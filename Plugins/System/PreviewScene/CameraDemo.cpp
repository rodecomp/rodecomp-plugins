#include "CameraDemo.h"
#include "CharacterDemo.h"
#include "ChatDemo.h"
#include "Combat.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Input/Mouse.h"
#include "Client/Mode/CGameMode.h"
#include "Contents/Actors/ActorPickNode.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Camera/Camera.h"
#include "Contents/Configuration/ServiceOptions.h"
#include "Contents/Effects/Particles/Particle.h"
#include "Contents/World/World.h"
#include "Render/Renderer.h"
#include "UI/GameSettings/TalkType.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <windows.h>

// Until the user takes over, each frame queues the game's own pending mouse state (or a WM_MOUSEWHEEL through
// CMouse::Message), which CGameMode::ProcessInput consumes in this frame: the provider's hooks see exactly the input a
// player would give. RO_PREVIEW_SETTING selects the movement that shows the edited setting.
namespace preview {
namespace {
  bool Is(const char* plugin, const char* name) { return std::strcmp(plugin, name) == 0; }

  char setting[40];
  bool Edited(const char* key) { return std::strcmp(setting, key) == 0; }

  constexpr unsigned kMsPerDegree = 40;  // right-drag: one pixel turns the camera one degree

  bool userControl;
  bool held;
  bool clicking;    // the left button is down for this frame
  int lastX;
  // Per scene: a worker shows several, each with its clock starting again.
  unsigned lastElapsed = ~0u, lastZoom, lastWheel, lastLook;
  float carryX;
  float before;     // the camera's distance or turn when the last measured input was given
  bool measuring;
  bool spawned;

  // A slow right-drag orbit through CGameMode::ProcessRightButtonDrag. The cursor returns to the left with the button
  // up, so the camera never turns back.
  void Orbit(unsigned elapsed) {
    const RendererViewport& view = g_renderer->viewport;
    const int span = view.width / 2;
    if (span <= 0) return;
    const int x = view.width / 4 + static_cast<int>(elapsed / kMsPerDegree) % span;
    if (held && x < lastX) {
      g_mouse.pendingButtons[1] = 0;
      held = false;
    } else {
      g_mouse.pendingButtons[1] = 1;
      held = true;
    }
    g_mouse.pendingX = lastX = x;
    g_mouse.pendingY = view.height * 3 / 4;
  }

  // Shift + right-drag up and down, further than any tilt range allows.
  void Tilt(unsigned elapsed) {
    const RendererViewport& view = g_renderer->viewport;
    const float phase = static_cast<float>(elapsed % 3600) / 1800.0f;
    const float along = phase < 1.0f ? phase : 2.0f - phase;
    HoldShift(true);
    g_mouse.pendingButtons[1] = 1;
    held = true;
    g_mouse.pendingX = view.width / 2;
    g_mouse.pendingY = view.height / 5 + static_cast<int>(along * static_cast<float>(view.height) * 0.6f);
  }

  // Separate wheel messages within one frame, as a fast spin delivers them.
  void Spin(int notches) {
    const short delta = notches < 0 ? -WHEEL_DELTA : WHEEL_DELTA;
    for (int i = 0; i < (notches < 0 ? -notches : notches); ++i) {
      g_mouse.Message(hWnd, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(delta)), 0);
    }
  }

  // Zoom in for `steps` periods, then out as far, one call of Spin per period.
  void ZoomCycle(unsigned elapsed, unsigned period, int steps, int notches) {
    const unsigned index = elapsed / period;
    if (index == lastZoom) return;
    lastZoom = index;
    Spin(index % (2 * steps) < static_cast<unsigned>(steps) ? notches : -notches);
  }

  // ThirdPerson reads the game cursor's move from where it held it last frame (no focus in a preview). `dx` pixels
  // aside, and up or down toward `pitch` degrees.
  void Move(const CGameMode& mode, float dx, float pitch) {
    carryX += dx;
    const int x = static_cast<int>(carryX);
    carryX -= static_cast<float>(x);
    const float down = std::clamp(mode.camera->frame.view.values[5], -1.0f, 1.0f);
    const float off = -std::asin(down) * 57.29578f - pitch;
    g_mouse.pendingX = g_mouse.x + x;
    g_mouse.pendingY = g_mouse.y + static_cast<int>(std::clamp(off * 1.5f, -60.0f, 60.0f));
  }

