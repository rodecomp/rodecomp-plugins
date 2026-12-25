// Window and System plugins, in the lab room: the game window's own frame photographed around the scene, a window edge
// dragged through the game's WindowProc, the resolutions a start would use, DebugTools' chat commands, and MapDebug's
// overlays and inspector.
#include "WindowDemo.h"
#include "CameraDemo.h"
#include "OverlayApi.h"
#include "RoPlugin.h"
#include "../GameControl/ExtensionApi.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Application/Launcher.h"
#include "Client/Input/Mouse.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Session/Session.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Contents/Tables/MessageTable.h"
#include "Network/Packets/PacketLengths.h"
#include "Render/DX7/RenderSystemDX7.h"
#include "Render/Renderer.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Chat/UINewChatWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/GameSettings/GameSettingsUI.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dwmapi.h>
#include <string>
#include <vector>

namespace preview {
namespace {
  const RoHostApi* g_host;
  bool Is(const char* plugin, const char* name) { return std::strcmp(plugin, name) == 0; }
  bool Edited(const char* key) {
    char setting[96];
    const DWORD length = GetEnvironmentVariableA("RO_PREVIEW_SETTING", setting, sizeof(setting));
    return length && length < sizeof(setting) && Is(setting, key);
  }
  bool DragsEdges(const char* plugin) { return Is(plugin, "LiveResolution") && (Edited("DragResize") || Edited("DragShape")); }

  void Message(const char* title, const char* text) {
    g_windowMgr.AddMessageBox(text, 0, true, 0, 0, title, 360, 140, nullptr, false);
  }

  // A real graphics-page change (another resolution), then the confirmation the client asks before applying it.
  // LiveResolution's LookupMessage hook replaces the restart warning only for a change it can apply live.
  void Resolution() {
    // With no settings window open the plugin leaves the game's own text alone.
    const std::string restart = LookupMessage(MSI_GRAPHIC_SETTING_WARNING_RESTART);
    auto* settings = static_cast<CUIGameSettingsUI*>(g_windowMgr.EnsureWindow(WID_GAMESETTINGSUI));
    if (!settings || !settings->m_graphicsPage || !settings->m_graphicsPage->m_graphics) {
      Message("Graphics", "The client did not open its settings window.");
      return;
    }
    settings->m_tab->SelectIndex(3);  // Graphics
    auto& graphics = *settings->m_graphicsPage->m_graphics;
    graphics.m_pendingMode.width = graphics.m_mode.width == 1280 ? 1024 : 1280;
    graphics.m_pendingMode.height = graphics.m_mode.width == 1280 ? 768 : 720;
    char change[64];
    std::snprintf(change, sizeof(change), "%d x %d  >  %d x %d", graphics.m_mode.width, graphics.m_mode.height,
                  graphics.m_pendingMode.width, graphics.m_pendingMode.height);
    const std::string text = std::string("New resolution: ") + change + "\n\n^808080The game alone asks:\n" + restart +
                             "\n\n^0000FFWith this plugin it asks:\n" + LookupMessage(MSI_GRAPHIC_SETTING_WARNING_RESTART);
    // Beside each other, so that neither covers the other.
    settings->Move((std::max)(0, (g_renderer->viewport.width - settings->geometry.width - 16 - 380) / 2), settings->geometry.y);
    g_windowMgr.AddMessageBox(text.c_str(), 0, true, 0, 0, "Graphics", 380, 230, nullptr, false);
    g_windowMgr.rendered.back()->Move(settings->geometry.x + settings->geometry.width + 16, settings->geometry.y);
  }

  // What the plugin makes of resolutions a player may have saved: the function it applies at each start.
  void Limits() {
    const HMODULE module = GetModuleHandleA("MinResolution.dll");
    const auto limit = module ? reinterpret_cast<void (*)(int*, int*)>(GetProcAddress(module, "MinResolution_Limit")) : nullptr;
    if (!limit) return;
    std::string text = "Saved resolution > the game starts at";
    constexpr int saved[][2] = {{800, 600}, {800, 720}, {1920, 1080}, {3840, 2160}, {16000, 12000}};
    for (const auto& size : saved) {
      int width = size[0], height = size[1];
      limit(&width, &height);
      const bool changed = width != size[0] || height != size[1];
      char line[96];
      std::snprintf(line, sizeof(line), "\n^000000%d x %d  >  %s%d x %d%s", size[0], size[1], changed ? "^FF0000" : "^808080", width,
                    height, changed ? "  (changed)" : "");
      text += line;
    }
    g_windowMgr.AddMessageBox(text.c_str(), 0, true, 0, 0, "Resolution", 420, 200, nullptr, false);
  }

