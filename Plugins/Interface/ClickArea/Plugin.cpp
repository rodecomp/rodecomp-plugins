// CGameActor/CItem/CSkill::SetRenderInfo widen a pick rectangle smaller than a function-local minimum (UiScaleX * 40
// or 34) before CActorPickNode::AddPickInfo. Each SetRenderInfo is hooked to remember its raw bounds and minimum; the
// AddPickInfo inside it rebuilds the horizontal and vertical extent from the raw bounds, widened to minimum >> Shift.
// (WARP patches the stores of those statics; they are not exported, so the rectangle is redone instead.)
#include "RoPlugin.h"

#include "Contents/Actors/ActorPickNode.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/Item.h"
#include "Contents/Actors/Skill.h"
#include "Render/Renderer.h"
#include "../../System/GameControl/GameControlApi.h"

#include <cstdio>
#include <iterator>

namespace {
  constexpr const char* kName = "ClickArea";

  int g_shift;
  int g_startShift;
  struct Pending {
    bool active;
    float left, top, right, bottom;
    float factor;
  } g_pending;

  void (CGameActor::*g_actorInfo)(const float*, float, float);
  void (CItem::*g_itemInfo)(const float*, float, float);
  void (CSkill::*g_skillInfo)(const float*, float, float);
  void (CActorPickNode::*g_addPickInfo)(ActorPickInfo*);

  struct Scope {
    Scope(const float* bounds, float factor) {
      g_pending = {true, bounds[0] < bounds[2] ? bounds[0] : bounds[2], bounds[1], bounds[0] > bounds[2] ? bounds[0] : bounds[2], bounds[3], factor};
    }
    ~Scope() { g_pending.active = false; }
  };

  void Fit(float& low, float& high, float rawLow, float rawHigh, int minimum) {
    low = rawLow;
    high = rawHigh;
    const int size = static_cast<int>(high - low);
    if (size < minimum) {
      const float grow = static_cast<float>((minimum - size) / 2);
      low -= grow;
      high += grow;
    }
  }

  struct PickNodeHook : CActorPickNode {
    void AddPickInfoDetour(ActorPickInfo* info) {
      if (g_pending.active) {
        g_pending.active = false;
        const int minimum = static_cast<int>(g_renderer->UiScaleX() * g_pending.factor) >> g_shift;
        Fit(info->corners[0].x, info->corners[1].x, g_pending.left, g_pending.right, minimum);
        Fit(info->corners[0].y, info->corners[1].y, g_pending.top, g_pending.bottom, minimum);
      }
      (this->*g_addPickInfo)(info);
    }
  };

  struct ActorHook : CGameActor {
    void Detour(const float* bounds, float x, float y) { Scope scope(bounds, 40.0f); (this->*g_actorInfo)(bounds, x, y); }
  };
  struct ItemHook : CItem {
    void Detour(const float* bounds, float x, float y) { Scope scope(bounds, 34.0f); (this->*g_itemInfo)(bounds, x, y); }
  };
  struct SkillHook : CSkill {
    void Detour(const float* bounds, float x, float y) { Scope scope(bounds, 34.0f); (this->*g_skillInfo)(bounds, x, y); }
  };

  const wchar_t* const kShifts[] = {L"Game size", L"Half", L"Quarter", L"Eighth", L"Sixteenth"};
  const gamecontrol::PanelControl controls[] = {
    {L"Minimum click size", gamecontrol::ControlKind::Choice, kShifts, 0, 4, [](CGameMode&) { return g_shift; },
     [](CGameMode&, int v) { g_shift = v; }},
  };
  const gamecontrol::ExtensionPanel panel = {L"Click area", L"Minimum pick rectangle of actors, items and skills.", controls,
                                             unsigned(std::size(controls)), [](CGameMode&, wchar_t* text, unsigned size) {
                                               swprintf_s(text, size, L"Actors %d px, items and skills %d px (startup: %ls)",
                                                          static_cast<int>(g_renderer->UiScaleX() * 40.0f) >> g_shift,
                                                          static_cast<int>(g_renderer->UiScaleX() * 34.0f) >> g_shift,
                                                          kShifts[g_startShift]);
                                             }};
}

RO_PLUGIN_EXPORT const gamecontrol::ExtensionPanel* GameControl_GetPanelV1() { return g_startShift ? &panel : nullptr; }

// Only the hooks remain, which the host removes; the startup value is cleared so a later load without a shrink shows
// no panel.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  g_startShift = 0;
  g_pending.active = false;
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_shift = static_cast<int>(host->SettingInt(kName, "Shift"));
  if (g_shift == 0) {
    return true;
  }
  g_startShift = g_shift;
  return ro::Hook(host, &CActorPickNode::AddPickInfo, &PickNodeHook::AddPickInfoDetour, g_addPickInfo, kName) &&
         ro::HookVirtual<&CGameActor::SetRenderInfo>(host, &ActorHook::Detour, g_actorInfo, kName) &&
         ro::HookVirtual<&CItem::SetRenderInfo>(host, &ItemHook::Detour, g_itemInfo, kName) &&
         ro::HookVirtual<&CSkill::SetRenderInfo>(host, &SkillHook::Detour, g_skillInfo, kName);
}
