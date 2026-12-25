// CMode::DrawCursor is the last thing both modes draw over the interface: the previewed plugin's own windows
// (OverlayApi.h) and the photographed window frame (WindowDemo) are drawn just before it.
#include "Overlay.h"
#include "OverlayApi.h"
#include "RoPlugin.h"
#include "WindowDemo.h"

#include "Client/Input/Mouse.h"
#include "Client/Mode/CMode.h"
#include "Render/Renderer.h"
#include "Render/Textures/Texture.h"
#include "Render/Textures/TextureCache.h"

#include <cstring>
#include <vector>

namespace preview {
namespace {
  constexpr const char* kOwner = "PreviewScene";
  constexpr int kArgb = 4;  // TextureFormat::A8R8G8B8

  struct Slot {
    CTexture* texture;
    int width, height;
    unsigned revision;
    int x, y;
  };
  Slot g_slots[kMaxOverlays];
  int g_shown;         // overlays in the last frame
  int g_hovered = -1;  // the overlay that took the last mouse move
  int g_pressed = -1;  // the overlay that took WM_LBUTTONDOWN
  char g_source[96];
  void (CMode::*g_drawCursor)();

  OverlayInput Input() {
    const HMODULE module = *g_source ? GetModuleHandleA(g_source) : nullptr;
    return module ? reinterpret_cast<OverlayInput>(GetProcAddress(module, kOverlayInputExport)) : nullptr;
  }

  void Hover(OverlayInput input, int index) {
    if (g_hovered == index) return;
    if (g_hovered >= 0) input(g_hovered, WM_MOUSELEAVE, 0, 0, 0);
    g_hovered = index;
  }

  void Upload(Slot& slot, const Overlay& overlay) {
    if (slot.texture && (slot.width != overlay.width || slot.height != overlay.height)) {
      delete slot.texture;
      slot.texture = nullptr;
    }
    if (!slot.texture) {
      slot.texture = g_texMgr.CreateTexture(overlay.width, overlay.height, kArgb, false, false);
      if (!slot.texture) return;
      slot.width = overlay.width;
      slot.height = overlay.height;
    } else if (slot.revision == overlay.revision) {
      return;
    }
    slot.revision = overlay.revision;
    // The game blends straight alpha.
    static std::vector<std::uint32_t> straight;
    straight.resize(static_cast<std::size_t>(overlay.width) * overlay.height);
    auto* out = straight.data();
    for (int y = 0; y < overlay.height; ++y) {
      const auto* row = overlay.pixels + y * overlay.stride;
      for (int x = 0; x < overlay.width; ++x, ++out) {
        const std::uint32_t pixel = row[x], alpha = pixel >> 24;
        *out = alpha == 0 ? 0 : alpha == 255 ? pixel :
          alpha << 24 | ((pixel >> 16 & 255) * 255 / alpha) << 16 | ((pixel >> 8 & 255) * 255 / alpha) << 8 | (pixel & 255) * 255 / alpha;
      }
    }
    slot.texture->Upload(0, 0, overlay.width, overlay.height, straight.data(), 0, overlay.width);
  }

  struct Cursor : CMode {
    void DrawCursorDetour() {
      // Read each frame: a switch replaces the provider, and a live plugin can be unloaded.
      char provider[sizeof(g_source)];
      const DWORD length = GetEnvironmentVariableA("RO_PREVIEW_PROVIDER", provider, sizeof(provider));
      if (length && length < sizeof(provider)) {
        if (std::strcmp(provider, g_source)) {
          std::strcpy(g_source, provider);
          for (Slot& slot : g_slots) {
            delete slot.texture;
            slot = {};
          }
          g_hovered = g_pressed = -1;
        }
        const HMODULE module = GetModuleHandleA(provider);
        auto get = module ? reinterpret_cast<GetOverlay>(GetProcAddress(module, kOverlayExport)) : nullptr;
        if (!get && FramesWindow(provider)) get = &WindowOverlay;
        Overlay overlay{};
        g_shown = 0;
        for (int i = 0; get && i < kMaxOverlays && get(i, g_renderer->viewport.width, g_renderer->viewport.height, &overlay); ++i) {
          g_shown = i + 1;
          g_slots[i].x = overlay.x;
          g_slots[i].y = overlay.y;
          if (overlay.width <= 0 || overlay.height <= 0) continue;
          Upload(g_slots[i], overlay);
          if (g_slots[i].texture) g_slots[i].texture->Draw(overlay.x, overlay.y, overlay.width, overlay.height, 0xFFFFFFFF);
        }
      }
      (this->*g_drawCursor)();
    }
  };
}

bool OverlayMouse(unsigned message, std::uintptr_t wParam, int x, int y) {
  const OverlayInput input = Input();
  if (!input) return false;
  if (g_pressed >= 0) {
    const int index = g_pressed;
    if (message == WM_LBUTTONUP) g_pressed = -1;
    input(index, message, wParam, x, y);
    return true;
  }
  // A drag the game began stays the game's.
  int taken = -1;
  if (!g_mouse.pendingButtons[0] && !g_mouse.pendingButtons[1]) {
    for (int i = g_shown - 1; i >= 0 && taken < 0; --i) {
      const Slot& slot = g_slots[i];
      if (x >= slot.x && y >= slot.y && x < slot.x + slot.width && y < slot.y + slot.height && input(i, message, wParam, x, y)) taken = i;
    }
  }
  Hover(input, taken);
  if (message == WM_LBUTTONDOWN) g_pressed = taken;
  return taken >= 0;
}

bool OverlayKey(unsigned message, std::uintptr_t key, int info) {
  const OverlayInput input = Input();
  return input && input(-1, message, key, info, 0);
}

void LeaveOverlays() {
  if (g_pressed >= 0) return;
  if (const OverlayInput input = Input()) Hover(input, -1);
  g_hovered = -1;
}

void CancelOverlayPress() {
  if (g_pressed < 0) return;
  const int index = g_pressed;
  g_pressed = -1;
  if (const OverlayInput input = Input()) input(index, WM_CAPTURECHANGED, 0, 0, 0);
}

bool InstallOverlay(const RoHostApi* host) {
  InitWindowDemo(host);
  return ro::Hook(host, &CMode::DrawCursor, &Cursor::DrawCursorDetour, g_drawCursor, kOwner);
}
}
