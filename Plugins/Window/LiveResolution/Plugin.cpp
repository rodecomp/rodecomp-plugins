// Applies a new resolution or full screen on/off from Settings > Graphics while the game runs, instead of the game's
// quit-and-restart. CUIGraphicsPage::ApplySettings (hooked) stores the new mode and, when the graphics page changed,
// sets g_restartClient, closes the connection and quits; its only caller, CUIGameSettingsUI::OnApply (inlined into the
// Apply button's lambda, not hookable), first asks MSI_GRAPHIC_SETTING_WARNING_RESTART.
// - ApplySettings: when only the mode or full screen changed (same graphics API and adapter), the detour stores them
//   the way the original does (the globals are also what the game saves on exit), then resizes in place: the window is
//   restyled and sized as InitApp creates it (after Rect, InitApp's window rectangle, which WindowProc's
//   WM_GETMINMAXINFO pins the window to), the render system is resized (below), CRenderer::SetSize recomputes the
//   viewport and projection, and the UI follows (UIWindowMgr's cached screen size, full-screen windows, windows left
//   outside the screen). Anything else, a window Windows keeps smaller than the mode, or a resize that fails, goes to
//   the original (restart).
// - LookupMessage (hooked): while the graphics page has only such a change, the restart warning is replaced by the
//   game's plain "apply these settings?" message, MSI_GRAPHIC_SETTING_APPLY.
// - DragResize (setting, off by default): WindowFrame owns the game window's WindowProc hook and its resizable frame,
//   so this uses WindowFrame's API (a required dependency) and only when that frame is on. While an edge is dragged
//   (WM_SIZING) DragShape decides the proportions: the game's current width / height ratio kept, kept only from the
//   corners, or free. The size stays at least the smallest the game keeps at its next start: 640 x 664
//   (CSession::LoadOptionInfo rejects a HEIGHT below 664), or MinResolution's MinWidth x its threshold when it runs
//   (MinResolution_MinWidth / MinResolution_SmallestHeight, looked up at run time so that plugin stays optional). When
//   the drag ends the game is resized to the window's client size, as Apply does. Maximize makes the largest window of
//   that ratio on its monitor's work area, centred, or fills the work area when the shape is free.
// Render systems (RenderSystemHolder::system->Backend()):
// - 2, DirectX 9: DeviceOwnerDX9's presentation gets the new size and Windowed flag (full screen: the adapter's mode
//   of that size), then IDirect3DDevice9Ex::ResetEx, as DeviceOwnerDX9::CheckState does after a mode change. On a 9Ex
//   device every resource survives a reset; the back buffer is re-acquired and the reset's default render states are
//   replaced by the game's (DeviceStateDX9 re-read, SetInitialStates, UpdateMipmapFiltering, ClipFullscreenCursor).
// - 3–5, DirectX 12, OpenGL and Vulkan: look up RendererCore_Resize at runtime so RendererCore stays optional.
// - 1, DirectX 7: DirectDraw has no reset. The size-dependent surfaces (primary, back, depth, capture) are released and
//   made again by the exe's own DeviceOwnerDX7::CreateSurfaces, after the cooperative level for the new mode; the
//   Direct3D device is pointed at the new render target, the depth buffer rebuilt as CreateDepth does, and the texture
//   cache reloaded because a display mode change loses video-memory surfaces.
#include "RoPlugin.h"

// RenderSystemDX9.h needs d3d9.h first; DirectX 7 is in ResizeDX7.cpp (d3d.h and d3d9.h cannot share a file).
#include <d3d9.h>

#include "ResizeDX7.h"
#include "WindowFrameApi.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Application/Launcher.h"
#include "Contents/Tables/MessageTable.h"
#include "Render/DX7/RenderSystemDX7.h"
#include "Render/DX9/DeviceOwnerDX9.h"
#include "Render/DX9/RenderSystemDX9.h"
#include "Render/DeviceContext/DCSurface.h"
#include "Render/Renderer.h"
#include "Render/RenderSystemBase.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/GameSettings/GameSettingsUI.h"
#include "UI/Buttons/UIRadioButton.h"
#include "UI/Window/UIWindow.h"
#include "UI/Window/UIWindowMgr.h"

#include <windows.h>

#include <algorithm>