  const ActorPickInfo* FindMonster(const CActorPickNode& node) {
    for (const ActorPickInfo* info : node.pickInfos) {
      if (info && info->job >= 1001 && info->job <= 3999) return info;
    }
    for (const CActorPickNode* child : node.children) {
      if (const ActorPickInfo* info = child ? FindMonster(*child) : nullptr) return info;
    }
    return nullptr;
  }

  void EndClick() {
    if (clicking) g_mouse.pendingButtons[0] = 0;
    clicking = false;
  }

  // A Poring kept just beside the crosshair, out of the plugin's normal reach, and a left click every 1.5 seconds.
  float BesideMonster(CGameMode& mode) {
    const float yaw = mode.camera->camera.yaw / 57.29578f;
    EndClick();
    if (!spawned) {
      int column, row, subColumn, subRow;
      const vector3d& at = mode.scene->player->placement.position;
      mode.WorldSubcell(at.x, at.z, column, row, subColumn, subRow);
      spawned = Spawn(mode, 1002, column + static_cast<int>(std::lround(std::sin(yaw) * 6.0f)),
                      row + static_cast<int>(std::lround(std::cos(yaw) * 6.0f)));
      return 0.0f;
    }
    const ActorPickInfo* monster = FindMonster(g_actorPickNode);
    if (!monster) return 0.0f;
    const RendererViewport& view = g_renderer->viewport;
    const float gap = std::min(monster->corners[0].x, monster->corners[1].x) - static_cast<float>(view.width) * 0.5f;
    const float off = gap - static_cast<float>(view.height) * 0.082f;
    // Not while the camera still turns: a first click that hits would start an attack that goes on by itself.
    if (const unsigned index = lastElapsed / 1500; index != lastWheel && std::fabs(off) < static_cast<float>(view.height) * 0.01f) {
      // Where a click lands now: the plugin holds the game's cursor at the point it aims at.
      lastWheel = index;
      const ActorPickInfo* hit = g_actorPickNode.Pick(vector2d(static_cast<float>(g_mouse.x), static_cast<float>(g_mouse.y)));
      char line[96];
      std::snprintf(line, sizeof(line), "Poring %.1f%% of the screen's height aside: a click %s", gap * 100.0f / static_cast<float>(view.height),
                    hit == monster ? "hits it" : "misses it");
      ChatNotice(line);
      g_mouse.pendingButtons[0] = 1;
      clicking = true;
    }
    // Turning right moves the monster left.
    return std::clamp(off * 0.4f, -40.0f, 40.0f);
  }

  void ThirdPersonView(CGameMode& mode, unsigned elapsed) {
    const float dt = std::min(static_cast<float>(elapsed - lastLook), 100.0f);
    lastLook = elapsed;
    constexpr float kPitch = -12.0f;
    if (Edited("Mouse")) {
      // The same movement of the hand, right and back.
      Move(mode, 400.0f * (std::sin(elapsed / 640.0f) - std::sin((static_cast<float>(elapsed) - dt) / 640.0f)), kPitch);
    } else if (Edited("Sight")) {
      Move(mode, 0.0f, -4.0f);
    } else if (Edited("AimPull")) {
      Move(mode, BesideMonster(mode), -30.0f);  // the crosshair level with the Poring
    } else if (Edited("MouseSmooth")) {
      // A jerk of the mouse at once, then how far the first frame turned.
      const float yaw = mode.camera->camera.yaw;
      if (measuring) {
        measuring = false;
        char line[80];
        std::snprintf(line, sizeof(line), "12 degree jerk: the first frame turned %.1f", std::fabs(std::remainder(yaw - before, 360.0f)));
        ChatNotice(line);
      }
      const unsigned index = elapsed / 900;
      const bool jerk = index != lastWheel;
      if (jerk) {
        lastWheel = index;
        before = yaw;
        measuring = true;
      }
      Move(mode, jerk ? (index % 2 ? 120.0f : -120.0f) : 0.0f, kPitch);
    } else if (Edited("Shoulder") || Edited("FovBehind")) {
      Move(mode, dt * 0.04f, kPitch);
    } else if (Edited("Face")) {
      Move(mode, dt * 0.7f, kPitch);  // 70 degrees a second at the normal mouse speed
    } else {
      Move(mode, dt * 0.15f, kPitch);
      const unsigned index = elapsed / 700;
      if (index != lastWheel) {
        lastWheel = index;
        const unsigned phase = index % 16;
        if (phase >= 8 && phase < 11) g_mouse.pendingWheel = WHEEL_DELTA;
        else if (phase >= 12 && phase < 15) g_mouse.pendingWheel = -WHEEL_DELTA;
      }
    }
  }