  // ---- MapDebug, through the actions it offers to tools: a terrain overlay with the model boxes, then the inspector. ----
  void Inspect(CGameMode& mode, unsigned elapsedMs) {
    static int shown = -1;
    static unsigned previous;
    if (elapsedMs < previous) shown = -1;
    previous = elapsedMs;
    if (UserInControl()) return;
    struct Action { const char* id; const char* arguments; };
    static constexpr Action phases[][3] = {
      {{"overlay", R"({"layer":"water","radius":12})"}, {"select_model", R"({"index":0})"}, {"gizmos", R"({"show":false,"boxes":"nearby"})"}},
      {{"overlay", R"({"layer":"water","radius":12})"}, {"select_model", R"({"index":0})"}, {"gizmos", R"({"show":true,"boxes":"nearby"})"}},
      {{"overlay", R"({"layer":"height","radius":12})"}, {"select_model", R"({"index":0})"}, {"gizmos", R"({"show":false,"boxes":"all"})"}},
    };
    const int phase = static_cast<int>(elapsedMs / 3000 % std::size(phases));
    if (phase == shown) return;
    shown = phase;
    const HMODULE module = GetModuleHandleA("MapDebug.dll");
    const auto get = module ? reinterpret_cast<gamecontrol::GetExtensionV2>(GetProcAddress(module, "GameControl_GetExtensionV2")) : nullptr;
    if (!get) return;
    const gamecontrol::ExtensionV2& extension = *get();
    for (const Action& action : phases[phase]) {
      for (unsigned i = 0; i < extension.actionCount; ++i) {
        if (std::strcmp(extension.actions[i].id, action.id)) continue;
        bool success = false;
        const char* reply = extension.actions[i].invoke(mode, action.id, action.arguments, &success);
        if (!success) g_host->Log("PreviewScene: MapDebug %s: %s", action.id, reply);
      }
    }
  }

  // ---- DebugTools: a chat line sent as Enter does, and a packet number looked up as the connection does. ----
  void ShowChat() {
    if (auto* chat = g_windowMgr.EnsureWindow(WID_CHATWND)) chat->Show(1);
  }
  void Type(const char* text) {
    if (g_windowMgr.chatWnd) g_windowMgr.chatWnd->m_chatEdit->SetText(text);
  }
  constexpr int kHotkeyGuide = WID_HOTKEYGUIDEWND;

  // What the manager never lets a preview do.
  const char* NotShown() {
    if (Edited("CrashCommand")) return "/crash makes the game crash on purpose.\nThe preview does not run it.";
    if (Edited("PingLog")) return "The game writes PingLog.txt in the client folder.\nNothing changes on screen, and the preview writes no log.";
    if (Edited("ResourceLog")) return "The game writes resources.log in the client folder.\nNothing changes on screen, and the preview writes no log.";
    return nullptr;
  }

