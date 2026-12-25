#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

class CGameMode;
struct RoHostApi;

namespace preview {
  struct Overlay;

  void InitWindowDemo(const RoHostApi* host);
  void WindowDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs);
  // Plugins whose result is the game window's own frame, shown around the scene.
  bool FramesWindow(const char* plugin);
  // The frame's title bar, sides and bottom (OverlayApi.h).
  bool WindowOverlay(int index, int viewportWidth, int viewportHeight, Overlay* out);
}