namespace {
  constexpr const char* kName = "LiveResolution";
  constexpr int kBackendDX7 = 1;
  constexpr int kBackendDX9 = 2;
  constexpr int kBackendDX12 = 3;
  constexpr int kBackendOpenGL = 4;
  constexpr int kBackendVulkan = 5;

  const RoHostApi* g_host;
  void (GameSettingsUI::CUIGraphicsPage::*g_applySettings)();
  decltype(&LookupMessage) g_lookupMessage;
  // The exe's GetRenderSystemHolder: the header's inline copy would have its own empty static in this DLL.
  RenderSystemHolder* (*g_getRenderSystemHolder)();

  struct Mode {
    int width;
    int height;
    bool fullscreen;
  };

  // The window as InitApp creates it: a pop-up covering the mode in full screen, else a caption window with that
  // client size, centred on the screen.
  void PlaceWindow(const Mode& mode) {
    const DWORD style = mode.fullscreen ? WS_POPUP : WS_CLIPCHILDREN | WS_CAPTION | WS_MINIMIZEBOX;
    const LONG current = GetWindowLongA(hWnd, GWL_STYLE);
    // Keep what other plugins added (WindowFrame's resizable frame); only the caption/pop-up part follows the mode.
    const LONG kept = current & ~(WS_POPUP | WS_CAPTION | WS_BORDER | WS_DLGFRAME | WS_THICKFRAME | WS_SYSMENU | WS_MAXIMIZEBOX);
    const LONG next = mode.fullscreen ? (kept & ~(WS_THICKFRAME | WS_MINIMIZEBOX)) | static_cast<LONG>(style)
                                      : kept | static_cast<LONG>(style) | (current & (WS_THICKFRAME | WS_SYSMENU | WS_MAXIMIZEBOX));
    SetWindowLongA(hWnd, GWL_STYLE, next | WS_VISIBLE);

    RECT rect = {0, 0, mode.width, mode.height};
    AdjustWindowRectEx(&rect, static_cast<DWORD>(next), FALSE, static_cast<DWORD>(GetWindowLongA(hWnd, GWL_EXSTYLE)));
    const int outerWidth = rect.right - rect.left;
    const int outerHeight = rect.bottom - rect.top;
    int x = 0;
    int y = 0;
    if (!mode.fullscreen) {
      x = std::max(0, (GetSystemMetrics(SM_CXSCREEN) - outerWidth) / 2);
      y = std::max(0, (GetSystemMetrics(SM_CYSCREEN) - outerHeight) / 2);
    }
    SetRect(&Rect, x, y, x + outerWidth, y + outerHeight);
    SetWindowPos(hWnd, mode.fullscreen ? HWND_TOPMOST : HWND_NOTOPMOST, x, y, outerWidth, outerHeight, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
  }

  // The window's client area is what every render system presents into; true when it is exactly the mode.
  bool ClientIs(const Mode& mode) {
    RECT client;
    return GetClientRect(hWnd, &client) && client.right == mode.width && client.bottom == mode.height;
  }

  // DeviceOwnerDX9::CreateDevice's full screen mode: the adapter's X8R8G8B8 mode of that size, highest refresh rate.
  bool FindDisplayModeDX9(DeviceOwnerDX9& owner, const Mode& mode, D3DDISPLAYMODEEX& found) {
    D3DDISPLAYMODEFILTER filter = {sizeof(filter), D3DFMT_X8R8G8B8, D3DSCANLINEORDERING_PROGRESSIVE};
    bool any = false;
    for (D3DSCANLINEORDERING order : {D3DSCANLINEORDERING_PROGRESSIVE, D3DSCANLINEORDERING_INTERLACED}) {
      filter.ScanLineOrdering = order;
      const UINT count = owner.direct3D->GetAdapterModeCountEx(owner.adapter, &filter);
      for (UINT i = 0; i < count; ++i) {
        D3DDISPLAYMODEEX candidate = {sizeof(candidate)};
        if (SUCCEEDED(owner.direct3D->EnumAdapterModesEx(owner.adapter, &filter, i, &candidate)) &&
            candidate.Width == static_cast<UINT>(mode.width) && candidate.Height == static_cast<UINT>(mode.height) &&
            (!any || candidate.RefreshRate > found.RefreshRate)) {
          found = candidate;
          any = true;
        }
      }
      if (any) {
        return true;
      }
    }
    return false;
  }

  HRESULT ResizeDX9(CRenderSystemBase* system, const Mode& mode) {
    DeviceOwnerDX9& owner = static_cast<CRenderSystemDX9*>(system)->Device();
    if (!owner.device) {
      return E_FAIL;
    }
    D3DPRESENT_PARAMETERS presentation = owner.presentation;
    D3DDISPLAYMODEEX displayMode = owner.displayMode;
    presentation.Windowed = !mode.fullscreen;
    presentation.BackBufferWidth = mode.width;
    presentation.BackBufferHeight = mode.height;
    presentation.FullScreen_RefreshRateInHz = 0;
    if (mode.fullscreen) {
      if (!FindDisplayModeDX9(owner, mode, displayMode)) {
        g_host->Log("%s: the display has no %dx%d mode", kName, mode.width, mode.height);
        return E_INVALIDARG;
      }
      presentation.FullScreen_RefreshRateInHz = displayMode.RefreshRate;
    }

    // The back buffer reference must be gone before a reset.
    if (owner.backBuffer) {
      owner.backBuffer->Release();
      owner.backBuffer = nullptr;
    }
    const HRESULT result = owner.device->ResetEx(&presentation, mode.fullscreen ? &displayMode : nullptr);
    if (FAILED(result)) {
      // Back to the size the device had; the game keeps running at it.
      owner.device->ResetEx(&owner.presentation, owner.presentation.Windowed ? nullptr : &owner.displayMode);
      owner.AcquireBackBuffer();
      return result;
    }
    owner.presentation = presentation;
    owner.displayMode = displayMode;
    owner.lastPresent = D3D_OK;
    owner.AcquireBackBuffer();
    // A reset sets every render state to its default; the game's cache must not skip the ones it sets again.
    owner.state.Initialize(owner.device);
    owner.SetInitialStates();
    owner.UpdateMipmapFiltering();
    owner.ClipFullscreenCursor();
    return D3D_OK;
  }

  HRESULT ResizePluginBackend(CRenderSystemBase* system, const Mode& mode) {
    using Resize = long (*)(CRenderSystemBase*, unsigned, unsigned, bool);
    const HMODULE module = GetModuleHandleA("RendererCore.dll");
    const auto resize = module ? reinterpret_cast<Resize>(GetProcAddress(module, "RendererCore_Resize")) : nullptr;
    if (!resize) {
      g_host->Log("%s: RendererCore_Resize is unavailable", kName);
      return E_NOTIMPL;
    }
    return resize(system, mode.width, mode.height, mode.fullscreen);
  }

  // A position on one axis after a resize: a window centred on the screen stays centred, one in the far half keeps its
  // distance to that edge (the minimap's zoom bar, the cash shop button and the chat box are placed from the right or
  // bottom when created and never again), one in the near half stays put; then it is kept on the screen.
  int Anchored(int position, int size, int oldExtent, int newExtent) {
    const int before = position;
    const int after = oldExtent - (position + size);
    int next = position;
    if (std::abs(before - after) <= 2) {
      next = (newExtent - size) / 2;
    } else if (after < before) {
      next = newExtent - size - after;
    }
    return std::clamp(next, 0, std::max(0, newExtent - size));
  }

  // Everything sized or placed from the screen once rather than each frame.
  void FitInterface(int oldWidth, int oldHeight, const Mode& mode) {
    g_windowMgr.screenWidth = mode.width;
    g_windowMgr.screenHeight = mode.height;
    for (UIWindow* window : g_windowMgr.rendered) {
      if (!window) {
        continue;
      }
      WindowGeometry& geometry = window->geometry;
      // Windows the game sizes to the whole screen (map, video, wait screen) keep covering it.
      if (geometry.x == 0 && geometry.y == 0 && geometry.width == oldWidth && geometry.height == oldHeight) {
        window->SetSize(mode.width, mode.height);
        continue;
      }
      const int x = Anchored(geometry.x, geometry.width, oldWidth, mode.width);
      const int y = Anchored(geometry.y, geometry.height, oldHeight, mode.height);
      if (x != geometry.x || y != geometry.y) {
        window->Move(x, y);
      }
    }
  }

  // The page's pending change, when it is one this plugin applies live.
  bool LiveChange(GameSettingsUI::CUIGraphicsPage* page, Mode& mode) {
    if (!page || !page->IsModified()) {
      return false;
    }
    GameSettingsUI::CUIGroupGraphicsAPI* api = page->m_graphicsApi;
    GameSettingsUI::CUIGroupGraphics* graphics = page->m_graphics;
    RenderSystemHolder* holder = g_getRenderSystemHolder();
    if (!holder || !holder->system || api->m_pendingBackend != api->m_backend || !graphics->m_adapter.Matches(graphics->m_pendingAdapter)) {
      return false;
    }
    const int backend = holder->system->Backend();
    if (backend != kBackendDX7 && backend != kBackendDX9 && backend != kBackendDX12 &&
        backend != kBackendOpenGL && backend != kBackendVulkan) {
      return false;
    }
    mode = {static_cast<int>(graphics->m_pendingMode.width), static_cast<int>(graphics->m_pendingMode.height), page->m_fullscreen->m_onButton->checked};
    return mode.width > 0 && mode.height > 0;
  }

  // Resizes the running game to `mode`: the window (unless the user already sized it by dragging), the render system,
  // the renderer's viewport and the UI, and stores the mode where the original does (also what the game saves on
  // exit). False, with the window put back, when Windows keeps the window smaller or the render system fails.
  bool ResizeGame(const Mode& mode, bool placeWindow) {
    RenderSystemHolder* holder = g_getRenderSystemHolder();
    CRenderSystemBase* system = holder ? holder->system : nullptr;
    if (!system) {
      return false;
    }
    const int backend = system->Backend();
    const Mode old = {static_cast<int>(system->Width()), static_cast<int>(system->Height()), g_configuredFullscreen != 0};

    if (placeWindow) {
      PlaceWindow(mode);
    } else {
      // The size the user dragged to is the size WM_GETMINMAXINFO must allow from now on.
      GetWindowRect(hWnd, &Rect);
    }
    if (!mode.fullscreen && !ClientIs(mode)) {
      // Windows kept the window smaller (a mode larger than the desktop): the image would be stretched into it.
      RECT client;
      GetClientRect(hWnd, &client);
      g_host->Log("%s: the window can only be %ldx%ld, not %dx%d", kName, client.right, client.bottom, mode.width, mode.height);
      PlaceWindow(old);
      return false;
    }
    HRESULT result;
    switch (backend) {
    case kBackendDX9:
      result = ResizeDX9(system, mode);
      break;
    case kBackendDX12:
    case kBackendOpenGL:
    case kBackendVulkan:
      result = ResizePluginBackend(system, mode);
      break;
    case kBackendDX7:
      result = ResizeDX7(mode.width, mode.height, mode.fullscreen);
      break;
    default:
      result = E_NOTIMPL;
      break;
    }
    if (FAILED(result)) {
      g_host->Log("%s: resizing to %dx%d%s failed (0x%08X)", kName, mode.width, mode.height, mode.fullscreen ? " full screen" : "",
                  static_cast<unsigned>(result));
      PlaceWindow(old);
      return false;
    }

    g_configuredScreenWidth = mode.width;
    g_configuredScreenHeight = mode.height;
    g_configuredFullscreen = mode.fullscreen;
    g_viewportWidth = mode.width;
    g_viewportHeight = mode.height;
    g_renderer->SetSize(static_cast<int>(system->Width()), static_cast<int>(system->Height()));
    FitInterface(old.width, old.height, mode);
    g_host->Log("%s: now %ux%u%s", kName, system->Width(), system->Height(), mode.fullscreen ? " full screen" : "");
    return true;
  }

  struct GraphicsPageHook : GameSettingsUI::CUIGraphicsPage {
    void ApplySettingsDetour() {
      Mode mode;
      if (!LiveChange(this, mode) || !ResizeGame(mode, true)) {
        // Not a live change, or it could not be applied: the game's restart.
        (this->*g_applySettings)();
        return;
      }
      // The rest of what the original stores, without the restart.
      GameSettingsUI::CUIGroupGraphics* graphics = this->m_graphics;
      graphics->m_mode = graphics->m_pendingMode;
      g_configuredBitsPerPixel = graphics->m_pendingMode.bitsPerPixel;
    }
  };

  // ---- DragResize: the resizable frame (WindowFrame) keeps the current ratio and resizes the game on release ----

  // The client width / height the user's window keeps; set from the game's size when a drag starts.
  double g_ratio;
  // DragShape setting: how the window's proportions follow a drag.
  enum class Shape { KeepRatio, CornersKeepRatio, Free };
  Shape g_shape = Shape::KeepRatio;
  // The smallest client size the frame allows. The height is the smallest the game keeps at its next start
  // (CSession::LoadOptionInfo rejects a HEIGHT below 664, or MinResolution's threshold when that plugin runs) and never
  // below 480: the game's layout assumes 480 lines and CGameMode::ProcessStatusIconTooltip divides by zero under ~204.
  // The width is 640, or MinResolution's MinWidth when it runs.
  constexpr int kDefaultMinWidth = 640;
  constexpr int kGameSmallestHeight = 664;
  constexpr int kSafeSmallestHeight = 480;
  int g_minClientWidth = kDefaultMinWidth;
  int g_minClientHeight = kGameSmallestHeight;

  // MinResolution is optional and may load after this plugin, so it is asked when a drag starts, not at init.
  int FromMinResolution(const char* function, int fallback) {
    if (const HMODULE minResolution = GetModuleHandleA("MinResolution.dll")) {
      if (const auto value = reinterpret_cast<int (*)()>(GetProcAddress(minResolution, function))) {
        return std::max(1, value());
      }
    }
    return fallback;
  }

  // The outer size the frame adds to a client area, for the window's current style.
  SIZE FrameExtra() {
    RECT rect = {0, 0, 0, 0};
    AdjustWindowRectEx(&rect, static_cast<DWORD>(GetWindowLongA(hWnd, GWL_STYLE)), FALSE, static_cast<DWORD>(GetWindowLongA(hWnd, GWL_EXSTYLE)));
    return {rect.right - rect.left, rect.bottom - rect.top};
  }

  double CurrentRatio() {
    RenderSystemHolder* holder = g_getRenderSystemHolder();
    if (holder && holder->system && holder->system->Height()) {
      return static_cast<double>(holder->system->Width()) / holder->system->Height();
    }
    return 4.0 / 3.0;
  }

  bool Corner(int edge) {
    return edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT || edge == WMSZ_BOTTOMLEFT || edge == WMSZ_BOTTOMRIGHT;
  }

  // WM_SIZING: the size is kept at least the minimum; with the ratio kept, the dragged edge decides the size and the
  // other side follows. The edges opposite the dragged one stay where they are.
  void OnSizing(int edge, RECT* rect) {
    if (g_ratio <= 0) {
      g_ratio = CurrentRatio();
      g_minClientWidth = FromMinResolution("MinResolution_MinWidth", kDefaultMinWidth);
      g_minClientHeight = std::max(kSafeSmallestHeight, FromMinResolution("MinResolution_SmallestHeight", kGameSmallestHeight));
    }
    const SIZE extra = FrameExtra();
    int width = static_cast<int>(rect->right - rect->left - extra.cx);
    int height = static_cast<int>(rect->bottom - rect->top - extra.cy);
    const bool keepRatio = g_shape == Shape::KeepRatio || (g_shape == Shape::CornersKeepRatio && Corner(edge));
    if (keepRatio) {
      // Both minimums hold at this ratio: the width that keeps the height at its minimum, if that is larger.
      const int minWidth = std::max(g_minClientWidth, static_cast<int>(g_minClientHeight * g_ratio + 0.5));
      if (edge == WMSZ_TOP || edge == WMSZ_BOTTOM) {
        width = static_cast<int>(height * g_ratio + 0.5);
      }
      width = std::max(minWidth, width);
      height = static_cast<int>(width / g_ratio + 0.5);
    } else {
      width = std::max(g_minClientWidth, width);
      height = std::max(g_minClientHeight, height);
    }
    if (edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT) {
      rect->left = rect->right - (width + extra.cx);
    } else {
      rect->right = rect->left + width + extra.cx;
    }
    if (edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT) {
      rect->top = rect->bottom - (height + extra.cy);
    } else {
      rect->bottom = rect->top + height + extra.cy;
    }
  }

  // The end of a drag: the game takes the window's client size.
  void OnResized(int width, int height) {
    g_ratio = 0;
    if (width <= 0 || height <= 0 || IsIconic(hWnd)) {
      return;
    }
    RenderSystemHolder* holder = g_getRenderSystemHolder();
    if (!holder || !holder->system || (static_cast<int>(holder->system->Width()) == width && static_cast<int>(holder->system->Height()) == height)) {
      return;
    }
    ResizeGame({width, height, false}, false);
  }

  // Maximize: the whole work area of the window's monitor when the shape is free, else the largest window of the
  // current ratio on it, centred.
  void OnMaximize() {
    // A minimized window is restored first, so the frame and client sizes below are real ones.
    if (IsIconic(hWnd)) {
      ShowWindow(hWnd, SW_RESTORE);
    }
    const double ratio = CurrentRatio();
    MONITORINFO monitor = {sizeof(monitor)};
    GetMonitorInfoA(MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST), &monitor);
    const RECT& area = monitor.rcWork;
    const SIZE extra = FrameExtra();
    int width = area.right - area.left - extra.cx;
    int height = area.bottom - area.top - extra.cy;
    if (g_shape != Shape::Free) {
      if (static_cast<int>(width / ratio + 0.5) <= height) {
        height = static_cast<int>(width / ratio + 0.5);
      } else {
        width = static_cast<int>(height * ratio + 0.5);
      }
    }
    const int outerWidth = width + extra.cx;
    const int outerHeight = height + extra.cy;
    const int x = area.left + (area.right - area.left - outerWidth) / 2;
    const int y = area.top + (area.bottom - area.top - outerHeight) / 2;
    SetRect(&Rect, x, y, x + outerWidth, y + outerHeight);
    SetWindowPos(hWnd, nullptr, x, y, outerWidth, outerHeight, SWP_NOZORDER | SWP_NOACTIVATE);
    ResizeGame({width, height, false}, false);
  }

