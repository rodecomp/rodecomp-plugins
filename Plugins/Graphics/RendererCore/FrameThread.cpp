// The render thread and what else a frame does only on Windows: the choice of threads by measurement, the copied frame
// packets, the world snapshots' part of a frame, and the frames per second the drivers report.
#include "Renderer.h"
#include "RendererCoreApi.h"
#include "FrameStats.h"
#include "OptimizeSwitchApi.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMgr.h"
#include "Render/Primitives/LightmappedPrimitive.h"
#include "Render/Primitives/RenderPrimitive.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>

namespace {
  volatile LONG gpuFps = -1;
}

void RendererCore_PublishGpuFps(float fps) {
  InterlockedExchange(&gpuFps, static_cast<LONG>(fps + 0.5f));
}

int RendererCore_GpuFps() {
  return InterlockedCompareExchange(&gpuFps, 0, 0);
}

PluginRenderer* g_worldRenderer = nullptr;
bool g_fastGeometry = false;

PluginRenderer::PluginRenderer(RenderDevice& owner) : device(&owner) {
  g_worldRenderer = this;
}

// The render thread may still draw a copied frame.
PluginRenderer::~PluginRenderer() {
  if (device->Deferring()) device->extensions->SyncCall([] {});
  if (g_worldRenderer == this) {
    InterlockedExchange(&gpuFps, -1);
    RendererCore_DropWorldSnapshot();
    g_worldRenderer = nullptr;
  }
}

void PluginRenderer::CaptureWorld(PluginFrameQueues& q) {
  q.retainedWorld = std::move(replayWorld);
  bool replay = false;
  const auto revision = RendererCore_WorldRevision(&replay);
  const auto* world = replay ? q.retainedWorld.get() : CapturedWorld(revision);
  q.opaqueRevision = world && multiTextureQueue.empty() && lightmappedFirst.size() == world->lightmapped.size() &&
                     opaqueQueue.size() == world->opaque.size() && secondaryOpaqueQueue.size() == world->secondaryOpaque.size() &&
                     preOpaqueQueue.size() == world->preOpaque.size() && postOpaqueQueue.size() == world->postOpaque.size()
                         ? revision : 0;
  q.batchSprites = g_fastGeometry && device->fast && OptimizeSwitch_Enabled();
}

RenderVertex* RendererCore_EffectVertices(unsigned count) {
  auto* r = g_worldRenderer;
  if (!r || r != g_renderer || count > EffectVertices::blockSize) return nullptr;
  auto& arena = r->effects;
  if (!arena.active || arena.used + count > EffectVertices::blockSize) {
    if (arena.active == arena.blocks.size()) arena.blocks.emplace_back();
    auto& block = arena.blocks[arena.active];
    if (block.use_count() != 1) {
      block.reset(new RenderVertex[EffectVertices::blockSize]);
      CountBuildAllocation(EffectVertices::blockSize * sizeof(RenderVertex));
    }
    ++arena.active;
    arena.used = 0;
  }
  auto* vertices = arena.blocks[arena.active - 1].get() + arena.used;
  arena.used += count;
  return vertices;
}

