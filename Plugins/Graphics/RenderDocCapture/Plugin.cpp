// Frames: queue a bounded multi-frame capture before Present via RendererDX12's frame callback.
// Use RenderDoc's launch settings for the destination. Never load a capture runtime into a normal game.
#include "RoPlugin.h"
#include "RendererDX12Api.h"
#include "renderdoc_app.h"
#include <windows.h>

namespace {
  constexpr const char* kName = "RenderDocCapture";
  RENDERDOC_API_1_6_0* g_api;
  unsigned g_frames;
  const RoHostApi* g_host;

  void Capture(DeviceDX12&, DeviceStateDX12&, void*) {
    static bool held = false;
    static unsigned remaining = 0;
    if (remaining) {
      const bool saved = g_api->EndFrameCapture(nullptr, nullptr) != 0;
      g_host->Log("%s: capture %s (%u saved)", kName, saved ? "complete" : "failed", g_api->GetNumCaptures());
      remaining = saved ? remaining - 1 : 0;
    }
    const bool down = (GetAsyncKeyState(VK_F11) & GetAsyncKeyState(VK_CONTROL) & GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    if (down && !held && !g_api->IsFrameCapturing()) {
      DWORD pid = 0;
      GetWindowThreadProcessId(GetForegroundWindow(), &pid);
      if (pid == GetCurrentProcessId()) {
        remaining = g_frames;
      }
    }
    held = down;
    if (remaining) {
      g_api->StartFrameCapture(nullptr, nullptr);
      if (!g_api->IsFrameCapturing()) {
        remaining = 0;
        g_host->Log("%s: no active frame capturer", kName);
      }
    }
  }
}

// RendererDX12 drops the frame callback (the render thread is done with it); a capture still open is ended.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  RendererDX12_RemoveAll();
  if (g_api && g_api->IsFrameCapturing()) g_api->EndFrameCapture(nullptr, nullptr);
  g_api = nullptr;
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  HMODULE module = GetModuleHandleW(L"renderdoc.dll");
  if (!module) {
    host->Log("%s: normal launch, capture inactive", kName);
    return true;
  }
  auto getApi = reinterpret_cast<pRENDERDOC_GetAPI>(GetProcAddress(module, "RENDERDOC_GetAPI"));
  void* api = nullptr;
  if (host->version < 6 || !getApi || !getApi(eRENDERDOC_API_Version_1_6_0, &api)) {
    host->Log("%s: requires host API 6 and RenderDoc API 1.6", kName);
    return false;
  }
  g_api = static_cast<RENDERDOC_API_1_6_0*>(api);
  g_host = host;
  g_frames = static_cast<unsigned>(host->SettingInt(kName, "Frames"));
  if (!RendererDX12_AddFrameCallback(Capture, nullptr)) return false;
  host->Log("%s: Ctrl+Shift+F11 captures %u frame(s)", kName, g_frames);
  return true;
}
