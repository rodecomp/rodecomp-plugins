#include "Layer.h"
#include "../RendererCore/RendererCoreApi.h"
#include "RoPlugin.h"

#include <algorithm>
#include <intrin.h>
#include <utility>
#include <vector>

namespace {
  // Every registration remembers the module that made it (the caller's DLL), so RenderLayer_RemoveAll drops one
  // dependent's when it unloads.
  template <class Fn> struct Registered {
    Fn first;
    void* second;
    HMODULE owner;
  };
  template <class Fn> using Registry = std::vector<Registered<Fn>>;
  Registry<RenderLayerWorldCallback> g_world;
  using Drawer = std::pair<RenderLayerDrawCallback, void*>;
  struct DrawEntry { Drawer handler; RenderLayerDrawFilter filter; HMODULE owner; };
  std::vector<DrawEntry> g_draw;
  Registry<RenderLayerReleaseCallback> g_release;
  Registry<RenderLayerStageCallback> g_stage, g_lateStage;
  template <class Fn> struct DemandEntry {
    Fn first;
    RenderLayerDemand second;
    HMODULE owner;
  };
  std::vector<DemandEntry<RenderLayerStageCallback>> g_stageDemand;
  std::vector<DemandEntry<RenderLayerWorldCallback>> g_worldDemand;
  std::vector<DemandEntry<RenderLayerDrawCallback>> g_drawDemand;

  template<class Fn>
  bool Needed(const std::vector<DemandEntry<Fn>>& filters, Fn fn, unsigned published, unsigned stage) {
    for (const auto& entry : filters) if (entry.first == fn) return entry.second(published, stage);
    return true;
  }
  Registry<RenderLayerPublishCallback> g_publish;
  std::vector<RenderLayerSnapshot> g_participants;
  std::vector<HMODULE> g_participantOwners;  // one per participant, in the same order
  decltype(&RendererCore_CapturingWorld) g_capturing;
  decltype(&RendererCore_WorldRevision) g_revision;
  unsigned long long g_worldRevision[2];
  bool g_replay;
  unsigned g_nextPublish;
  unsigned g_publishing;
  bool g_inPublish;
  unsigned g_drawing;
  RenderLayerShadowMask g_shadowMask{};
  RenderLayerShadowMap g_shadowMap{};
  unsigned g_shadowMapFrame = ~0u;
  RenderLayerRestore g_restore = nullptr;
  RenderLayerStageCallback g_restoreOwner = nullptr;
  HMODULE g_restoreModule = nullptr;
  bool g_restored = false;
  unsigned g_shadowFrame = 0;
  const void* (*g_original)(const void*);
  bool g_depthRequested;
  std::pair<RenderLayerDrawCallback, void*> g_lastDrawer;
  bool g_gpuWork = true;

  template <class Fn> bool Add(Registry<Fn>& list, Fn callback, void* user, HMODULE owner) {
    if (!callback || std::any_of(list.begin(), list.end(), [&](const auto& e) { return e.first == callback && e.second == user; }))
      return false;
    list.push_back({callback, user, owner});
    return true;
  }
  template <class Fn> void Remove(Registry<Fn>& list, Fn callback, void* user) {
    std::erase_if(list, [&](const auto& e) { return e.first == callback && e.second == user; });
  }
  template <class Fn> void SetDemand(std::vector<DemandEntry<Fn>>& filters, Fn callback, RenderLayerDemand demand, HMODULE owner) {
    std::erase_if(filters, [=](const auto& filter) { return filter.first == callback; });
    if (demand) filters.push_back({callback, demand, owner});
  }
}

HMODULE renderlayer::Caller(void* address) { return ro::CallerModule(address); }
using renderlayer::Caller;

void RenderLayer_SetStageDemand(RenderLayerStageCallback callback, RenderLayerDemand demand) {
  SetDemand(g_stageDemand, callback, demand, Caller(_ReturnAddress()));
}
void RenderLayer_SetWorldDemand(RenderLayerWorldCallback callback, RenderLayerDemand demand) {
  SetDemand(g_worldDemand, callback, demand, Caller(_ReturnAddress()));
}

void RenderLayer_SetDrawDemand(RenderLayerDrawCallback callback, RenderLayerDemand demand) {
  SetDemand(g_drawDemand, callback, demand, Caller(_ReturnAddress()));
}

