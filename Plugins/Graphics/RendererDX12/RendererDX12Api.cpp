#include "RendererDX12Api.h"

#include "../RendererCore/RendererCoreApi.h"
#include "RoPlugin.h"

#include "Render/Primitives/RenderPrimitive.h"
#include "Render/RenderSystemBase.h"

#include <algorithm>
#include <cstddef>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <intrin.h>
#include <utility>
#include <vector>

std::atomic<unsigned> diagFlagsDX12{0};

namespace {
  DeviceDX12* g_device;
  // RendererDX12_GetStats may run on a background reader (PerfMonitor): it holds this shared while it reads the device,
  // and SetActiveDeviceDX12 exclusive, so the device is not torn down under it (DeviceDX12::Close clears it first).
  SRWLOCK g_deviceLock = SRWLOCK_INIT;
  std::vector<std::pair<RendererDX12FrameCallback, void*>> g_frameCallbacks;
  std::vector<std::pair<RendererDX12WorldCallback, void*>> g_worldCallbacks;
  std::vector<std::pair<RendererDX12DrawCallback, void*>> g_drawCallbacks;
  // One per draw callback, in the same order; null: the callback wants every command.
  std::vector<RendererDX12DrawFilter> g_drawFilters;
  std::vector<std::pair<RendererDX12StageCallback, void*>> g_stageCallbacks;
  std::vector<std::pair<RendererDX12PublishCallback, void*>> g_publishCallbacks;
  // The module that added each callback above (RendererDX12_RemoveAll), one per entry in the same order.
  std::vector<HMODULE> g_frameOwners, g_worldOwners, g_drawOwners, g_stageOwners, g_publishOwners;
  bool g_renderThread;
  RendererDX12WorldCallback g_filteredWorld;
  RendererDX12StageCallback g_filteredStage;
  bool (*g_passWanted)(unsigned sequence, unsigned stage);
  HMODULE g_layerDemandOwner;
  RendererDX12DrawCallback g_demandDraw;
  bool (*g_drawWanted)(unsigned sequence);
  HMODULE g_drawDemandOwner;
  HMODULE g_restoreOwner;
  RendererDX12DiagnosticSink g_diagSink = {};
  void* g_diagUser = nullptr;
  HMODULE g_diagOwner;  // under g_diagLock
  SRWLOCK g_diagLock = SRWLOCK_INIT;

  template <class Entry> bool AddOwned(std::vector<Entry>& list, std::vector<HMODULE>& owners, Entry entry, HMODULE owner) {
    if (!entry.first || std::find(list.begin(), list.end(), entry) != list.end()) return false;
    list.push_back(entry);
    owners.push_back(owner);
    return true;
  }
  template <class Entry> void RemoveOwned(std::vector<Entry>& list, std::vector<HMODULE>& owners, const Entry& entry) {
    const auto found = std::find(list.begin(), list.end(), entry);
    if (found == list.end()) return;
    owners.erase(owners.begin() + (found - list.begin()));
    list.erase(found);
  }
  // Removes the entries of `owner`, keeping the others' order.
  template <class Entry> void RemoveOwner(std::vector<Entry>& list, std::vector<HMODULE>& owners, HMODULE owner) {
    for (std::size_t i = list.size(); i-- > 0;) {
      if (owners[i] != owner) continue;
      list.erase(list.begin() + i);
      owners.erase(owners.begin() + i);
    }
  }
}

HMODULE CallerDX12(void* address) { return ro::CallerModule(address); }

bool RendererDX12_SetDiagnosticSink(const RendererDX12DiagnosticSink* sink, void* user) {
  AcquireSRWLockExclusive(&g_diagLock);
  if (!sink) {
    g_diagSink = {};
    g_diagUser = nullptr;
    g_diagOwner = nullptr;
  } else if (!((sink->version == 1 && sink->size >= offsetof(RendererDX12DiagnosticSink, initializing)) ||
               (sink->version == 2 && sink->size >= sizeof(*sink)))) {
    ReleaseSRWLockExclusive(&g_diagLock);
    return false;
  } else {
    g_diagSink = {};
    std::memcpy(&g_diagSink, sink, sink->version == 1 ? offsetof(RendererDX12DiagnosticSink, initializing) : sizeof(*sink));
    g_diagUser = user;
    g_diagOwner = CallerDX12(_ReturnAddress());
  }
  diagFlagsDX12.store(!sink ? 0u : DiagActive | (g_diagSink.trackResources ? DiagResources : 0u) |
                      (g_diagSink.markers ? DiagMarkers : 0u));
  ReleaseSRWLockExclusive(&g_diagLock);
  return true;
}

