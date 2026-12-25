// Hooks InitApp's only window creation once for all four settings. InitApp calls CreateWindowExA directly (no exe
// function wraps it), so user32's CreateWindowExA is hooked and only the call with the game's window class
// (g_windowName, the pointer InitApp registers) is changed:
// - MiniTitle: adds WS_EX_TOOLWINDOW to the extended style.
// - Borderless: when the window InitApp asks for (outer size) is at least the screen size, it becomes a WS_POPUP |
//   WS_VISIBLE window at 0,0 exactly the size of the screen, as WARP's BorderlessFSW code before CreateWindowExA did.
//   SysMenu then leaves it alone. The process is made DPI aware (SetProcessDPIAware) first, as WARP BorderlessFSW_IAT
//   does, so on a scaled display the screen size is the real pixel size and the popup covers the whole screen.
// - SysMenu: gives the windowed client WS_OVERLAPPEDWINDOW (InitApp's style is inline, so the outer size InitApp computed
//   with AdjustWindowRect is grown by the new frame's extra border). WindowProc (hooked only for SysMenu):
//   - WM_GETMINMAXINFO: the original pins both the minimum and the maximum track size to InitApp's window rectangle
//     (Rect). In a window the default maximum is kept, so maximize can work; with a sizing callback (a dependent
//     plugin resizes the game) the minimum is the callback's too. RenderSystemHolder::IsWindowed() answers true in
//     *full screen* (CRenderSystemDX9: presentation.Windowed == 0), hence FullScreen() / InWindow() here.
//   - SC_MINIMIZE/SC_MOUSEMENU/SC_RESTORE/SC_MONITORPOWER: the original swallows them in full screen; there they are
//     handed to DefWindowProcA (minimizing a full-screen client). In a window the original already passes them on.
//   - In a window the frame is Windows' own: WM_NCHITTEST, WM_SETCURSOR over the frame, SC_MOVE (the original runs its
//     own drag loop for it) and SC_SIZE (the original swallows unknown system commands) go to DefWindowProcA. The edges
//     only resize with a dependent plugin's sizing callback; without one they answer HTBORDER (no stretched game).
//   - For dependent plugins (WindowFrameApi.h), in a window: WM_SIZING, the end of a resize (WM_EXITSIZEMOVE, a
//     restore) and maximize (SC_MAXIMIZE, a double-click on the title bar) go to their callbacks.
// - Title: InitApp passes g_windowName as the title, so after creation a non-empty Title replaces it.
// Restart-only: the main window's style, size and title are set when InitApp creates it at startup, and SetProcessDPIAware cannot be undone.
// In a preview the switches also change live (PreviewSettingV1): PreviewScene creates a window like InitApp's for each picture of the frame.
#include "RoPlugin.h"
#include "WindowFrameApi.h"

#include "../../System/PreviewScene/ProviderApi.h"

#include "Client/Application/ApplicationWindow.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Render/DeviceContext/DCSurface.h"

#include <intrin.h>
#include <windows.h>

namespace {
  constexpr const char* kName = "WindowFrame";

  constexpr DWORD kSysMenuStyle = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;

  const char* g_title;  // host-owned, valid for the life of the process; "" keeps the game's title
  bool g_miniTitle;
  bool g_sysMenu;
  bool g_borderless;
  struct Switches {
    bool miniTitle, sysMenu, borderless;
  } g_initial;             // as the settings gave them, for a preview's Restore
  unsigned g_previewEdit;  // counts a preview's live changes

  decltype(&::CreateWindowExA) g_originalCreate;
  decltype(&WindowProc) g_originalWindowProc;
  // The exe's GetRenderSystemHolder: the header's inline copy would have its own empty static in this DLL.
  RenderSystemHolder* (*g_getRenderSystemHolder)();

  // Each callback remembers the DLL that registered it, so WindowFrame_RemoveAll clears only the caller's.
  WindowFrameSizingCallback g_onSizing;
  WindowFrameResizedCallback g_onResized;
  WindowFrameMaximizeCallback g_onMaximize;
  HMODULE g_sizingOwner;
  HMODULE g_resizedOwner;
  HMODULE g_maximizeOwner;

  HMODULE Caller(void* address) { return ro::CallerModule(address); }

  void ReportClientSize(HWND window) {
    RECT client;
    if (g_onResized && GetClientRect(window, &client)) {
      g_onResized(client.right, client.bottom);
    }
  }

