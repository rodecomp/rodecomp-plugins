// SimulationClock captures only the world portion of the game queues. Replay re-submits geometry,
// never a color buffer. The game's own UI, overlays and Present still run on every frame.
#include "Renderer.h"
#include "RendererCoreApi.h"
#include "RoPlugin.h"
#include "Render/Primitives/LightmappedPrimitive.h"
#include "Render/Primitives/RenderPrimitive.h"
#include "OptimizeSwitchApi.h"
#include <algorithm>
#include <atomic>
#include <cstring>

namespace {
  std::atomic<unsigned> resources{1};
  WorldParticipant participant{};
  bool (*drawSafe)(bool);
  HMODULE participantOwner, drawSafeOwner;
  unsigned long long revision, publishing;
  bool replaying;
  struct Snapshot {
    unsigned generation = 0;
    bool capturing = false, valid = false;
    // At most two previous frames are drawing while the producer builds the next.
    std::shared_ptr<PluginFrameQueues> slots[3];
    std::shared_ptr<PluginFrameQueues>* current = nullptr;
    std::vector<RenderCommand*> sources;
  } saved;

  template<class Function>
  void VisitQueues(PluginRenderer& game, Function fn) {
    auto& q = **saved.current;
    fn(game.opaqueQueue, q.opaque);
    fn(game.preOpaqueQueue, q.preOpaque);
    fn(game.postOpaqueQueue, q.postOpaque);
    fn(game.secondaryOpaqueQueue, q.secondaryOpaque);
    fn(game.customBlendQueue, q.customBlend);
    fn(game.floorCustomBlendQueue, q.topmostCustomBlend);
    fn(game.depthSortedAlphaQueue, q.depthSortedAlpha);
    fn(game.alphaTestedQueue, q.alphaTested);
    fn(game.noDepthAlphaQueue, q.noDepthAlpha);
    fn(game.alphaQueue, q.alpha);
    fn(game.secondaryAlphaQueue, q.secondaryAlpha);
    fn(game.depthSortedAdditiveQueue, q.depthSortedAdditive);
    fn(game.additiveQueue, q.additive);
    fn(game.noDepthAdditiveQueue, q.noDepthAdditive);
    fn(game.floorAlphaQueue, q.topmostAlpha);
    fn(game.highAlphaRefQueue, q.highAlphaRef);
    fn(game.noDepthCustomBlendQueue, q.noDepthCustomBlend);
  }

  bool Available() {
    auto* r = g_worldRenderer;
    if (!r || r != g_renderer || !OptimizeSwitch_Enabled()) return false;
    // Never consult drawing.active here: it belongs to the concurrent render packet.
    // Native layers draw synchronously. DX12 checks registered handlers, not previous-frame demand.
    if (r->device->extensions) {
      if (r->device->native) {
        if (r->device->extensions->HasDrawCallbacks() && !participant.capture) return false;
      } else if (!drawSafe || !drawSafe(participant.capture != nullptr)) return false;
    }
    bool empty = r->lightmappedFirst.empty() && r->lightmappedSecond.empty() && r->multiTextureQueue.empty();
    VisitQueues(*r, [&](auto& input, auto&) { empty = empty && input.empty(); });
    return empty;
  }

  template<class F>
  void VisitCommands(PluginFrameQueues& q, F fn) {
    for (auto* list : {&q.opaque, &q.preOpaque, &q.postOpaque, &q.secondaryOpaque, &q.customBlend, &q.topmostCustomBlend})
      for (auto*& cmd : *list) if (cmd) fn(cmd);
    for (auto* list : {&q.depthSortedAlpha, &q.alphaTested, &q.noDepthAlpha, &q.alpha, &q.secondaryAlpha,
                       &q.depthSortedAdditive, &q.additive, &q.noDepthAdditive, &q.topmostAlpha, &q.highAlphaRef, &q.noDepthCustomBlend})
      for (auto& entry : *list) if (entry.second) fn(entry.second);
  }
}

void InvalidateWorldResources() { resources.fetch_add(1, std::memory_order_release); }

HMODULE CallerCore(void* address) { return ro::CallerModule(address); }

