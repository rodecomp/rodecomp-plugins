#include "ShadowEffect.h"

#include "Shadows.h"

#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace enhanced {
  namespace {
    using namespace reshade::api;

    // The depth map's side, from ShadowQuality (SetShadowQuality).
    unsigned kMapSize = 2048;
    // Defines put before kSource for Medium and Low; empty for High, which compiles kSource as it is.
    std::string g_defines;
    std::string g_source;
    // The depth map holds casters this far before and behind the focus along the light: taller than any map.
    constexpr float kDepthRange = 4000.0f;

    // Three techniques, one per vertex layout: Casters (passes: solid, cut out by a repeating texture, by a clamped
    // one), Receive (full screen) and Sprites. Clip-space positions land on the same pixels on every device
    // (RenderLayerApi.h), so nothing here shifts by half a pixel.
    const char kSource[] = R"(
#ifndef SHADOW_BLOCKERS
#define SHADOW_BLOCKERS 12
#define SHADOW_TAPS 24
#define SPRITE_TAPS 8
#define SPRITE_RADIUS 2.5
#endif
uniform float4 LightX;   // world -> map clip x
uniform float4 LightY;   // world -> map clip y
uniform float4 LightZ;   // world -> map depth 0..1
uniform float4 Screen;   // 1 / width, 1 / height, width, height
uniform float4 Ray;      // view x per pixel x, offset; view y per pixel y, offset (divided by the view depth)
uniform float4 Decode;   // depth decode offset, scale; opacity; penumbra (map uv per unit of map depth)
uniform float4 MapU;     // view -> map u
uniform float4 MapV;     // view -> map v
uniform float4 MapZ;     // view -> map depth
uniform float4 Map;      // one map texel (uv), depth bias, blocker search radius (uv), contact strength
uniform float4 Shade;    // the colour of the shade
uniform float4 History; // previous visibility weight, maximum retained difference, terrain normal radius in world units
#if RENDERLAYER_GATHER
uniform float4 Dirty;
#endif
// DX12 retains the exact receiver Z alongside visibility. A regional hit
// copies both channels, so the pair always describes the same receiver.
#if RENDERLAYER_GATHER
texture VisibilityTexture { Format = RG32F; };
#else
texture VisibilityTexture { Format = R32F; };
#endif
sampler Visibility { Texture = VisibilityTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };
texture PreviousTexture { Format = R32F; };
sampler Previous { Texture = PreviousTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };

texture CasterTexture { Format = RGBA8; };
texture DepthTexture { Format = R32F; };
texture TerrainTexture { Format = R32F; };
sampler Terrain { Texture = TerrainTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };
texture ShadowMapTexture { Format = R32F; };
texture SpriteTexture { Format = RGBA8; };
// The map's models repeat their textures; sprites are clamped.
sampler CasterWrap { Texture = CasterTexture; AddressU = WRAP; AddressV = WRAP; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };
sampler CasterClamp { Texture = CasterTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };
sampler Depth { Texture = DepthTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };
sampler ShadowMap { Texture = ShadowMapTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };
sampler Sprite { Texture = SpriteTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };

// Casters, seen from the sun into the depth map.
struct CasterOut { float4 position : SV_Position; float3 data : TEXCOORD0; };
CasterOut VSCaster(float3 position : TEXCOORD0, float2 uv : TEXCOORD1) {
  float4 world = float4(position, 1.0);
  float3 light = float3(dot(LightX, world), dot(LightY, world), dot(LightZ, world));
  CasterOut o;
  // A caster nearer the sun than the map's range still casts: it is kept on the near plane.
  o.position = float4(light.x, light.y, max(light.z, 0.0), 1.0);
  o.data = float3(uv, light.z);
  return o;
}
float4 PSCasterSolid(float4 pixel : SV_Position, float3 data : TEXCOORD0) : SV_Target { return float4(data.z, 0.0, 0.0, 1.0); }
float4 PSCasterWrap(float4 pixel : SV_Position, float3 data : TEXCOORD0) : SV_Target {
  if (tex2D(CasterWrap, data.xy).a < 0.5) discard;
  return float4(data.z, 0.0, 0.0, 1.0);
}
float4 PSCasterClamp(float4 pixel : SV_Position, float3 data : TEXCOORD0) : SV_Target {
  if (tex2D(CasterClamp, data.xy).a < 0.5) discard;
  return float4(data.z, 0.0, 0.0, 1.0);
}

float MapDepth(float2 uv) { return tex2Dlod(ShadowMap, float4(uv, 0.0, 0.0)).r; }
// The four texels from the one centred at `base` (x right, y down): (base, +x, +y, +xy). One hardware gather where
// there is one, aimed at their shared corner (half a texel from every edge of the footprint); the same four point
// fetches otherwise. The same values either way.
float4 MapDepth4(float2 base) {
#if RENDERLAYER_GATHER
  float4 g = tex2DgatherR(ShadowMap, base + 0.5 * Map.x);
  return float4(g.w, g.z, g.x, g.y);
#else
  return float4(MapDepth(base), MapDepth(base + float2(Map.x, 0.0)), MapDepth(base + float2(0.0, Map.x)), MapDepth(base + Map.xx));
#endif
}
// A disc of evenly spread samples (Vogel). The same for every pixel: a per-pixel turn would show as grain, which
// nothing here averages away over time.
float2 Disc(float index, float count) {
  float angle = index * 2.39996323;
  return sqrt((index + 0.5) / count) * float2(cos(angle), sin(angle));
}
// Receiver plane at the four texel centres, in MapDepth4 order. The same two offsets
// on each axis serve both comparisons in that row or column.
float4 PlaneDepth4(float2 base, float2 centre, float reference, float2 slope) {
  float2 x = (base.x + float2(0.0, Map.x) - centre.x) * slope.x;
  float2 y = (base.y + float2(0.0, Map.x) - centre.y) * slope.y;
  return reference + (x.xyxy + y.xxyy);
}
// How lit `uv` is, 0..1: the four texels around it are compared, each with the receiver's plane at its own centre,
// and the results are blended by where uv lies between them, so the answer changes smoothly across a texel.
float Lit(float2 uv, float2 centre, float reference, float2 slope) {
  float2 t = uv / Map.x - 0.5;
  float2 f = frac(t);
  float2 base = (floor(t) + 0.5) * Map.x;
  float4 lit = step(PlaneDepth4(base, centre, reference, slope), MapDepth4(base));
  return lerp(lerp(lit.x, lit.y, f.x), lerp(lit.z, lit.w, f.x), f.y);
}

)"
R"(
// The world's pixels the sun does not reach, darkened: a full-screen pass multiplying the picture.
struct ScreenOut { float4 position : SV_Position; float2 uv : TEXCOORD0; };
ScreenOut VSScreen(float2 position : TEXCOORD0) {
  ScreenOut o;
  o.position = float4(position, 0.0, 1.0);
  o.uv = float2(position.x * 0.5 + 0.5, 0.5 - position.y * 0.5);
  return o;
}
// Render the same terrain triangles from the camera, before any models can hide them. Linear
// view depth is perspective-correct; the depth attachment selects the frontmost terrain face.
struct TerrainOut { float4 position : SV_Position; float depth : TEXCOORD0; };
TerrainOut VSTerrain(float3 position : TEXCOORD0, float2 uv : TEXCOORD1) {
  float4 world = float4(position, 1.0);
  // The terrain pass binds the camera matrix in the caster projection slots.
  float3 p = float3(dot(LightX, world), dot(LightY, world), dot(LightZ, world));
  float2 screen = (p.xy - Ray.yw * p.z) / Ray.xz + 0.5 * p.z;
  TerrainOut o;
  o.position = float4((screen * Screen.xy * 2.0 - p.z) * float2(1.0, -1.0), (p.z - Decode.x) * Decode.y, p.z);
  o.depth = p.z;
  return o;
}
float4 PSTerrain(float4 pixel : SV_Position, float depth : TEXCOORD0) : SV_Target {
  return float4(depth, 0.0, 0.0, 1.0);
}