void PluginRenderer::Snapshot(PluginFrameQueues& q) {
  BuildTimer timer(RendererBuildSnapshot);
  SwapQueues(*this, q);
  this->lightmappedFirst.swap(q.lightmapped);

  // What the frame will hold of the game's pools: commands and vertices there need no copy.
  this->m_commandIndex.Update(this->commands.m_commands);
  this->m_primitiveIndex.Update(this->primitives.m_commands);
  q.vertexRanges.clear();
  // Transfer ownership rather than copying all projected effect vertices into q.vertices.
  std::swap(effects, q.effects);
  effects.Reset();
  for (unsigned i = 0; i < q.effects.active; ++i) {
    const auto* start = q.effects.blocks[i].get();
    q.vertexRanges.emplace_back(start, start + EffectVertices::blockSize);
  }
  for (const auto* block : this->vertices.m_active) q.vertexRanges.emplace_back(block->data(), block->data() + block->size());
  std::sort(q.vertexRanges.begin(), q.vertexRanges.end());
  const auto inVertexPool = [&](const RenderVertex* vertices) {
    auto it = std::upper_bound(q.vertexRanges.begin(), q.vertexRanges.end(), vertices,
                               [](const RenderVertex* v, const auto& range) { return v < range.first; });
    return it != q.vertexRanges.begin() && vertices < (--it)->second;
  };

  // Pass 1: what must be copied. Commands from the pools are drawn in place unless their vertices are elsewhere (a
  // triangle of an effect, SubmitTriangle, rewritten next frame) or they have indices (plugins' per-frame buffers):
  // those are patched in place, as each is one pool element. A command outside the pools (a member of an effect or a
  // window) is copied whole, once however many queues hold it: marked in padding_0016, which the game never writes.
  struct Work {
    RenderCommand* command;  // the game's
    bool whole;              // copied into q.commands
    bool vertices, indices;
  };
  thread_local std::vector<Work> work;
  thread_local std::vector<std::pair<RenderCommand**, std::size_t>> rewrite;  // queue slot -> its whole copy
  work.clear();
  rewrite.clear();
  q.originals.clear();
  const std::uint16_t tag = static_cast<std::uint16_t>(0x8000u | (q.sequence & 0x7FFFu));
  std::size_t vertexCount = 0, indexCount = 0;
  const auto* retained = q.retainedWorld.get();
  const auto* firstSaved = retained ? retained->commands.data() : nullptr;
  const auto* endSaved = firstSaved ? firstSaved + retained->commands.size() : nullptr;
  const auto visit = [&](RenderCommand*& slot) {
    RenderCommand* const command = slot;
    if (!command || (firstSaved && command >= firstSaved && command < endSaved)) return;
    const bool primitive = this->m_primitiveIndex.Contains(command);
    const bool pooled = primitive || this->m_commandIndex.Contains(command);
    const bool ownVertices = command->vertexCount <= 0 || (primitive && command->vertices == static_cast<RenderPrimitive*>(command)->quad) ||
                             inVertexPool(command->vertices);
    if (pooled) {
      if (ownVertices && !command->indices) return;
    } else {
      if (command->padding_0016 == tag) {
        const auto found = std::find(q.originals.begin(), q.originals.end(), command);
        if (found != q.originals.end()) {
          rewrite.emplace_back(&slot, found - q.originals.begin());
          return;
        }
      }
      command->padding_0016 = tag;
      rewrite.emplace_back(&slot, q.originals.size());
      q.originals.push_back(command);
    }
    const Work item{command, !pooled, !ownVertices, command->indices != nullptr};
    if (item.vertices) vertexCount += command->vertexCount;
    if (item.indices) indexCount += command->indexCount;
    work.push_back(item);
  };
  for (auto* queue : {&q.opaque, &q.preOpaque, &q.postOpaque, &q.secondaryOpaque, &q.customBlend, &q.topmostCustomBlend}) {
    for (RenderCommand*& slot : *queue) visit(slot);
  }
  for (auto* queue : {&q.depthSortedAlpha, &q.alphaTested, &q.noDepthAlpha, &q.alpha, &q.secondaryAlpha, &q.depthSortedAdditive,
                      &q.additive, &q.noDepthAdditive, &q.topmostAlpha, &q.highAlphaRef, &q.noDepthCustomBlend}) {
    for (DepthPrimitive& entry : *queue) visit(entry.second);
  }
  // Auxiliary commands are members of effects (NyanggrassEffect): copied whole with their vertices.
  std::size_t lightmappedVertexCount = 0;
  for (const LightmappedCommand* command : q.auxiliary) {
    if (command->vertexCount > 0) lightmappedVertexCount += command->vertexCount;
    if (command->indices) indexCount += command->indexCount;
  }

  // Pass 2: sized once, then filled (pointers into the arrays stay valid).
  const auto resize = [](auto& v, std::size_t count) {
    const auto old = v.capacity();
    v.resize(count);
    if (v.capacity() != old) CountBuildAllocation((v.capacity() - old) * sizeof(v[0]));
  };
  resize(q.commands, q.originals.size());
  resize(q.vertices, vertexCount);
  resize(q.indices, indexCount);
  resize(q.lightmappedCommands, q.auxiliary.size());
  resize(q.lightmappedVertices, lightmappedVertexCount);
  RenderCommand* whole = q.commands.data();
  RenderVertex* vertices = q.vertices.data();
  std::uint16_t* indices = q.indices.data();
  for (const Work& item : work) {
    RenderCommand* target = item.command;
    if (item.whole) {
      std::memcpy(whole, item.command, sizeof(RenderCommand));
      target = whole++;
    }
    if (item.vertices) {
      std::memcpy(vertices, target->vertices, target->vertexCount * sizeof(RenderVertex));
      target->vertices = vertices;
      vertices += target->vertexCount;
    }
    if (item.indices) {
      std::memcpy(indices, target->indices, target->indexCount * sizeof(std::uint16_t));
      target->indices = indices;
      indices += target->indexCount;
    }
  }
  for (const auto& entry : rewrite) *entry.first = &q.commands[entry.second];

  LightmappedVertex* lightmappedVertices = q.lightmappedVertices.data();
  for (std::size_t i = 0; i < q.auxiliary.size(); ++i) {
    LightmappedCommand& copy = q.lightmappedCommands[i];
    std::memcpy(&copy, q.auxiliary[i], sizeof(LightmappedCommand));
    if (copy.vertexCount > 0) {
      std::memcpy(lightmappedVertices, copy.vertices, copy.vertexCount * sizeof(LightmappedVertex));
      copy.vertices = lightmappedVertices;
      lightmappedVertices += copy.vertexCount;
    }
    if (copy.indices) {
      std::memcpy(indices, copy.indices, copy.indexCount * sizeof(std::uint16_t));
      copy.indices = indices;
      indices += copy.indexCount;
    }
    q.auxiliary[i] = &copy;
  }

  // The pools go with the frame; the game gets the ones this frame object held before (drawn, or empty: Acquire
  // grows them). Their positions point into the pools given away until ClearFrame rewinds them, right after.
  this->commands.m_commands.swap(q.commandPool);
  this->primitives.m_commands.swap(q.primitivePool);
  this->lightmapped.m_commands.swap(q.lightmappedPool);
  this->vertices.m_active.swap(q.vertexActive);
  std::swap(this->m_commandIndex, q.commandIndex);
  std::swap(this->m_primitiveIndex, q.primitiveIndex);
}