void DiagInitializingDX12(ID3D12Device* device, IDXGIFactory4* factory) {
  AcquireSRWLockShared(&g_diagLock);
  const auto fn = g_diagSink.initializing;
  void* user = g_diagUser;
  ReleaseSRWLockShared(&g_diagLock);
  if (fn) fn(device, factory, user);
}

void DiagStageDX12(const char* name, unsigned code, unsigned long long value) {
  if (!diagFlagsDX12.load(std::memory_order_relaxed)) return;
  AcquireSRWLockShared(&g_diagLock);
  const auto fn = g_diagSink.stage;
  void* user = g_diagUser;
  ReleaseSRWLockShared(&g_diagLock);
  if (fn) fn(name, code, value, user);
}

void DiagInitFailedDX12(const char* stage, long hr) {
  AcquireSRWLockShared(&g_diagLock);
  const auto fn = g_diagSink.initFailed;
  void* user = g_diagUser;
  ReleaseSRWLockShared(&g_diagLock);
  if (fn) fn(stage, hr, user);
}

void DiagDeviceReadyDX12(ID3D12Device* device, IDXGIFactory4* factory, IDXGISwapChain3* swapChain,
                         const RendererDX12DeviceInfo& info) {
  AcquireSRWLockShared(&g_diagLock);
  const auto fn = g_diagSink.deviceReady;
  void* user = g_diagUser;
  ReleaseSRWLockShared(&g_diagLock);
  if (fn) fn(device, factory, swapChain, &info, user);
}

void DiagDeviceLostDX12(ID3D12Device* device, const char* where, long hr) {
  AcquireSRWLockShared(&g_diagLock);
  const auto fn = g_diagSink.deviceLost;
  void* user = g_diagUser;
  ReleaseSRWLockShared(&g_diagLock);
  if (fn) fn(device, where, hr, user);
}

void DiagDeviceClosingDX12(ID3D12Device* device) {
  AcquireSRWLockShared(&g_diagLock);
  const auto fn = g_diagSink.deviceClosing;
  void* user = g_diagUser;
  ReleaseSRWLockShared(&g_diagLock);
  if (fn) fn(device, user);
}

extern "C" __declspec(dllexport) void RendererDX12_ReportWorldPass(const char* stage, unsigned sequence, unsigned long long revision) {
  if (g_device && stage) {
    if (!std::strcmp(stage, "Runtime:ShadowReuse")) g_device->NoteShadow(true);
    else if (!std::strcmp(stage, "Runtime:ShadowReceive")) g_device->NoteShadow(false);
  }
  DiagStageDX12(stage, sequence, revision);
}

extern "C" __declspec(dllexport) bool RendererDX12_OpaqueCache(unsigned long long revision, unsigned mode, bool store) {
  return g_device && g_device->OpaqueCache(revision, mode, store);
}

bool WorldDrawSafeDX12(bool layerRegistered) {
  return g_drawCallbacks.empty() || (layerRegistered && g_drawCallbacks.size() == 1 && g_drawCallbacks.front().first == g_demandDraw);
}

bool RendererDX12_AddPublishCallback(RendererDX12PublishCallback callback, void* user) {
  return AddOwned(g_publishCallbacks, g_publishOwners, std::make_pair(callback, user), CallerDX12(_ReturnAddress()));
}

void RendererDX12_RemovePublishCallback(RendererDX12PublishCallback callback, void* user) {
  RemoveOwned(g_publishCallbacks, g_publishOwners, std::make_pair(callback, user));
}

bool RendererDX12_HasPublishCallbacks() { return !g_publishCallbacks.empty(); }

unsigned RendererDX12_DrawingSequence() {
  return g_device ? g_device->drawing.sequence : 0;
}

