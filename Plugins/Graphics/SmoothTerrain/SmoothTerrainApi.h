#pragma once
#include "Contents/Ground/GroundSpatial.h"
#include <windows.h>

// Game thread only. The caller must not retain the patch across a map change or a plugin change.
// Row-major native strips, owned by SmoothTerrain. A null result keeps the original quad.
struct TerrainPatch {
  const GroundQuad* parts;
  int divisions;
  const GroundQuad* begin() const { return parts; }
  const GroundQuad* end() const { return parts + divisions * divisions; }
};

#ifdef SMOOTHTERRAIN_EXPORTS
extern "C" __declspec(dllexport) const TerrainPatch* SmoothTerrain_PatchV2(const GroundQuad* top);
#else
// The lookup for one pass over the ground. Never keep one: SmoothTerrain can be loaded and unloaded in between.
class Terrain {
public:
  Terrain() {
    if (const auto module = GetModuleHandleW(L"SmoothTerrain.dll"))
      lookup = reinterpret_cast<Lookup>(GetProcAddress(module, "SmoothTerrain_PatchV2"));
  }
  const TerrainPatch* operator()(const GroundQuad* top) const { return lookup && top ? lookup(top) : nullptr; }

private:
  using Lookup = const TerrainPatch* (*)(const GroundQuad*);
  Lookup lookup = nullptr;
};

// For a single quad.
inline const TerrainPatch* TerrainFor(const GroundQuad* top) { return Terrain()(top); }
#endif
