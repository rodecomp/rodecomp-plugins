// Hooks CSession::LoadExternalSettings, the only loader of g_session.m_makeableDoram (Lua MakeableRace.Doram): after
// the original, forces the flag to false, so UINewMakeCharWnd shows the "coming soon" Doram tile and refuses it.
// Loaded into a running game, it changes the flag at once; unloading puts back the value the settings gave.
#include "RoPlugin.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Session/Session.h"

namespace {
  constexpr const char* kName = "DisableDoram";

  void (CSession::*g_original)();
  bool g_makeable;  // the game's own value

  void Disable() {
    g_makeable = g_session.m_makeableDoram;
    g_session.m_makeableDoram = false;
  }

  struct SessionHook : CSession {
    void LoadExternalSettingsDetour() {
      (this->*g_original)();
      Disable();
    }
  };
}

RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) { g_session.m_makeableDoram = g_makeable; }

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (!ro::Hook(host, &CSession::LoadExternalSettings, &SessionHook::LoadExternalSettingsDetour, g_original, kName)) {
    return false;
  }
  if (hWnd) {  // the game is running: its settings are loaded
    Disable();
  }
  return true;
}