const void* RendererDX12_OriginalCommand(const void* command) {
  if (!g_device) return command;
  const DeviceDX12::Drawing& drawing = g_device->drawing;
  const auto* copy = static_cast<const RenderCommand*>(command);
  if (!drawing.begin || copy < drawing.begin || copy >= drawing.end) return command;
  return drawing.originals[copy - drawing.begin];
}

extern "C" __declspec(dllexport) unsigned RendererDX12_ReadProfiles(DxFrameProfile* out, unsigned count, unsigned size) {
  if (!out || size != sizeof(DxFrameProfile)) return 0;
  AcquireSRWLockShared(&g_deviceLock);
  const unsigned n = g_device ? g_device->ReadProfiles(out, count) : 0;
  ReleaseSRWLockShared(&g_deviceLock);
  return n;
}

extern "C" __declspec(dllexport) SIZE_T RendererDX12_ExchangeScene(RendererDX12WorldContext& context) {
  return g_device ? g_device->ExchangeScene(context) : 0;
}

extern "C" __declspec(dllexport) bool RendererDX12_SetRestore(DeviceDX12::Restore fn) {
  if (!g_device || g_stageCallbacks.size() != 1 || g_stageCallbacks.front().first != g_filteredStage) return false;
  g_device->restoreOpaque = fn;
  g_restoreOwner = CallerDX12(_ReturnAddress());
  return true;
}

void RendererDX12_Finish() {
  if (!g_device) return;
  // On the render thread after every packet handed over: Flush submits what is recorded and waits for the GPU.
  if (g_device->Deferring()) g_device->SyncCall([] { g_device->Flush(); });
  else g_device->Flush();
}

void RendererDX12_RemoveAll() {
  const HMODULE owner = CallerDX12(_ReturnAddress());
  RendererDX12_Finish();
  RemoveOwner(g_frameCallbacks, g_frameOwners, owner);
  RemoveOwner(g_worldCallbacks, g_worldOwners, owner);
  RemoveOwner(g_stageCallbacks, g_stageOwners, owner);
  RemoveOwner(g_publishCallbacks, g_publishOwners, owner);
  for (std::size_t i = g_drawCallbacks.size(); i-- > 0;) {
    if (g_drawOwners[i] != owner) continue;
    g_drawCallbacks.erase(g_drawCallbacks.begin() + i);
    g_drawFilters.erase(g_drawFilters.begin() + i);
    g_drawOwners.erase(g_drawOwners.begin() + i);
  }
  if (g_layerDemandOwner == owner) {
    g_filteredWorld = nullptr;
    g_filteredStage = nullptr;
    g_passWanted = nullptr;
    g_layerDemandOwner = nullptr;
  }
  if (g_drawDemandOwner == owner) {
    g_demandDraw = nullptr;
    g_drawWanted = nullptr;
    g_drawDemandOwner = nullptr;
  }
  if (g_restoreOwner == owner) {
    if (g_device) g_device->restoreOpaque = nullptr;
    g_restoreOwner = nullptr;
  }
  AcquireSRWLockExclusive(&g_diagLock);
  if (g_diagOwner == owner) {
    g_diagSink = {};
    g_diagUser = nullptr;
    g_diagOwner = nullptr;
    diagFlagsDX12.store(0);
  }
  ReleaseSRWLockExclusive(&g_diagLock);
  ForgetMagnificationDX12(owner);
}

bool RendererDX12_GetStats(RendererDX12Stats* out) {
  if (!out) return false;
  AcquireSRWLockShared(&g_deviceLock);
  const bool result = g_device && g_device->Stats(*out);
  ReleaseSRWLockShared(&g_deviceLock);
  return result;
}

bool RendererDX12_GetTelemetry(RendererDX12Telemetry* out) {
  if (!out || out->size < offsetof(RendererDX12Telemetry, flags)) return false;
  AcquireSRWLockShared(&g_deviceLock);
  const bool result = g_device && g_device->Telemetry(*out);
  ReleaseSRWLockShared(&g_deviceLock);
  return result;
}

bool RendererDX12_RenderThread() {
  return g_device && g_device->Threaded();
}

