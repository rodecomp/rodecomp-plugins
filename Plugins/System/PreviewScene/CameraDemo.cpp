#include "CameraDemo.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Input/Mouse.h"
#include "Client/Mode/CGameMode.h"
#include "Contents/Configuration/ServiceOptions.h"
#include "Render/Renderer.h"
#include "UI/GameSettings/TalkType.h"

#include <cmath>
#include <cstring>
#include <windows.h>

// Until the user takes over, each frame queues the game's own pending mouse state (or a WM_MOUSEWHEEL through
// CMouse::Message), which CGameMode::ProcessInput consumes in this frame: the provider's hooks see exactly the input a
// player would give. Modifier keys are physical and left alone.
namespace preview {
namespace {
  bool Is(const char* plugin, const char* name) { return std::strcmp(plugin, name) == 0; }

  constexpr unsigned kMsPerDegree = 40;  // right-drag: one pixel turns the camera one degree

  bool userControl;
  bool held;
  int lastX;
  // Per scene: a worker shows several, each with its clock starting again.
  unsigned lastElapsed = ~0u, lastZoom, lastWheel, lastLook;
  float carryX, carryY;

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

  // ThirdPerson reads the game cursor's move from where it held it last frame (no focus in a preview).
  void Look(unsigned elapsed) {
    const float dt = static_cast<float>(elapsed - lastLook);
    lastLook = elapsed;
    if (dt <= 0.0f || dt > 200.0f) return;
    carryX += dt / 25.0f;
    carryY += 12.0f * (std::sin(elapsed / 1800.0f) - std::sin((elapsed - dt) / 1800.0f));
    const int dx = static_cast<int>(carryX), dy = static_cast<int>(carryY);
    carryX -= static_cast<float>(dx);
    carryY -= static_cast<float>(dy);
    g_mouse.pendingX = g_mouse.x + dx;
    g_mouse.pendingY = g_mouse.y + dy;
  }
}

void TakeCameraControl() {
  if (userControl) return;
  userControl = true;
  if (held) g_mouse.pendingButtons[1] = 0;
  held = false;
}

bool UserInControl() { return userControl; }

void ReleaseCameraControl() { userControl = false; }

void CameraDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs) {
  if (!mode->camera || !mode->scene) return;
  const bool started = elapsedMs < lastElapsed;
  lastElapsed = elapsedMs;
  if (started) {
    held = false;
    lastZoom = lastWheel = ~0u;
    lastLook = elapsedMs;
    carryX = carryY = 0;
    // Right-click and wheel would otherwise cast the shortcut bar's automatic skills. Not saved: the preview
    // suppresses SaveOptionInfo.
    ServiceOptions::Set(TT_QUICKSPELL_ON_OFF, false);
    ServiceOptions::Set(TT_QUICKSPELL2_ON_OFF, false);
    if (!userControl && !Is(plugin, "Zoom")) {
      const RendererViewport& view = g_renderer->viewport;
      g_mouse.SetX(view.width / 2);
      g_mouse.SetY(view.height * 3 / 4);
    }
  }
  if (userControl || Is(plugin, "Zoom")) return;  // Zoom shows its distance: no scripted input
  g_mouse.active = 1;
  if (elapsedMs < 800) return;
  if (Is(plugin, "CamAngle")) {
    Orbit(elapsedMs);
  } else if (Is(plugin, "FreeIndoorCamera")) {
    Orbit(elapsedMs);
    ZoomCycle(elapsedMs, 450, 8, 1);
  } else if (Is(plugin, "FixWheelZoom")) {
    // Three notches per frame: the game alone keeps one of them.
    ZoomCycle(elapsedMs, 900, 4, 3);
  } else if (Is(plugin, "ThirdPerson")) {
    Look(elapsedMs);
    const unsigned index = elapsedMs / 700;
    if (index != lastWheel) {
      lastWheel = index;
      const unsigned phase = index % 16;
      if (phase >= 8 && phase < 11) g_mouse.pendingWheel = WHEEL_DELTA;
      else if (phase >= 12 && phase < 15) g_mouse.pendingWheel = -WHEEL_DELTA;
    }
  }
}
}
