// Shadows that characters and monsters cast from the lights near them (torches, spells), besides the sun's.
// A sprite is flat, so for each light it stands as an upright card turned to face that light, and its shadow is the
// sprite's own outline. Each world pixel in reach is traced to the light: where the ray crosses the card on an opaque
// texel the light is blocked. The light has a size, so the shadow is sharp at the feet and softer further away.
// Drawn at the opaque stage: sprites are not in the picture yet, so a card never shades its own sprite.
#ifndef RAGEXE_PLUGIN_REALTIMESHADOWS_LOCALSHADOWS_H
#define RAGEXE_PLUGIN_REALTIMESHADOWS_LOCALSHADOWS_H

#include "RenderLayerApi.h"
#include "ShadowEffect.h"

#include <vector>

namespace enhanced {
  // One corner of the part of the screen a card's shadow can fall on; the rest is the same for all six.
  struct LocalShadowVertex {
    float u, v;                      // screen, 0..1
    float light[3], radius;          // view space
    float foot[3], weight;           // the card's origin; how much of the light there is this one's
    float across[3], offsetU;        // the card's unit axes; texture = scale * (across, up) + offset
    float up[3], offsetV;
    float scale[4];
    float bounds[4];                 // the sprite's texture rectangle: min u, min v, max u, max v
  };

  struct LocalShadows {
    std::vector<LocalShadowVertex> vertices;
    std::vector<ShadowBatch> batches;
    float screen[4];  // 1 / width, 1 / height, width, height
    float ray[4];     // view x per pixel x, offset; view y per pixel y, offset (divided by the view depth)
    float decode[4];  // depth decode offset, scale; opacity
  };

  void DrawLocalShadows(const RenderLayerFrame& frame, const LocalShadows& shadows);
  void ReleaseLocalShadows(reshade::api::device* device);
  void PrepareLocalShadows();
}

#endif
