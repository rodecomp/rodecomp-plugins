// CSession::IsBerserkActive is only asked by CGameMode::SendMsg's chat channels, which drop the message while it
// returns 1. It always returns 0 here.
#include "RoPlugin.h"

#include "Client/Session/Session.h"

namespace {
  constexpr const char* kName = "BerserkChat";

  int (CSession::*g_original)() const;

  struct SessionHook : CSession {
    int IsBerserkActive() const {
      return 0;
    }
  };
}

// Only the hooks remain, which the host removes; their state is scoped to one detour call.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  return ro::Hook(host, &CSession::IsBerserkActive, &SessionHook::IsBerserkActive, g_original, kName);
}
