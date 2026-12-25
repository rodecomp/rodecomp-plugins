// The water pass, on every renderer RenderLayer runs on (DirectX 9 and 12): each quad of the game's water surface is
// drawn by a pixel shader instead of as a flat translucent texture. Per pixel:
//   - vertical depth controls the soft shore edge, light absorption and the map's shallow to offshore gradient;
//   - swells and fine ripples change the surface lighting without moving the shoreline geometry;
//   - ripples refract the bed, lit by caustics in calm shallows;
//   - broken waves carry foam up and down the beach.
// One ReShade FX source; RenderLayer compiles it for the device and draws it. Independent of the game: it takes plain
// vertices and numbers.
#ifndef RAGEXE_PLUGIN_ENHANCEDWATER_WATEREFFECT_H
#define RAGEXE_PLUGIN_ENHANCEDWATER_WATEREFFECT_H

#include "RenderLayerApi.h"
#include "Wake.h"

namespace enhanced {
  // A point of the water surface at rest: where it is in the world, with the game's colours and texture coordinates
  // there. The vertex shader projects it as CRenderer::Project does.
  struct WaterVertex {
    float worldX, worldY, worldZ;
    float shore;  // smoothed signed distance to the beach, in ground cells
    unsigned long diffuse, specular;  // specular's alpha: the game's fog factor (255: no fog)
    float u, v;
  };


  struct WaterFrame {
    float eye[3];            // the camera, world
    float view[12];          // CRenderer::Project's matrix (its view z row is used)
    float viewport[4];       // its scale x, y and centre x, y
    float right[3], down[3]; // change of world ray per projected pixel at unit view depth
    float sunShift[2];       // horizontal travel of transmitted sunlight per unit depth
    float towardsLight[3];   // unit, world
    float numerator;         // view depth = numerator / rhw (CRenderer::Project)
    float depthDecode[2];    // a depth buffer value z to a view depth: [0] / (1 - z / [1])
    float seconds;
    float strength;          // 0..1: waves, reflections, foam and caustics
    float tile;              // world units one repeat of the water texture covers
    float sky[3], sun[3];    // what the surface reflects
    float shallow[3], offshore[3];
    float tint, caustics, glints;  // weighted by place, weather and Water
    float foamScale, rippleScale, bendScale, reflectionScale, highlightScale;
    float wakeScale, floatScale, swayScale;  // the panel's wakes, boats and sea plants amounts, eased (0..2)
    const WakeImage* wake;        // this frame's wakes, held by the published frame
    // Pixels the pass may read from its copy of the picture: every water quad on screen, widened by the largest
    // refraction offset and the bilinear footprint. Empty (left >= right) when no quad is in front of the camera;
    // `whole` when one crosses the near plane and no bound holds.
    int readLeft, readTop, readRight, readBottom;
    bool readWhole;
    float fogColor[3];
    bool fog;
  };

  // Draws one game water quad (four vertices, a triangle strip) from a RenderLayer draw callback, in
  // place of the game's draw. `frame` holds the published water inputs; the picture is copied when each run starts (!draw.continued).
  // False when the device cannot do it (nothing was recorded: the game draws its own water).
  bool DrawWaterQuad(const RenderLayerDraw& draw, const WaterFrame& frame, const WaterVertex* quad);
  // The pass cannot run on the current device (its shader or copy failed); logged once.
  bool WaterEffectFailed();
  // Destroys what the pass created on `device`.
  void ReleaseWaterEffect(reshade::api::device* device);
  // Has RenderLayer compile the pass's shaders ahead of its first draw (plugin start).
  void PrepareWaterEffect();
}

#endif
