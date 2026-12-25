#pragma once

#include <cstdint>
#include <windows.h>

namespace recorder {
  enum class ToolbarAction { Record, Pause, Stop, Select, Delay, Audio, Cursor, Close };
  void ToolbarCommand(ToolbarAction action, int value = 0);

  // Game thread. screenArea is the capture rectangle in desktop coordinates.
  void SyncToolbar(HWND game, RECT screenArea, bool recording, bool paused, int countdown, int delay, bool audio, bool cursor);
  void CloseToolbar();
  // The manager's preview: the same toolbar as premultiplied BGRA, without a window. Valid until the next call.
  const std::uint32_t* RenderToolbar(int dpi, bool recording, bool paused, int countdown, int delay, bool audio, bool cursor, SIZE& size, int& stride);
  // Its mouse, in pixels from its top left: WM_MOUSEMOVE, WM_LBUTTONDOWN, WM_LBUTTONUP, WM_MOUSELEAVE or
  // WM_CAPTURECHANGED. True while the grip is held. The area selector and the delay menu are windows of their own:
  // those two buttons are disabled here.
  bool ToolbarPointer(UINT message, POINT point);
}