// A point sample belongs to the centre of its actual texel, not the fractional probe position.
float3 ReceiverOffset(float2 uv, float2 delta, float3 view) {
  float depth = tex2Dlod(Terrain, float4(uv + delta, 0.0, 0.0)).r;
  float2 pixel = clamp(floor((uv + delta) * Screen.zw), 0.0, Screen.zw - 1.0);
  float3 offset = float3(pixel * Ray.xz + Ray.yw, 1.0) * depth - view;
  return float3(dot(MapU.xyz, offset), dot(MapV.xyz, offset), dot(MapZ.xyz, offset));
}
float4 PSReceive(float4 pixelPosition : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  // The pixel back in view space, then in the light's.
  float z = tex2Dlod(Depth, float4(uv, 0.0, 0.0)).r;
  float2 pixel = uv * Screen.zw - 0.5;
  float depth = Decode.x / max(1.0 - z / Decode.y, 0.000001);
  float4 view = float4((pixel.x * Ray.x + Ray.y) * depth, (pixel.y * Ray.z + Ray.w) * depth, depth, 1.0);
  float3 light = float3(dot(MapU, view), dot(MapV, view), dot(MapZ, view));

  // How the receiver's depth changes across the map, from its neighbours on screen: each sample is compared with
  // the receiver's own plane, so a slope does not shadow itself (receiver-plane depth bias).
  float3 dx = ddx(light), dy = ddy(light);
#if RENDERLAYER_GATHER
  // Check precisely the receiver stencil, including the derivative quad. Only
  // reuse outside both the old and new projected caster footprints.
  if (any(light.xy < Dirty.xy) || any(light.xy > Dirty.zw)) {
    // All four lanes share the same quad centre, including clamped border lanes.
    float2 centre = (2.0 * floor(pixelPosition.xy * 0.5) + 1.0) * Screen.xy;
    bool same = all(tex2DgatherR(Depth, centre) == tex2DgatherG(Visibility, centre));
    // Terrain depth is immutable for this projection; only the scene's derivative quad can change.
    if (same) return tex2Dlod(Visibility, float4(uv, 0.0, 0.0));
  }
#endif
  // Use the same footprint for blocker bias and grazing visibility. Mixing a triangle-local
  // slope with a filtered incidence leaves triangular steps along low-angle shore shadows.
  // Compare in device depth: projection and rasterization round differently by a few float ULPs.
  float ground = tex2Dlod(Terrain, float4(uv, 0.0, 0.0)).r;
  if (History.z > 0.0 && ground > 0.0 && abs((1.0 - Decode.x / ground) * Decode.y - z) < 0.000001) {
    float2 pixels = clamp(round(History.z / (abs(Ray.xz) * ground)), 1.0, 80.0);
    float2 radius = pixels * Screen.xy;
    float2 innerPixels = max(round(pixels * 0.4), 1.0);
    float2 innerRadius = innerPixels * Screen.xy;
    float2 ratio = pixels / innerPixels;
    float3 left = ReceiverOffset(uv, float2(-radius.x, 0.0), view.xyz);
    float3 right = ReceiverOffset(uv, float2(radius.x, 0.0), view.xyz);
    float3 up = ReceiverOffset(uv, float2(0.0, -radius.y), view.xyz);
    float3 down = ReceiverOffset(uv, float2(0.0, radius.y), view.xyz);
    // A bend in one axis must not drop both tangents back to a single
    // triangle. Use the inner footprint when the outer one crosses a ledge.
    float3 west = ReceiverOffset(uv, float2(-innerRadius.x, 0.0), view.xyz);
    float3 east = ReceiverOffset(uv, float2(innerRadius.x, 0.0), view.xyz);
    float3 north = ReceiverOffset(uv, float2(0.0, -innerRadius.y), view.xyz);
    float3 south = ReceiverOffset(uv, float2(0.0, innerRadius.y), view.xyz);
    float3 metric = float3(1.0, 1.0, Shade.w) * History.w;
    float2 outer = float2(length((left+right)*metric), length((up+down)*metric));
    float2 inner = float2(length((west+east)*metric), length((north+south)*metric)) * ratio;
    float2 wide = 1.0 - smoothstep(0.65, 1.6, outer);
    float2 valid = 1.0 - smoothstep(0.75, 1.8, inner);
    float3 tx = lerp((east-west)*ratio.x, right-left, wide.x * 0.75);
    float3 ty = lerp((south-north)*ratio.y, down-up, wide.y * 0.75);
    dx = lerp(dx, tx * (0.5 * Screen.x / radius.x), valid.x);
    dy = lerp(dy, ty * (0.5 * Screen.y / radius.y), valid.y);
  }
  float3 plane = cross(dx, dy);
  float2 slope = abs(plane.z) > 1e-12 ? -plane.xy / plane.z : float2(0.0, 0.0);
  float slopeLimit = 6.0 * Map.y / Map.x;
  slope = clamp(slope, -slopeLimit, slopeLimit);
  // Plane correction already compensates for texel offsets. Keep the full safety margin on
  // grazing faces, where a small error in the slope becomes a large error in depth.
  plane.xy *= Shade.w;
  float incidence = abs(plane.z) * rsqrt(max(dot(plane, plane), 1e-30));
  float contact = Map.w * smoothstep(0.18, 0.65, incidence);
  float bias = Map.y * (1.0 - 0.78 * contact);
  float reference = light.z - bias;

  // Filter the blocker decision, not raw depths: interpolating across a silhouette would invent
  // a caster between the feet and the ground. A moving texel now changes the penumbra gradually.
  float blockers = 0.0, separation = 0.0;
#if RENDERLAYER_GATHER
  [unroll]
#endif
  for (int i = 0; i < SHADOW_BLOCKERS; ++i) {
    float2 sampleUV = light.xy + Disc(i, SHADOW_BLOCKERS) * Map.z;
    float2 grid = sampleUV / Map.x - 0.5;
    float2 f = frac(grid);
    float2 base = (floor(grid) + 0.5) * Map.x;
    float4 d = MapDepth4(base);
    float4 gap = PlaneDepth4(base, light.xy, reference, slope) - d;
    float4 w = float4(1.0 - f, f);
    float4 weight = w.xzxz * w.yyww * saturate(gap / bias);
    blockers += dot(weight, float4(1.0, 1.0, 1.0, 1.0));
    separation += dot(weight, gap + bias);
  }
  float radius = clamp(separation * Decode.w / max(blockers, 1.0), Map.x, Map.z);
  // A blocker only just inside the search is far from the pixel: the filter grows with how many were found, so the
  // shadow's outer edge fades in instead of starting where the search first meets it.
  radius = lerp(Map.x, radius, saturate(blockers / 4.0));
  radius -= Map.x * 0.42 * contact * (1.0 - smoothstep(Map.x, 2.0 * Map.x, radius));
  float lit = 0.0;
#if RENDERLAYER_GATHER
  [unroll]
#endif
  for (int j = 0; j < SHADOW_TAPS; ++j) lit += Lit(light.xy + Disc(j, SHADOW_TAPS) * radius, light.xy, reference, slope);
  float shadow = 1.0 - lit / SHADOW_TAPS;
  // Edge-on faces cover less than a texel and their depth slope changes sign at grazing incidence.
  // Fade the unreliable comparison into partial shade there. Shade.w converts depth to UV units.
  shadow = lerp(0.5, shadow, smoothstep(0.02, 0.16, incidence));

  // Nothing beyond the map's edge, on the sky, or outside the map's depth.
  float2 edge = min(light.xy, 1.0 - light.xy);
  shadow *= saturate(min(edge.x, edge.y) * 24.0) * step(z, 0.99999) * step(light.z, 1.0);
  return float4(shadow, z, 0.0, 1.0);
}
// History must continue to converge even on frames that reuse the raw visibility.
float Accumulate(float shadow, float prior) {
  return shadow + History.x * clamp(prior - shadow, -History.y, History.y);
}
float4 FilterVisibility(float2 uv, float shadow) {
  if (History.x > 0.0) shadow = Accumulate(shadow, tex2Dlod(Previous, float4(uv, 0.0, 0.0)).r);
  return float4(shadow, 0.0, 0.0, 1.0);
}
float4 HistoryValue(float2 uv) {
  return FilterVisibility(uv, tex2Dlod(Visibility, float4(uv, 0.0, 0.0)).r);
}
float4 PSHistory(float4 pixel : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return HistoryValue(uv); }
#if RENDERLAYER_GATHER
texture OpaqueTexture;
sampler OpaqueColour { Texture = OpaqueTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; };
struct Restored { float4 colour : SV_Target0; float4 mask : SV_Target1; float depth : SV_Depth; };
Restored PSRestore(float4 pixel : SV_Position, float2 uv : TEXCOORD0) {
  Restored o;
  // Restore is one-to-one: use the raster pixel, not interpolated UVs.
  int2 cell = int2(pixel.xy);
  float2 receiver = tex2Dfetch(Visibility, cell).rg;
  o.colour = tex2Dfetch(OpaqueColour, cell);
  float shadow = receiver.r;
  if (History.x > 0.0)
    shadow = Accumulate(shadow, tex2Dfetch(Previous, cell).r);
  o.mask = float4(shadow, 0.0, 0.0, 1.0);
  o.colour.rgb *= lerp(float3(1.0, 1.0, 1.0), Shade.rgb, o.mask.r * Decode.z);
  o.depth = receiver.g;
  return o;
}
struct Filtered { float4 colour : SV_Target0; float4 mask : SV_Target1; };
Filtered PSFiltered(float4 pixel : SV_Position, float2 uv : TEXCOORD0) {
  Filtered o;
  o.mask = HistoryValue(uv);
  o.colour = float4(lerp(float3(1.0, 1.0, 1.0), Shade.rgb, o.mask.r * Decode.z), 1.0);
  return o;
}
#endif
float4 PSApply(float4 pixel : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float shadow = tex2Dlod(Previous, float4(uv, 0.0, 0.0)).r;
  return float4(lerp(float3(1.0, 1.0, 1.0), Shade.rgb, shadow * Decode.z), 1.0);
}