void PluginRenderer::Tuner::Frame(bool threadAllowed, int& out) {
  if (this->fixed == -2) {
    char value[4] = {};
    this->fixed = -1;
    if (GetEnvironmentVariableA("RENDERERDX12_MODE", value, sizeof(value)) && value[0] >= '0' && value[0] <= '3') {
      this->fixed = value[0] - '0';
      LogRenderer("RendererDX12: render thread %d, early submit %d (RENDERERDX12_MODE)", this->fixed & 1, this->fixed >> 1);
    } else if (GetEnvironmentVariableA("RENDERERDX12_TUNE", value, sizeof(value)) && value[0] == '0') {
      this->fixed = 3;
      LogRenderer("RendererDX12: no measuring (RENDERERDX12_TUNE=0): render thread with its setting, early submit on");
    }
  }
  if (this->fixed >= 0) {
    out = threadAllowed ? this->fixed : (this->fixed & ~1);
    return;
  }
  // A round runs the choices in short slices, interleaved (A B C D A B C D ...), so a load that changes during the
  // round (a burst of monsters arriving) weighs on every choice alike; each choice's slices are compared by their
  // median ms per frame. A slice's first frames are not counted (the render thread's pipeline fills or drains). A
  // choice replaces the one in use only after winning two rounds in a row by kMargin; rounds repeat every kPeriodMs.
  constexpr double kSliceMs = 100, kSettleMs = 20, kPeriodMs = 15000, kMargin = 0.05;
  static const auto frequency = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
  LARGE_INTEGER counter;
  QueryPerformanceCounter(&counter);
  const auto ms = [&](LONGLONG from) { return double(counter.QuadPart - from) * 1000.0 / double(frequency.QuadPart); };
  // A mode change or a stalled producer invalidates the entire interleaved round.
  if (allowed != threadAllowed || (slice >= 0 && ms(sliceStart) > 2 * kSliceMs)) {
    allowed = threadAllowed;
    slice = candidate = -1;
    stableRounds = 0;
    settledAt = counter.QuadPart;
  }
  if (!threadAllowed) this->choice &= ~1;
  int choices[kChoices];
  int count = 0;
  for (int c = 0; c < kChoices; ++c) {
    if (!(c & 1) || threadAllowed) choices[count++] = c;
  }

  if (this->slice < 0) {
    if (this->settledAt != 0 && ms(this->settledAt) < kPeriodMs * (1u << stableRounds)) {
      out = this->choice;
      return;
    }
    this->slice = 0;
    this->sliceStart = counter.QuadPart;
    this->sliceFrames = 0;
    for (auto& list : this->samples) list.clear();
  } else {
    const double elapsed = ms(this->sliceStart);
    if (this->sliceFrames == 0 && elapsed >= kSettleMs) {
      this->sliceStart = counter.QuadPart;
      this->sliceFrames = 1;
    } else if (this->sliceFrames > 0) {
      ++this->sliceFrames;
      if (elapsed >= kSliceMs) {
        this->samples[choices[this->slice % count]].push_back(elapsed / double(this->sliceFrames - 1));
        ++this->slice;
        this->sliceStart = counter.QuadPart;
        this->sliceFrames = 0;
        if (this->slice == count * kSlicesPerChoice) {
          double median[kChoices] = {};
          for (int i = 0; i < count; ++i) {
            auto& list = this->samples[choices[i]];
            std::sort(list.begin(), list.end());
            median[choices[i]] = list.empty() ? 1e9 : list[list.size() / 2];
          }
          int winner = choices[0];
          for (int i = 1; i < count; ++i) {
            if (median[choices[i]] < median[winner]) winner = choices[i];
          }
          const bool better = winner != this->choice && median[winner] < median[this->choice] * (1.0 - kMargin);
          const int previous = this->choice;
          if (better && winner == this->candidate) {
            this->choice = winner;
            this->candidate = -1;
          } else {
            this->candidate = better ? winner : -1;
          }
          LogRenderer("RendererDX12: median ms per frame: %.3f one thread, %.3f render thread, %.3f one thread + early submit, "
                  "%.3f render thread + early submit; %s %s%s",
                  median[0], median[1], median[2], median[3],
                  this->choice != previous ? "now using" : this->candidate >= 0 ? "still using (one more win to switch)" : "keeping",
                  (this->choice & 1) ? "the render thread" : "one thread", (this->choice & 2) ? " with early submit" : "");
          this->slice = -1;
          // A pending switch is confirmed right away rather than after a full period.
          stableRounds = !better && winner == previous ? std::min(stableRounds + 1, 3u) : 0;
          this->settledAt = this->candidate >= 0 ? 0 : counter.QuadPart;
          out = this->choice;
          return;
        }
      }
    }
  }
  out = choices[this->slice % count];
}

