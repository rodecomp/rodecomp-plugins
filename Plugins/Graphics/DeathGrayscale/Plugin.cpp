#include "GraphicsCoreApi.h"
#include "RoPlugin.h"

#include "Contents/Actors/Pc.h"
#include "Contents/Camera/Camera.h"
#include "Contents/World/World.h"

#include <cmath>
#include <iterator>

namespace enhanced {
  namespace {
    constexpr const char* kName = "DeathGrayscale";
    constexpr const char* kGrays[] = {"Off", "Always", "WhenDead"};
    constexpr SettingInfo kGray{"Gray", "Grey screen", Kind::Choice, 0, 0, kGrays, std::size(kGrays)};
    Gray g_mode = Gray::Off;
    float g_gray;

    void SetGray(int, float value) {
      g_mode = static_cast<Gray>(static_cast<int>(value));
      if (g_mode == Gray::Off) g_gray = 0.0f;
    }

    float Measure(const CView& view, bool continuous, double dt) {
      if (g_mode == Gray::Off) return 0.0f;
      const CPlayer* player = view.scene ? view.scene->player : nullptr;
      const float target = g_mode == Gray::Always || (player && player->render.state == ST_DEAD) ? 1.0f : 0.0f;
      if (!continuous) {
        g_gray = target;
      } else if (g_gray != target) {
        g_gray = static_cast<float>(target + (g_gray - target) * std::exp(-6.0 * dt));
        // Finish the fade so an otherwise unmodified frame needs no compositor pass.
        if (std::fabs(g_gray - target) < 0.0001f) g_gray = target;
      }
      return g_gray;
    }
  }
}

// GraphicsCore drops the grey measure and the setting; nothing else is changed outside this DLL.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) { enhanced::GraphicsCore_RemoveAll(); }

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi*) {
  using namespace enhanced;
  return GraphicsCore_RegisterGray(Measure) && GraphicsCore_RegisterSettings(kName, &kGray, 1, SetGray);
}
