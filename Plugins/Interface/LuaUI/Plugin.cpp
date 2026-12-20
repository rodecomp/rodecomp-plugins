// LuaUI: Lua-driven visual customization layer for all Ragnarok Online UI windows.
// Hooks (all chained; C++ retains 100% of logic, networking, events, drag-and-drop, and state):
// - UIWindowMgr::EnsureWindow & UIWindowMgr::CreateLayoutWindow: after the game creates and configures
//   a window and all of its child controls, register semantic control names, capture a default snapshot,
//   and apply data/Interface/<window>/layout.lua if present.
// - UIWindowMgr::Destroy & UIWindowMgr::ResetWindows: release per-window style/name/snapshot records so
//   deleted windows never leave stale state or leaks.
// - UIWindow::Update: render custom control visuals (button states, checkboxes, scrollbars, progress bars,
//   static bitmaps, resizers, generic backgrounds/borders/decorations) on any customized window or control.
// - UIItemWnd::Paint / SendMsg / GetItemAt / OnLBtnDown (in InventoryHooks.cpp): full visual customization
//   support for the Inventory window including custom backgrounds, slots, item grid geometry, and count text.
// - CSession::GetTalkType: adds /reloadui [window] chat command to hot-reload Lua scripts and images live.
#include "LuaUI.h"

#include "Client/Session/Session.h"
#include "UI/Items/UIItemWnd.h"
#include "UI/Window/UIWindow.h"
#include "UI/Window/UIWindowMgr.h"

#include <cstring>
#include <string>

namespace luaui {
  const RoHostApi* g_host = nullptr;
  Settings g_settings;
}

namespace {
  using luaui::kName;

  UIWindow* (UIWindowMgr::*g_ensureWindow)(int) = nullptr;
  UIWindow* (UIWindowMgr::*g_createLayoutWindow)(int) = nullptr;
  void (UIWindowMgr::*g_destroyWindow)(UIWindow*) = nullptr;
  void (UIWindowMgr::*g_resetWindows)() = nullptr;
  bool (UIWindow::*g_windowUpdate)(int) = nullptr;
  int (CSession::*g_getTalkType)(const char*, int*, std::string*) = nullptr;

  bool g_initialized = false;

  void EnsureInitialized() {
    if (g_initialized) return;
    g_initialized = true;
    luaui::InitDefaultWindowMappings();
    luaui::InitLuaEngine();
  }

  std::string Trim(const std::string& input) {
    const std::size_t start = input.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    const std::size_t end = input.find_last_not_of(" \t\r\n");
    return input.substr(start, end - start + 1);
  }

  struct WindowMgrHook : UIWindowMgr {
    UIWindow* EnsureWindowDetour(int id) {
      UIWindow* window = (this->*g_ensureWindow)(id);
      if (window && luaui::g_settings.enabled) {
        EnsureInitialized();
        luaui::ApplyLayoutIfAvailable(window, id);
      }
      return window;
    }

    UIWindow* CreateLayoutWindowDetour(int id) {
      UIWindow* window = (this->*g_createLayoutWindow)(id);
      if (window && luaui::g_settings.enabled) {
        EnsureInitialized();
        luaui::ApplyLayoutIfAvailable(window, id);
      }
      return window;
    }

    void DestroyDetour(UIWindow* window) {
      if (window) {
        luaui::OnWindowDestroyed(window);
      }
      (this->*g_destroyWindow)(window);
    }

    void ResetWindowsDetour() {
      luaui::OnAllWindowsReset();
      (this->*g_resetWindows)();
    }
  };

  struct WindowHook : UIWindow {
    bool UpdateDetour(int redraw) {
      if (this->m_dirty == 1 && luaui::g_settings.enabled) {
        UIWindow* self = static_cast<UIWindow*>(this);
        if (const luaui::ControlStyle* style = luaui::FindStyle(self->Uid())) {
          // UIItemWnd handles its own customized PaintDetour; other controls/windows paint here
          if (!dynamic_cast<UIItemWnd*>(self)) {
            if (luaui::PaintCustomControl(self, *style)) {
              self->m_dirty = 0;
              return (this->*g_windowUpdate)(1);
            }
            // Non-replacing overlays (decorations / borders drawn on top of original Paint)
            if (style->hasBorder || style->hasInnerBorder || !style->decorations.empty()) {
              self->Paint();
              self->m_dirty = 0;
              luaui::DrawDecorations(self, style->decorations);
              luaui::DrawWindowBorders(self, *style);
              return (this->*g_windowUpdate)(1);
            }
          }
        }
      }
      return (this->*g_windowUpdate)(redraw);
    }
  };

  struct SessionHook : CSession {
    int GetTalkTypeDetour(const char* text, int* talkType, std::string* parts) {
      if (text && luaui::g_settings.enabled && !luaui::g_settings.reloadCommand.empty()) {
        const std::string& cmd = luaui::g_settings.reloadCommand;
        const std::size_t cmdLen = cmd.size();
        if (_strnicmp(text, cmd.c_str(), cmdLen) == 0 && (text[cmdLen] == '\0' || text[cmdLen] == ' ')) {
          EnsureInitialized();
          const std::string arg = Trim(text + cmdLen);
          std::string error;
          if (luaui::ReloadLayout(arg, &error)) {
            const std::string msg = arg.empty() ? "[LuaUI] Reloaded all active UI layouts."
                                                : "[LuaUI] Reloaded layout: " + arg;
            luaui::ChatPrint(msg.c_str(), 0x00FF80);
          } else {
            const std::string msg = "[LuaUI] Reload failed: " + error;
            luaui::ChatPrint(msg.c_str(), 0x5555FF);
          }
          *talkType = -1;
          return -1;
        }
      }
      return (this->*g_getTalkType)(text, talkType, parts);
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  luaui::g_host = host;
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }

  luaui::g_settings.enabled = host->SettingBool(kName, "Enabled");
  luaui::g_settings.rootFolder = host->SettingString(kName, "RootFolder");
  luaui::g_settings.reloadCommand = host->SettingString(kName, "ReloadCommand");
  luaui::g_settings.logDebug = host->SettingBool(kName, "LogDebug");

  if (!luaui::g_settings.enabled) {
    host->Log("%s: Enabled is off, nothing to do", kName);
    return true;
  }

  if (luaui::g_settings.rootFolder.empty()) {
    luaui::g_settings.rootFolder = "Interface";
  }

  const bool ok =
    ro::Hook(host, &UIWindowMgr::EnsureWindow, &WindowMgrHook::EnsureWindowDetour, g_ensureWindow, kName) &&
    ro::Hook(host, &UIWindowMgr::CreateLayoutWindow, &WindowMgrHook::CreateLayoutWindowDetour, g_createLayoutWindow,
             kName) &&
    ro::Hook(host, &UIWindowMgr::Destroy, &WindowMgrHook::DestroyDetour, g_destroyWindow, kName) &&
    ro::Hook(host, &UIWindowMgr::ResetWindows, &WindowMgrHook::ResetWindowsDetour, g_resetWindows, kName) &&
    ro::HookVirtual<&UIWindow::Update>(host, &WindowHook::UpdateDetour, g_windowUpdate, kName) &&
    ro::Hook(host, &CSession::GetTalkType, &SessionHook::GetTalkTypeDetour, g_getTalkType, kName) &&
    luaui::InstallInventoryHooks(host);

  if (ok) {
    host->Log("%s: initialized (folder=data/%s, reload=%s)", kName, luaui::g_settings.rootFolder.c_str(),
              luaui::g_settings.reloadCommand.c_str());
  }
  return ok;
}
