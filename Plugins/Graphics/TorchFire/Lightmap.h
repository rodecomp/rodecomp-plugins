// The map torches' warm light baked into the ground's lightmap when the map loads, so the ground's own lighting (and
// what reads it: the models' lighting, the lightmap overlay) includes it. The live flicker stays in the pass's light.
#ifndef RAGEXE_PLUGIN_TORCHFIRE_LIGHTMAP_H
#define RAGEXE_PLUGIN_TORCHFIRE_LIGHTMAP_H

struct RoHostApi;

namespace torchfire {
  // The share of the pass's light a torch keeps when the lightmap carries the rest.
  constexpr float kPoolShare = 0.6f;
  bool InstallLightmap(const RoHostApi* host);
  // The current map's lightmap carries its torches' light.
  bool TorchesBaked();
  // The world is left (GraphicsCore cleanup): the ground the bake changed is gone.
  void ForgetBake();
  // RoPlugin_Shutdown: the current map's ground gets back the lightmap colours the game built.
  void UnbakeTorches();
}

#endif