void PublishFrameDX12(unsigned sequence) {
  if (diagFlagsDX12.load(std::memory_order_relaxed)) {
    bool replay;
    const auto revision = RendererCore_WorldRevision(&replay);
    if (revision) DiagStageDX12(replay ? "Runtime:ReplayWorld" : "Runtime:FreshWorld", sequence, revision);
  }
  for (std::size_t i = 0; i < g_publishCallbacks.size(); ++i) {
    g_publishCallbacks[i].first(sequence, g_publishCallbacks[i].second);
  }
}

void SetRenderThreadDX12(bool enabled) {
  g_renderThread = enabled;
}

bool RenderThreadDX12() {
  return g_renderThread;
}

DeviceDX12* RendererDX12_Device() {
  return g_device;
}

extern "C" __declspec(dllexport) bool RendererDX12_RequestReadback() {
  if (!g_device) return false;
  g_device->RequestReadback();
  return true;
}

bool RendererDX12_AddFrameCallback(RendererDX12FrameCallback callback, void* user) {
  return AddOwned(g_frameCallbacks, g_frameOwners, std::make_pair(callback, user), CallerDX12(_ReturnAddress()));
}

void RendererDX12_RemoveFrameCallback(RendererDX12FrameCallback callback, void* user) {
  RemoveOwned(g_frameCallbacks, g_frameOwners, std::make_pair(callback, user));
}

bool RendererDX12_AddWorldCallback(RendererDX12WorldCallback callback, void* user) {
  return AddOwned(g_worldCallbacks, g_worldOwners, std::make_pair(callback, user), CallerDX12(_ReturnAddress()));
}

void RendererDX12_RemoveWorldCallback(RendererDX12WorldCallback callback, void* user) {
  RemoveOwned(g_worldCallbacks, g_worldOwners, std::make_pair(callback, user));
}

namespace {
  bool AddDraw(RendererDX12DrawCallback callback, RendererDX12DrawFilter filter, void* user, HMODULE owner) {
    if (!AddOwned(g_drawCallbacks, g_drawOwners, std::make_pair(callback, user), owner)) return false;
    g_drawFilters.push_back(filter);
    return true;
  }
}

bool RendererDX12_AddDrawCallback(RendererDX12DrawCallback callback, void* user) {
  return AddDraw(callback, nullptr, user, CallerDX12(_ReturnAddress()));
}

bool RendererDX12_AddFilteredDrawCallback(RendererDX12DrawCallback callback, RendererDX12DrawFilter filter, void* user) {
  return AddDraw(callback, filter, user, CallerDX12(_ReturnAddress()));
}

void RendererDX12_RemoveDrawCallback(RendererDX12DrawCallback callback, void* user) {
  const auto found = std::find(g_drawCallbacks.begin(), g_drawCallbacks.end(), std::make_pair(callback, user));
  if (found != g_drawCallbacks.end()) {
    const auto index = found - g_drawCallbacks.begin();
    g_drawFilters.erase(g_drawFilters.begin() + index);
    g_drawOwners.erase(g_drawOwners.begin() + index);
    g_drawCallbacks.erase(found);
  }
}

bool DrawWantedDX12(const void* command) {
  for (std::size_t i = 0; i < g_drawCallbacks.size(); ++i) {
    if (!g_drawFilters[i] || g_drawFilters[i](command, g_drawCallbacks[i].second)) return true;
  }
  return false;
}

bool RendererDX12_AddStageCallback(RendererDX12StageCallback callback, void* user) {
  return AddOwned(g_stageCallbacks, g_stageOwners, std::make_pair(callback, user), CallerDX12(_ReturnAddress()));
}

void RendererDX12_RemoveStageCallback(RendererDX12StageCallback callback, void* user) {
  RemoveOwned(g_stageCallbacks, g_stageOwners, std::make_pair(callback, user));
}

bool RendererDX12_TextureSrv(const void* texture, D3D12_CPU_DESCRIPTOR_HANDLE* srv) {
  if (!g_device) {
    return false;
  }
  *srv = g_device->TextureSrv(g_device->ResolveTexture(texture));
  return true;
}

void RendererDX12_MarkGpu(const char* point) {
  if (g_device) g_device->Mark(point);
}

long RendererDX12_Resize(CRenderSystemBase* renderSystem, unsigned width, unsigned height, bool fullscreen) {
  if (!renderSystem || renderSystem->Backend() != BackendDX12) return E_INVALIDARG;
  return RendererCore_Resize(renderSystem, width, height, fullscreen);
}

