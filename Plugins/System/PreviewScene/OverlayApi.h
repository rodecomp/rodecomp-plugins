#pragma once

#include <cstdint>

namespace preview {
  // One rectangle of a plugin's own interface, in game pixels. Pixels are premultiplied BGRA rows from the top,
  // `stride` pixels apart, and stay valid until the next call. A new revision means the pixels changed.
  struct Overlay {
    int x, y, width, height;
    const std::uint32_t* pixels;
    int stride;
    unsigned revision;
  };

  // Optional C export of the previewed plugin. Interfaces that are Windows popups in the real game cannot float over
  // the manager, and the manager scales the game's surface: PreviewScene draws them inside the frame instead.
  // Called on the game thread once per frame with index 0, 1, ... until it returns false.
  using GetOverlay = bool (*)(int index, int viewportWidth, int viewportHeight, Overlay* out);
  inline constexpr char kOverlayExport[] = "PreviewOverlayV1";

  // Optional C export beside it: the scene's input, on the game thread. True takes the message from the game.
  // - Mouse over overlay `index`: WM_MOUSEMOVE, WM_LBUTTONDOWN / UP, WM_RBUTTONDOWN / UP and WM_MOUSEWHEEL, x and y in
  //   game pixels from the frame's top left. An overlay that takes WM_LBUTTONDOWN gets every message up to
  //   WM_LBUTTONUP, or WM_CAPTURECHANGED when the drag is cut short. WM_MOUSELEAVE follows the last move over it.
  // - Keyboard, once the user has clicked the scene: WM_KEYDOWN / UP with index -1, also with no overlay shown;
  //   x is the message's lParam.
  using OverlayInput = bool (*)(int index, unsigned message, std::uintptr_t wParam, int x, int y);
  inline constexpr char kOverlayInputExport[] = "PreviewOverlayInputV1";
  inline constexpr int kMaxOverlays = 4;
}
