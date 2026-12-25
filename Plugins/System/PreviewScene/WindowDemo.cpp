#include "WindowDemo.h"
#include "OverlayApi.h"
#include "RoPlugin.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Application/Launcher.h"
#include "Client/Mode/CGameMode.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Contents/Tables/MessageTable.h"
#include "Render/DX7/RenderSystemDX7.h"
#include "Render/Renderer.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/GameSettings/GameSettingsUI.h"
#include "UI/Window/UIWindowMgr.h"

#include <cstdio>
#include <cstring>
#include <dwmapi.h>

namespace preview {
namespace {
  const RoHostApi* g_host;
  bool Is(const char* plugin, const char* name) { return std::strcmp(plugin, name) == 0; }

  void Message(const char* title, const char* text) {
    g_windowMgr.AddMessageBox(text, 0, true, 0, 0, title, 360, 140, nullptr, false);
  }

  // A real graphics-page change (another resolution), then the confirmation the client asks before applying it.
  // LiveResolution's LookupMessage hook replaces the restart warning only for a change it can apply live.
  void Resolution() {
    auto* settings = static_cast<CUIGameSettingsUI*>(g_windowMgr.EnsureWindow(WID_GAMESETTINGSUI));
    if (!settings || !settings->m_graphicsPage || !settings->m_graphicsPage->m_graphics) {
      Message("Graphics", "The client did not open its settings window.");
      return;
    }
    auto& graphics = *settings->m_graphicsPage->m_graphics;
    graphics.m_pendingMode.width = graphics.m_mode.width == 1280 ? 1024 : 1280;
    graphics.m_pendingMode.height = graphics.m_mode.width == 1280 ? 768 : 720;
    Message("Graphics", LookupMessage(MSI_GRAPHIC_SETTING_WARNING_RESTART));
  }

  // The size the client derived from the player's saved WIDTH/HEIGHT at startup, with MinResolution's limits.
  void Limits() {
    char text[256];
    const HMODULE module = GetModuleHandleA("MinResolution.dll");
    const auto smallest = module ? reinterpret_cast<int (*)()>(GetProcAddress(module, "MinResolution_SmallestHeight")) : nullptr;
    const auto width = module ? reinterpret_cast<int (*)()>(GetProcAddress(module, "MinResolution_MinWidth")) : nullptr;
    if (smallest && width)
      std::snprintf(text, sizeof(text), "Startup resolution: %d x %d\nHeights below %d fall back to %d pixels wide.",
                    g_configuredScreenWidth, g_configuredScreenHeight, smallest(), width());
    else
      std::snprintf(text, sizeof(text), "Startup resolution: %d x %d", g_configuredScreenWidth, g_configuredScreenHeight);
    Message("Resolution", text);
  }

  // ---- The real window frame. ----
  // The preview's own window is a borderless child, so the frame is photographed from a second window: created by
  // the call InitApp makes (WindowFrame and WindowIcon hook it by g_windowName), never visible to the player.
  struct Shot {
    HDC dc;
    HBITMAP image;
    HGDIOBJ previous;
    std::uint32_t* pixels;
    int width, height;   // the bitmap: the whole window with its invisible resize borders
    RECT frame, client;  // the visible window and its client area, inside the bitmap
    int viewportWidth, viewportHeight;
    unsigned revision;
  } shot;

  // Runs before the new window can appear or take the focus (Borderless creates it WS_VISIBLE).
  LRESULT CALLBACK KeepHidden(int code, WPARAM window, LPARAM data) {
    if (code == HCBT_ACTIVATE) return 1;
    if (code == HCBT_CREATEWND) {
      const BOOL cloak = TRUE;
      DwmSetWindowAttribute(reinterpret_cast<HWND>(window), DWMWA_CLOAK, &cloak, sizeof(cloak));
      auto* create = reinterpret_cast<CBT_CREATEWNDA*>(data)->lpcs;
      create->x = create->y = -32000;
    }
    return CallNextHookEx(nullptr, code, window, data);
  }

  void Release() {
    if (shot.dc) {
      SelectObject(shot.dc, shot.previous);
      DeleteDC(shot.dc);
    }
    if (shot.image) DeleteObject(shot.image);
    const unsigned revision = shot.revision;
    shot = {};
    shot.revision = revision;
  }