bool RenderLayer_AddWorldCallback(RenderLayerWorldCallback callback, void* user) {
  return Add(g_world, callback, user, Caller(_ReturnAddress()));
}
void RenderLayer_RemoveWorldCallback(RenderLayerWorldCallback callback, void* user) { Remove(g_world, callback, user); }
bool RenderLayer_AddDrawCallback(RenderLayerDrawCallback callback, void* user, RenderLayerDrawFilter filter) {
  Drawer handler{callback, user};
  if (!callback || std::any_of(g_draw.begin(), g_draw.end(), [&](const auto& e) { return e.handler == handler; })) return false;
  g_draw.push_back({handler, filter, Caller(_ReturnAddress())});
  return true;
}
void RenderLayer_RemoveDrawCallback(RenderLayerDrawCallback callback, void* user) {
  g_draw.erase(std::remove_if(g_draw.begin(), g_draw.end(), [&](const auto& e) { return e.handler == Drawer{callback, user}; }), g_draw.end());
  if (g_lastDrawer == std::make_pair(callback, user)) g_lastDrawer = {};
}
bool RenderLayer_AddReleaseCallback(RenderLayerReleaseCallback callback, void* user) {
  return Add(g_release, callback, user, Caller(_ReturnAddress()));
}
void RenderLayer_RemoveReleaseCallback(RenderLayerReleaseCallback callback, void* user) { Remove(g_release, callback, user); }
bool RenderLayer_AddStageCallback(RenderLayerStageCallback callback, void* user) {
  return Add(g_stage, callback, user, Caller(_ReturnAddress()));
}
void RenderLayer_SetRestore(RenderLayerStageCallback owner, RenderLayerRestore restore) {
  g_restoreOwner = owner;
  g_restore = restore;
  g_restoreModule = Caller(_ReturnAddress());
}
bool RenderLayer_AddLateStageCallback(RenderLayerStageCallback callback, void* user) {
  return Add(g_lateStage, callback, user, Caller(_ReturnAddress()));
}
void RenderLayer_RemoveStageCallback(RenderLayerStageCallback callback, void* user) {
  Remove(g_stage, callback, user);
  Remove(g_lateStage, callback, user);
}

bool RenderLayer_AddPublishCallback(RenderLayerPublishCallback callback, void* user) {
  return Add(g_publish, callback, user, Caller(_ReturnAddress()));
}
void RenderLayer_RemovePublishCallback(RenderLayerPublishCallback callback, void* user) { Remove(g_publish, callback, user); }
unsigned RenderLayer_PublishIndex() { return g_inPublish ? g_publishing : g_nextPublish; }
unsigned RenderLayer_DrawingIndex() { return g_drawing; }

void RenderLayer_SetShadowMask(const RenderLayerFrame& frame, const RenderLayerShadowMask& mask) {
  g_shadowMask = mask;
  g_shadowFrame = frame.publishedIndex;
}

RenderLayerShadowMask RenderLayer_GetShadowMask(const RenderLayerFrame& frame) {
  return g_shadowFrame == frame.publishedIndex ? g_shadowMask : RenderLayerShadowMask{};
}

void RenderLayer_SetShadowMap(const RenderLayerFrame& frame, const RenderLayerShadowMap& map) {
  g_shadowMap = map;
  g_shadowMapFrame = frame.publishedIndex;
}

RenderLayerShadowMap RenderLayer_GetShadowMap(const RenderLayerFrame& frame) {
  return g_shadowMapFrame == frame.publishedIndex ? g_shadowMap : RenderLayerShadowMap{};
}
const void* RenderLayer_OriginalCommand(const void* command) { return g_original ? g_original(command) : command; }

bool RenderLayer_AddSnapshot(const RenderLayerSnapshot& participant) {
  g_participants.push_back(participant);
  g_participantOwners.push_back(Caller(_ReturnAddress()));
  return true;
}

