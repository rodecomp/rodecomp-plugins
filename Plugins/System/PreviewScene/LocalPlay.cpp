// The game's replay checks (g_replayAnimationScaling) that stop a player's own input:
// - UIWindowMgr::ProcessShortcutKey refuses every hotkey but the recorded windows', and CGameMode::SendMsg ignores
//   MM_USING_SKILL. Hooked: skill slots, flag hotkeys and the chat hotkey (Enter: opens the input line, then submits
//   it) run as in play. Others stay refused: some save files or start web requests, which do not go through
//   CConnection.
// - UIWindowMgr::ProcessEnterKey does nothing. Hooked: with the chat hotkey turned off in the game's settings, it is
//   what submits the line.
// CConnection::Send (hooked) shows the request the game built, which is dropped as before, and answers it locally.
#include "LocalPlay.h"
#include "ChatDemo.h"
#include "InterfaceDemo.h"
#include "RoPlugin.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/GameModeEnums.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Replay/Replay.h"
#include "Client/Session/Session.h"
#include "Contents/Hotkeys/InterfaceHotkey.h"
#include "Contents/Skills/SkillId.h"
#include "Contents/Skills/SkillInfo.h"
#include "Network/Connection/Connection.h"
#include "Network/Packets/PacketId.h"
#include "Network/Packets/UseSkillPacket.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <cstring>
#include <iterator>
#include <windows.h>

namespace {
  constexpr const char* kOwner = "PreviewScene";
  constexpr unsigned kCastDelay = 500;  // ms between two casts, which the server enforces in play

  bool learned;
  ULONGLONG nextCast;

  bool (UIWindowMgr::*processShortcutKey)(int);
  bool (UIWindowMgr::*processEnterKey)();
  bool (CConnection::*sendPacket)(int, const void*);

  struct Keys : UIWindowMgr {
    bool Shortcut(int action) {
      const int hotkey = g_replayAnimationScaling && action == 4 ? this->GetHotkeyBehavior() : -1;
      if (hotkey >= HK_FLAG_1 + 200 && hotkey <= HK_FLAG_10 + 200) {
        const preview::Playing playing;
        const preview::FlagService flags;
        return (this->*processShortcutKey)(action);
      }
      if (hotkey == HK_CHATMODE_ONOFF + 100 && preview::BeginTyping()) {
        const preview::Playing playing;
        const bool handled = (this->*processShortcutKey)(action);
        preview::EndTyping();
        return handled;
      }
      if (hotkey >= 0 && hotkey < static_cast<int>(std::size(g_session.m_shortcutSlots)) && g_session.m_shortcutSlots[hotkey].enabled) {
        const preview::Playing playing;
        return (this->*processShortcutKey)(action);
      }
      return (this->*processShortcutKey)(action);
    }

    bool Enter() {
      // With no input line open, the game presses the default button of every window instead: not in a preview.
      if (!g_replayAnimationScaling || !this->inputSuggestionsEnabled || !preview::BeginTyping()) return (this->*processEnterKey)();
      const preview::Playing playing;
      const bool handled = (this->*processEnterKey)();
      preview::EndTyping();
      return handled;
    }
  };

  struct Server : CConnection {
    bool Answer(int bytes, const void* data) {
      // Read first: Send may scramble the packet's type in place.
      PACKET_CZ_USE_SKILL2 skill{};
      if (bytes == sizeof(skill)) std::memcpy(&skill, data, sizeof(skill));
      preview::AnswerChat(bytes, data);
      const bool sent = (this->*sendPacket)(bytes, data);
      auto* game = skill.packetType == ID_CZ_USE_SKILL2 && g_replayAnimationScaling == 0 ? g_modeMgr.GetGameMode() : nullptr;
      const ULONGLONG now = GetTickCount64();
      if (game && now >= nextCast) {
        nextCast = now + kCastDelay;
        game->ReceiveSkillUse(skill.skillId, skill.level, g_session.m_aid, skill.targetId, true);
      }
      return sent;
    }
  };

  void SetFirstSlot(const NormalItemSlot& slot) {
    g_session.m_shortcutSlots[0] = slot;
    g_session.m_normalItemSlots[0] = slot;
  }
}

namespace preview {
  Playing::Playing() : m_replaying(g_replayAnimationScaling) { g_replayAnimationScaling = 0; }
  Playing::~Playing() { g_replayAnimationScaling = m_replaying; }

  void LearnSkill() {
    if (!learned) {
      CSkillInfo skill;
      skill.id = SM_MAGNUM;
      skill.type = SKILLTYPE_TOME;
      skill.level = skill.maxLevel = 10;
      skill.spCost = skill.upgradable = skill.range = skill.treePosition = skill.canPlanLevel = 0;
      skill.name = "SM_MAGNUM";
      g_session.m_skillBundle.Add(skill);
      SetFirstSlot({1, SM_MAGNUM, 10});
      learned = true;
    }
    if (auto* bar = g_windowMgr.EnsureWindow(WID_SHORTCUTWND)) bar->SendMsg(nullptr, UM_REFRESHITEM, 0, 0, 0, 0);
  }

  void StartLocalPlay() {
    nextCast = 0;
    if (!learned) return;
    learned = false;
    g_session.m_skillBundle.Remove(SM_MAGNUM);
    SetFirstSlot({});
    g_session.automaticSkillHotkey = 0;
  }

  bool InstallLocalPlay(const RoHostApi* host) {
    return ro::Hook(host, &UIWindowMgr::ProcessShortcutKey, &Keys::Shortcut, processShortcutKey, kOwner) &&
           ro::Hook(host, &UIWindowMgr::ProcessEnterKey, &Keys::Enter, processEnterKey, kOwner) &&
           ro::Hook(host, &CConnection::Send, &Server::Answer, sendPacket, kOwner);
  }
}