// The sprites, darkened one by one where the map and its models shade them.
struct SpriteOut { float4 position : SV_Position; float2 uv : TEXCOORD0; float3 light : TEXCOORD1; };
// A vertex the game already placed on screen, drawn again where it was, a hair nearer: the depth the device computes
// here is not bit for bit the one it wrote for the game's own vertex, and an equal-depth test would pass on some rows
// and fail on others, differently each frame. The margin is far below the step between two sprite layers.
SpriteOut VSSprite(float4 screen : TEXCOORD0, float2 uv : TEXCOORD1, float3 world : TEXCOORD2) {
  float4 place = float4(world, 1.0);
  float w = 1.0 / screen.w;
  float2 clipXY = float2((screen.x + 0.5) * Screen.x * 2.0 - 1.0, 1.0 - (screen.y + 0.5) * Screen.y * 2.0);
  SpriteOut o;
  o.position = float4(clipXY * w, max(screen.z - 0.00003, 0.0) * w, w);
  o.uv = uv;
  o.light = float3(dot(LightX, place) * 0.5 + 0.5, 0.5 - dot(LightY, place) * 0.5, dot(LightZ, place));
  return o;
}
float4 PSSprite(float4 pixel : SV_Position, float2 uv : TEXCOORD0, float3 light : TEXCOORD1) : SV_Target {
  if (tex2D(Sprite, uv).a < 0.5) discard;
  float reference = light.z - 3.0 * Map.y;
  float lit = 0.0;
  for (int i = 0; i < SPRITE_TAPS; ++i) lit += Lit(light.xy + Disc(i, SPRITE_TAPS) * SPRITE_RADIUS * Map.x, light.xy, reference, float2(0.0, 0.0));
  float shadow = 1.0 - lit / SPRITE_TAPS;
  float2 edge = min(light.xy, 1.0 - light.xy);
  shadow *= saturate(min(edge.x, edge.y) * 24.0) * step(light.z, 1.0);
  return float4(lerp(float3(1.0, 1.0, 1.0), Shade.rgb, shadow * Decode.z), 1.0);
}

