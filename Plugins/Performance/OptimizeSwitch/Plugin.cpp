// CSession::GetTalkType recognizes /optimize; CGameMode::ExecuteTalkType handles it locally and reports the state.
// Off also gives the game's own Sleep delays back (SleepDelays_SetActive), so the comparison is with the game as is.
// Restart-only: RenderLayer keeps its OptimizeSwitch_Enabled export without depending on it.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"
#include "SleepDelaysApi.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Session/Session.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "../../System/GameControl/GameControlApi.h"

#include <atomic>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <string_view>

namespace {
  constexpr const char* kName = "OptimizeSwitch";
  constexpr char kCommand[] = "/optimize";
  constexpr char kWhitespace[] = " \t";

  // Private talk types, outside the game's TALKTYPE range. Only execution changes the switch:
  // GetTalkType is also called for service-option lookups.
  enum : int { kToggle = 0x4F500000, kOn, kOff, kUsage };

  std::atomic<bool> g_enabled{true};
  std::atomic<std::uint32_t> g_generation{0};

  int (CSession::*g_getTalkType)(const char*, int*, std::string*);
  void (CGameMode::*g_executeTalkType)(int, std::string*);

  void SetEnabled(bool enabled) {
    if (enabled != g_enabled.load(std::memory_order_relaxed)) {
      g_enabled.store(enabled, std::memory_order_relaxed);
      g_generation.fetch_add(1, std::memory_order_relaxed);
      SleepDelays_SetActive(enabled);
    }
  }

  void PushLine(const char* line) {
    g_windowMgr.SendNotice(UIM_PUSHINTOCHATHISTORY, reinterpret_cast<std::intptr_t>(line), 0xFFFF, 0, 0, 0);
  }

  struct SessionHook : CSession {
    int GetTalkTypeDetour(const char* text, int* talkType, std::string* parts) {
      if (text && text[0] == '/' && _strnicmp(text, kCommand, sizeof(kCommand) - 1) == 0) {
        std::string_view tail(text + sizeof(kCommand) - 1);
        if (tail.empty() || tail.find_first_of(kWhitespace) == 0) {
          const auto start = tail.find_first_not_of(kWhitespace);
          if (start == std::string_view::npos) {
            *talkType = kToggle;
          } else {
            const std::string_view argument = tail.substr(start, tail.find_last_not_of(kWhitespace) - start + 1);
            if (argument.size() == 2 && _strnicmp(argument.data(), "on", 2) == 0) {
              *talkType = kOn;
            } else if (argument.size() == 3 && _strnicmp(argument.data(), "off", 3) == 0) {
              *talkType = kOff;
            } else {
              *talkType = kUsage;
            }
          }
          return -1;  // A local command: do not copy this line into chatInputText.
        }
      }
      return (this->*g_getTalkType)(text, talkType, parts);
    }
  };

  struct GameModeHook : CGameMode {
    void ExecuteTalkTypeDetour(int talkType, std::string* parts) {
      if (talkType == kUsage) {
        PushLine("Usage: /optimize [on|off]");
        return;
      }
      if (talkType == kToggle || talkType == kOn || talkType == kOff) {
        const bool enabled = talkType == kToggle ? !g_enabled.load(std::memory_order_relaxed) : talkType == kOn;
        SetEnabled(enabled);
        PushLine(enabled ? "Optimizations: ON" : "Optimizations: OFF");
        return;
      }
      (this->*g_executeTalkType)(talkType, parts);
    }
  };

  const gamecontrol::PanelControl controls[] = {
    {L"Optimizations", gamecontrol::ControlKind::Toggle, nullptr, 0, 1,
     [](CGameMode&) { return int(g_enabled.load(std::memory_order_relaxed)); },
     [](CGameMode&, int v) { SetEnabled(v != 0); }},
  };
  const gamecontrol::ExtensionPanel panel = {
    L"Optimize", L"Same as /optimize: compare the frame rate with the game as is.", controls,
    unsigned(std::size(controls)), [](CGameMode&, wchar_t* text, unsigned size) {
      swprintf_s(text, size, L"Optimizations %ls",
                 g_enabled.load(std::memory_order_relaxed) ? L"ON" : L"OFF (game's own frame sleep back)");
    }};
}

RO_PLUGIN_EXPORT const gamecontrol::ExtensionPanel* GameControl_GetPanelV1() { return &panel; }

bool OptimizeSwitch_Enabled() { return g_enabled.load(std::memory_order_relaxed); }
std::uint32_t OptimizeSwitch_Generation() { return g_generation.load(std::memory_order_relaxed); }

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  return ro::Hook(host, &CGameMode::ExecuteTalkType, &GameModeHook::ExecuteTalkTypeDetour, g_executeTalkType, kName) &&
         ro::Hook(host, &CSession::GetTalkType, &SessionHook::GetTalkTypeDetour, g_getTalkType, kName);
}
