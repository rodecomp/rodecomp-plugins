// Roulette window tweaks (NEMO ChangeRouletteSpeed, ChangeRoulette{Gold,Silver,Bronze}Limit, AllowCloseRoulletteByEsc).
// - SpinDelay: RouletteMgr::StartSpin sets m_interval (35 ms, the delay between wheel frames, which then grows by a
//   third every cycle); after it, m_interval is the setting.
// - Gold/Silver/BronzeCost: UIRoulletteWnd::UpdateButtons (the Start button) and CoinType (which coin a spin uses)
//   test m_goldPoint >= 10, m_silverPoint >= 10 and m_bronzePoint > 0 (1). While they run, each count is scaled so
//   those tests mean ">= the configured cost" and is put back afterwards. The server decides what a spin costs: set
//   the same costs there.
// - CloseOnEsc: UIWindowMgr::ProcessHotkeyAction(VK_ESCAPE) closes the roulette window when it is open, before the
//   game's Esc handling, which leaves it open.
#include "RoPlugin.h"

#include "Contents/Events/RouletteMgr.h"
#include "UI/Events/UIRoulletteWnd.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <windows.h>

namespace {
  constexpr const char* kName = "Roulette";
  constexpr int kGameGold = 10;
  constexpr int kGameSilver = 10;
  constexpr int kGameBronze = 1;

  int g_spinDelay;
  int g_gold = kGameGold;
  int g_silver = kGameSilver;
  int g_bronze = kGameBronze;

  // A coin count as the game's test sees it: `count >= cost` becomes `scaled >= gameCost`.
  int Scaled(int count, int cost, int gameCost) {
    return count >= cost ? gameCost : 0;
  }

  // Scales the three counts for the duration of a call; the original counts come back afterwards.
  struct ScaledCoins {
    int gold;
    int silver;
    int bronze;
    ScaledCoins() : gold(g_rouletteMgr->m_goldPoint), silver(g_rouletteMgr->m_silverPoint), bronze(g_rouletteMgr->m_bronzePoint) {
      g_rouletteMgr->m_goldPoint = Scaled(gold, g_gold, kGameGold);
      g_rouletteMgr->m_silverPoint = Scaled(silver, g_silver, kGameSilver);
      g_rouletteMgr->m_bronzePoint = Scaled(bronze, g_bronze, kGameBronze);
    }
    ~ScaledCoins() {
      g_rouletteMgr->m_goldPoint = gold;
      g_rouletteMgr->m_silverPoint = silver;
      g_rouletteMgr->m_bronzePoint = bronze;
    }
  };

  void (RouletteMgr::*g_startSpin)(int, int, int, int);
  void (UIRoulletteWnd::*g_updateButtons)();
  int (UIRoulletteWnd::*g_coinType)() const;
  bool (UIWindowMgr::*g_processHotkeyAction)(int, int);

  struct RouletteHook : RouletteMgr {
    void StartSpinDetour(int x, int y, int originX, int originY) {
      (this->*g_startSpin)(x, y, originX, originY);
      this->m_interval = static_cast<unsigned long>(g_spinDelay);
    }
  };

  struct WindowHook : UIRoulletteWnd {
    void UpdateButtonsDetour() {
      ScaledCoins scaled;
      (this->*g_updateButtons)();
    }
    int CoinTypeDetour() const {
      ScaledCoins scaled;
      return (this->*g_coinType)();
    }
  };

  struct WindowMgrHook : UIWindowMgr {
    bool ProcessHotkeyActionDetour(int action, int pressed) {
      if (action == VK_ESCAPE && pressed && this->roulletteWnd != nullptr && this->CloseWindow(WID_ROULLETTEWND)) {
        return false;
      }
      return (this->*g_processHotkeyAction)(action, pressed);
    }
  };
}

// Only the hooks remain, which the host removes; the coin counts are put back by each call and StartSpin sets m_interval anew.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_spinDelay = static_cast<int>(host->SettingInt(kName, "SpinDelay"));
  g_gold = static_cast<int>(host->SettingInt(kName, "GoldCost"));
  g_silver = static_cast<int>(host->SettingInt(kName, "SilverCost"));
  g_bronze = static_cast<int>(host->SettingInt(kName, "BronzeCost"));
  const bool esc = host->SettingBool(kName, "CloseOnEsc");
  const bool speed = g_spinDelay != 35;
  const bool costs = g_gold != kGameGold || g_silver != kGameSilver || g_bronze != kGameBronze;
  if (!speed && !costs && !esc) {
    host->Log("%s: every setting is the game's, nothing to do", kName);
    return true;
  }
  return (!speed || ro::Hook(host, &RouletteMgr::StartSpin, &RouletteHook::StartSpinDetour, g_startSpin, kName)) &&
         (!costs || (ro::Hook(host, &UIRoulletteWnd::UpdateButtons, &WindowHook::UpdateButtonsDetour, g_updateButtons, kName) &&
                     ro::Hook(host, &UIRoulletteWnd::CoinType, &WindowHook::CoinTypeDetour, g_coinType, kName))) &&
         (!esc || ro::Hook(host, &UIWindowMgr::ProcessHotkeyAction, &WindowMgrHook::ProcessHotkeyActionDetour, g_processHotkeyAction, kName));
}