// Passes 0-2: sun casters (solid, repeating, clamped). Pass 3: camera-space terrain only.
technique Casters {
  pass { VertexShader = VSCaster; PixelShader = PSCasterSolid; PrimitiveTopology = TRIANGLELIST; }
  pass { VertexShader = VSCaster; PixelShader = PSCasterWrap; PrimitiveTopology = TRIANGLELIST; }
  pass { VertexShader = VSCaster; PixelShader = PSCasterClamp; PrimitiveTopology = TRIANGLELIST; }
  pass { VertexShader = VSTerrain; PixelShader = PSTerrain; PrimitiveTopology = TRIANGLELIST; }
}
// The target multiplied by the shade.
technique Receive {
  pass {
    VertexShader = VSScreen;
    PixelShader = PSReceive;
    PrimitiveTopology = TRIANGLESTRIP;
  }
  pass {
    VertexShader = VSScreen;
    PixelShader = PSApply;
    PrimitiveTopology = TRIANGLESTRIP;
    BlendEnable = true;
    SrcBlend = ZERO;
    DestBlend = SRCCOLOR;
    RenderTargetWriteMask = 7;
  }
  pass { VertexShader = VSScreen; PixelShader = PSHistory; PrimitiveTopology = TRIANGLESTRIP; }
#if RENDERLAYER_GATHER
  pass {
    VertexShader = VSScreen; PixelShader = PSFiltered; PrimitiveTopology = TRIANGLESTRIP;
    BlendEnable = true; SrcBlend = ZERO; DestBlend = SRCCOLOR; RenderTargetWriteMask = 7;
  }
  pass { VertexShader = VSScreen; PixelShader = PSRestore; PrimitiveTopology = TRIANGLESTRIP; }
#endif
}
// Multiplied where the sprite is the nearest thing drawn, and once per pixel: the stencil counts.
technique Sprites {
  pass {
    VertexShader = VSSprite;
    PixelShader = PSSprite;
    PrimitiveTopology = TRIANGLELIST;
    BlendEnable = true;
    SrcBlend = ZERO;
    DestBlend = SRCCOLOR;
    RenderTargetWriteMask = 7;
    StencilEnable = true;
    StencilFunc = EQUAL;
    StencilRef = 0;
    StencilPass = INCRSAT;
    StencilFail = KEEP;
    StencilZFail = KEEP;
  }
}
)";

    const input_element kCasterInputs[] = {
      {0, "TEXCOORD", 0, format::r32g32b32_float, 0, offsetof(ShadowVertex, x)},
      {1, "TEXCOORD", 1, format::r32g32_float, 0, offsetof(ShadowVertex, u)},
    };
    const input_element kScreenInputs[] = {
      {0, "TEXCOORD", 0, format::r32g32_float, 0, 0},
    };
    const input_element kSpriteInputs[] = {
      {0, "TEXCOORD", 0, format::r32g32b32a32_float, 0, offsetof(ShadowReceiverVertex, x)},
      {1, "TEXCOORD", 1, format::r32g32_float, 0, offsetof(ShadowReceiverVertex, u)},
      {2, "TEXCOORD", 2, format::r32g32b32_float, 0, offsetof(ShadowReceiverVertex, worldX)},
    };

    enum Row { kLightX, kLightY, kLightZ, kScreen, kRay, kDecode, kMapU, kMapV, kMapZ, kMap, kShade, kHistory, kDirty, kRows };
    const char* const kRowNames[kRows] = {"LightX", "LightY", "LightZ", "Screen", "Ray", "Decode", "MapU", "MapV", "MapZ", "Map", "Shade", "History", "Dirty"};
    enum Tex { kCaster, kDepth, kShadowMap, kSprite, kPrevious, kVisibility, kOpaque, kTerrain, kTextures };
    const char* const kTextureNames[kTextures] = {"CasterTexture", "DepthTexture", "ShadowMapTexture", "SpriteTexture", "PreviousTexture", "VisibilityTexture", "OpaqueTexture", "TerrainTexture"};
    enum CasterPass { kSolid, kCutoutWrap, kCutoutClamp, kTerrainDepth };

    struct Program {
      RenderLayerProgram* program = nullptr;
      int rows[kRows] = {};
      int textures[kTextures] = {};
      std::vector<unsigned char> uniforms;
    };

    // Only the render-side callbacks touch this: programs, targets, visibility history and the fixed GPU buffer.
    struct State {
      device* owner = nullptr;
      bool failed = false;
      Program casters, receive, sprites;
      RenderLayerTarget* history[2] = {};
      RenderLayerTarget* visibility = nullptr;
      RenderLayerTarget* priorVisibility = nullptr;
      RenderLayerTarget* terrain = nullptr;
      bool terrainValid = false;
      unsigned long long visibilityRevision = 0;
      float visibilityRows[kRows][4] = {};
      std::vector<ShadowVertex> moving;
      std::vector<ShadowBatch> movingBatches;
      unsigned width = 0, height = 0;
      ShadowView previous = {};
      ULONGLONG tick = 0;
      RenderLayerTarget* map = nullptr;         // R32F with its own depth buffer
      RenderLayerTarget* staticMap = nullptr;   // the map with the terrain and the models only
      bool staticReady = false;                 // spriteMap is this frame's
      RenderLayerTarget* spriteMap = nullptr;   // staticMap or fixedMap: the terrain and the models only
      // The terrain and the models drawn into the map (colour and depth), kept while what they were drawn with stays:
      // the light rows, the GPU buffer's revision and the batches. Direct3D 12 only (RenderLayer copies depth there).
      RenderLayerTarget* fixedMap = nullptr;
      bool fixedMapValid = false;
      float fixedMapRows[3][4] = {};
      float lastRows[3][4] = {};                // the previous frame's light rows
      unsigned fixedMapRevision = 0;
      std::vector<ShadowBatch> fixedMapBatches;
      // Verify: the cached map and a redrawn one read back and compared some frames later.
      RenderLayerTarget* verifyMap = nullptr;
      resource readback = {};
      unsigned readbackPitch = 0, readbackDepthPitch = 0;
      unsigned pendingFrames = 0;              // frames until the readback holds a comparison; 0: none pending
      unsigned hitsSinceCheck = 0;
      std::uint64_t hits = 0, misses = 0, checks = 0, mismatches = 0;
      ULONGLONG lastReport = 0;
      RenderLayerBuffer* fixed = nullptr;
      unsigned fixedRevision = 0;
      unsigned fixedCount = 0;
      bool fixedUploaded = false;
      float anchor[3] = {};
      bool anchored = false;
    } g_state;

    void Fail(device* device, const char* why) {
      g_host->Log("%s: shadows unavailable (%s); the game's are kept", kName, why);
      ReleaseShadowEffect(g_state.owner);
      g_state.owner = device;
      g_state.failed = true;
    }

    bool Create(const RenderLayerFrame& frame, Program& out, const char* technique, const input_element* inputs, unsigned count) {
      std::string errors;
      out.program = RenderLayer_CreateProgram(frame.device, frame.format, g_source.c_str(), inputs, count, errors, technique);
      if (!out.program) {
        g_host->Log("%s: shadow shader %s: %s", kName, technique, errors.c_str());
        return false;
      }
      for (int i = 0; i < kRows; ++i) out.rows[i] = RenderLayer_Uniform(out.program, kRowNames[i]);
      for (int i = 0; i < kTextures; ++i) out.textures[i] = RenderLayer_Texture(out.program, kTextureNames[i]);
      out.uniforms.assign(RenderLayer_UniformSize(out.program), 0);
      return true;
    }

    bool Prepare(const RenderLayerFrame& frame) {
      if (g_state.owner != frame.device) {
        ReleaseShadowEffect(g_state.owner);
        g_state.owner = frame.device;
      }
      if (g_state.failed) return false;
      if (frame.width != g_state.width || frame.height != g_state.height) {
        g_state.width = frame.width;
        g_state.height = frame.height;
        g_state.tick = 0;
        g_state.visibilityRevision = 0;
        RenderLayer_DestroyTarget(frame.device, g_state.visibility);
        RenderLayer_DestroyTarget(frame.device, g_state.terrain);
        g_state.terrain = nullptr;
        g_state.terrainValid = false;
        const auto visibilityFormat = frame.device->get_api() == device_api::d3d12 ? format::r32g32_float : format::r32_float;
        g_state.visibility = RenderLayer_CreateTarget(frame.device, frame.width, frame.height, visibilityFormat, false);
        if (frame.device->get_api() == device_api::d3d12) {
          RenderLayer_DestroyTarget(frame.device, g_state.priorVisibility);
          g_state.priorVisibility = RenderLayer_CreateTarget(frame.device, frame.width, frame.height, visibilityFormat, false);
        }
        if (!g_state.visibility) {
          Fail(frame.device, "visibility allocation failed");
          return false;
        }
        for (auto& target : g_state.history) {
          RenderLayer_DestroyTarget(frame.device, target);
          target = RenderLayer_CreateTarget(frame.device, frame.width, frame.height, format::r32_float, false);
          if (!target) {
            Fail(frame.device, "visibility history allocation failed");
            return false;
          }
        }
      }
      if (g_state.map) return true;
      if (!Create(frame, g_state.casters, "Casters", kCasterInputs, 2) || !Create(frame, g_state.receive, "Receive", kScreenInputs, 1) ||
          !Create(frame, g_state.sprites, "Sprites", kSpriteInputs, 3)) {
        Fail(frame.device, "their shaders could not be built");
        return false;
      }
      if (g_state.receive.textures[kPrevious] < 0 || g_state.receive.textures[kVisibility] < 0) {
        Fail(frame.device, "visibility history sampler is unavailable");
        return false;
      }
      g_state.map = RenderLayer_CreateTarget(frame.device, kMapSize, kMapSize, format::r32_float, true);
      if (frame.device->get_api() == device_api::d3d12) {
        g_state.fixedMap = RenderLayer_CreateTarget(frame.device, kMapSize, kMapSize, format::r32_float, true);
        if (!g_state.fixedMap) g_host->Log("%s: no memory to keep the map's casters between frames; drawn every frame", kName);
      }
      g_state.staticMap = RenderLayer_CreateTarget(frame.device, kMapSize, kMapSize, format::r32_float, false);
      g_state.fixed = RenderLayer_CreateBuffer(frame.device);
      if (!g_state.map || !g_state.staticMap || !g_state.fixed) {
        Fail(frame.device, "the depth map could not be created");
        return false;
      }
      g_host->Log("%s: shadows ready (%ux%u depth map)", kName, kMapSize, kMapSize);
      return true;
    }

    void Set(Program& p, Row row, const float* values) {
      if (p.rows[row] >= 0) std::memcpy(p.uniforms.data() + p.rows[row], values, 4 * sizeof(float));
    }

    float Dot(const float* a, const float* b) {
      return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    }

    void Cross(const float* a, const float* b, float* out) {
      out[0] = a[1] * b[2] - a[2] * b[1];
      out[1] = a[2] * b[0] - a[0] * b[2];
      out[2] = a[0] * b[1] - a[1] * b[0];
    }

    // Every row any of the three programs reads.
    struct Rows {
      float r[kRows][4];
    };

    // world -> light as n . p + k, rewritten for a view-space point (view = B p + t).
    void ToView(const float* n, float k, const double inverse[3][3], const float* t, float* row) {
      for (int j = 0; j < 3; ++j) row[j] = static_cast<float>(n[0] * inverse[0][j] + n[1] * inverse[1][j] + n[2] * inverse[2][j]);
      row[3] = k - Dot(row, t);
    }

    bool Build(const ShadowView& view, unsigned width, unsigned height, Rows& rows) {
      // The light's axes: forward along its rays, right and up across them.
      const float forward[3] = {-view.towardsLight[0], -view.towardsLight[1], -view.towardsLight[2]};
      const float helper[3] = {std::fabs(forward[1]) < 0.99f ? 0.0f : 1.0f, std::fabs(forward[1]) < 0.99f ? 1.0f : 0.0f, 0.0f};
      float right[3], up[3];
      Cross(helper, forward, right);
      const float length = std::sqrt(Dot(right, right));
      if (!(length > 1e-6f) || !(view.radius > 0.0f)) return false;
      for (float& value : right) value /= length;
      Cross(forward, right, up);

      // Snap camera motion, not the rotating projection of the entire world. Keep the grid
      // anchored near the player so the sun's angular velocity acts on local distances only.
      const float texel = 2.0f * view.radius / kMapSize;
      float* anchor = g_state.anchor;
      if (!g_state.anchored) {
        std::copy_n(view.focus, 3, anchor);
        g_state.anchored = true;
      }
      const float delta[3] = {view.focus[0] - anchor[0], view.focus[1] - anchor[1], view.focus[2] - anchor[2]};
      const float shiftX = std::round(Dot(delta, right) / texel) * texel;
      const float shiftY = std::round(Dot(delta, up) / texel) * texel;
      const float shiftZ = Dot(delta, forward);
      for (int i = 0; i < 3; ++i)
        anchor[i] += right[i] * shiftX + up[i] * shiftY + forward[i] * shiftZ;
      const float centreRight = Dot(anchor, right);
      const float centreUp = Dot(anchor, up);
      const float centreForward = Dot(anchor, forward);
      const float inverseRadius = 1.0f / view.radius, inverseDepth = 0.5f / kDepthRange;

      rows = {};
      float (*r)[4] = rows.r;
      for (int i = 0; i < 3; ++i) {
        r[kLightX][i] = right[i] * inverseRadius;
        r[kLightY][i] = up[i] * inverseRadius;
        r[kLightZ][i] = forward[i] * inverseDepth;
      }
      r[kLightX][3] = -centreRight * inverseRadius;
      r[kLightY][3] = -centreUp * inverseRadius;
      r[kLightZ][3] = (kDepthRange - centreForward) * inverseDepth;

      // view = B p + t; the receiver pass starts from view space, so each light row goes through B's inverse.
      const float* m = view.view;
      const double b[3][3] = {{m[0], m[3], m[6]}, {m[1], m[4], m[7]}, {m[2], m[5], m[8]}};
      const float t[3] = {m[9], m[10], m[11]};
      double inverse[3][3];
      const double det = b[0][0] * (b[1][1] * b[2][2] - b[1][2] * b[2][1]) - b[0][1] * (b[1][0] * b[2][2] - b[1][2] * b[2][0]) +
                         b[0][2] * (b[1][0] * b[2][1] - b[1][1] * b[2][0]);
      if (std::fabs(det) < 1e-12) return false;
      for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
          const int r0 = (j + 1) % 3, r1 = (j + 2) % 3, c0 = (i + 1) % 3, c1 = (i + 2) % 3;
          inverse[i][j] = (b[r0][c0] * b[r1][c1] - b[r0][c1] * b[r1][c0]) / det;
        }
      }
      float mapU[3], mapV[3];
      for (int i = 0; i < 3; ++i) {
        mapU[i] = 0.5f * r[kLightX][i];
        mapV[i] = -0.5f * r[kLightY][i];
      }
      const float scale = view.numerator * view.scaleX, scaleY = view.numerator * view.scaleY;
      if (std::fabs(scale) < 1e-6f || std::fabs(scaleY) < 1e-6f) return false;
      r[kScreen][0] = 1.0f / width, r[kScreen][1] = 1.0f / height, r[kScreen][2] = static_cast<float>(width), r[kScreen][3] = static_cast<float>(height);
      r[kRay][0] = 1.0f / scale, r[kRay][1] = -view.centerX / scale, r[kRay][2] = 1.0f / scaleY, r[kRay][3] = -view.centerY / scaleY;
      r[kDecode][0] = view.offset;
      r[kDecode][1] = 1.0067114f * view.numerator;
      r[kDecode][2] = std::clamp(view.opacity, 0.0f, 1.0f);
      // A caster `d` units of depth before the receiver spreads its edge over d * tan(sun's half-angle); the sun is
      // drawn larger than life (about 2 degrees at softness 1), as games do, so the gradient is visible.
      r[kDecode][3] = 2.0f * kDepthRange * 0.035f * std::max(view.softness, 0.0f) / (2.0f * view.radius);
      ToView(mapU, 0.5f * r[kLightX][3] + 0.5f, inverse, t, r[kMapU]);
      ToView(mapV, -0.5f * r[kLightY][3] + 0.5f, inverse, t, r[kMapV]);
      ToView(r[kLightZ], r[kLightZ][3], inverse, t, r[kMapZ]);
      const float texelUv = 1.0f / kMapSize;
      const float bias = (1.0f + 1.5f * texel) * inverseDepth;
      r[kMap][0] = texelUv;
      r[kMap][1] = bias;
      // The widest penumbra: 5 world units, and no more texels than the filter's samples cover without gaps.
      r[kMap][2] = std::min(5.0f / (2.0f * view.radius), 7.0f * 2048.0f / kMapSize * texelUv);
      r[kMap][3] = view.contact;
      std::copy_n(view.shade, 3, r[kShade]);
      r[kShade][3] = kDepthRange / view.radius;
      return true;
    }

    void Fill(Program& p, const Rows& rows) {
      for (int i = 0; i < kRows; ++i) Set(p, static_cast<Row>(i), rows.r[i]);
    }

    // Draws the batches into the bound map: from the kept buffer (fixed) or uploaded now (moving).
    void DrawBatches(const RenderLayerFrame& frame, RenderLayerTarget* target, const std::vector<ShadowBatch>& batches, const ShadowVertex* vertices,
                     unsigned available, CasterPass cutout) {
      Program& p = g_state.casters;
      resource_view textures[kTextures] = {};
      int bound = -1;
      const void* boundTexture = nullptr;
      for (const ShadowBatch& batch : batches) {
        if (batch.count < 3 || batch.first + batch.count > available) continue;
        const int pass = batch.texture ? cutout : kSolid;
        if (pass != bound) {
          if (p.textures[kCaster] >= 0) textures[p.textures[kCaster]] = RenderLayer_GameTexture(frame, batch.texture);
          RenderLayer_BindPassTo(p.program, frame, pass, target, p.uniforms.data(), textures);
          bound = pass;
          boundTexture = batch.texture;
        } else if (batch.texture != boundTexture) {
          if (p.textures[kCaster] >= 0) textures[p.textures[kCaster]] = RenderLayer_GameTexture(frame, batch.texture);
          RenderLayer_BindTextures(p.program, frame, pass, textures);
          boundTexture = batch.texture;
        }
        if (vertices) {
          RenderLayer_Draw(frame, vertices + batch.first, batch.count, sizeof(ShadowVertex));
        } else {
          RenderLayer_DrawBuffer(frame, g_state.fixed, sizeof(ShadowVertex), batch.first, batch.count);
        }
      }
    }

    bool SameBatches(const std::vector<ShadowBatch>& a, const std::vector<ShadowBatch>& b) {
      if (a.size() != b.size()) return false;
      for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].texture != b[i].texture || a[i].first != b[i].first || a[i].count != b[i].count) return false;
      }
      return true;
    }

    // REALTIMESHADOWS_CHECK=1: every 60th frame that reuses the kept casters, the map is also drawn the original way
    // (cleared, every caster drawn) into another target; both are read back and compared byte for byte a few frames
    // later, once the GPU is done. Counts go to RoPluginHost.log every 5 seconds.
    const bool g_check = [] {
      char value[8] = {};
      return GetEnvironmentVariableA("REALTIMESHADOWS_CHECK", value, sizeof(value)) > 0 && value[0] == '1';
    }();
    constexpr unsigned kCheckEvery = 60, kCheckDelay = 8;
    unsigned MapBytes() { return kMapSize * kMapSize * 4; }

    resource TargetResource(const RenderLayerFrame& frame, RenderLayerTarget* target) {
      return frame.device->get_resource_from_view(RenderLayer_TargetTexture(frame, target));
    }

    void CopyToReadback(const RenderLayerFrame& frame, RenderLayerTarget* target, uint64_t offset) {
      const resource texture = TargetResource(frame, target);
      const resource_usage readable = resource_usage::shader_resource, source = resource_usage::copy_source;
      frame.list->barrier(1, &texture, &readable, &source);
      frame.list->copy_texture_to_buffer(texture, 0, nullptr, g_state.readback, offset, kMapSize, kMapSize);
      frame.list->barrier(1, &texture, &source, &readable);
    }

    // Compares a readback recorded kCheckDelay frames ago, and logs the counts.
    void CheckReadback(device* device) {
      if (g_state.pendingFrames > 0 && --g_state.pendingFrames == 0) {
        void* data = nullptr;
        if (device->map_buffer_region(g_state.readback, 0, 2ull * MapBytes(), map_access::read_only, &data)) {
          const auto* bytes = static_cast<const unsigned char*>(data);
          ++g_state.checks;
          if (std::memcmp(bytes, bytes + MapBytes(), MapBytes()) != 0) {
            ++g_state.mismatches;
            unsigned differing = 0;
            for (unsigned i = 0; i < MapBytes(); i += 4) differing += std::memcmp(bytes + i, bytes + MapBytes() + i, 4) != 0;
            g_host->Log("%s: check: kept casters differ from the redrawn map in %u texels", kName, differing);
          }
          device->unmap_buffer_region(g_state.readback);
        }
      }
      const ULONGLONG now = GetTickCount64();
      if (now - g_state.lastReport >= 5000) {
        g_state.lastReport = now;
        g_host->Log("%s: kept casters: %llu frames reused, %llu drawn; check: %llu maps compared, %llu mismatched", kName,
                    g_state.hits, g_state.misses, g_state.checks, g_state.mismatches);
        g_state.hits = g_state.misses = 0;
      }
    }

    bool CreateCheck(device* device) {
      if (g_state.readback != 0) return true;
      g_state.verifyMap = RenderLayer_CreateTarget(device, kMapSize, kMapSize, format::r32_float, true);
      const resource_desc desc(2ull * MapBytes(), memory_heap::readback, resource_usage::copy_dest);
      if (!g_state.verifyMap || !device->create_resource(desc, nullptr, resource_usage::copy_dest, &g_state.readback)) {
        g_host->Log("%s: check: its readback could not be created", kName);
        return false;
      }
      return true;
    }

    // The casters into g_state.map. The map's own terrain and models are copied from fixedMap (colour and depth) when
    // they would be drawn the same as when it was kept; the result is the same map either way. Returns the target that
    // holds the terrain and models alone for the sprites (staticMap or fixedMap), null when there is none.
    RenderLayerTarget* DrawCasters(const RenderLayerFrame& frame, const Rows& rows, const ShadowCasters& casters,
                                   const std::vector<ShadowBatch>& fixedBatches) {
      const float cleared[4] = {1.0f, 1.0f, 1.0f, 1.0f};
      const bool keep = g_state.fixedMap && OptimizeSwitch_Enabled();
      if (!keep) {
        g_state.fixedMapValid = false;
        RenderLayer_ClearTarget(frame, g_state.map, cleared, 1.0f);
        DrawBatches(frame, g_state.map, fixedBatches, nullptr, g_state.fixedCount, kCutoutWrap);
        RenderLayerTarget* fixedOnly = nullptr;
        // The sprites are compared with the map as it is now, without themselves.
        if (!casters.receivers.empty()) {
          RenderLayer_CopyTargetTo(frame, g_state.map, g_state.staticMap);
          fixedOnly = g_state.staticMap;
        }
        DrawBatches(frame, g_state.map, casters.movingBatches, casters.moving.data(), static_cast<unsigned>(casters.moving.size()), kCutoutClamp);
        return fixedOnly;
      }
      const bool hit = g_state.fixedMapValid && g_state.fixedMapRevision == g_state.fixedRevision &&
                       !std::memcmp(g_state.fixedMapRows, rows.r[kLightX], sizeof(g_state.fixedMapRows)) &&
                       SameBatches(g_state.fixedMapBatches, fixedBatches);
      // Colour and depth either way: the sprites are depth tested against the terrain and models.
      if (hit) {
        ++g_state.hits;
        RenderLayer_CopyTargetTo(frame, g_state.fixedMap, g_state.map);
      } else {
        ++g_state.misses;
        RenderLayer_ClearTarget(frame, g_state.map, cleared, 1.0f);
        DrawBatches(frame, g_state.map, fixedBatches, nullptr, g_state.fixedCount, kCutoutWrap);
        // Kept only once the light held still for a frame: a sun that moves every frame (a fast day cycle) would pay
        // the copy for nothing.
        const bool steady = !std::memcmp(g_state.lastRows, rows.r[kLightX], sizeof(g_state.lastRows));
        g_state.fixedMapValid = steady;
        if (steady) {
          RenderLayer_CopyTargetTo(frame, g_state.map, g_state.fixedMap);
          g_state.fixedMapRevision = g_state.fixedRevision;
          std::memcpy(g_state.fixedMapRows, rows.r[kLightX], sizeof(g_state.fixedMapRows));
          g_state.fixedMapBatches = fixedBatches;
        }
      }
      std::memcpy(g_state.lastRows, rows.r[kLightX], sizeof(g_state.lastRows));
      // The sprites are compared with the map without themselves.
      RenderLayerTarget* fixedOnly = nullptr;
      if (!casters.receivers.empty()) {
        if (!g_state.fixedMapValid) RenderLayer_CopyTargetTo(frame, g_state.map, g_state.staticMap);
        fixedOnly = g_state.fixedMapValid ? g_state.fixedMap : g_state.staticMap;
      }
      DrawBatches(frame, g_state.map, casters.movingBatches, casters.moving.data(), static_cast<unsigned>(casters.moving.size()), kCutoutClamp);
      if (g_check) {
        CheckReadback(frame.device);
        if (hit && g_state.pendingFrames == 0 && ++g_state.hitsSinceCheck >= kCheckEvery && CreateCheck(frame.device)) {
          g_state.hitsSinceCheck = 0;
          // The original path, into verifyMap.
          RenderLayer_ClearTarget(frame, g_state.verifyMap, cleared, 1.0f);
          DrawBatches(frame, g_state.verifyMap, fixedBatches, nullptr, g_state.fixedCount, kCutoutWrap);
          DrawBatches(frame, g_state.verifyMap, casters.movingBatches, casters.moving.data(), static_cast<unsigned>(casters.moving.size()),
                      kCutoutClamp);
          CopyToReadback(frame, g_state.map, 0);
          CopyToReadback(frame, g_state.verifyMap, MapBytes());
          g_state.pendingFrames = kCheckDelay;
        }
      }
      return fixedOnly;
    }
  }

  bool DrawShadows(const RenderLayerFrame& frame, const ShadowView& view, const ShadowCasters& casters,
                   const ShadowGeometry& fixed, const std::vector<ShadowBatch>& fixedBatches,
                   resource_view colour) {
    const bool restoring = colour != 0;
    g_state.staticReady = false;
    Rows rows{};
    if (!Prepare(frame)) return false;
    if (!Build(view, frame.width, frame.height, rows)) return !restoring;
    RenderLayer_MarkGpu(frame, "before shadows");
    if (g_state.fixedRevision != fixed.revision || !g_state.fixedUploaded) {
      g_state.tick = 0;
      g_state.visibilityRevision = 0;
      const size_t bytes = fixed.vertices.size() * sizeof(ShadowVertex);
      g_state.fixedUploaded = RenderLayer_UploadBuffer(frame, g_state.fixed, fixed.vertices.data(), bytes);
      g_state.fixedRevision = fixed.revision;
      g_state.terrainValid = false;
      g_state.fixedCount = g_state.fixedUploaded ? static_cast<unsigned>(fixed.vertices.size()) : 0;
    }
    // Without motion vectors, only reuse a pixel when its camera and projection are stationary.
    const ULONGLONG now = GetTickCount64();
    const auto& last = g_state.previous;
    const bool sameCamera = g_state.tick &&
                       !std::memcmp(view.view, last.view, sizeof(view.view)) && view.scaleX == last.scaleX &&
                       view.scaleY == last.scaleY && view.centerX == last.centerX && view.centerY == last.centerY &&
                       view.offset == last.offset && view.numerator == last.numerator;
    const bool reuse = sameCamera && now - g_state.tick < 120 && Dot(view.towardsLight, last.towardsLight) > 0.999f;
    rows.r[kHistory][0] = reuse ? std::exp(-static_cast<float>(std::max<ULONGLONG>(1, now - g_state.tick)) / 65.0f) : 0.0f;
    rows.r[kHistory][1] = 0.35f;
    if (view.normalRadius > 0 && g_state.fixedUploaded && !g_state.terrain) {
      g_state.terrain = RenderLayer_CreateTarget(frame.device, frame.width, frame.height, format::r32_float, true);
      if (!g_state.terrain) {
        Fail(frame.device, "terrain depth allocation failed");
        return false;
      }
    }
    const float radius = g_state.fixedUploaded ? view.normalRadius : 0.0f;
    rows.r[kHistory][2] = radius;
    rows.r[kHistory][3] = radius > 0 ? 2 * view.radius / radius : 0;
    // Whole-frame hits require the same revision. Across revisions the shader checks
    // receiver depth and excludes the swept caster bounds before using prior visibility.
    const auto revision = OptimizeSwitch_Enabled() && !g_check ? RenderLayer_WorldRevision(frame) : 0;
    const float weight = rows.r[kHistory][0];
    rows.r[kHistory][0] = 0;
    const bool hit = revision && revision == g_state.visibilityRevision && g_state.fixedUploaded &&
                     !std::memcmp(rows.r, g_state.visibilityRows, sizeof(rows.r)) &&
                     SameBatches(casters.movingBatches, g_state.movingBatches) && casters.moving.size() == g_state.moving.size() &&
                     (casters.moving.empty() || !std::memcmp(casters.moving.data(), g_state.moving.data(), casters.moving.size() * sizeof(ShadowVertex)));
    if (restoring && !hit) return false;
    const bool regional = revision && g_state.visibilityRevision && g_state.priorVisibility &&
                          g_state.fixedMapValid && SameBatches(g_state.fixedMapBatches, fixedBatches) &&
                          !std::memcmp(rows.r, g_state.visibilityRows, sizeof(rows.r));
    float dirty[] = {-1e20f, -1e20f, 1e20f, 1e20f};
    if (!hit && regional) {
      dirty[0] = dirty[1] = 1.0f;
      dirty[2] = dirty[3] = 0.0f;
      const float pad = rows.r[kMap][2] + 3 * rows.r[kMap][0];
      for (const auto* vertices : {static_cast<const std::vector<ShadowVertex>*>(&g_state.moving), &casters.moving}) {
        for (const auto& v : *vertices) {
          const float xyz[] = {v.x, v.y, v.z};
          for (int axis = 0; axis < 2; ++axis) {
            const float* row = rows.r[kLightX + axis];
            const float uv = 0.5f + (axis ? -0.5f : 0.5f) * (Dot(row, xyz) + row[3]);
            dirty[axis] = std::min(dirty[axis], uv - pad);
            dirty[axis + 2] = std::max(dirty[axis + 2], uv + pad);
          }
        }
      }
    }
    if (!hit) {
      g_state.visibilityRevision = 0;
      if (revision) {
        std::memcpy(g_state.visibilityRows, rows.r, sizeof(rows.r));
        g_state.moving = casters.moving;
        g_state.movingBatches = casters.movingBatches;
      }
    }
    rows.r[kHistory][0] = weight;
    std::memcpy(rows.r[kDirty], dirty, sizeof(dirty));
    Program& p = g_state.receive;
    Fill(p, rows);
    resource_view textures[kTextures] = {};
    // One oversized triangle avoids shading helper lanes along an internal diagonal.
    static constexpr float screen[6] = {-1, 1, 3, 1, -1, -3};
    if (!hit) {
      const resource_view depth = RenderLayer_ReadDepth(frame);
      if (depth == 0) return false;
      Fill(g_state.casters, rows);
      if (!sameCamera || radius == 0) g_state.terrainValid = false;
      if (radius > 0 && !g_state.terrainValid) {
        constexpr float empty[4] = {};
        RenderLayer_ClearTarget(frame, g_state.terrain, empty, 1.0f);
        auto& caster = g_state.casters;
        for (int i = 0; i < 3; ++i) {
          const float camera[] = {view.view[i], view.view[i+3], view.view[i+6], view.view[i+9]};
          Set(caster, static_cast<Row>(kLightX + i), camera);
        }
        RenderLayer_BindPassTo(caster.program, frame, kTerrainDepth, g_state.terrain, caster.uniforms.data(), textures);
        for (const auto& batch : fixedBatches) {
          const unsigned first = std::max(batch.first, fixed.terrainFirst);
          const unsigned end = std::min(batch.first + batch.count, fixed.terrainEnd);
          if (end > first) RenderLayer_DrawBuffer(frame, g_state.fixed, sizeof(ShadowVertex), first, end - first);
        }
        for (int i = kLightX; i <= kLightZ; ++i) Set(caster, static_cast<Row>(i), rows.r[i]);
        g_state.terrainValid = true;
      }
      if (p.textures[kTerrain] >= 0) textures[p.textures[kTerrain]] = radius > 0 ? RenderLayer_TargetTexture(frame, g_state.terrain) : depth;
      g_state.spriteMap = DrawCasters(frame, rows, casters, fixedBatches);
      RenderLayer_MarkGpu(frame, "shadow casters");
      if (p.textures[kDepth] >= 0) textures[p.textures[kDepth]] = depth;
      if (p.textures[kShadowMap] >= 0) textures[p.textures[kShadowMap]] = RenderLayer_TargetTexture(frame, g_state.map);
      if (regional) {
        std::swap(g_state.visibility, g_state.priorVisibility);
        textures[p.textures[kVisibility]] = RenderLayer_TargetTexture(frame, g_state.priorVisibility);
      }
      RenderLayer_BindPassTo(p.program, frame, 0, g_state.visibility, p.uniforms.data(), textures);
      RenderLayer_Draw(frame, screen, 3, 2 * sizeof(float));
      RenderLayer_MarkGpu(frame, regional ? "shadow regional" : "shadow visibility");
      g_state.visibilityRevision = revision;
    }
    g_state.staticReady = g_state.spriteMap != nullptr;
    textures[p.textures[kVisibility]] = RenderLayer_TargetTexture(frame, g_state.visibility);
    textures[p.textures[kPrevious]] = RenderLayer_TargetTexture(frame, g_state.history[0]);
    if (restoring) {
      if (p.textures[kOpaque] < 0) return false;
      textures[p.textures[kOpaque]] = colour;
      if (!RenderLayer_BindRestore(p.program, frame, 4, g_state.history[1], p.uniforms.data(), textures)) return false;
    }
    g_state.previous = view;
    g_state.tick = now;
    const bool fused = restoring || RenderLayer_BindWithHistory(p.program, frame, 3, g_state.history[1], p.uniforms.data(), textures);
    if (!fused) RenderLayer_BindPassTo(p.program, frame, 2, g_state.history[1], p.uniforms.data(), textures);
    RenderLayer_Draw(frame, screen, 3, 2 * sizeof(float));
    RenderLayer_MarkGpu(frame, restoring ? "opaque + shadow" : fused ? "shadow history + apply" : "shadow history");
    std::swap(g_state.history[0], g_state.history[1]);
    textures[p.textures[kPrevious]] = RenderLayer_TargetTexture(frame, g_state.history[0]);
    if (!fused) {
      RenderLayer_BindPass(p.program, frame, 1, p.uniforms.data(), textures);
      RenderLayer_Draw(frame, screen, 3, 2 * sizeof(float));
    }
    // Grass samples precisely the mask used by the scene.
    const float* shade = rows.r[kShade];
    const float opacity = rows.r[kDecode][2];
    RenderLayer_SetShadowMask(frame, {textures[p.textures[kPrevious]],
                                      {(1 - shade[0]) * opacity, (1 - shade[1]) * opacity, (1 - shade[2]) * opacity}});
    // Light shafts test points in the air against the same map the receivers used.
    RenderLayerShadowMap map{RenderLayer_TargetTexture(frame, g_state.map)};
    std::copy_n(rows.r[kMapU], 4, map.mapU);
    std::copy_n(rows.r[kMapV], 4, map.mapV);
    std::copy_n(rows.r[kMapZ], 4, map.mapZ);
    map.bias = rows.r[kMap][1];
    RenderLayer_SetShadowMap(frame, map);
    RenderLayer_MarkGpu(frame, "shadow receive");
    RenderLayer_ReportWorldPass(frame, hit ? "Runtime:ShadowReuse" : "Runtime:ShadowReceive");
    return true;
  }

  void DrawSpriteShadows(const RenderLayerFrame& frame, const ShadowView& view, const ShadowCasters& casters) {
    Rows rows{};
    if (!g_state.staticReady || g_state.owner != frame.device || g_state.failed || !Build(view, frame.width, frame.height, rows)) return;
    g_state.staticReady = false;
    Program& p = g_state.sprites;
    Fill(p, rows);
    resource_view textures[kTextures] = {};
    if (p.textures[kShadowMap] >= 0) textures[p.textures[kShadowMap]] = RenderLayer_TargetTexture(frame, g_state.spriteMap);
    // Multiplied onto the target where the sprite is the nearest thing drawn, and once per pixel: the stencil counts.
    RenderLayer_MarkGpu(frame, "before sprite shadows");
    if (!RenderLayer_BindPassDepth(p.program, frame, 0, p.uniforms.data(), textures)) return;
    const void* boundTexture = nullptr;
    const unsigned available = static_cast<unsigned>(casters.receivers.size());
    for (const ShadowBatch& batch : casters.receiverBatches) {
      if (!batch.texture || batch.count < 3 || batch.first + batch.count > available) continue;
      if (batch.texture != boundTexture) {
        if (p.textures[kSprite] >= 0) textures[p.textures[kSprite]] = RenderLayer_GameTexture(frame, batch.texture);
        RenderLayer_BindTextures(p.program, frame, 0, textures);
        boundTexture = batch.texture;
      }
      RenderLayer_Draw(frame, casters.receivers.data() + batch.first, batch.count, sizeof(ShadowReceiverVertex));
    }
    RenderLayer_MarkGpu(frame, "sprite shadows");
  }

  void SetShadowQuality(int quality) {
    // Medium and Low: a 1024 map (each texel twice as wide, the same world size) and fewer samples. The penumbra's
    // widest radius and the sprites' filter keep their size in world units.
    static const char* const kDefines[3] = {
      "",
      "#define SHADOW_BLOCKERS 8\n#define SHADOW_TAPS 12\n#define SPRITE_TAPS 6\n#define SPRITE_RADIUS 1.25\n",
      "#define SHADOW_BLOCKERS 6\n#define SHADOW_TAPS 8\n#define SPRITE_TAPS 4\n#define SPRITE_RADIUS 1.25\n",
    };
    quality = std::clamp(quality, 0, 2);
    kMapSize = quality == 0 ? 2048 : 1024;
    g_source = std::string(kDefines[quality]) + kSource;
  }

  void PrepareShadowEffect() {
    for (const char* technique : {"Casters", "Receive", "Sprites"}) RenderLayer_PrepareProgram(g_source.c_str(), technique);
  }

  void ReleaseShadowEffect(device* device) {
    if (!device || device != g_state.owner) return;
    RenderLayer_DestroyBuffer(device, g_state.fixed);
    RenderLayer_DestroyTarget(device, g_state.priorVisibility);
    RenderLayer_DestroyTarget(device, g_state.terrain);
    RenderLayer_DestroyTarget(device, g_state.visibility);
    for (auto* target : g_state.history) RenderLayer_DestroyTarget(device, target);
    RenderLayer_DestroyTarget(device, g_state.staticMap);
    RenderLayer_DestroyTarget(device, g_state.fixedMap);
    RenderLayer_DestroyTarget(device, g_state.verifyMap);
    if (g_state.readback != 0) device->destroy_resource(g_state.readback);
    RenderLayer_DestroyTarget(device, g_state.map);
    RenderLayer_DestroyProgram(g_state.sprites.program);
    RenderLayer_DestroyProgram(g_state.receive.program);
    RenderLayer_DestroyProgram(g_state.casters.program);
    g_state = {};
  }
}