  // The game's own name for it is IsWindowed(), but it answers true in full screen (see the header comment).
  bool FullScreen() {
    RenderSystemHolder* holder = g_getRenderSystemHolder();
    return holder && holder->IsWindowed();
  }

  bool InWindow() {
    RenderSystemHolder* holder = g_getRenderSystemHolder();
    return holder && holder->system && !holder->IsWindowed();
  }

  HWND WINAPI CreateWindowExHook(
    DWORD extendedStyle, LPCSTR className, LPCSTR title, DWORD style, int x, int y, int width, int height, HWND parent, HMENU menu,
    HINSTANCE instance, LPVOID parameter
  ) {
    if (className != g_windowName) {
      return g_originalCreate(extendedStyle, className, title, style, x, y, width, height, parent, menu, instance, parameter);
    }
    if (g_miniTitle) {
      extendedStyle |= WS_EX_TOOLWINDOW;
    }
    bool borderless = false;
    if (g_borderless) {
      SetProcessDPIAware();
      const int screenWidth = GetSystemMetrics(SM_CXSCREEN);
      const int screenHeight = GetSystemMetrics(SM_CYSCREEN);
      if (width >= screenWidth && height >= screenHeight) {
        style = WS_POPUP | WS_VISIBLE;
        x = 0;
        y = 0;
        width = screenWidth;
        height = screenHeight;
        borderless = true;
      }
    }
    if (g_sysMenu && !borderless && style != WS_POPUP) {
      RECT before{0, 0, 0, 0};
      RECT after{0, 0, 0, 0};
      AdjustWindowRect(&before, style, FALSE);
      AdjustWindowRect(&after, kSysMenuStyle, FALSE);
      width += (after.right - after.left) - (before.right - before.left);
      height += (after.bottom - after.top) - (before.bottom - before.top);
      style = kSysMenuStyle;
    }
    HWND window = g_originalCreate(extendedStyle, className, title, style, x, y, width, height, parent, menu, instance, parameter);
    if (window && g_title[0]) {
      SetWindowTextA(window, g_title);
    }
    return window;
  }

  // The parts of the frame that resize the window.
  bool SizingEdge(LRESULT hit) {
    return hit >= HTLEFT && hit <= HTBOTTOMRIGHT;
  }

  LRESULT CALLBACK WindowProcHook(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    // The frame is Windows' own: hit-testing, its cursors and its move/size loop. The original swallows WM_SETCURSOR
    // and every system command it does not know (SC_SIZE), and runs its own drag for SC_MOVE in a window.
    if (InWindow()) {
      if (message == WM_NCHITTEST) {
        const LRESULT hit = DefWindowProcA(window, message, wParam, lParam);
        // Edges only resize when a dependent plugin resizes the game with them; otherwise the game would be stretched.
        return SizingEdge(hit) && !g_onSizing ? HTBORDER : hit;
      }
      if (message == WM_SETCURSOR && LOWORD(lParam) != HTCLIENT) {
        return DefWindowProcA(window, message, wParam, lParam);
      }
      if (message == WM_SYSCOMMAND && ((wParam & 0xFFF0) == SC_MOVE || ((wParam & 0xFFF0) == SC_SIZE && g_onSizing))) {
        return DefWindowProcA(window, message, wParam, lParam);
      }
    }
    if (message == WM_GETMINMAXINFO) {
      MINMAXINFO* info = reinterpret_cast<MINMAXINFO*>(lParam);
      const POINT minTrackSize = info->ptMinTrackSize;
      const POINT maxTrackSize = info->ptMaxTrackSize;
      LRESULT result = g_originalWindowProc(window, message, wParam, lParam);
      if (hWnd && InWindow()) {
        info->ptMaxTrackSize = maxTrackSize;
        if (g_onSizing) {
          // The sizing callback bounds the size while dragging; Windows' own minimum is the floor here.
          info->ptMinTrackSize = minTrackSize;
        }
      }
      return result;
    }
    if (message == WM_SIZING && g_onSizing && InWindow()) {
      g_onSizing(static_cast<int>(wParam), reinterpret_cast<RECT*>(lParam));
      return TRUE;
    }
    if (message == WM_EXITSIZEMOVE && InWindow()) {
      const LRESULT result = g_originalWindowProc(window, message, wParam, lParam);
      ReportClientSize(window);
      return result;
    }
    if (message == WM_NCLBUTTONDBLCLK && wParam == HTCAPTION && g_onMaximize && InWindow()) {
      if (IsZoomed(window)) {
        ShowWindow(window, SW_RESTORE);
        ReportClientSize(window);
      } else {
        g_onMaximize();
      }
      return 0;
    }
    if (message == WM_SYSCOMMAND) {
      switch (wParam & 0xFFF0) {
      case SC_MAXIMIZE:
        if (g_onMaximize && InWindow()) {
          g_onMaximize();
          return 0;
        }
        break;
      case SC_RESTORE:
        if (g_onResized && InWindow()) {
          const LRESULT result = DefWindowProcA(window, message, wParam, lParam);
          ReportClientSize(window);
          return result;
        }
        if (FullScreen()) {
          return DefWindowProcA(window, message, wParam, lParam);
        }
        break;
      case SC_MINIMIZE:
      case SC_MOUSEMENU:
      case SC_MONITORPOWER:
        if (FullScreen()) {
          return DefWindowProcA(window, message, wParam, lParam);
        }
        break;
      }
    }
    return g_originalWindowProc(window, message, wParam, lParam);
  }
}

