// Chase and attack-request timers of the player's pending attack (WARP-style "chase / attack-request timer" patch).
// CPlayer::UpdatePendingAction holds all three tests inline:
// - ChaseDelay / ResumeChaseDelay: a new move toward an out-of-range target is sent once
//   timeGetTime() > tickOfMoveForAttack + (proceedType == PT_ATTACK_2 ? 1200 : 450).
// - AttackRequestDelay: an attack request is repeated once attackReqTime + 1200 < timeGetTime() (both the actor and
//   the trap / ground-unit target paths).
// The hook runs UpdatePendingAction with those ticks moved back by (game delay - configured delay), so the game's
// constants become the configured ones; a shifted tick is put back after the call unless the game stored a new one.
// Installed only when a delay differs from the game's.
#include "RoPlugin.h"

#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/Pc.h"

namespace {
  constexpr const char* kName = "AttackTimers";

  unsigned g_chaseShift, g_resumeChaseShift, g_attackShift;

  void (CPlayer::*g_updatePendingAction)();

  // Moves `tick` back by `shift` for the call; restores it unless the call stored a new one.
  template <class T>
  struct ShiftedTick {
    T& tick;
    T saved;
    T shifted;
    ShiftedTick(T& t, unsigned shift) : tick(t), saved(t), shifted(static_cast<T>(t - shift)) { tick = shifted; }
    ~ShiftedTick() {
      if (tick == shifted) {
        tick = saved;
      }
    }
  };

  struct PlayerHook : CPlayer {
    void UpdatePendingActionDetour() {
      const unsigned chase = this->proceedType == PT_ATTACK_2 ? g_resumeChaseShift : g_chaseShift;
      ShiftedTick<std::uint32_t> move(this->tickOfMoveForAttack, chase);
      ShiftedTick<int> attack(this->attackReqTime, g_attackShift);
      (this->*g_updatePendingAction)();
    }
  };
}

// The detour puts the shifted ticks back before returning, so only the hook (removed by the host) remains.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  const int chase = host->SettingInt(kName, "ChaseDelay");
  const int resumeChase = host->SettingInt(kName, "ResumeChaseDelay");
  const int attack = host->SettingInt(kName, "AttackRequestDelay");
  g_chaseShift = 450u - static_cast<unsigned>(chase);
  g_resumeChaseShift = 1200u - static_cast<unsigned>(resumeChase);
  g_attackShift = 1200u - static_cast<unsigned>(attack);
  if (!g_chaseShift && !g_resumeChaseShift && !g_attackShift) {
    host->Log("%s: all delays are the game's, nothing to do", kName);
    return true;
  }
  host->Log("%s: chase %d ms, resumed chase %d ms, attack request %d ms", kName, chase, resumeChase, attack);
  return ro::Hook(host, &CPlayer::UpdatePendingAction, &PlayerHook::UpdatePendingActionDetour, g_updatePendingAction, kName);
}
