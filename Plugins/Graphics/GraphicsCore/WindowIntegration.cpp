#include "WindowIntegration.h"

#include "Settings.h"
#include "Sun.h"

#include <algorithm>
#include <iterator>

namespace enhanced {
  namespace {
    WindowCallbacks g_windows;
    HMODULE g_windowsOwner;
    // The plugins that use the light pool, each once.
    HMODULE g_lightPool[8];
    int g_lightPoolCount;
  }

  extern "C" GRAPHICSCORE_API void GraphicsCore_RegisterLightPool() {
    const HMODULE owner = Caller(_ReturnAddress());
    if (g_lightPoolCount < int(std::size(g_lightPool)) && std::find(g_lightPool, g_lightPool + g_lightPoolCount, owner) == g_lightPool + g_lightPoolCount)
      g_lightPool[g_lightPoolCount++] = owner;
  }

  bool LightPoolWanted() {
    return g_lightPoolCount > 0;
  }

  extern "C" GRAPHICSCORE_API bool GraphicsCore_RegisterWindows(const WindowCallbacks& callbacks) {
    if (g_windows.command || !callbacks.command) return false;
    if ((callbacks.prepare || callbacks.forget || callbacks.targets) && !(callbacks.prepare && callbacks.forget && callbacks.targets))
      return false;
    g_windows = callbacks;
    g_windowsOwner = Caller(_ReturnAddress());
    return true;
  }

  void RemoveWindows(HMODULE owner) {
    g_lightPoolCount = int(std::remove(g_lightPool, g_lightPool + g_lightPoolCount, owner) - g_lightPool);
    if (g_windowsOwner != owner) return;
    g_windows = {};
    g_windowsOwner = nullptr;
  }

  bool WindowCommand(const char* text) {
    return g_windows.command && g_windows.command(text);
  }

  void PrepareWindows(const CView& view) {
    if (g_windows.prepare) g_windows.prepare(view, SkyActive(), SkyNight());
  }

  void ForgetWindows() {
    if (g_windows.forget) g_windows.forget();
  }

  bool HasWindowLighting() {
    return g_windows.targets != nullptr || LightPoolWanted();
  }

  WindowTargets GetWindowTargets(const RenderLayerFrame& frame) {
    return g_windows.targets ? g_windows.targets(frame) : WindowTargets{};
  }
}
