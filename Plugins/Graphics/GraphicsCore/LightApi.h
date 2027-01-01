#pragma once

namespace enhanced {
  // (1.13.0) A light near the ground that an effect draws this frame: a torch, a spell.
  struct LocalLight {
    float x, y, z;   // world, y down
    float radius;    // how far it reaches, world units
    float strength;  // 0..1, its fade
  };

  extern "C" {
    // While the world renders (GraphicsCore_InWorldRender). Lights within a few units of each other are one.
    GRAPHICSCORE_API void GraphicsCore_AddLocalLight(const LocalLight& light);
    // From ShadowCallbacks::finish: the lights of the world being finished, those of a replayed world included.
    GRAPHICSCORE_API unsigned GraphicsCore_LocalLights(const LocalLight** lights);
  }
}
