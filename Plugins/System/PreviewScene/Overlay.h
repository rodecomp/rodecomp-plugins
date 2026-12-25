#pragma once

#include <cstdint>

struct RoHostApi;

namespace preview {
  bool InstallOverlay(const RoHostApi* host);
  // The scene's input for the plugin's overlays (OverlayInput in OverlayApi.h). True: not for the game.
  bool OverlayMouse(unsigned message, std::uintptr_t wParam, int x, int y);
  bool OverlayKey(unsigned message, std::uintptr_t key, int info);
  // The cursor left the scene. A press goes on, as with a captured mouse.
  void LeaveOverlays();
  // The capture or the focus went elsewhere: the release will not come.
  void CancelOverlayPress();
}