  void Tools(CGameMode& mode, unsigned elapsedMs) {
    static unsigned previous, begin, step;
    if (elapsedMs < previous) begin = step = 0;
    previous = elapsedMs;
    if (const char* reason = NotShown()) {
      if (!step && elapsedMs >= 300) {
        ++step;
        Message("DebugTools", reason);
      }
      return;
    }
    const bool window = Edited("MakeWindowCommand"), packet = Edited("PacketErrors");
    if ((!window && !packet) || UserInControl()) return;
    const unsigned now = elapsedMs - begin;
    char command[32];
    std::snprintf(command, sizeof(command), "/makewindow %d", kHotkeyGuide);
    if (step == 0 && now >= 200) {
      ++step;
      ShowChat();
      if (window) Type(command);
    } else if (step == 1 && now >= 900) {
      ++step;
      if (window) {
        std::string parts[3];
        int type = 0;
        g_session.GetTalkType(command, &type, parts);
        mode.ExecuteTalkType(type, parts);
        Type("");
      } else {
        static int id = 0x7F00;  // the plugin reports each number once
        ++id;
        char line[80];
        std::snprintf(line, sizeof(line), "Preview: the server sends packet 0x%04X", id);
        g_windowMgr.SendNotice(UIM_PUSHINTOCHATHISTORY, reinterpret_cast<std::intptr_t>(line), 0xFFFFFF, 0, 0, 0);
        g_packetLengths.Lookup(id);
      }
    } else if (step == 2 && now >= 4500) {
      if (window) g_windowMgr.CloseWindow(kHotkeyGuide);
      step = 0;
      begin = elapsedMs;
    }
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

  // The visible window ends up `width` x `height`.
  void Photograph(HWND window, int width, int height) {
    if (!(GetWindowLongA(window, GWL_STYLE) & WS_CAPTION)) return;  // borderless: the game fills everything
    ShowWindow(window, SW_SHOWNOACTIVATE);
    // As it looks in play, with the focus.
    SendMessageA(window, WM_NCACTIVATE, TRUE, 0);
    RECT outer;
    Measure(window, outer);
    // The resize borders outside the visible window are extra.
    SetWindowPos(window, nullptr, 0, 0, width + (outer.right - outer.left) - (shot.frame.right - shot.frame.left),
                 height + (outer.bottom - outer.top) - (shot.frame.bottom - shot.frame.top),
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

  // `prepare` chooses the visible window's size once the window exists.
  template <class Prepare>
  void Capture(int viewportWidth, int viewportHeight, Prepare prepare) {
    Release();
    shot.viewportWidth = viewportWidth;
    shot.viewportHeight = viewportHeight;
    ++shot.revision;
    // InitApp's windowed style, as large as the screen: WindowFrame's Borderless acts on no smaller window. Photograph
    // gives it the size that is shown.
    constexpr DWORD style = WS_CLIPCHILDREN | WS_CAPTION | WS_MINIMIZEBOX;
    RECT rect{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    AdjustWindowRect(&rect, style, FALSE);
    // An owned window gets no taskbar button.
    const HWND owner = CreateWindowExA(0, "STATIC", nullptr, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, g_instance, nullptr);
    const HHOOK hook = SetWindowsHookExA(WH_CBT, &KeepHidden, nullptr, GetCurrentThreadId());
    const HWND window = hook ? CreateWindowExA(0, g_windowName, g_windowName, style, 0, 0, rect.right - rect.left,
                                               rect.bottom - rect.top, owner, nullptr, g_instance, nullptr) : nullptr;
    if (window) {
      // The class procedure ends the preview when its window is destroyed; this one is only a photograph.
      SetWindowLongPtrA(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&DefWindowProcA));
      const SIZE size = prepare(window);
      Photograph(window, size.cx, size.cy);
      const LONG created = GetWindowLongA(window, GWL_STYLE);
      DestroyWindow(window);
      static LONG reported;
      if (!shot.pixels || created != reported)
        g_host->Log("PreviewScene: window frame %s, style %08lX", shot.pixels ? "captured" : created & WS_CAPTION ? "capture failed" : "none (borderless)", created);
      reported = created;
    } else {
      g_host->Log("PreviewScene: cannot create the framed window (%lu)", GetLastError());
    }
    if (hook) UnhookWindowsHookEx(hook);
    if (owner) DestroyWindow(owner);
  }

  // ---- LiveResolution's DragResize: the pointer pulls a corner, then the right edge, then the bottom one. ----
  // The game's WindowProc (with WindowFrame's hook) says whether the frame can be dragged there and what size a drag
  // gives, at full size; the window is then shown at the scale that fits the preview.
  struct Drag {
    std::vector<std::uint32_t> image;
    int width, height;
    int step;  // the last one drawn
    unsigned elapsed;
    unsigned revision;
  } drag;

  constexpr int kPull = 1300, kStep = 100;  // ms per pull, ms between two drawings
  constexpr int kGameHeight = 800;
  constexpr double kRoom = 1.4;  // the largest a pull makes the window
  constexpr std::uint32_t kDesktop = 0xFF24303C;

  void DrawDrag(int viewportWidth, int viewportHeight) {
    const int step = static_cast<int>(drag.elapsed / kStep % (3 * kPull / kStep));
    if (drag.step == step && drag.width == viewportWidth && drag.height == viewportHeight) return;
    drag.step = step;
    const int at = step * kStep, pull = at / kPull;
    const double progress = (std::min)(1.0, (at % kPull) / 700.0);
    constexpr int edges[] = {WMSZ_BOTTOMRIGHT, WMSZ_RIGHT, WMSZ_BOTTOM};
    const int edge = edges[pull];
    const int gameWidth = kGameHeight * viewportWidth / viewportHeight;
    const int margin = viewportHeight * 3 / 100;
    const double scale = (viewportHeight - 2 * margin - GetSystemMetrics(SM_CYCAPTION)) / (kRoom * kGameHeight);
    // Mostly sideways: a corner that keeps the proportions does not follow it.
    const int moveX = edge == WMSZ_BOTTOM ? 0 : static_cast<int>(gameWidth * 0.38 * progress);
    const int moveY = edge == WMSZ_RIGHT ? 0 : static_cast<int>(kGameHeight * (edge == WMSZ_BOTTOM ? 0.38 : 0.05) * progress);
    SIZE shown{};
    Capture(viewportWidth, viewportHeight, [&](HWND window) {
      RECT outer, extra{};
      GetWindowRect(window, &outer);
      AdjustWindowRectEx(&extra, GetWindowLongA(window, GWL_STYLE), FALSE, GetWindowLongA(window, GWL_EXSTYLE));
      const POINT grip{edge == WMSZ_BOTTOM ? (outer.left + outer.right) / 2 : outer.right - 2,
                       edge == WMSZ_RIGHT ? (outer.top + outer.bottom) / 2 : outer.bottom - 2};
      RECT rect{0, 0, gameWidth + extra.right - extra.left, kGameHeight + extra.bottom - extra.top};
      // Both answers are about the game's main window: this one, for the two calls.
      const HWND game = hWnd;
      hWnd = window;
      const LRESULT hit = WindowProc(window, WM_NCHITTEST, 0, MAKELPARAM(grip.x, grip.y));
      if (hit >= HTLEFT && hit <= HTBOTTOMRIGHT) {
        rect.right += moveX;
        rect.bottom += moveY;
        WindowProc(window, WM_SIZING, edge, reinterpret_cast<LPARAM>(&rect));
      }
      hWnd = game;
      shown = {static_cast<LONG>((rect.right - (extra.right - extra.left)) * scale),
               static_cast<LONG>((rect.bottom - (extra.bottom - extra.top)) * scale) + GetSystemMetrics(SM_CYCAPTION)};
      return shown;
    });
    // The desktop around the window, its frame, and a hole where the game shows.
    drag.width = viewportWidth;
    drag.height = viewportHeight;
    drag.image.assign(static_cast<std::size_t>(viewportWidth) * viewportHeight, kDesktop);
    ++drag.revision;
    if (!shot.pixels) return;
    const RECT& f = shot.frame;
    const RECT& c = shot.client;
    for (int y = f.top; y < f.bottom; ++y) {
      const int row = y - f.top + margin;
      if (row >= viewportHeight) break;
      for (int x = f.left; x < f.right; ++x) {
        const int column = x - f.left + margin;
        if (column >= viewportWidth) break;
        const bool inside = x >= c.left && x < c.right && y >= c.top && y < c.bottom;
        drag.image[static_cast<std::size_t>(row) * viewportWidth + column] = inside ? 0 : shot.pixels[y * shot.width + x];
      }
    }
    if (UserInControl()) return;
    // The pointer is where the hand moved it, whether or not the window followed.
    const int width = static_cast<int>((gameWidth + moveX) * scale), height = static_cast<int>((kGameHeight + moveY) * scale);
    g_mouse.active = 1;
    // Also the current position: the cursor is drawn right after this, in the same frame as the window it pulls.
    g_mouse.x = g_mouse.pendingX = margin + (edge == WMSZ_BOTTOM ? width / 2 : width);
    g_mouse.y = g_mouse.pendingY = margin + GetSystemMetrics(SM_CYCAPTION) + (edge == WMSZ_RIGHT ? height / 2 : height);
  }
}

void InitWindowDemo(const RoHostApi* host) { g_host = host; }

bool FramesWindow(const char* plugin) { return Is(plugin, "WindowFrame") || Is(plugin, "WindowIcon") || DragsEdges(plugin); }

bool WindowOverlay(int index, int viewportWidth, int viewportHeight, Overlay* out) {
  if (DragsEdges("LiveResolution") && GetModuleHandleA("LiveResolution.dll")) {
    if (index) return false;
    DrawDrag(viewportWidth, viewportHeight);
    *out = {0, 0, viewportWidth, viewportHeight, drag.image.data(), viewportWidth, drag.revision};
    return true;
  }
  static unsigned edit;
  const HMODULE frame = GetModuleHandleA("WindowFrame.dll");
  const auto edits = frame ? reinterpret_cast<unsigned (*)()>(GetProcAddress(frame, "WindowFrame_PreviewEdit")) : nullptr;
  const unsigned now = edits ? edits() : 0;
  if (shot.viewportWidth != viewportWidth || shot.viewportHeight != viewportHeight || edit != now) {
    edit = now;
    Capture(viewportWidth, viewportHeight, [&](HWND) { return SIZE{viewportWidth, viewportHeight}; });
  }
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
  g_windowMgr.CloseWindow(WID_MINIMAPZOOMWND);
  if (elapsedMs < previous) {  // the scene restarted, maybe with another icon
    done = false;
    Release();
    drag.step = -1;
  }
  previous = elapsedMs;
  if (!UserInControl()) drag.elapsed = elapsedMs;
  if (Is(plugin, "DebugTools")) {
    if (mode->scene) Tools(*mode, elapsedMs);
    return;
  }
  if (Is(plugin, "MapDebug")) {
    if (mode->scene) Inspect(*mode, elapsedMs);
    return;
  }
  if (DragsEdges(plugin)) return;
  if (done || elapsedMs < 600 || !mode->scene) return;
  done = true;
  if (Is(plugin, "LiveResolution")) Resolution();
  else if (Is(plugin, "MinResolution")) Limits();
}
}
