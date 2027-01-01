// Full screen with DirectX 7, as a window that covers the monitor. DirectDraw's exclusive mode loses its surfaces on
// Alt+Tab and, on current Windows, again right after each restore, so the game stays black or keeps its last picture.
// - DeviceOwnerDX7::CreateSurfaces (hooked; used at start and by LiveResolution): a full-screen request becomes the
//   game's own windowed path. The window has the size of the mode while the surfaces are made, which gives them that
//   size, then covers the monitor; the game's copy to the screen stretches the picture. The display mode is not changed.
//   A mode larger than 2048 (the game's own DirectX 7 list ends there, and the game does not start with one) is drawn
//   at the largest size of the same shape that fits.
//   g_configuredFullscreen keeps the player's choice, which is what the game saves and shows in its settings.
// - DeviceOwnerDX7::Present (hooked): without the wait for the vertical blank the original copies to desktop
//   coordinates, but the primary of a chosen graphics card starts at its own monitor. The first frame on new surfaces
//   also sets the render target again: after LiveResolution changes the resolution, the device otherwise accepts every
//   call and draws nothing.
// - CMouse::Message (hooked): the cursor's place in the window becomes its place in the game's picture.
// - DeviceOwnerDX7::RestoreLostSurfaces (hooked): the original only clears surfacesLost when the primary and the depth
//   buffer are both still lost, and no frame is shown while it is set. Here it is cleared once nothing is lost.
// Restart-only: the surfaces and the window are made when the game starts.
#include "RoPlugin.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Application/Launcher.h"
#include "Client/Input/Mouse.h"
#include "Client/Mode/CLoginMode.h"
#include "Render/DX7/DeviceOwnerDX7.h"
#include "Render/DX7/DirectDrawEnumeration.h"

#include <algorithm>

namespace {
  constexpr const char* kName = "FullScreenDX7";
  constexpr int kLargest = 2048;  // EnumerateDisplayModesDX7's widest mode

  const RoHostApi* g_host;
  bool g_covering;  // the window covers the monitor in place of exclusive full screen
  bool g_newSurfaces;  // made since the last frame

  HRESULT (DeviceOwnerDX7::*g_createSurfaces)(const DDSURFACEDESC2*, DWORD);
  HRESULT (DeviceOwnerDX7::*g_present)(bool);
  int (DeviceOwnerDX7::*g_restoreLost)();
  void (CMouse::*g_mouseMessage)(HWND, UINT, WPARAM, LPARAM);

  bool Lost(IDirectDrawSurface7* surface) {
    return surface && surface->IsLost() != DD_OK;
  }

  // The monitor of the chosen graphics card; without a choice, the one the window is on.
  RECT Monitor(HWND window) {
    if (!IsRectEmpty(&g_monitorRectangleDX7)) {
      return g_monitorRectangleDX7;
    }
    MONITORINFO information = {sizeof(information)};
    GetMonitorInfoA(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), &information);
    return information.rcMonitor;
  }

  void Place(HWND window, int x, int y, int width, int height) {
    SetRect(&Rect, x, y, x + width, y + height);  // WindowProc's WM_GETMINMAXINFO keeps the window at this size
    SetWindowPos(window, HWND_NOTOPMOST, x, y, width, height, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
  }

  struct OwnerHook : DeviceOwnerDX7 {
    HRESULT CreateSurfacesDetour(const DDSURFACEDESC2* mode, DWORD flags) {
      g_covering = false;
      if (!(flags & 1)) {
        return (this->*g_createSurfaces)(mode, flags);
      }
      const RECT monitor = Monitor(this->window);
      int width = static_cast<int>(mode->dwWidth);
      int height = static_cast<int>(mode->dwHeight);
      if (const int longest = std::max(width, height); longest > kLargest) {
        width = MulDiv(width, kLargest, longest);
        height = MulDiv(height, kLargest, longest);
      }
      this->draw->SetCooperativeLevel(this->window, DDSCL_NORMAL | DDSCL_FPUSETUP | DDSCL_MULTITHREADED);
      ShowWindow(this->window, SW_SHOWNORMAL);
      // While `fullscreen` is still set, WindowProc does not present on WM_MOVE: there is no surface yet.
      Place(this->window, monitor.left, monitor.top, width, height);
      this->fullscreen = 0;
      const HRESULT result = (this->*g_createSurfaces)(mode, flags & ~1u);
      if (SUCCEEDED(result)) {
        g_covering = true;
        g_newSurfaces = true;
        Place(this->window, monitor.left, monitor.top, monitor.right - monitor.left, monitor.bottom - monitor.top);
        g_host->Log("%s: %lux%lu shown on the whole monitor, %ldx%ld", kName, this->width, this->height,
                    monitor.right - monitor.left, monitor.bottom - monitor.top);
      }
      return result;
    }

    HRESULT PresentDetour(bool wait) {
      if (g_covering && g_newSurfaces && this->device) {
        g_newSurfaces = false;
        this->device->SetRenderTarget(this->renderTarget, 0);
      }
      if (!g_covering || wait) {
        return (this->*g_present)(wait);
      }
      // Without a window the original keeps `destination` as it is set here.
      const HWND own = this->window;
      GetClientRect(own, &this->destination);
      this->window = nullptr;
      const HRESULT result = (this->*g_present)(wait);
      this->window = own;
      return result;
    }

    int RestoreLostDetour() {
      const int lost = (this->*g_restoreLost)();
      if (!lost || !g_covering || this->draw->TestCooperativeLevel() != DD_OK) {
        return lost;
      }
      if (Lost(this->primary) || Lost(this->backBuffer) || Lost(this->depthBuffer)) {
        this->draw->RestoreAllSurfaces();
      }
      this->surfacesLost = Lost(this->primary) || Lost(this->backBuffer) || Lost(this->depthBuffer);
      if (!this->surfacesLost) {
        g_restoreSurfaces = 1;  // the game's modes then draw every window again, and the login its background
      }
      return lost;
    }
  };

  struct MouseHook : CMouse {
    void MessageDetour(HWND source, UINT message, WPARAM keys, LPARAM position) {
      (this->*g_mouseMessage)(source, message, keys, position);
      RECT client;
      const DeviceOwnerDX7* owner = g_deviceOwnerDX7;
      if (message == WM_MOUSEMOVE && g_covering && owner && GetClientRect(hWnd, &client) && client.right > 0 && client.bottom > 0) {
        this->pendingX = MulDiv(this->pendingX, static_cast<int>(owner->width), client.right);
        this->pendingY = MulDiv(this->pendingY, static_cast<int>(owner->height), client.bottom);
      }
    }
  };
}

extern "C" __declspec(dllexport) bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  return ro::Hook(host, &DeviceOwnerDX7::CreateSurfaces, &OwnerHook::CreateSurfacesDetour, g_createSurfaces, kName) &&
         ro::Hook(host, &DeviceOwnerDX7::Present, &OwnerHook::PresentDetour, g_present, kName) &&
         ro::Hook(host, &DeviceOwnerDX7::RestoreLostSurfaces, &OwnerHook::RestoreLostDetour, g_restoreLost, kName) &&
         ro::Hook(host, &CMouse::Message, &MouseHook::MessageDetour, g_mouseMessage, kName);
}
