#include "RoPlugin.h"
#include "GraphicsCoreApi.h"
#include "SpriteInterpolation.h"

namespace enhanced {
  bool g_smoothSprites;
}

// GraphicsCore drops the cleanup and the setting; the in-between images are freed with the atlas entries for them.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  enhanced::GraphicsCore_RemoveAll();
  enhanced::ReleaseSpriteInterpolation();
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  using namespace enhanced;
  static constexpr SettingInfo setting{"SmoothSprites", "Smooth character and monster animations", Kind::Toggle, 0.0f, 0.0f, nullptr, 0};
  return InstallSpriteInterpolation(host) && GraphicsCore_RegisterCleanup(ForgetSpriteInterpolation) &&
         GraphicsCore_RegisterSettings(kName, &setting, 1, [](int, float value) { g_smoothSprites = value >= 0.5f; });
}
