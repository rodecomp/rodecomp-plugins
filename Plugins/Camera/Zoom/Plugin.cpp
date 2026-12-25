// Sets the outdoor camera's maximum distance, the cap the game keeps in g_serviceOptionJitterScale (480 with its
// zoom-out option /zoom on, 400 with it off). The setting replaces both: it is the zoom-out limit whatever /zoom is.
// Keep the game's caps at startup defaults until the player moves the GameControl slider.
// CGameMode::InitializeCamera: after the original, an outdoor map without view parameters re-clamps
// g_outdoorCameraDistance to [minimum, Distance] (only distance fields are written).
// CGameMode::ProcessMouseWheel / ProcessRightButtonDrag (wheel and Ctrl+right-drag zoom): the cap is set to Distance
// around the original and restored after, so the Shift+Ctrl pitch-limit check in both also uses it. A Distance below
// the game's minimum (230, WARP ZoomIn25Percent's 128) lowers g_cameraMinDistance the same way.
#include "RoPlugin.h"
#include "../../System/GameControl/GameControlApi.h"
#include "../../System/PreviewScene/ProviderApi.h"
#include <cmath>
#include <cwchar>
#include <iterator>

#include "Client/Mode/CGameMode.h"
#include "Contents/Camera/Camera.h"
#include "Client/Mode/ModeMgr.h"
#include "Render/Renderer.h"
#include "Contents/Configuration/ServiceOptions.h"
#include "UI/GameSettings/TalkType.h"

namespace {
  constexpr const char* kName = "Zoom";
  constexpr float kGameMaxDistance = 480.0f;  // the exe's option-on cap (ApplyServiceOptionJitterScale, LoadOptionInfo)

  float g_maxDistance;
  float initialDistance;
  bool interactive;
  bool overrideDistance;

  // The saved outdoor / indoor distances from before this plugin's first distance change: each map's ExitFrame stores
  // g_cameraDistance into them, so Shutdown puts these back.
  bool g_saved;
  float g_savedOutdoorDistance, g_savedIndoorDistance;

  void SaveDistances() {
    if (g_saved) return;
    g_saved = true;
    g_savedOutdoorDistance = g_outdoorCameraDistance;
    g_savedIndoorDistance = g_indoorCameraDistance;
  }

  // A map with fixed view parameters (or no rotation) keeps its own camera.
  bool CanZoom(CGameMode& game) {
    return interactive || (game.canRotateView && !game.hasViewParameters);
  }

  void SetDistance(CGameMode& game, float distance) {
    SaveDistances();
    g_cameraDistance = distance;
    game.camera->camera.distance = game.camera->camera.desiredDistance = distance;
  }

  const gamecontrol::PanelControl controls[] = {
    {L"Maximum distance", gamecontrol::ControlKind::Range, nullptr, 100, 2400,
     [](CGameMode&) { return int(std::round(g_maxDistance)); }, [](CGameMode& game, int v) {
       g_maxDistance = float(v);
       overrideDistance = true;
       if (CanZoom(game)) SetDistance(game, g_maxDistance);
     }},
    {L"Restore startup values", gamecontrol::ControlKind::Action, nullptr, 0, 0, nullptr, [](CGameMode& game, int) {
       g_maxDistance = initialDistance;
       overrideDistance = interactive || initialDistance != kGameMaxDistance;
       if (CanZoom(game)) SetDistance(game, g_maxDistance);
     }},
  };
  const gamecontrol::ExtensionPanel panel = {L"Zoom", L"Preview full zoom outdoors. Long distances widen the field of view.",
    controls, unsigned(std::size(controls)), [](CGameMode& game, wchar_t* text, unsigned size) {
      swprintf_s(text, size, L"Distance %.1f  |  %ls", game.camera->camera.desiredDistance,
                 CanZoom(game) ? L"Zoom enabled" : L"Fixed map view");
    }};

  void (CGameMode::*g_originalInitializeCamera)();
  void (CGameMode::*g_originalProcessMouseWheel)(int);
  void (CGameMode::*g_originalProcessRightButtonDrag)();

  void (CView::*originalUpdate)();
  bool widened;

  void RestoreProjection() {
    if (!widened) return;
    widened = false;
    if (g_renderer) g_renderer->SetSize(g_renderer->viewport.width, g_renderer->viewport.height);
  }

