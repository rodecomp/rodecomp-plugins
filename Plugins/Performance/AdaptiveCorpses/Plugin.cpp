// SpawnCorpse counts successful creations after the death animation. CCorpse::OnProcess
// keeps the game's pose and fade but returns false sooner in a burst, so the world
// removes the body normally. CWorld::Clear resets the window between maps.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"
#include "Client/Mode/CGameMode.h"
#include "Contents/Actors/EffectActors.h"
#include "Contents/World/World.h"
#include "CorpseFade.h"
#include <windows.h>
#include <timeapi.h>

namespace {
  constexpr const char* kName = "AdaptiveCorpses";
  decltype(&CGameMode::SpawnCorpse) spawn;
  decltype(&CCorpse::OnProcess) process;
  decltype(&CWorld::Clear) clear;
  CorpseFade fade;
  unsigned generation;

  struct Mode : CGameMode {
    CCorpse* SpawnDetour(float x, float y, float z, const char* action, const char* sprite, int animation, int motion,
                         float angle) {
      auto* corpse = (this->*spawn)(x, y, z, action, sprite, animation, motion, angle);
      if (corpse && OptimizeSwitch_Enabled()) {
        const auto current = OptimizeSwitch_Generation();
        if (generation != current) {
          fade = {};
          generation = current;
        }
        fade.Spawn(corpse->render.motionStartTime);
      }
      return corpse;
    }
  };

  struct Corpse : CCorpse {
    bool ProcessDetour() {
      if (!(this->*process)()) return false;
      if (!fade.active || !OptimizeSwitch_Enabled() || generation != OptimizeSwitch_Generation()) return true;
      const auto now = timeGetTime();
      auto& alpha = render.colorChannels.alpha;
      if (!alpha) return true;  // Preserve the game's final transparent tick outside a burst.
      alpha = static_cast<unsigned char>(fade.Alpha(now, render.motionStartTime, alpha));
      return alpha != 0;
    }
  };

  struct World : CWorld {
    void ClearDetour() {
      fade = {};
      (this->*clear)();
    }
  };
}

// Only the hooks remain: the game recomputes each corpse's alpha itself. The burst history is forgotten.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  fade = {};
  generation = 0;
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  fade = {};
  generation = 0;
  return ro::Hook(host, &CGameMode::SpawnCorpse, &Mode::SpawnDetour, spawn, kName) &&
         ro::HookVirtual<&CCorpse::OnProcess>(host, &Corpse::ProcessDetour, process, kName) &&
         ro::Hook(host, &CWorld::Clear, &World::ClearDetour, clear, kName);
}
