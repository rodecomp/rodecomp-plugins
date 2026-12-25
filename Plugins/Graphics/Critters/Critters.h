// Critters: the game side (Critters.cpp: the creatures moved on and turned to the screen once a frame, the pollen's
// numbers) and the render side (CrittersEffect.cpp: the sprites and the pollen drawn through RenderLayer).
#ifndef RAGEXE_PLUGIN_CRITTERS_CRITTERS_H
#define RAGEXE_PLUGIN_CRITTERS_CRITTERS_H

#include "RenderLayerApi.h"

#include "Life.h"

#include <vector>

struct RoHostApi;

namespace critters {
  constexpr const char* kName = "Critters";
  extern const RoHostApi* g_host;

  struct Settings {
    Switches on;
    bool pollen;
    int pollenAmount;  // 0..200 %
  };
  extern Settings g_settings;

  // A sprite turned to the screen, in the game's pixels (the render side scales them to the target).
  struct Drawn {
    float x, y, size, depth;      // its middle, its size (at least a pixel) and its view depth
    float kind, p1, p2, alpha;
    float angle, squash;          // its heading on the screen (radians); how flat a circle on the ground looks
    float waterX, waterY, waterDepth, water;  // a dragonfly's point on the water under it (water 1: known)
    // A butterfly's body in the view (unit vectors, view space: x right, y down, z away): forward, right and up (its
    // bank turned in); its hindwings' lag (radians).
    float forward[3], right[3], up[3], lag;
  };

  struct Pollen {
    float amount;        // 0..2 (0: none)
    float shift[2];      // the camera's place along the view's across and down, game pixels
    float drift, blow;   // the shared wind: how far it carried the motes so far, how fast now (game pixels)
  };

  // One frame's inputs, as the render callbacks read them.
  struct CrittersFrame {
    bool valid = false;
    int gameWidth = 0;
    float nearZ = 0, farScale = 0;  // depth d -> view z: nearZ / (1 - d / farScale)
    float time = 0;                 // seconds within the hour
    float light = 1;                // the creatures' light (darker at night)
    float night = 0;                // the sky's night, 0-1
    float sun[3] = {0, -1, 0};      // towards the sun (or the moon), view space
    bool seaLight = false;          // under the sea: light from above over the whole picture
    std::vector<Drawn> sprites;
    Pollen pollen{};
  };

  bool InstallCritters(const RoHostApi* host);
  // RoPlugin_Shutdown, after RenderLayer_RemoveAll: everything the creatures gathered is dropped.
  void UninstallCritters();

  void DrawCritters(const RenderLayerFrame& frame, const CrittersFrame& in);
  void PrepareCrittersEffect();
  void ReleaseCrittersEffect(reshade::api::device* device);
}

#endif
