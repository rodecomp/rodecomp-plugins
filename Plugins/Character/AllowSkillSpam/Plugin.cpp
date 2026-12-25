// Port of WARP's AllowSkillSpam as it applies to 2026-02-19 (its "modern reorder" path):
// - UIWindowMgr::ProcessKeyDown runs the hotkey shortcut only on the first WM_KEYDOWN (pressed = 1); key auto-repeat
//   (pressed = 0) goes straight to ProcessHotkeyAction. WARP swaps the two tests at 0xAA56CF so a repeat of the key
//   held in g_session.automaticSkillHotkey runs the shortcut too. The detour does the same by passing pressed = 1 for
//   that key: the original then skips DisableAll (key equals automaticSkillHotkey) and runs ProcessShortcutKey.
// - WARP hooks the CZ_USE_SKILL2 build in CGameMode::SendMsg(MM_USE_SKILL) (mov eax, 438h at 0xCF884F) to copy
//   g_session.m_currentHotkey into automaticSkillHotkey, so the hotkey of every skill used becomes the repeating
//   one. SendMsg is a huge switch, so this plugin does it in CConnection::Send, which that case calls right after;
//   CZ_USE_SKILL2 has no other sender.
#include "RoPlugin.h"

#include "Client/Session/Session.h"
#include "Network/Connection/Connection.h"
#include "Network/Packets/PacketId.h"
#include "Network/Packets/UseSkillPacket.h"
#include "UI/Window/UIWindowMgr.h"

namespace {
  constexpr const char* kName = "AllowSkillSpam";

  bool (CConnection::*g_send)(int, const void*);
  bool (UIWindowMgr::*g_processKeyDown)(int, int, int);

  struct ConnectionHook : CConnection {
    bool SendDetour(int bytes, const void* data) {
      const auto* packet = static_cast<const PACKET_CZ_USE_SKILL2*>(data);
      if (bytes == sizeof(PACKET_CZ_USE_SKILL2) && packet->packetType == ID_CZ_USE_SKILL2) {
        g_session.automaticSkillHotkey = g_session.m_currentHotkey;
      }
      return (this->*g_send)(bytes, data);
    }
  };

  struct WindowMgrHook : UIWindowMgr {
    bool ProcessKeyDownDetour(int key, int keyData, int pressed) {
      if (pressed == 0 && key != 0 && key == g_session.automaticSkillHotkey) {
        pressed = 1;
      }
      return (this->*g_processKeyDown)(key, keyData, pressed);
    }
  };
}

// Clears the repeating hotkey this plugin set from a CZ_USE_SKILL2, unless one of the game's automatic skills
// (options 2, 21, 23: AutomaticSkills::ActiveOption) is running, whose hotkey the game set itself.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  if (g_session.m_options.Get(2) == 0 && g_session.m_options.Get(21) == 0 && g_session.m_options.Get(23) == 0) {
    g_session.automaticSkillHotkey = 0;
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  return ro::Hook(host, &CConnection::Send, &ConnectionHook::SendDetour, g_send, kName) &&
         ro::Hook(host, &UIWindowMgr::ProcessKeyDown, &WindowMgrHook::ProcessKeyDownDetour, g_processKeyDown, kName);
}
