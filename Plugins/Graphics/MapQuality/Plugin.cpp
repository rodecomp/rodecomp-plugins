// GroundLightmapSet::Build decodes each map's lightmaps into a 32-bit (A8R8G8B8) 256x256 atlas, then uploads it with
// TextureCache::Upload(..., format 1 = A4R4G4B4, ...), so the ground's light and shadow keep only 4 bits per channel
// and show banding. While Build runs, the Upload detour asks for format 4 (A8R8G8B8) instead, as WARP IncrMapQuality
// changes the push 1.
#include "RoPlugin.h"

#include "Contents/Ground/GroundGeometry.h"
#include "Render/Textures/Texture.h"
#include "Render/Textures/TextureCache.h"

#include <cstdint>

namespace {
  constexpr const char* kName = "MapQuality";

  bool g_inBuild;

  void (GroundLightmapSet::*g_build)(CGndRes&);
  CTexture* (TextureCache::*g_upload)(int, int, const std::uint32_t*, int, int, bool, bool, bool);

  struct LightmapHook : GroundLightmapSet {
    void BuildDetour(CGndRes& resource) {
      g_inBuild = true;
      (this->*g_build)(resource);
      g_inBuild = false;
    }
  };

  struct TextureCacheHook : TextureCache {
    CTexture* UploadDetour(int width, int height, const std::uint32_t* pixels, int format, int option, bool fullSize, bool dynamic,
                           bool renderTarget) {
      if (g_inBuild && format == A4R4G4B4) {
        format = A8R8G8B8;
      }
      return (this->*g_upload)(width, height, pixels, format, option, fullSize, dynamic, renderTarget);
    }
  };
}

// The next map's lightmaps are built by the game alone: only the hooks (removed by the host) remain.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  if (!host->SettingBool(kName, "TrueColorLightmaps")) {
    host->Log("%s: TrueColorLightmaps is off, nothing to do", kName);
    return true;
  }
  return ro::Hook(host, &GroundLightmapSet::Build, &LightmapHook::BuildDetour, g_build, kName) &&
         ro::Hook(host, &TextureCache::Upload, &TextureCacheHook::UploadDetour, g_upload, kName);
}
