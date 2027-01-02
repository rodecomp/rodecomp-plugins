// Wakes and floating models.
// - Wakes: the water around the player is simulated as a height field, one sample every kWakeCell world units over
//   kWakeSize samples a side, recentred as the player moves. iWave (Tessendorf 2004, "Interactive Water Surfaces"):
//   the surface's vertical derivative is a convolution of its height with a fixed kernel, so every wavelength runs at
//   its own deep-water speed (w^2 = g k): a ring spreads as a train of ripples, short ones ahead, and a moving source
//   leaves a V of them behind it. Characters standing in water push it down where they walk, throw a ring when they
//   wade in and make faint rings while they stand; floating models make rings as they bob. Where a character walks
//   the water is churned white. The water pass reads the slopes, height and churn (WaterEffect.h). Only while
//   something moves: once the water is still again nothing is simulated or uploaded.
// - Floating models: C3dActorV1/V2::Draw (hooked) moves a map model that floats, its hull reaching into water deeper
//   than itself without touching the bed (boats, not bridges), with the long waves under it (WaterEffect.cpp's
//   WindSea): it rises and sinks with their mean height over the hull and tilts with their slope. Sea plants (corals,
//   seaweed: map models named so) standing in water bend to and fro with the same waves. The model's own matrices,
//   bounds and shadows are unchanged; only its drawing moves.
#ifndef RAGEXE_PLUGIN_ENHANCEDWATER_WAKE_H
#define RAGEXE_PLUGIN_ENHANCEDWATER_WAKE_H

#include <vector>

struct RoHostApi;

namespace enhanced {
  constexpr int kWakeSize = 128;
  constexpr float kWakeCell = 1.5f;

  // One published copy of the wakes: kWakeSize^2 RGBA texels, rows along z. Red and green: the surface's slope along
  // x and z (128 + 508 slope, up positive); blue: churned water (0..1); alpha unused.
  struct WakeImage {
    std::vector<unsigned char> texels;
    float origin[2] = {};  // world x, z of the grid's first corner
    unsigned revision = 0; // 0: none yet
    bool active = false;   // false: still water, nothing to draw
  };

  // Game thread, once per frame with water: advances the wakes to now and copies them into `slot` when newer.
  // wakes, floating (boats) and swaying (sea plants): 0..2, the panel's amounts (0 stops each).
  void PublishWakes(WakeImage& slot, float wakes, float floating, float swaying);
  // Hooks C3dActorV1/V2::Draw for floating models.
  bool InstallWakes(const RoHostApi* host);
}

#endif