WINDOWFRAME_API bool WindowFrame_Resizable() {
  return g_sysMenu;
}

WINDOWFRAME_API void WindowFrame_OnSizing(WindowFrameSizingCallback callback) {
  g_onSizing = callback;
  g_sizingOwner = Caller(_ReturnAddress());
}

WINDOWFRAME_API void WindowFrame_OnResized(WindowFrameResizedCallback callback) {
  g_onResized = callback;
  g_resizedOwner = Caller(_ReturnAddress());
}

WINDOWFRAME_API void WindowFrame_OnMaximize(WindowFrameMaximizeCallback callback) {
  g_onMaximize = callback;
  g_maximizeOwner = Caller(_ReturnAddress());
}

WINDOWFRAME_API void WindowFrame_RemoveAll() {
  const HMODULE owner = Caller(_ReturnAddress());
  if (g_sizingOwner == owner) {
    g_onSizing = nullptr;
    g_sizingOwner = nullptr;
  }
  if (g_resizedOwner == owner) {
    g_onResized = nullptr;
    g_resizedOwner = nullptr;
  }
  if (g_maximizeOwner == owner) {
    g_onMaximize = nullptr;
    g_maximizeOwner = nullptr;
  }
}

RO_PLUGIN_EXPORT bool PreviewSettingV1(CGameMode*, const char* key, int value, bool reset) {
  if (reset) {
    g_miniTitle = g_initial.miniTitle;
    g_sysMenu = g_initial.sysMenu;
    g_borderless = g_initial.borderless;
  } else if (!key || value < 0 || value > 1) {
    return false;
  } else if (!std::strcmp(key, "MiniTitle")) {
    g_miniTitle = value != 0;
  } else if (!std::strcmp(key, "SysMenu")) {
    g_sysMenu = value != 0;
  } else if (!std::strcmp(key, "Borderless")) {
    g_borderless = value != 0;
  } else {
    return false;
  }
  ++g_previewEdit;
  return true;
}

// PreviewScene takes a new picture of the frame when this changes.
RO_PLUGIN_EXPORT unsigned WindowFrame_PreviewEdit() {
  return g_previewEdit;
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_title = host->SettingString(kName, "Title");
  g_miniTitle = host->SettingBool(kName, "MiniTitle");
  g_sysMenu = host->SettingBool(kName, "SysMenu");
  g_borderless = host->SettingBool(kName, "Borderless");
  g_initial = {g_miniTitle, g_sysMenu, g_borderless};
  const bool frame = g_sysMenu || preview::Interactive();
  if (!g_title[0] && !g_miniTitle && !frame && !g_borderless) {
    host->Log("%s: Title is empty and MiniTitle, SysMenu and Borderless are off, nothing to do", kName);
    return true;
  }
  if (g_title[0]) {
    host->Log("%s: title \"%s\"", kName, g_title);
  }
  if (frame) {
    g_getRenderSystemHolder = reinterpret_cast<RenderSystemHolder* (*)()>(host->Resolve("?GetRenderSystemHolder@@YAPAURenderSystemHolder@@XZ"));
    if (!g_getRenderSystemHolder) {
      host->Log("%s: no exe function named GetRenderSystemHolder", kName);
      return false;
    }
  }
  return ro::HookSystem(host, "user32.dll", "CreateWindowExA", &CreateWindowExHook, g_originalCreate, kName) &&
         (!frame || ro::Hook(host, &WindowProc, &WindowProcHook, g_originalWindowProc, kName));
}