  // Three notches within one frame, and how far they moved the camera: the game alone keeps one of them.
  void FastWheel(const CGameMode& mode, unsigned elapsed) {
    const float distance = mode.camera->camera.desiredDistance;
    if (measuring) {
      measuring = false;
      char line[80];
      std::snprintf(line, sizeof(line), "3 wheel notches: the camera moved %.0f units", std::fabs(distance - before));
      ChatNotice(line);
    }
    const unsigned index = elapsed / 1100;
    if (index == lastZoom) return;
    lastZoom = index;
    before = distance;
    measuring = true;
    // Away from the nearer end of the game's 230 to 300 units: at an end the camera has nowhere to go.
    Spin(distance > 265.0f ? -3 : 3);
  }
}

static bool userView;  // kept over a reload of the same scene

void TakeCameraControl() {
  if (userControl) return;
  userControl = true;
  if (held) g_mouse.pendingButtons[1] = 0;
  held = false;
  EndClick();
  HoldShift(false);
  HoldPlace(false);
}

bool UserInControl() { return userControl; }

void ReleaseCameraControl(bool keepView) {
  userView = keepView;
  userControl = false;
}

bool UserHasView() { return userControl || userView; }

void CameraDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs) {
  if (!mode->camera || !mode->scene) return;
  const bool started = elapsedMs < lastElapsed;
  lastElapsed = elapsedMs;
  if (started) {
    if (held) g_mouse.pendingButtons[1] = 0;
    held = measuring = spawned = false;
    EndClick();
    lastZoom = lastWheel = ~0u;
    lastLook = elapsedMs;
    carryX = 0;
    HoldShift(false);
    g_windowMgr.CloseWindow(WID_MINIMAPZOOMWND);
    // AimPull's Poring, when the scene restarts for another setting.
    if (CGameActor* monster = mode->scene->GetGameActorByAID(0x7f000001)) monster->SendMsg(nullptr, AM_OUTOFSIGHT, 0, 0, 0, 0, 0, 0);
    if (GetEnvironmentVariableA("RO_PREVIEW_SETTING", setting, sizeof(setting)) >= sizeof(setting)) setting[0] = 0;
    // A click that misses the Poring asks to walk: the scene stays where it is.
    HoldPlace(!userControl && Is(plugin, "ThirdPerson") && Edited("AimPull"));
    if (Is(plugin, "FixWheelZoom") || (Is(plugin, "ThirdPerson") && (Edited("MouseSmooth") || Edited("AimPull")))) ShowChat();
    // Right-click and wheel would otherwise cast the shortcut bar's automatic skills. Not saved: the preview
    // suppresses SaveOptionInfo.
    ServiceOptions::Set(TT_QUICKSPELL_ON_OFF, false);
    ServiceOptions::Set(TT_QUICKSPELL2_ON_OFF, false);
    if (!userControl && !Is(plugin, "Zoom")) {
      const RendererViewport& view = g_renderer->viewport;
      g_mouse.SetX(view.width / 2);
      // Off the chat window, which would take FixWheelZoom's wheel.
      g_mouse.SetY(Is(plugin, "FixWheelZoom") ? view.height / 3 : view.height * 3 / 4);
    }
  }
  if (userControl || Edited("Distance")) return;  // Zoom's edited distance is shown still
  g_mouse.active = 1;
  if (elapsedMs < 300) return;
  if (Is(plugin, "CamAngle")) {
    if (Edited("Range")) Tilt(elapsedMs);
    else Orbit(elapsedMs);
  } else if (Is(plugin, "FreeIndoorCamera")) {
    Orbit(elapsedMs);
    ZoomCycle(elapsedMs, 450, 8, 1);
  } else if (Is(plugin, "Zoom")) {
    ZoomCycle(elapsedMs, 250, 10, 1);  // in from the distance set, and back out to it
  } else if (Is(plugin, "FixWheelZoom")) {
    FastWheel(*mode, elapsedMs);
  } else if (Is(plugin, "ThirdPerson")) {
    ThirdPersonView(*mode, elapsedMs);
  }
}
}