bool RendererCore_SetWorldParticipant(const WorldParticipant* layer) {
  if (!layer || participant.capture || saved.capturing || saved.valid) return false;
  participant = *layer;
  participantOwner = CallerCore(_ReturnAddress());
  return true;
}
void RendererCore_SetWorldDrawCheck(bool (*safe)(bool)) {
  drawSafe = safe;
  drawSafeOwner = CallerCore(_ReturnAddress());
}

void RendererCore_RemoveAll() {
  const HMODULE owner = CallerCore(_ReturnAddress());
  // The render thread may still draw a copied frame with the caller's code.
  if (auto* r = g_worldRenderer; r && r->device->Deferring()) r->device->extensions->SyncCall([] {});
  if (participantOwner == owner) {
    // The kept snapshot holds the participant's state: dropped while its code is loaded.
    RendererCore_DropWorldSnapshot();
    participant = {};
    participantOwner = nullptr;
  }
  if (drawSafeOwner == owner) {
    drawSafe = nullptr;
    drawSafeOwner = nullptr;
  }
  ForgetAlphaSpritesOf(owner);
  ForgetNativeWorldOf(owner);
  ForgetMagnificationOf(owner);
}
bool RendererCore_Active() { return g_worldRenderer && g_worldRenderer == g_renderer; }
bool RendererCore_CapturingWorld() { return saved.capturing; }
bool RendererCore_HasWorldSnapshot() { return saved.valid; }
unsigned long long RendererCore_WorldRevision(bool* replay) {
  *replay = replaying;
  return publishing;
}
void WorldPublished() { publishing = 0; replaying = false; }

void RendererCore_DropWorldSnapshot() {
  if (saved.valid && participant.drop) participant.drop();
  const bool pending = saved.capturing;
  saved.valid = saved.capturing = false;
  if (pending && participant.finish) participant.finish();
}

bool RendererCore_BeginWorldCapture() {
  RendererCore_DropWorldSnapshot();
  // Select storage before VisitQueues binds its output references, even for the empty check.
  // Never overwrite commands still in use by the render thread.
  saved.current = nullptr;
  for (auto& slot : saved.slots) {
    if (!slot) slot = std::make_shared<PluginFrameQueues>();
    if (slot.use_count() == 1) {
      saved.current = &slot;
      break;
    }
  }
  if (!saved.current || !Available()) return false;
  // Release pins for every completed frame before allocating this pass's blocks.
  for (auto& slot : saved.slots) {
    if (slot.use_count() == 1) slot->effects.blocks.clear();
  }
  saved.generation = resources.load(std::memory_order_acquire);
  publishing = ++revision;
  replaying = false;
  saved.capturing = true;
  return true;
}