void RenderLayer_RemoveAll() {
  const HMODULE owner = Caller(_ReturnAddress());
  const auto mine = [owner](const auto& entry) { return entry.owner == owner; };
  // The renderer is done with every callback handed over and the GPU with their work: the caller's release callbacks
  // destroy what it created on RenderLayer's device, as before a device goes away.
  Registry<RenderLayerReleaseCallback> releases;
  std::copy_if(g_release.begin(), g_release.end(), std::back_inserter(releases), mine);
  renderlayer::Quiesce([](reshade::api::device* device, void* list) {
    for (const auto& entry : *static_cast<const Registry<RenderLayerReleaseCallback>*>(list)) entry.first(device, entry.second);
  }, &releases);
  for (auto* list : {&g_stage, &g_lateStage}) std::erase_if(*list, mine);
  std::erase_if(g_world, mine);
  std::erase_if(g_release, mine);
  std::erase_if(g_publish, mine);
  std::erase_if(g_draw, mine);
  g_lastDrawer = {};
  std::erase_if(g_stageDemand, mine);
  std::erase_if(g_worldDemand, mine);
  std::erase_if(g_drawDemand, mine);
  if (g_restoreModule == owner) {
    g_restore = nullptr;
    g_restoreOwner = nullptr;
    g_restoreModule = nullptr;
    g_restored = false;
  }
  if (std::find(g_participantOwners.begin(), g_participantOwners.end(), owner) != g_participantOwners.end()) {
    // A kept world snapshot holds the caller's captured state: every participant drops it while the caller is loaded.
    if (g_capturing) {
      using Drop = void (*)();
      static const auto drop = reinterpret_cast<Drop>(GetProcAddress(GetModuleHandleA("RendererCore.dll"), "RendererCore_DropWorldSnapshot"));
      if (drop) drop();
    }
    for (size_t i = g_participants.size(); i-- > 0;) {
      if (g_participantOwners[i] != owner) continue;
      g_participants.erase(g_participants.begin() + i);
      g_participantOwners.erase(g_participantOwners.begin() + i);
    }
  }
  renderlayer::ForgetPrepared(owner);
}
bool RenderLayer_CapturingWorld() { return g_capturing && g_capturing(); }
bool RenderLayer_ReplayingWorld() { return g_replay; }
unsigned long long RenderLayer_WorldRevision(const RenderLayerFrame& frame) { return g_worldRevision[frame.publishedIndex & 1]; }
void RenderLayer_ReportWorldPass(const RenderLayerFrame& frame, const char* stage) {
  if (frame.device->get_api() != reshade::api::device_api::d3d12) return;
  using Report = void (*)(const char*, unsigned, unsigned long long);
  static const auto report = reinterpret_cast<Report>(GetProcAddress(GetModuleHandleA("RendererDX12.dll"), "RendererDX12_ReportWorldPass"));
  if (report) report(stage, frame.publishedIndex, g_worldRevision[frame.publishedIndex & 1]);
}

void renderlayer::ConnectWorldSnapshots() {
  if (g_capturing) return;
  const auto core = GetModuleHandleA("RendererCore.dll");
  if (!core) return;
  auto connect = reinterpret_cast<decltype(&RendererCore_SetWorldParticipant)>(GetProcAddress(core, "RendererCore_SetWorldParticipant"));
  if (!connect) return;
  static const WorldParticipant layer{
    [](const WorldCapture& world) {
      for (const auto& entry : g_draw) {
        if (std::none_of(g_participants.begin(), g_participants.end(), [&](const auto& p) { return p.draw == entry.handler.first; }))
          return false;
      }
      for (const auto& p : g_participants) if (p.capture && !p.capture(world.retainedCommand)) return false;
      return true;
    },
    [] {
      for (const auto& p : g_participants) if (p.valid && !p.valid()) return false;
      return true;
    },
    [] {
      g_replay = true;
      for (const auto& p : g_participants) if (p.replay) p.replay();
      g_replay = false;
    },
    [] { for (const auto& p : g_participants) if (p.drop) p.drop(); },
    [] { for (const auto& p : g_participants) if (p.finish) p.finish(); }
  };
  if (connect(&layer)) {
    g_capturing = reinterpret_cast<decltype(g_capturing)>(GetProcAddress(core, "RendererCore_CapturingWorld"));
    g_revision = reinterpret_cast<decltype(g_revision)>(GetProcAddress(core, "RendererCore_WorldRevision"));
  }
}

