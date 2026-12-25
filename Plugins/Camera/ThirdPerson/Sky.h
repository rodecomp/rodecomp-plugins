#pragma once

#include "../../Graphics/GraphicsCore/GraphicsCoreApi.h"
#include "../../Graphics/RenderLayer/RenderLayerApi.h"
#include "Render/Renderer.h"

#include <windows.h>
#include <algorithm>

namespace sky {
  // Render after the opaque world with z=1, less-equal and no depth writes. The sky fills only
  // untouched pixels; the game's sprites, water and effects then blend over it normally.
  constexpr char kSource[] = R"(
struct SkyVertex {
  float4 position : SV_Position;
  float3 ray : TEXCOORD0;
  float4 light : TEXCOORD1;
  float3 zenith : TEXCOORD2;
  float3 sun : TEXCOORD3;
};
SkyVertex SkyVS(float2 xy : TEXCOORD0, float3 ray : TEXCOORD1, float4 light : TEXCOORD2,
                float3 zenith : TEXCOORD3, float3 sun : TEXCOORD4) {
  SkyVertex o;
  o.position = float4(xy, 1.0, 1.0);
  o.ray = ray;
  o.light = light;
  o.zenith = zenith;
  o.sun = sun;
  return o;
}
float4 SkyPS(SkyVertex i) : SV_Target {
  float3 ray = normalize(i.ray);
  float night = i.light.w;
  // Both colours are DayNightCycle's own (DayLook::sky, DayLook::sun): the horizon takes the light's tint,
  // orange at dusk, silver at night; without a sky provider GraphicsCore gives its neutral day.
  float3 horizon = lerp(i.zenith, i.sun, 0.45);
  float3 colour = lerp(horizon, i.zenith * 0.78, smoothstep(-0.02, 0.82, -ray.y));
  float alignment = saturate(dot(ray, i.light.xyz));
  float radius = lerp(0.030, 0.039, night);
  float disc = smoothstep(1.0 - radius * radius * 0.56, 1.0 - radius * radius * 0.44, alignment);
  float3 source = lerp(i.sun, float3(0.84, 0.90, 1.0), night);
  colour += source * (pow(alignment, 32.0) * 0.18 + pow(alignment, 440.0) * 0.46) * (1.0 - night * 0.6);
  colour = lerp(colour, lerp(float3(1.0, 0.99, 0.89), source, night), disc);
  return float4(colour, 1.0);
}
technique Sky { pass { VertexShader = SkyVS; PixelShader = SkyPS; RenderTargetWriteMask = 7; } }
)";

  struct Vertex {
    float x, y, ray[3], towards[3], night, zenith[3], sun[3];
  };
  struct Frame {
    bool active;
    Vertex vertices[3];
  };
  Frame pending, published[2];
  void (*logMessage)(const char*, ...);
  decltype(&enhanced::GraphicsCore_SkyLook) look;
  decltype(&enhanced::GraphicsCore_SkyNight) night;
  decltype(&enhanced::GraphicsCore_SunTowards) towards;
  decltype(&RenderLayer_RequestDepth) requestDepth;
  decltype(&RenderLayer_PublishIndex) publishIndex;
  decltype(&RenderLayer_CreateProgram) createProgram;
  decltype(&RenderLayer_DestroyProgram) destroyProgram;
  decltype(&RenderLayer_BindPassDepth) bind;
  decltype(&RenderLayer_Draw) draw;
  RenderLayerProgram* program;
  reshade::api::device* owner;
  reshade::api::format target;

  void Prepare(const float* view, const RendererViewport& viewport) {
    if (!requestDepth) return;
    requestDepth();
    const enhanced::DayLook& day = look();
    float direction[3];
    // DayNightCycle already reverses the direction at night. Don't raise low lights as the
    // shadow projection does: the disc must travel all the way to the horizon.
    towards(direction, 0.0f);
    const float darkness = night();
    pending.active = true;
    for (int i = 0; i < 3; ++i) {
      Vertex& v = pending.vertices[i];
      v.x = i == 1 ? 3.0f : -1.0f;
      v.y = i == 2 ? -3.0f : 1.0f;
      const float x = ((1.0f + v.x) * 0.5f * viewport.width - 0.5f - viewport.centerX) / viewport.scaleX;
      const float y = ((1.0f - v.y) * 0.5f * viewport.height - 0.5f - viewport.centerY) / viewport.scaleY;
      for (int axis = 0; axis < 3; ++axis) {
        const float* row = view + 3 * axis;
        v.ray[axis] = x * row[0] + y * row[1] + row[2];
        v.towards[axis] = direction[axis];
        v.zenith[axis] = day.sky[axis];
        v.sun[axis] = day.sun[axis];
      }
      v.night = darkness;
    }
  }

  void Publish(void*) {
    Frame& frame = published[publishIndex() & 1];
    frame.active = pending.active;
    if (pending.active) {
      std::copy_n(pending.vertices, 3, frame.vertices);
      pending.active = false;
    }
  }

  bool Needed(unsigned index, unsigned stage) {
    return stage == RenderLayerStage_Opaque && published[index & 1].active;
  }

  void Release(reshade::api::device* device, void*) {
    if (device != owner) return;
    if (program) destroyProgram(program);
    owner = nullptr;
    program = nullptr;
  }

  void Stage(const RenderLayerFrame& frame, RenderLayerStage, void*) {
    using namespace reshade::api;
    if (owner != frame.device || target != frame.format) {
      Release(owner, nullptr);
      owner = frame.device;
      target = frame.format;
      const input_element inputs[] = {
        {0, "TEXCOORD", 0, format::r32g32_float, 0, offsetof(Vertex, x)},
        {1, "TEXCOORD", 1, format::r32g32b32_float, 0, offsetof(Vertex, ray)},
        {2, "TEXCOORD", 2, format::r32g32b32a32_float, 0, offsetof(Vertex, towards)},
        {3, "TEXCOORD", 3, format::r32g32b32_float, 0, offsetof(Vertex, zenith)},
        {4, "TEXCOORD", 4, format::r32g32b32_float, 0, offsetof(Vertex, sun)},
      };
      std::string errors;
      program = createProgram(owner, target, kSource, inputs, _countof(inputs), errors, nullptr);
      if (!program) logMessage("ThirdPerson: sky shader failed: %s", errors.c_str());
    }
    if (program && bind(program, frame, 0, nullptr, nullptr))
      draw(frame, published[frame.publishedIndex & 1].vertices, 3, sizeof(Vertex));
  }

  // Both plugins are optional. RenderLayer exports the game's x86 C++ ABI, GraphicsCore the C ABI.
  void Install(void (*log)(const char*, ...)) {
    const HMODULE core = GetModuleHandleA("GraphicsCore.dll");
    const HMODULE layer = GetModuleHandleA("RenderLayer.dll");
    if (!core || !layer) return;
    logMessage = log;
    look = reinterpret_cast<decltype(look)>(GetProcAddress(core, "GraphicsCore_SkyLook"));
    night = reinterpret_cast<decltype(night)>(GetProcAddress(core, "GraphicsCore_SkyNight"));
    towards = reinterpret_cast<decltype(towards)>(GetProcAddress(core, "GraphicsCore_SunTowards"));
    decltype(&RenderLayer_AddPublishCallback) addPublish;
    decltype(&RenderLayer_AddStageCallback) addStage;
    decltype(&RenderLayer_AddReleaseCallback) addRelease;
    decltype(&RenderLayer_SetStageDemand) demand;
    addPublish = reinterpret_cast<decltype(addPublish)>(GetProcAddress(layer, "?RenderLayer_AddPublishCallback@@YA_NP6AXPAX@Z0@Z"));
    addRelease = reinterpret_cast<decltype(addRelease)>(GetProcAddress(layer, "?RenderLayer_AddReleaseCallback@@YA_NP6AXPAUdevice@api@reshade@@PAX@Z1@Z"));
    addStage = reinterpret_cast<decltype(addStage)>(GetProcAddress(layer, "?RenderLayer_AddStageCallback@@YA_NP6AXABURenderLayerFrame@@W4RenderLayerStage@@PAX@Z2@Z"));
    demand = reinterpret_cast<decltype(demand)>(GetProcAddress(layer, "?RenderLayer_SetStageDemand@@YAXP6AXABURenderLayerFrame@@W4RenderLayerStage@@PAX@ZP6A_NII@Z@Z"));
    publishIndex = reinterpret_cast<decltype(publishIndex)>(GetProcAddress(layer, "?RenderLayer_PublishIndex@@YAIXZ"));
    createProgram = reinterpret_cast<decltype(createProgram)>(GetProcAddress(layer, "?RenderLayer_CreateProgram@@YAPAURenderLayerProgram@@PAUdevice@api@reshade@@W4format@34@PBDPBUinput_element@34@IAAV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@2@Z"));
    destroyProgram = reinterpret_cast<decltype(destroyProgram)>(GetProcAddress(layer, "?RenderLayer_DestroyProgram@@YAXPAURenderLayerProgram@@@Z"));
    bind = reinterpret_cast<decltype(bind)>(GetProcAddress(layer, "?RenderLayer_BindPassDepth@@YA_NPBURenderLayerProgram@@ABURenderLayerFrame@@IPBXPBUresource_view@api@reshade@@@Z"));
    draw = reinterpret_cast<decltype(draw)>(GetProcAddress(layer, "?RenderLayer_Draw@@YA_NABURenderLayerFrame@@PBXII@Z"));
    if (!look || !night || !towards || !addPublish || !addRelease || !addStage || !demand || !publishIndex || !createProgram ||
        !destroyProgram || !bind || !draw) return;
    requestDepth = reinterpret_cast<decltype(requestDepth)>(GetProcAddress(layer, "?RenderLayer_RequestDepth@@YAXXZ"));
    if (!requestDepth) return;
    addPublish(Publish, nullptr);
    addRelease(Release, nullptr);
    addStage(Stage, nullptr);
    demand(Stage, Needed);
    log("ThirdPerson: sky from GraphicsCore");
  }

  // RoPlugin_Shutdown: RenderLayer drops what Install registered and runs Release (the program). Both bases are
  // restart-only, so the pointers above stayed valid; they are dropped for a later Install.
  void Uninstall() {
    if (const HMODULE layer = GetModuleHandleA("RenderLayer.dll"))
      if (const auto removeAll = reinterpret_cast<void (*)()>(GetProcAddress(layer, "RenderLayer_RemoveAll"))) removeAll();
    pending = {};
    published[0] = published[1] = {};
    look = nullptr;
    night = nullptr;
    towards = nullptr;
    requestDepth = nullptr;
    publishIndex = nullptr;
    createProgram = nullptr;
    destroyProgram = nullptr;
    bind = nullptr;
    draw = nullptr;
    program = nullptr;
    owner = nullptr;
  }
}