void SetActiveDeviceDX12(DeviceDX12* device) {
  AcquireSRWLockExclusive(&g_deviceLock);
  g_device = device;
  ReleaseSRWLockExclusive(&g_deviceLock);
}

namespace {
  void (*g_log)(const char*, ...);
}

void SetLogDX12(void (*log)(const char*, ...)) {
  g_log = log;
}

void LogDX12(const char* format, ...) {
  if (!g_log) {
    return;
  }
  char text[1024];
  va_list arguments;
  va_start(arguments, format);
  std::vsnprintf(text, sizeof(text), format, arguments);
  va_end(arguments);
  g_log("%s", text);
}

void RunFrameCallbacksDX12(DeviceDX12& device) {
  if (g_frameCallbacks.empty()) {
    return;
  }
  device.SetRenderTarget(nullptr);
  GpuResource* const textures[2] = {device.state.textures[0], device.state.textures[1]};
  for (std::size_t i = 0; i < g_frameCallbacks.size(); ++i) {
    ScopedDeviceStateDX12 restore(device.state);
    g_frameCallbacks[i].first(device, device.state, g_frameCallbacks[i].second);
    device.state.textures[0] = textures[0];
    device.state.textures[1] = textures[1];
  }
}

bool HasFrameCallbacksDX12() {
  return !g_frameCallbacks.empty();
}

// A layer may aggregate many optional effects. Query its published slot before
// opening a callback list. Other subscribers are always given their own draw.
extern "C" __declspec(dllexport) void RendererDX12_SetLayerDemand(RendererDX12WorldCallback world,
    RendererDX12StageCallback stage, bool (*wanted)(unsigned, unsigned)) {
  g_filteredWorld = world;
  g_filteredStage = stage;
  g_passWanted = wanted;
  g_layerDemandOwner = CallerDX12(_ReturnAddress());
}

// A layer's draw callback may say per frame whether it has anything to draw: a frame where it has nothing keeps the
// renderer's fast paths. Other draw callbacks always count.
extern "C" __declspec(dllexport) void RendererDX12_SetDrawDemand(RendererDX12DrawCallback callback, bool (*wanted)(unsigned)) {
  g_demandDraw = callback;
  g_drawWanted = wanted;
  g_drawDemandOwner = CallerDX12(_ReturnAddress());
}

bool DrawsInDX12(unsigned sequence) {
  for (const auto& entry : g_drawCallbacks)
    if (entry.first != g_demandDraw || !g_drawWanted || g_drawWanted(sequence)) return true;
  return false;
}

bool PassNeededDX12(unsigned sequence, unsigned stage) {
  if (!g_passWanted) return true;
  if (stage == 2) {
    if (g_worldCallbacks.size() != 1 || g_worldCallbacks.front().first != g_filteredWorld) return true;
  } else if (g_stageCallbacks.size() != 1 || g_stageCallbacks.front().first != g_filteredStage) return true;
  return g_passWanted(sequence, stage);
}

bool HasWorldCallbacksDX12() {
  return !g_worldCallbacks.empty();
}

void RunWorldCallbacksDX12(const RendererDX12WorldContext& context) {
  for (std::size_t i = 0; i < g_worldCallbacks.size(); ++i) {
    g_worldCallbacks[i].first(context, g_worldCallbacks[i].second);
  }
}

bool HasStageCallbacksDX12() {
  return !g_stageCallbacks.empty();
}

void RunStageCallbacksDX12(const RendererDX12WorldContext& context, unsigned stage) {
  for (std::size_t i = 0; i < g_stageCallbacks.size(); ++i) {
    g_stageCallbacks[i].first(context, stage, g_stageCallbacks[i].second);
  }
}

bool HasDrawCallbacksDX12() {
  return !g_drawCallbacks.empty();
}

bool RunDrawCallbacksDX12(const RendererDX12WorldContext& context, const RendererDX12Draw& draw) {
  for (std::size_t i = 0; i < g_drawCallbacks.size(); ++i) {
    if (g_drawCallbacks[i].first(context, draw, g_drawCallbacks[i].second)) {
      return true;
    }
  }
  return false;
}