bool PluginRenderer::DrawOnThread() {
  RenderDevice* const device = this->device;
  // /optimize (OptimizeSwitch) takes effect here, between two frames: stopping the render thread draws every frame
  // handed over first.
  const bool optimized = OptimizeSwitch_Enabled();
  device->SetOptimized(optimized);
  auto* ext = device->extensions;
  // Native renderers' extensions are only their world callbacks: no render thread or early submit to tune.
  if (ext && !device->native) {
    int choice = 0;
    if (optimized) m_tuner.Frame(ext->ThreadAllowed(), choice);
    ext->SetEarlySubmit((choice & 2) != 0);
    const bool threaded = (choice & 1) != 0;
    if (threaded != ext->Threaded()) {
      if (threaded) ext->StartRenderThread();
      else ext->StopRenderThread();
    }
  }
  if (!ext || !ext->Threaded()) return false;

  // UINT_MAX and zero both select slot zero. Drain before the counter wraps so
  // frame parity and the driver's completion counter restart together.
  if (m_sequence == 0 && m_slots[0]) ext->SyncCall([] {});
  auto& slot = m_slots[m_sequence % 3];
  if (!slot) slot = std::make_unique<PluginFrameQueues>();
  PluginFrameQueues& q = *slot;
  this->CaptureState(q);
  this->Snapshot(q);
  this->ClearFrame();
  // Publishers keep two copies picked by index parity: the frame two back used the copy this publish overwrites, so
  // it must be drawn first. Without publishers nothing is overwritten: the slot reused here belongs to the frame
  // three back, whose packet SubmitPacket already saw finish (at most two are in flight), so the game only waits there.
  static const auto hasPublishers = [] {
    const HMODULE dx12 = GetModuleHandleA("RendererDX12.dll");
    return dx12 ? reinterpret_cast<bool (*)()>(GetProcAddress(dx12, "RendererDX12_HasPublishCallbacks")) : nullptr;
  }();
  if (q.sequence >= 2 && (!hasPublishers || hasPublishers())) {
    FenceWaitTimer wait;
    if (m_submittedDraws < q.sequence - 1) {
      ext->SubmitPacket();
      m_submittedDraws = q.sequence;
    }
    ext->WaitDrawn(q.sequence - 1);
  }
  ext->Publish(q.sequence);
  WorldPublished();
  ext->Defer([this, frame = slot.get()] {
    auto* ext = this->device->extensions;
    this->device->state.Begin();
    const RenderCommand* const begin = frame->commands.data();
    ext->drawing = {true, frame->sequence, begin, begin + frame->commands.size(), frame->originals.data()};
    this->DrawQueues(*frame);
    frame->retainedWorld.reset();
    ext->drawing.active = false;
    this->m_queues = nullptr;
    this->device->state.End();
    ext->FrameDrawn(frame->sequence);
  });
  return true;
}