bool RenderLayer_Active() { return renderlayer::Active(); }
void RenderLayer_RequestDepth() { g_depthRequested = true; }
reshade::api::resource_view RenderLayer_WorldDepth() { return renderlayer::WorldDepthDX9(); }

bool RenderLayer_CopyTarget(const RenderLayerFrame& frame, reshade::api::resource destination) {
  renderlayer::NoteGpuWork();
  return frame.backend->copyTarget(frame, destination, nullptr);
}
bool RenderLayer_CopyTargetRect(const RenderLayerFrame& frame, reshade::api::resource destination, int left, int top, int right, int bottom) {
  left = std::max(left, 0);
  top = std::max(top, 0);
  right = std::min(right, static_cast<int>(frame.width));
  bottom = std::min(bottom, static_cast<int>(frame.height));
  if (left >= right || top >= bottom) return true;  // nothing on screen: the copy is never read
  renderlayer::NoteGpuWork();
  if (left == 0 && top == 0 && right == static_cast<int>(frame.width) && bottom == static_cast<int>(frame.height))
    return frame.backend->copyTarget(frame, destination, nullptr);
  const reshade::api::subresource_box box = {uint32_t(left), uint32_t(top), 0, uint32_t(right), uint32_t(bottom), 1};
  return frame.backend->copyTarget(frame, destination, &box);
}
reshade::api::resource_view RenderLayer_ReadDepth(const RenderLayerFrame& frame) {
  return frame.backend->readDepth(frame);
}
bool RenderLayer_UpdateTexture(const RenderLayerFrame& frame, reshade::api::resource texture, const void* data, unsigned rowPitch,
                               unsigned slicePitch) {
  renderlayer::NoteGpuWork();
  return frame.backend->updateTexture(frame, texture, data, rowPitch, slicePitch);
}

