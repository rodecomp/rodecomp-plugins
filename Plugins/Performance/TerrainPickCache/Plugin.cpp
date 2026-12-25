// TerrainPickCache: CGameMode::PickScreenTerrain finds the map cell under the mouse by casting a ray (CRenderer::Ray from
// the mouse position, the camera's eye and inverse matrix) through the spatial tree (WorldRayQuery::Collect) and testing
// both triangles of every terrain cell in each node it crosses (C3dAttr::RayDistance). CGameMode::ProcessInput calls it
// on every frame to choose the cursor, and ProcessGroundClick a second time in the same frame: two full ray casts per
// frame for a mouse and a camera that usually haven't moved.
// - CGameMode::PickScreenTerrain: the result depends only on the ray (six floats), the terrain (CWorld::terrain: cell
//   heights, read only after loading) and the tree's nodes (their bounds and terrain cell ranges, set when the map is
//   loaded: CWorld::InitWorld). The detour computes the same ray with the exe's CRenderer::Ray and returns the cell and
//   result the original returned for that exact ray, terrain and world, and calls the original otherwise. A new map
//   (CWorld::InitWorld) forgets the result.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Client/Input/Mouse.h"
#include "Client/Mode/CGameMode.h"
#include "Contents/Camera/Camera.h"
#include "Contents/World/World.h"
#include "Render/Renderer.h"

#include <cstring>

namespace {
  constexpr const char* kName = "TerrainPickCache";

  bool (CGameMode::*g_pick)(int&, int&);
  void (CWorld::*g_initWorld)();

  struct Pick {
    bool valid = false;
    std::uint32_t generation = 0;
    const CWorld* world = nullptr;
    const C3dAttr* terrain = nullptr;
    float ray[6] = {};
    int column = 0, row = 0;
    bool found = false;
  } g_last;

  struct GameModeHook : CGameMode {
    bool PickScreenTerrainDetour(int& column, int& row) {
      if (!OptimizeSwitch_Enabled()) return (this->*g_pick)(column, row);
      const auto generation = OptimizeSwitch_Generation();
      float ray[6];
      g_renderer->Ray(g_mouse.x, g_mouse.y, &this->camera->frame.eye.x, this->camera->frame.inverse.values, ray);
      const CWorld* world = this->scene;
      if (g_last.valid && g_last.generation == generation && g_last.world == world &&
          g_last.terrain == world->terrain && std::memcmp(g_last.ray, ray, sizeof(ray)) == 0) {
        // The original writes the cell only when it found one: unchanged otherwise.
        if (g_last.found) {
          column = g_last.column;
          row = g_last.row;
        }
        return g_last.found;
      }
      int pickedColumn = column, pickedRow = row;
      const bool found = (this->*g_pick)(pickedColumn, pickedRow);
      column = pickedColumn;
      row = pickedRow;
      g_last.valid = true;
      g_last.generation = generation;
      g_last.world = world;
      g_last.terrain = world->terrain;
      std::memcpy(g_last.ray, ray, sizeof(ray));
      g_last.found = found;
      g_last.column = pickedColumn;
      g_last.row = pickedRow;
      return found;
    }
  };

  struct WorldHook : CWorld {
    void InitWorldDetour() {
      g_last.valid = false;
      (this->*g_initWorld)();
      g_last.valid = false;
    }
  };
}

// Only the hooks remain; the remembered pick (its world pointer is only compared) is forgotten.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) { g_last = Pick{}; }

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_last = Pick{};
  return ro::Hook(host, &CGameMode::PickScreenTerrain, &GameModeHook::PickScreenTerrainDetour, g_pick, kName) &&
         ro::Hook(host, &CWorld::InitWorld, &WorldHook::InitWorldDetour, g_initWorld, kName);
}
