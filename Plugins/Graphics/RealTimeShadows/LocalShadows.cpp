#include "LocalShadows.h"

#include "Shadows.h"

#include "RoPlugin.h"

#include <cstddef>
#include <cstring>
#include <string>

namespace enhanced {
  namespace {
    using namespace reshade::api;

    const char kSource[] = R"(
uniform float4 Screen;
uniform float4 Ray;
uniform float4 Decode;
texture DepthTexture { Format = R32F; };
texture SpriteTexture { Format = RGBA8; };
texture MaskTexture { Format = RGBA16F; };
sampler Depth { Texture = DepthTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };
sampler Sprite { Texture = SpriteTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };
sampler Mask { Texture = MaskTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };

struct Varying {
  float4 position : SV_Position;
  float4 light : TEXCOORD0;
  float4 foot : TEXCOORD1;
  float4 across : TEXCOORD2;
  float4 up : TEXCOORD3;
  float4 scale : TEXCOORD4;
  float4 bounds : TEXCOORD5;
};
Varying VS(float2 uv : TEXCOORD0, float4 light : TEXCOORD1, float4 foot : TEXCOORD2, float4 across : TEXCOORD3,
           float4 up : TEXCOORD4, float4 scale : TEXCOORD5, float4 bounds : TEXCOORD6) {
  Varying o;
  o.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
  o.light = light;
  o.foot = foot;
  o.across = across;
  o.up = up;
  o.scale = scale;
  o.bounds = bounds;
  return o;
}
float2 Disc(float index, float count) {
  float angle = index * 2.39996323;
  return sqrt((index + 0.5) / count) * float2(cos(angle), sin(angle));
}
float4 PSShadow(Varying i) : SV_Target {
  float2 uv = (i.position.xy + RENDERLAYER_PIXEL_OFFSET) * Screen.xy;
  float z = tex2Dlod(Depth, float4(uv, 0.0, 0.0)).r;
  float depth = Decode.x / max(1.0 - z / Decode.y, 0.000001);
  float3 p = float3((uv * Screen.zw - 0.5) * Ray.xz + Ray.yw, 1.0) * depth;
  float3 ray = i.light.xyz - p;
  float reach = 1.0 - dot(ray, ray) / (i.light.w * i.light.w);
  // Where the ray to the light crosses the card: 0 at the pixel, 1 at the light.
  float3 normal = cross(i.across.xyz, i.up.xyz);
  float along = dot(normal, ray);
  float t = dot(normal, i.foot.xyz - p) / (abs(along) > 0.0001 ? along : 0.0001);
  if (z > 0.99999 || reach <= 0.0 || t <= 0.0 || t >= 1.0) discard;
  float3 hit = p + ray * t - i.foot.xyz;
  float2 at = float2(dot(hit, i.across.xyz), dot(hit, i.up.xyz));
  // The light is about three units across: seen through the card its edge moves by that share of the way.
  float spread = 0.12 + 1.5 * t;
  float blocked = 0.0;
  [unroll] for (int s = 0; s < 8; ++s) {
    float2 q = at + Disc(s, 8) * spread;
    float2 texel = float2(dot(i.scale.xy, q) + i.across.w, dot(i.scale.zw, q) + i.up.w);
    float inside = all(texel >= i.bounds.xy) && all(texel <= i.bounds.zw) ? 1.0 : 0.0;
    blocked += inside * smoothstep(0.25, 0.75, tex2Dlod(Sprite, float4(texel, 0.0, 0.0)).a);
  }
  return blocked / 8.0 * i.foot.w * smoothstep(0.0, 0.5, reach);
}
float4 PSApply(Varying i) : SV_Target {
  float2 uv = (i.position.xy + RENDERLAYER_PIXEL_OFFSET) * Screen.xy;
  // Without the warm light the shade is cooler.
  return float4(lerp(float3(1.0, 1.0, 1.0), float3(0.26, 0.31, 0.42), tex2Dlod(Mask, float4(uv, 0.0, 0.0)).r * Decode.z), 1.0);
}
// The darkest of a sprite's layers and lights, then the picture multiplied once.
technique LocalShadows {
  pass { VertexShader = VS; PixelShader = PSShadow; BlendEnable = true; SrcBlend = ONE; DestBlend = ONE; BlendOp = MAX;
         SrcBlendAlpha = ONE; DestBlendAlpha = ONE; BlendOpAlpha = MAX; }
  pass { VertexShader = VS; PixelShader = PSApply; BlendEnable = true; SrcBlend = ZERO; DestBlend = SRCCOLOR; RenderTargetWriteMask = 7; }
}
)";
    const input_element kInputs[] = {
      {0, "TEXCOORD", 0, format::r32g32_float, 0, offsetof(LocalShadowVertex, u)},
      {1, "TEXCOORD", 1, format::r32g32b32a32_float, 0, offsetof(LocalShadowVertex, light)},
      {2, "TEXCOORD", 2, format::r32g32b32a32_float, 0, offsetof(LocalShadowVertex, foot)},
      {3, "TEXCOORD", 3, format::r32g32b32a32_float, 0, offsetof(LocalShadowVertex, across)},
      {4, "TEXCOORD", 4, format::r32g32b32a32_float, 0, offsetof(LocalShadowVertex, up)},
      {5, "TEXCOORD", 5, format::r32g32b32a32_float, 0, offsetof(LocalShadowVertex, scale)},
      {6, "TEXCOORD", 6, format::r32g32b32a32_float, 0, offsetof(LocalShadowVertex, bounds)},
    };