  struct ViewHook : CView {
    void UpdateDetour() {
      RestoreProjection();
      (this->*originalUpdate)();
      // Leave room for terrain beyond the target inside the game's 1500-unit far plane.
      constexpr float orbit = 800.0f;
      const float distance = camera.distance;
      auto* game = g_modeMgr.GetGameMode();
      if (distance <= orbit || !game || game->camera != this || !CanZoom(*game)) return;

      // Keep focal length / eye distance unchanged at the target. Picking and frustum
      // collection use the same viewport, while smoothing retains the logical distance.
      const float ratio = orbit / distance;
      auto& v = g_renderer->viewport;
      v.scaleX *= ratio;
      v.scaleY *= ratio;
      v.horizontal *= ratio;
      v.vertical *= ratio;
      widened = true;
      auto& eye = frame.eye;
      const auto& target = camera.target;
      eye.x = target.x + (eye.x - target.x) * ratio;
      eye.y = target.y + (eye.y - target.y) * ratio;
      eye.z = target.z + (eye.z - target.z) * ratio;
      frame.view.LookAt(eye, target, frame.up);
      frame.inverse.MakeInverse(frame.view);
      g_renderer->SetCamera(&eye.x, &target.x, &frame.up.x);
    }
  };

  // Sets the caps for one call of the original.
  class ScopedCaps {
  public:
    ScopedCaps() : cap_(g_serviceOptionJitterScale), min_(g_cameraMinDistance) {
      SaveDistances();  // the original may now zoom past the game's cap
      g_serviceOptionJitterScale = g_maxDistance;
      if (g_cameraMinDistance > g_maxDistance) {
        g_cameraMinDistance = g_maxDistance;
      }
    }
    ~ScopedCaps() {
      g_serviceOptionJitterScale = cap_;
      g_cameraMinDistance = min_;
    }
    ScopedCaps(const ScopedCaps&) = delete;
    ScopedCaps& operator=(const ScopedCaps&) = delete;

  private:
    float cap_;
    float min_;
  };

  struct GameModeHook : CGameMode {
    void InitializeCamera() {
      (this->*g_originalInitializeCamera)();
      if (!overrideDistance || !CanZoom(*this)) {
        return;
      }
      // Show the actual limit, not a saved distance that may be well inside it.
      if (interactive) {
        SetDistance(*this, g_maxDistance);
        return;
      }
      float distance = g_outdoorCameraDistance;
      const float minimum = g_cameraMinDistance < g_maxDistance ? g_cameraMinDistance : g_maxDistance;
      if (minimum > distance) {
        distance = minimum;
      }
      if (distance > g_maxDistance) {
        distance = g_maxDistance;
      }
      SetDistance(*this, distance);
    }

    void ProcessMouseWheel(int requireControl) {
      if (!overrideDistance) return (this->*g_originalProcessMouseWheel)(requireControl);
      ScopedCaps caps;
      (this->*g_originalProcessMouseWheel)(requireControl);
    }

    void ProcessRightButtonDrag() {
      if (!overrideDistance) return (this->*g_originalProcessRightButtonDrag)();
      ScopedCaps caps;
      (this->*g_originalProcessRightButtonDrag)();
    }
  };
}

RO_PLUGIN_EXPORT const wchar_t* GameControl_PageV1() { return L"Camera"; }

RO_PLUGIN_EXPORT const gamecontrol::ExtensionPanel* GameControl_GetPanelV1() {
  return g_originalProcessRightButtonDrag ? &panel : nullptr;
}

RO_PLUGIN_EXPORT bool PreviewSettingV1(CGameMode* game, const char* key, int value, bool reset) {
  static constexpr const char* keys[] = {"Distance"};
  return interactive && game && game->camera && preview::Apply(keys, controls, game, key, value, reset);
}

// Puts back the outdoor / indoor distances from before this plugin's first distance change; with no map running, the
// next InitializeCamera rebuilds g_cameraDistance and the camera from them. The caps are changed for one call only.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  RestoreProjection();
  if (g_saved) {
    g_outdoorCameraDistance = g_savedOutdoorDistance;
    g_indoorCameraDistance = g_savedIndoorDistance;
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_saved = false;
  g_originalProcessRightButtonDrag = nullptr;  // GameControl_GetPanelV1 tests it
  g_maxDistance = static_cast<float>(host->SettingFloat(kName, "Distance"));
  initialDistance = g_maxDistance;
  interactive = preview::Interactive();
  overrideDistance = interactive || initialDistance != kGameMaxDistance;
  host->Log("%s: maximum distance %.1f", kName, g_maxDistance);
  return ro::HookVirtual<&CView::Update>(host, &ViewHook::UpdateDetour, originalUpdate, kName) &&
         ro::Hook(host, &CGameMode::InitializeCamera, &GameModeHook::InitializeCamera, g_originalInitializeCamera, kName) &&
         ro::Hook(host, &CGameMode::ProcessMouseWheel, &GameModeHook::ProcessMouseWheel, g_originalProcessMouseWheel, kName) &&
         ro::Hook(host, &CGameMode::ProcessRightButtonDrag, &GameModeHook::ProcessRightButtonDrag, g_originalProcessRightButtonDrag, kName);
}
