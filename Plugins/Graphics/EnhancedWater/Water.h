// The map's water: continuous waves on every renderer, and on DirectX 9 and 12 a water pass (WaterEffect.h, through
// RenderLayer) that draws the game's water quads with depth, refraction, reflections and shore foam, keeping the
// game's water texture. Characters wading through it leave wakes and boats float on its waves (Wake.h).
// Setting: water (0 keeps the game's water).
#ifndef RAGEXE_PLUGIN_ENHANCEDWATER_WATER_H
#define RAGEXE_PLUGIN_ENHANCEDWATER_WATER_H

struct RoHostApi;
class CRenderer;
struct RenderCommand;

namespace enhanced {
  constexpr const char* kName = "EnhancedWater";
  extern const RoHostApi* g_host;
  extern float g_water;
  // Percentages of each part of the effect, 100 its full designed strength; the defaults are plugin.toml's.
  // g_saved is the last saved set.
  struct WaterPreview {
    int foam = 37, ripples = 45, refraction = 69, reflections = 146, caustics = 100, glints = 42, wakes = 143,
        floating = 65, swaying = 100;
  };
  extern WaterPreview g_preview, g_saved;

  // Hooks GroundGeometry::UpdateWater and DrawWaterCell (the waves and the quads) and registers with RenderLayer to
  // publish and draw each frame's quads.
  bool InstallWater(const RoHostApi* host);
  // RoPlugin_Shutdown: the current map's spatial nodes get back the bounds the game gave them.
  void UninstallWater();
  // Called by the shared CRenderer::Submit hook, before the original, for world draws.
  void OnWaterSubmit(CRenderer& renderer, RenderCommand* command, int flags);
}

#endif
