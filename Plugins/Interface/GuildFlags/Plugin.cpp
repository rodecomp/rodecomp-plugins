// The launcher preloads model\3dmob\guildflag90_1.gr2 with GrannyAnimationLibrary::Load(name, 1, 0); WARP changes the
// PUSH 5 of the original client's call to 1. That load is hooked to pass job 1 for that model on any other value.
// Loaded into a running game, it moves the preloaded animation from job 5's slot to job 1's, where this load would have
// put it; unloading puts both slots back.
#include "RoPlugin.h"

#include "Client/Application/ApplicationWindow.h"
#include "Resource/Models/GrannyModelResource.h"

#include <cstring>

namespace {
  constexpr const char* kName = "GuildFlags";

  constexpr int kFlagJob = 1;
  constexpr int kGameJob = 5;  // the launcher's

  bool (GrannyAnimationLibrary::*g_load)(const char*, int, int);
  bool g_moved;
  granny_animation* g_flagSlot;  // what the two slots hold without the plugin
  granny_animation* g_gameSlot;

  struct LibraryHook : GrannyAnimationLibrary {
    bool LoadDetour(const char* name, int job, int action) {
      if (name != nullptr && _stricmp(name, "model\\3dmob\\guildflag90_1.gr2") == 0) {
        const bool loaded = (this->*g_load)(name, kFlagJob, action);
        if (loaded && job == kGameJob && action == 0) {
          g_moved = true;
          g_gameSlot = this->animations[kFlagJob][0];
        }
        return loaded;
      }
      return (this->*g_load)(name, job, action);
    }
  };
}

RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  if (g_moved) {
    g_grannyAnimationLibrary.animations[kFlagJob][0] = g_flagSlot;
    g_grannyAnimationLibrary.animations[kGameJob][0] = g_gameSlot;
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (!ro::Hook(host, &GrannyAnimationLibrary::Load, &LibraryHook::LoadDetour, g_load, kName)) {
    return false;
  }
  if (hWnd) {  // the game is running: its launcher has loaded the flag
    auto& animations = g_grannyAnimationLibrary.animations;
    g_flagSlot = animations[kFlagJob][0];
    g_gameSlot = animations[kGameJob][0];
    animations[kFlagJob][0] = g_gameSlot;
    animations[kGameJob][0] = nullptr;
    g_moved = true;
  }
  return true;
}
