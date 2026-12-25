#include "Sun.h"

#include "Settings.h"

#include "Contents/World/WorldModelLoading.h"

#include <algorithm>
#include <cmath>

namespace enhanced {
  namespace {
    constexpr DayLook kNeutral{{1, 1, 1}, {1, 1, 1}, 1, 0, 1, {.5f, .5f, .5f}, {.5f, .5f, .5f}, 0, 0, {0, 0, 0}, 0, .5f,
                               {.62f, .78f, .95f}, {1, .95f, .85f}};
    SkyCallback g_provider;
    HMODULE g_providerOwner;
    SkyFrame g_sky;
    bool g_active;

    // g_worldLightDirection points the way the light travels, away from its source.
    void MapTowards(float towards[3]) {
      towards[0] = -g_worldLightDirection.x, towards[1] = -g_worldLightDirection.y, towards[2] = -g_worldLightDirection.z;
    }
  }

  extern "C" GRAPHICSCORE_API bool GraphicsCore_RegisterSky(SkyCallback callback) {
    if (!callback || g_provider) return false;
    g_provider = callback;
    g_providerOwner = Caller(_ReturnAddress());
    return true;
  }

  // The map's own light from now on, as before the provider registered.
  void RemoveSky(HMODULE owner) {
    if (g_providerOwner != owner) return;
    g_provider = nullptr;
    g_providerOwner = nullptr;
    g_active = false;
  }

  void UpdateSky(bool world) {
    if (!world || !g_provider) {
      g_active = false;
      return;
    }
    MapTowards(g_sky.towards);
    g_active = g_provider(g_sky);
  }

  bool SkyActive() {
    return g_active;
  }

  const DayLook& GraphicsCore_SkyLook() {
    return g_active ? g_sky.look : kNeutral;
  }

  float SkyNight() {
    return g_active ? g_sky.night : 0.0f;
  }

  float GraphicsCore_SkyNight() {
    return SkyNight();
  }

  void GraphicsCore_SunTowards(float towards[3], float maxY) {
    if (g_active) {
      std::copy_n(g_sky.towards, 3, towards);
    } else {
      MapTowards(towards);
    }
    // A unit vector with its y at most maxY (towards[1] grows downwards: -1 is straight up).
    float length = std::sqrt(towards[0] * towards[0] + towards[1] * towards[1] + towards[2] * towards[2]);
    if (length < 1e-4f) {
      towards[0] = 0.0f, towards[1] = -1.0f, towards[2] = 0.0f;
      length = 1.0f;
    }
    for (int i = 0; i < 3; ++i) towards[i] /= length;
    towards[1] = std::min(towards[1], maxY);
    length = std::sqrt(towards[0] * towards[0] + towards[1] * towards[1] + towards[2] * towards[2]);
    for (int i = 0; i < 3; ++i) towards[i] /= length;
  }

  float SunShadowScale() {
    return g_active ? g_sky.shadowScale : 1.0f;
  }
}
