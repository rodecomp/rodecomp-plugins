// InitApp creates the main window with a direct CreateWindowExA call (no exe function wraps it), so user32's
// CreateWindowExA is hooked for both settings and only the call with the game's window class (g_windowName, the
// pointer InitApp registers) is changed; after the original creates the window, the icon is set on its class and
// title bar/taskbar entry:
// - Icon empty: icon 123 from this DLL's resources (icon.rc), since the exe has no resource section, so InitApp's
//   LoadIconA(123) finds nothing (WARP RestoreIcon).
// - Icon a path: the icon loaded from that .ico file (WARP CustomIcon); if it cannot be loaded, the window keeps the
//   game's own icon and the failure is logged.
// Loaded into a running game, it sets the icon of the window that is already open; unloading puts the game's icons back.
#include "RoPlugin.h"

#include "Client/Application/ApplicationWindow.h"
#include "Contents/Configuration/ServiceConfiguration.h"

namespace {
  constexpr const char* kName = "WindowIcon";

  const RoHostApi* g_host;
  decltype(&::CreateWindowExA) g_original;
  const wchar_t* g_icon;  // absolute path or empty, host-owned, valid for the life of the process
  const char* g_iconName;  // the same path in UTF-8, for the log

  // One icon size: ours, and what the window class and the main window had.
  struct Icon {
    int metric, classIndex, windowIndex;
    HICON own;
    LONG_PTR classIcon;
    LPARAM windowIcon;
  };
  Icon g_icons[] = {{SM_CXICON, GCLP_HICON, ICON_BIG}, {SM_CXSMICON, GCLP_HICONSM, ICON_SMALL}};
  bool g_applied;  // to the main window, which is always the first

  HICON LoadWindowIcon(int sizeMetric) {
    const int size = GetSystemMetrics(sizeMetric);
    if (*g_icon) {
      return static_cast<HICON>(LoadImageW(nullptr, g_icon, IMAGE_ICON, size, size, LR_LOADFROMFILE));
    }
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&LoadWindowIcon), &self);
    return static_cast<HICON>(LoadImageA(self, MAKEINTRESOURCEA(123), IMAGE_ICON, size, size, 0));
  }

  void SetIcons(HWND window) {
    for (Icon& icon : g_icons) {
      if (!icon.own && !(icon.own = LoadWindowIcon(icon.metric))) {
        continue;
      }
      const LONG_PTR classIcon = SetClassLongPtrA(window, icon.classIndex, reinterpret_cast<LONG_PTR>(icon.own));
      const LPARAM windowIcon = SendMessageA(window, WM_SETICON, icon.windowIndex, reinterpret_cast<LPARAM>(icon.own));
      if (!g_applied) {
        icon.classIcon = classIcon;
        icon.windowIcon = windowIcon;
      }
    }
    if (!g_icons[0].own && !g_icons[1].own) {
      g_host->Log("%s: cannot load icon %s", kName, *g_icon ? g_iconName : "123 (built-in)");
    }
    g_applied = true;
  }

  HWND WINAPI CreateWindowWithIcon(DWORD extendedStyle, LPCSTR className, LPCSTR title, DWORD style, int x, int y,
                                   int width, int height, HWND parent, HMENU menu, HINSTANCE instance, LPVOID parameter) {
    HWND window = g_original(extendedStyle, className, title, style, x, y, width, height, parent, menu, instance, parameter);
    if (window && className == g_windowName) {
      SetIcons(window);
    }
    return window;
  }
}

RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  for (Icon& icon : g_icons) {
    if (icon.own) {
      SetClassLongPtrA(hWnd, icon.classIndex, icon.classIcon);
      SendMessageA(hWnd, WM_SETICON, icon.windowIndex, icon.windowIcon);
      DestroyIcon(icon.own);
    }
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  if (host->version < 7) {
    host->Log("%s: needs RoPluginHost API 7 for path settings, found %u", kName, host->version);
    return false;
  }
  g_icon = host->SettingPath(kName, "Icon");
  g_iconName = host->SettingString(kName, "Icon");
  host->Log("%s: icon %s", kName, *g_icon ? g_iconName : "built-in");
  if (!ro::HookSystem(host, "user32.dll", "CreateWindowExA", &CreateWindowWithIcon, g_original, kName)) {
    return false;
  }
  if (hWnd) {  // the game is running: its window is open
    SetIcons(hWnd);
  }
  return true;
}