    struct State {
      device* owner = nullptr;
      bool failed = false;
      RenderLayerProgram* program = nullptr;
      RenderLayerTarget* mask = nullptr;
      unsigned width = 0, height = 0;
      int screen = -1, ray = -1, decode = -1, depth = -1, sprite = -1, maskTexture = -1;
      std::vector<unsigned char> uniforms;
    } g_state;

    bool Prepare(const RenderLayerFrame& frame) {
      State& s = g_state;
      if (s.owner != frame.device) {
        ReleaseLocalShadows(s.owner);
        s.owner = frame.device;
      }
      if (s.failed) return false;
      const char* why = nullptr;
      std::string errors;
      if (!s.program) {
        s.program = RenderLayer_CreateProgram(frame.device, frame.format, kSource, kInputs, 7, errors, "LocalShadows");
        if (s.program) {
          s.screen = RenderLayer_Uniform(s.program, "Screen");
          s.ray = RenderLayer_Uniform(s.program, "Ray");
          s.decode = RenderLayer_Uniform(s.program, "Decode");
          s.depth = RenderLayer_Texture(s.program, "DepthTexture");
          s.sprite = RenderLayer_Texture(s.program, "SpriteTexture");
          s.maskTexture = RenderLayer_Texture(s.program, "MaskTexture");
          s.uniforms.assign(RenderLayer_UniformSize(s.program), 0);
        }
        if (!s.program || s.screen < 0 || s.ray < 0 || s.decode < 0 || s.depth < 0 || s.sprite < 0 || s.maskTexture < 0) why = "shader";
        else g_host->Log("%s: shadows from torches and spells ready", kName);
      }
      if (!why && (s.width != frame.width || s.height != frame.height)) {
        RenderLayer_DestroyTarget(frame.device, s.mask);
        s.mask = RenderLayer_CreateTarget(frame.device, frame.width, frame.height, format::r16g16b16a16_float, false);
        s.width = frame.width;
        s.height = frame.height;
        if (!s.mask) why = "target";
      }
      if (!why) return true;
      g_host->Log("%s: no shadows from torches and spells (%s) %s", kName, why, errors.c_str());
      ReleaseLocalShadows(frame.device);
      s.owner = frame.device;
      s.failed = true;
      return false;
    }
  }

  void DrawLocalShadows(const RenderLayerFrame& frame, const LocalShadows& shadows) {
    if (!Prepare(frame)) return;
    State& s = g_state;
    const resource_view depth = RenderLayer_ReadDepth(frame);
    if (depth == 0) return;
    std::memcpy(s.uniforms.data() + s.screen, shadows.screen, sizeof(shadows.screen));
    std::memcpy(s.uniforms.data() + s.ray, shadows.ray, sizeof(shadows.ray));
    std::memcpy(s.uniforms.data() + s.decode, shadows.decode, sizeof(shadows.decode));
    RenderLayer_MarkGpu(frame, "before local shadows");
    constexpr float none[4] = {};
    RenderLayer_ClearTarget(frame, s.mask, none, 1.0f);
    resource_view textures[3] = {depth, depth, depth};
    const void* bound = nullptr;
    for (const ShadowBatch& batch : shadows.batches) {
      if (batch.texture != bound) {
        textures[s.sprite] = RenderLayer_GameTexture(frame, batch.texture);
        if (bound) RenderLayer_BindTextures(s.program, frame, 0, textures);
        else RenderLayer_BindPassTo(s.program, frame, 0, s.mask, s.uniforms.data(), textures);
        bound = batch.texture;
      }
      RenderLayer_Draw(frame, shadows.vertices.data() + batch.first, batch.count, sizeof(LocalShadowVertex));
    }
    LocalShadowVertex screen[3] = {};
    screen[1].u = 2.0f;
    screen[2].v = 2.0f;
    textures[s.sprite] = depth;
    textures[s.maskTexture] = RenderLayer_TargetTexture(frame, s.mask);
    RenderLayer_BindPass(s.program, frame, 1, s.uniforms.data(), textures);
    RenderLayer_Draw(frame, screen, 3, sizeof(LocalShadowVertex));
    RenderLayer_MarkGpu(frame, "local shadows");
  }

  void PrepareLocalShadows() {
    RenderLayer_PrepareProgram(kSource, "LocalShadows");
  }

  void ReleaseLocalShadows(device* device) {
    if (!device || device != g_state.owner) return;
    RenderLayer_DestroyTarget(device, g_state.mask);
    RenderLayer_DestroyProgram(g_state.program);
    g_state = {};
  }
}