bool RendererCore_RequestReadback() {
  if (!g_worldRenderer || g_worldRenderer != g_renderer) return false;
  const auto request = [](const char* driver, const char* symbol) {
    const HMODULE module = GetModuleHandleA(driver);
    auto fn = module ? reinterpret_cast<bool (*)()>(GetProcAddress(module, symbol)) : nullptr;
    return fn && fn();
  };
  return request("RendererDX12.dll", "RendererDX12_RequestReadback") ||
         request("RendererVulkan.dll", "RendererVulkan_RequestReadback") ||
         request("RendererOpenGL.dll", "RendererOpenGL_RequestReadback");
}

void PluginRenderer::BeforePresent() {
  BuildFrameEnd();
  if (g_modeMgr.currentMode && g_modeMgr.currentMode->screenshotRequested) RendererCore_RequestReadback();
}

void PluginRenderer::PresentFrame() {
  if (auto* ext = device->extensions; ext && ext->Threaded()) {
    // The frame is presented on the render thread; this one waits only while two frames are in flight.
    RenderDevice* const device = this->device;
    ext->Defer([device] { PresentMeasured(*device); });
    ext->SubmitPacket();
    m_submittedDraws = m_sequence;
  } else {
    PresentMeasured(*device);
  }
}

bool PluginRenderer::OpaqueCache(const PluginFrameQueues& queues, bool store) {
  using Cache = bool (*)(unsigned long long, unsigned, bool);
  static const auto cache = reinterpret_cast<Cache>(GetProcAddress(GetModuleHandleA("RendererDX12.dll"), "RendererDX12_OpaqueCache"));
  // Decided once a frame: /optimize may change while the frame is drawn.
  if (!store) {
    m_opaqueCached = queues.opaqueRevision && cache && device->extensions && !device->native && !queues.fogDirty && OptimizeSwitch_Enabled();
  }
  if (!m_opaqueCached) return false;
  const unsigned mode = unsigned(queues.lightmapOn) | (unsigned(queues.multitexture) << 8) | (unsigned(queues.twoPass) << 16);
  return cache(queues.opaqueRevision, mode, store);
}