  void Measure(HWND window, RECT& outer) {
    GetWindowRect(window, &outer);
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &shot.frame, sizeof(shot.frame)))) shot.frame = outer;
  }

  void Photograph(HWND window, int viewportWidth, int viewportHeight) {
    if (!(GetWindowLongA(window, GWL_STYLE) & WS_CAPTION)) return;  // borderless: the game fills everything
    ShowWindow(window, SW_SHOWNOACTIVATE);
    // As it looks in play, with the focus.
    SendMessageA(window, WM_NCACTIVATE, TRUE, 0);
    RECT outer;
    Measure(window, outer);
    // The visible window takes the whole preview; the resize borders outside it are extra.
    SetWindowPos(window, nullptr, 0, 0, viewportWidth + (outer.right - outer.left) - (shot.frame.right - shot.frame.left),
                 viewportHeight + (outer.bottom - outer.top) - (shot.frame.bottom - shot.frame.top),
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    Measure(window, outer);
    POINT origin{};
    GetClientRect(window, &shot.client);
    ClientToScreen(window, &origin);
    OffsetRect(&shot.client, origin.x - outer.left, origin.y - outer.top);
    OffsetRect(&shot.frame, -outer.left, -outer.top);
    shot.width = outer.right - outer.left;
    shot.height = outer.bottom - outer.top;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = shot.width;
    info.bmiHeader.biHeight = -shot.height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    shot.dc = CreateCompatibleDC(nullptr);
    shot.image = CreateDIBSection(shot.dc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&shot.pixels), nullptr, 0);
    if (!shot.image) return;
    shot.previous = SelectObject(shot.dc, shot.image);
    if (!PrintWindow(window, shot.dc, PW_RENDERFULLCONTENT)) {
      shot.pixels = nullptr;
      return;
    }
    GdiFlush();
    for (int i = 0; i < shot.width * shot.height; ++i) shot.pixels[i] |= 0xFF000000;
  }

  void Capture(int viewportWidth, int viewportHeight) {
    Release();
    shot.viewportWidth = viewportWidth;
    shot.viewportHeight = viewportHeight;
    ++shot.revision;
    // InitApp's windowed style. WindowFrame's Borderless only acts on a window as large as the screen.
    constexpr DWORD style = WS_CLIPCHILDREN | WS_CAPTION | WS_MINIMIZEBOX;
    RECT rect{0, 0, viewportWidth, viewportHeight};
    if (g_host->PluginVersion("WindowFrame") && g_host->SettingBool("WindowFrame", "Borderless"))
      rect = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    AdjustWindowRect(&rect, style, FALSE);
    // An owned window gets no taskbar button.
    const HWND owner = CreateWindowExA(0, "STATIC", nullptr, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, g_instance, nullptr);
    const HHOOK hook = SetWindowsHookExA(WH_CBT, &KeepHidden, nullptr, GetCurrentThreadId());
    const HWND window = hook ? CreateWindowExA(0, g_windowName, g_windowName, style, 0, 0, rect.right - rect.left,
                                               rect.bottom - rect.top, owner, nullptr, g_instance, nullptr) : nullptr;
    if (window) {
      // The class procedure ends the preview when its window is destroyed; this one is only a photograph.
      SetWindowLongPtrA(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&DefWindowProcA));
      Photograph(window, viewportWidth, viewportHeight);
      const LONG created = GetWindowLongA(window, GWL_STYLE);
      DestroyWindow(window);
      g_host->Log("PreviewScene: window frame %s, style %08lX", shot.pixels ? "captured" : created & WS_CAPTION ? "capture failed" : "none (borderless)", created);
    } else {
      g_host->Log("PreviewScene: cannot create the framed window (%lu)", GetLastError());
    }
    if (hook) UnhookWindowsHookEx(hook);
    if (owner) DestroyWindow(owner);
  }
}

void InitWindowDemo(const RoHostApi* host) { g_host = host; }

bool FramesWindow(const char* plugin) { return Is(plugin, "WindowFrame") || Is(plugin, "WindowIcon"); }

bool WindowOverlay(int index, int viewportWidth, int viewportHeight, Overlay* out) {
  if (shot.viewportWidth != viewportWidth || shot.viewportHeight != viewportHeight) Capture(viewportWidth, viewportHeight);
  if (!shot.pixels || index > 3) return false;
  const RECT& f = shot.frame;
  const RECT& c = shot.client;
  const RECT parts[] = {{f.left, f.top, f.right, c.top}, {f.left, c.top, c.left, c.bottom},
                        {c.right, c.top, f.right, c.bottom}, {f.left, c.bottom, f.right, f.bottom}};
  const RECT& part = parts[index];
  *out = {part.left - f.left, part.top - f.top, part.right - part.left, part.bottom - part.top,
          shot.pixels + part.top * shot.width + part.left, shot.width, shot.revision};
  return true;
}

void WindowDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs) {
  static bool done;
  static unsigned previous;
  if (elapsedMs < previous) {  // the scene restarted, maybe with another icon
    done = false;
    Release();
  }
  previous = elapsedMs;
  if (done || elapsedMs < 600 || !mode->scene) return;
  done = true;
  if (Is(plugin, "LiveResolution")) Resolution();
  else if (Is(plugin, "MinResolution")) Limits();
}
}