namespace renderlayer {
  void Quiesce(DeviceVisit visit, void* user) {
    QuiesceDX9(visit, user);
    QuiesceDX12(visit, user);
    QuiesceVulkan(visit, user);
    QuiesceOpenGL(visit, user);
  }
  bool HasWorldCallbacks() { return !g_world.empty(); }
  bool NeedsPass(unsigned published, unsigned stage) {
    if (stage == 2) {
      for (const auto& entry : g_world) if (Needed(g_worldDemand, entry.first, published, stage)) return true;
    } else {
      for (const auto* list : {&g_stage, &g_lateStage})
        for (const auto& entry : *list) if (Needed(g_stageDemand, entry.first, published, stage)) return true;
    }
    return false;
  }
  bool HasDrawCallbacks() { return !g_draw.empty(); }
  bool DrawsIn(unsigned published) {
    for (const auto& entry : g_draw) if (Needed(g_drawDemand, entry.handler.first, published, 0)) return true;
    return false;
  }
  bool HasStageCallbacks() { return !g_stage.empty() || !g_lateStage.empty(); }
  unsigned Publish() {
    g_publishing = g_nextPublish;
    g_worldRevision[g_publishing & 1] = g_revision ? g_revision(&g_replay) : 0;
    g_inPublish = true;
    for (const auto& entry : g_publish) entry.first(entry.second);
    g_inPublish = false;
    g_replay = false;
    return g_nextPublish++;
  }
  void SetDrawing(unsigned index) { g_drawing = index; }
  void SetOriginalCommand(const void* (*original)(const void*)) { g_original = original; }
  bool TakeDepthRequest() {
    const bool requested = g_depthRequested;
    g_depthRequested = false;
    return requested;
  }
  bool WantsDraw(const void* command) {
    for (const auto& e : g_draw) if (!e.filter || e.filter(command, e.handler.second)) return true;
    g_lastDrawer = {};
    return false;
  }
  void NoteGpuWork() { g_gpuWork = true; }
  bool TakeGpuWork() {
    const bool work = g_gpuWork;
    g_gpuWork = false;
    return work;
  }
  // The renderer drew before each run of callbacks.
  void RunWorldCallbacks(const RenderLayerFrame& frame) {
    g_lastDrawer = {};
    g_gpuWork = true;
    for (const auto& entry : g_world) {
      if (!Needed(g_worldDemand, entry.first, frame.publishedIndex, 2)) continue;
      if (!frame.backend->beginCallback(frame)) continue;
      entry.first(frame, entry.second);
      frame.backend->endCallback(frame);
    }
  }
  bool RestoreWorld(const RenderLayerFrame& frame, reshade::api::resource_view colour, reshade::api::resource_view depth) {
    if (!g_restore) return false;
    for (const auto& entry : g_stage) {
      if (!Needed(g_stageDemand, entry.first, frame.publishedIndex, RenderLayerStage_Opaque)) continue;
      if (entry.first != g_restoreOwner || !frame.backend->beginCallback(frame)) return false;
      g_shadowMask = {};
      g_restored = g_restore(frame, colour, depth);
      frame.backend->endCallback(frame);
      return g_restored;
    }
    return false;
  }
  void RunStageCallbacks(const RenderLayerFrame& frame, RenderLayerStage stage) {
    const bool restored = stage == RenderLayerStage_Opaque && g_restored;
    g_restored = false;
    if (stage == RenderLayerStage_Opaque && !restored) g_shadowMask = {};
    g_lastDrawer = {};
    g_gpuWork = true;
    for (const auto* list : {&g_stage, &g_lateStage})
      for (const auto& entry : *list) {
        if (restored && entry.first == g_restoreOwner) continue;
        if (!Needed(g_stageDemand, entry.first, frame.publishedIndex, stage)) continue;
        if (!frame.backend->beginCallback(frame)) continue;
        entry.first(frame, stage, entry.second);
        frame.backend->endCallback(frame);
      }
  }
  bool RunDrawCallbacks(const RenderLayerDraw& draw) {
    // A continued run: nothing was drawn since the callback's last draw.
    if (!draw.continued) g_gpuWork = true;
    for (const auto& entry : g_draw) {
      if (entry.filter && !entry.filter(draw.command, entry.handler.second)) continue;
      auto args = draw;
      args.continued = draw.continued && g_lastDrawer == entry.handler;
      args.bound = args.continued && draw.bound;
      const auto& frame = *draw.frame;
      if (!frame.backend->beginCallback(frame)) continue;
      const bool drawn = entry.handler.first(args, entry.handler.second);
      frame.backend->endCallback(frame);
      if (drawn) {
        g_lastDrawer = entry.handler;
        return true;
      }
    }
    g_lastDrawer = {};
    return false;
  }
  void ReleaseDevice(reshade::api::device* device) {
    g_shadowMask = {};
    g_lastDrawer = {};
    for (const auto& entry : g_release) entry.first(device, entry.second);
  }
  void AlphaRange(unsigned test, unsigned function, unsigned reference, float& low, float& high) {
    const float ref = static_cast<float>(reference & 255);
    low = 0.0f;
    high = 255.0f;
    if (!test) return;
    switch (function) {
      case 1: low = 1.0f; high = 0.0f; break;  // D3DCMP_NEVER
      case 2: low = ref; high = ref - 1.0f; break;  // LESS
      case 3: low = high = ref; break;  // EQUAL
      case 4: high = ref; break;  // LESSEQUAL
      case 5: low = ref + 1.0f; break;  // GREATER
      case 7: low = ref; break;  // GREATEREQUAL
      default: break;  // NOTEQUAL (not expressible as a range; the game does not use it), ALWAYS
    }
    if (function == 2) { low = 0.0f; high = ref - 1.0f; }
  }
  bool CopyTargetCommon(const RenderLayerFrame& frame, reshade::api::resource destination, const reshade::api::subresource_box* box) {
    using namespace reshade::api;
    const resource resources[] = {frame.targetResource, destination};
    const resource_usage before[] = {resource_usage::render_target, resource_usage::shader_resource};
    const resource_usage during[] = {resource_usage::copy_source, resource_usage::copy_dest};
    frame.list->barrier(2, resources, before, during);
    frame.list->copy_texture_region(resources[0], 0, box, destination, 0, box);
    frame.list->barrier(2, resources, during, before);
    return true;
  }
  void ClearCommon(const RenderLayerFrame& frame, RenderLayerTarget& target, const float color[4], float depth) {
    frame.list->clear_render_target_view(target.rtv, color);
    if (target.dsv != 0) frame.list->clear_depth_stencil_view(target.dsv, &depth, nullptr);
  }
}