  // CUIGameSettingsUI::OnApply asks MSI_GRAPHIC_SETTING_WARNING_RESTART when the graphics page is modified. It is
  // asked right before ApplySettings, so the page is known from the settings window it belongs to.
  const char* LookupMessageDetour(int id) {
    if (id == MSI_GRAPHIC_SETTING_WARNING_RESTART) {
      auto* settings = static_cast<CUIGameSettingsUI*>(g_windowMgr.LookupWindow(WID_GAMESETTINGSUI));
      Mode mode;
      if (settings && LiveChange(settings->m_graphicsPage, mode)) {
        return g_lookupMessage(MSI_GRAPHIC_SETTING_APPLY);
      }
    }
    return g_lookupMessage(id);
  }
}

// WindowFrame drops the drag callbacks; the hooks go with the host. A resize already applied stays (the game saves it).
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  WindowFrame_RemoveAll();
  g_ratio = 0;
  g_shape = Shape::KeepRatio;
  g_minClientWidth = kDefaultMinWidth;
  g_minClientHeight = kGameSmallestHeight;
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_host = host;
  g_getRenderSystemHolder = reinterpret_cast<RenderSystemHolder* (*)()>(host->Resolve("?GetRenderSystemHolder@@YAPAURenderSystemHolder@@XZ"));
  if (!g_getRenderSystemHolder) {
    host->Log("%s: GetRenderSystemHolder not found", kName);
    return false;
  }
  if (host->SettingBool(kName, "DragResize")) {
    if (WindowFrame_Resizable()) {
      const char* shape = host->SettingString(kName, "DragShape");
      g_shape = std::strcmp(shape, "Free") == 0 ? Shape::Free : std::strcmp(shape, "Corners") == 0 ? Shape::CornersKeepRatio : Shape::KeepRatio;
      WindowFrame_OnSizing(&OnSizing);
      WindowFrame_OnResized(&OnResized);
      WindowFrame_OnMaximize(&OnMaximize);
      host->Log("%s: the window can be resized by its edges (%s), down to the smallest size the next start accepts", kName, shape);
    } else {
      host->Log("%s: DragResize needs WindowFrame's \"Resizable frame with system menu\", which is off", kName);
    }
  }
  return ro::Hook(host, &GameSettingsUI::CUIGraphicsPage::ApplySettings, &GraphicsPageHook::ApplySettingsDetour, g_applySettings, kName) &&
         ro::Hook(host, &LookupMessage, &LookupMessageDetour, g_lookupMessage, kName);
}
