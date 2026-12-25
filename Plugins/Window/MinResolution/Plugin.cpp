// CSession::LoadOptionInfo reads WIDTH/HEIGHT and replaces them with 1024x768 when HEIGHT is below 664 (768 - 104),
// then copies them to the viewport. That check is inline, so after the original the size is recomputed from the same
// options with WARP's patched limits: the fallback becomes MinWidth x MinHeight and the HEIGHT threshold keeps the
// same 104-pixel margin below it (MinHeight - 104). With the defaults this is exactly the game's behaviour.
// The game is laid out for at least 480 lines (640x480 centring, viewport / 480 scaling) and divides by
// (height - 169) / 35 in CGameMode::ProcessStatusIconTooltip (the original exe too), which is 0 below 204: a status
// icon on a shorter screen crashes it. So the accepted HEIGHT never goes below 480 (MinHeight at least 584), whatever
// the setting says.
// CheckWidth: a WIDTH below MinWidth falls back too (the game only tests HEIGHT; NEMO LimitMinResolutionWidth).
// MaxWidth / MaxHeight: a larger WIDTH / HEIGHT is lowered to it, 0 for no limit (NEMO LimitMaxResolutionWidth/Height).
// MinResolution_SmallestHeight / MinResolution_MinWidth (MinResolutionApi.h) tell other plugins that threshold and
// the width, e.g. a window resizer that must not let the user pick a size the next start would reject.
// Loaded into a running game, it limits the configured resolution at once (what the settings window shows and the next
// start uses); the open window keeps its size, as after any resolution change. Unloading puts the game's value back,
// unless another one was chosen since.
#include "RoPlugin.h"
#include "MinResolutionApi.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Session/Session.h"
#include "Render/DX7/RenderSystemDX7.h"

namespace {
  constexpr const char* kName = "MinResolution";
  constexpr int kHeightMargin = 768 - 664;
  constexpr int kSmallestHeight = 480;

  int g_minWidth;
  int g_minHeight;
  bool g_checkWidth;
  int g_maxWidth;
  int g_maxHeight;

  void (CSession::*g_loadOptionInfo)();
  int g_gameWidth, g_gameHeight;      // the game's own configured resolution
  int g_limitedWidth, g_limitedHeight;  // what the plugin made of it

  struct SessionHook : CSession {
    void LoadOptionInfoDetour() {
      (this->*g_loadOptionInfo)();
      this->Limit();
      g_viewportWidth = g_configuredScreenWidth;
      g_viewportHeight = g_configuredScreenHeight;
    }

    void Limit() {
      int width = this->GetOptionInteger("WIDTH", g_minWidth);
      int height = this->GetOptionInteger("HEIGHT", g_minHeight);
      MinResolution_Limit(&width, &height);
      g_gameWidth = g_configuredScreenWidth;
      g_gameHeight = g_configuredScreenHeight;
      g_configuredScreenWidth = g_limitedWidth = width;
      g_configuredScreenHeight = g_limitedHeight = height;
    }
  };
}

MINRESOLUTION_API int MinResolution_SmallestHeight() {
  return g_minHeight - kHeightMargin;
}

MINRESOLUTION_API int MinResolution_MinWidth() {
  return g_minWidth;
}

MINRESOLUTION_API void MinResolution_Limit(int* width, int* height) {
  if (static_cast<unsigned>(*height) < static_cast<unsigned>(g_minHeight - kHeightMargin) ||
      (g_checkWidth && *width < g_minWidth)) {
    *width = g_minWidth;
    *height = g_minHeight;
  }
  if (g_maxWidth > 0 && *width > g_maxWidth) {
    *width = g_maxWidth;
  }
  if (g_maxHeight > 0 && *height > g_maxHeight) {
    *height = g_maxHeight;
  }
}

RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  if (g_configuredScreenWidth == g_limitedWidth && g_configuredScreenHeight == g_limitedHeight) {
    g_configuredScreenWidth = g_gameWidth;
    g_configuredScreenHeight = g_gameHeight;
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_minWidth = static_cast<int>(host->SettingInt(kName, "MinWidth"));
  g_minHeight = std::max(static_cast<int>(host->SettingInt(kName, "MinHeight")), kSmallestHeight + kHeightMargin);
  g_checkWidth = host->SettingBool(kName, "CheckWidth");
  g_maxWidth = static_cast<int>(host->SettingInt(kName, "MaxWidth"));
  g_maxHeight = static_cast<int>(host->SettingInt(kName, "MaxHeight"));
  if (g_maxWidth > 0 && g_maxWidth < g_minWidth) {
    g_maxWidth = g_minWidth;
  }
  if (g_maxHeight > 0 && g_maxHeight < g_minHeight) {
    g_maxHeight = g_minHeight;
  }
  host->Log("%s: minimum %dx%d, heights from %d kept, width checked %d, maximum %dx%d (0 = none)", kName, g_minWidth,
            g_minHeight, g_minHeight - kHeightMargin, g_checkWidth, g_maxWidth, g_maxHeight);
  if (!ro::Hook(host, &CSession::LoadOptionInfo, &SessionHook::LoadOptionInfoDetour, g_loadOptionInfo, kName)) {
    return false;
  }
  if (hWnd) {  // the game is running: its options are loaded
    static_cast<SessionHook&>(g_session).Limit();
  }
  return true;
}