void RendererCore_EndWorldCapture() {
  if (!saved.capturing) return;
  saved.capturing = false;
  struct Finish { ~Finish() { if (participant.finish) participant.finish(); } } finish;
  auto& r = *g_worldRenderer;
  if (saved.generation != resources.load(std::memory_order_acquire) || !r.multiTextureQueue.empty() || !r.lightmappedSecond.empty()) return;
  for (const auto* p : r.lightmappedFirst) if (!p || p->indices || p->vertexCount != 4 || p->vertices != p->quad) return;
  auto& q = **saved.current;
  q.retainedLight.resize(r.lightmappedFirst.size());
  q.lightmapped.resize(q.retainedLight.size());
  for (std::size_t i = 0; i < q.retainedLight.size(); ++i) {
    auto& dst = q.retainedLight[i];
    q.lightmapped[i] = &dst;
    const auto& src = *r.lightmappedFirst[i];
    static_cast<LightmappedCommand&>(dst) = src;
    std::copy_n(src.quad, 4, dst.quad);
    dst.vertices = dst.quad;
  }
  VisitQueues(r, [](auto& input, auto& output) { output = input; });
  auto& sources = saved.sources;
  sources.clear();
  VisitCommands(q, [&](RenderCommand* c) { sources.push_back(c); });
  // Preserve address tie-break order for equal-depth sprites and shared commands.
  const auto before = std::less<RenderCommand*>{};
  if (!std::is_sorted(sources.begin(), sources.end(), before)) std::sort(sources.begin(), sources.end(), before);
  sources.erase(std::unique(sources.begin(), sources.end()), sources.end());
  // Casting circles are already in frame-owned storage. Retain the active blocks
  // instead of copying millions of vertex bytes for every world refresh.
  q.effects.blocks.assign(r.effects.blocks.begin(), r.effects.blocks.begin() + r.effects.active);
  auto& ranges = q.vertexRanges;
  ranges.clear();
  for (const auto& block : q.effects.blocks)
    ranges.emplace_back(block.get(), block.get() + EffectVertices::blockSize);
  if (ranges.size() > 1) std::sort(ranges.begin(), ranges.end());
  const auto needsCopy = [&](const RenderCommand& cmd) {
    if (cmd.vertexCount <= 0) return false;
    if (ranges.empty()) return true;
    if (ranges.size() == 1) return cmd.vertices < ranges.front().first || cmd.vertices >= ranges.front().second;
    auto it = std::upper_bound(ranges.begin(), ranges.end(), cmd.vertices,
                               [](const RenderVertex* v, const auto& range) { return v < range.first; });
    return it == ranges.begin() || cmd.vertices >= (--it)->second;
  };
  std::size_t vertices = 0, indices = 0;
  for (const auto* c : sources) {
    if (needsCopy(*c)) vertices += c->vertexCount;
    if (c->indices) indices += c->indexCount;
  }
  q.commands.resize(sources.size());
  q.vertices.resize(vertices);
  q.indices.resize(indices);
  auto* v = q.vertices.data();
  auto* ix = q.indices.data();
  for (std::size_t i = 0; i < sources.size(); ++i) {
    auto& dst = q.commands[i];
    dst = *sources[i];
    if (needsCopy(dst)) {
      std::copy_n(dst.vertices, dst.vertexCount, v);
      dst.vertices = v;
      v += dst.vertexCount;
    }
    if (dst.indices && dst.indexCount) {
      std::copy_n(dst.indices, dst.indexCount, ix);
      dst.indices = ix;
      ix += dst.indexCount;
    }
  }
  // Pools usually submit runs in allocation order. Remap those linearly without
  // changing pointer tie-breaks or the shared-command identity seen by callbacks.
  auto next = sources.begin();
  VisitCommands(q, [&](RenderCommand*& c) {
    if (next == sources.end() || *next != c) next = std::lower_bound(sources.begin(), sources.end(), c, before);
    c = &q.commands[next - sources.begin()];
    ++next;
  });
  if (participant.capture) {
    const WorldCapture capture{revision, [](const void* key) -> const void* {
      const auto& keys = saved.sources;
      const auto it = std::lower_bound(keys.begin(), keys.end(), key, std::less<const void*>{});
      return it != keys.end() && *it == key ? &(**saved.current).commands[it - keys.begin()] : nullptr;
    }};
    if (!participant.capture(capture)) {
      participant.drop();
      return;
    }
  }
  sources.clear();
  // Replays normally have the same depth queue. Sort once, using the same bitwise
  // depth key and address tie-breaker as DrawQueues. Appended UI still goes through
  // the normal ordering check and full sort if necessary.
  if (q.depthSortedAlpha.size() >= 128) {
    std::sort(q.depthSortedAlpha.begin(), q.depthSortedAlpha.end(), [](const auto& a, const auto& b) {
      const auto left = DepthOrder(a.first), right = DepthOrder(b.first);
      return left != right ? left < right : std::less<RenderCommand*>{}(a.second, b.second);
    });
  }
  saved.valid = true;
}

// Used only while publishing the original frame. Do not retain this pointer:
// original commands still belong to the game, unlike the replay copies.
const PluginFrameQueues* PluginRenderer::CapturedWorld(unsigned long long id) const {
  return this == g_worldRenderer && id && id == revision && saved.valid && saved.current &&
         saved.generation == resources.load(std::memory_order_acquire) ? saved.current->get() : nullptr;
}

bool RendererCore_ReplayWorld() {
  if (!saved.valid || saved.generation != resources.load(std::memory_order_acquire) || !Available() ||
      (participant.valid && !participant.valid())) return false;
  auto& r = *g_worldRenderer;
  VisitQueues(r, [](auto& output, auto& input) { output = input; });
  r.replayWorld = *saved.current;
  // The slot stays pinned by retainedWorld until drawing finishes. Only the sortable
  // pointer list belongs to this frame, never the projected vertices or pool entries.
  r.lightmappedFirst = r.replayWorld->lightmapped;
  publishing = revision;
  replaying = true;
  if (participant.replay) participant.replay();
  return true;
}
