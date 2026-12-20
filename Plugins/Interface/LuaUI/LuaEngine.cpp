// Isolated Lua 5.1.4 VM, custom data/Interface require loader, global UI API, constants,
// and safe UID-backed UIWindow metatable bindings.
#include "LuaUI.h"

#include "Client/Session/Session.h"
#include "Render/Renderer.h"
#include "Resource/Bitmap/BitmapResource.h"
#include "UI/Buttons/ButtonState.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Buttons/UIButton.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Buttons/UIStaticBitmap.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Gauges/UIBarGraph.h"
#include "UI/Items/UIItemWnd.h"
#include "UI/Lists/UIListBox.h"
#include "UI/Lists/UIScrollBar.h"
#include "UI/Lists/UITabControl.h"
#include "UI/Text/UIStaticText.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIResizer.h"
#include "UI/Window/UIWindow.h"
#include "UI/Window/UIWindowMgr.h"

// Vendored Lua 5.1.4 is compiled as C++ inside this plugin DLL (no extern "C" -> zero collision with Ragexe.lib).
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace luaui {
  namespace {
    constexpr const char* kWindowMeta = "LuaUI.Window";

    struct WindowUserdata {
      std::uint32_t uid;
    };

    lua_State* g_L = nullptr;
    // folder -> Lua registry ref to the layout's environment/module table
    std::unordered_map<std::string, int> g_layoutEnvRefs;
    // Track which window UIDs have already had their layout check performed
    std::unordered_set<std::uint32_t> g_processedUids;
    // Map window UID -> folder name for OnResize / OnStateChange callbacks
    std::unordered_map<std::uint32_t, std::string> g_uidToFolder;

    int Traceback(lua_State* L) {
      if (!lua_isstring(L, 1)) {
        return 1;
      }
      lua_getfield(L, LUA_GLOBALSINDEX, "debug");
      if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return 1;
      }
      lua_getfield(L, -1, "traceback");
      if (!lua_isfunction(L, -1)) {
        lua_pop(L, 2);
        return 1;
      }
      lua_pushvalue(L, 1);
      lua_pushinteger(L, 2);
      lua_call(L, 2, 1);
      return 1;
    }

    bool SafePCall(lua_State* L, int nargs, int nresults, const char* context, std::string* errorOut = nullptr) {
      const int base = lua_gettop(L) - nargs;
      lua_pushcfunction(L, Traceback);
      lua_insert(L, base);
      const int status = lua_pcall(L, nargs, nresults, base);
      lua_remove(L, base);
      if (status != 0) {
        const char* err = lua_tostring(L, -1);
        const std::string msg = err ? err : "unknown Lua error";
        LogError("%s: %s", context, msg.c_str());
        if (errorOut) *errorOut = msg;
        lua_pop(L, 1);
        return false;
      }
      return true;
    }

    std::uint32_t PackRGBA(int r, int g, int b, int a) {
      r = std::clamp(r, 0, 255);
      g = std::clamp(g, 0, 255);
      b = std::clamp(b, 0, 255);
      a = std::clamp(a, 0, 255);
      return (static_cast<std::uint32_t>(a) << 24) | (static_cast<std::uint32_t>(b) << 16) |
             (static_cast<std::uint32_t>(g) << 8) | static_cast<std::uint32_t>(r);
    }

    std::uint32_t PackRGB(int r, int g, int b) {
      return PackRGBA(r, g, b, 255);
    }

    bool ParseHexColor(const char* text, std::uint32_t& outColor) {
      if (!text) return false;
      while (*text == ' ' || *text == '\t') ++text;
      if (*text == '#') ++text;
      if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) text += 2;
      const std::size_t len = std::strlen(text);
      if (len != 6 && len != 8) return false;
      char* end = nullptr;
      const unsigned long val = std::strtoul(text, &end, 16);
      if (!end || *end != '\0') return false;
      if (len == 6) {
        const int r = static_cast<int>((val >> 16) & 0xFF);
        const int g = static_cast<int>((val >> 8) & 0xFF);
        const int b = static_cast<int>(val & 0xFF);
        outColor = PackRGBA(r, g, b, 255);
      } else {
        const int r = static_cast<int>((val >> 24) & 0xFF);
        const int g = static_cast<int>((val >> 16) & 0xFF);
        const int b = static_cast<int>((val >> 8) & 0xFF);
        const int a = static_cast<int>(val & 0xFF);
        outColor = PackRGBA(r, g, b, a);
      }
      return true;
    }

    bool ReadColorAt(lua_State* L, int idx, std::uint32_t& outColor) {
      const int top = lua_gettop(L);
      if (lua_isstring(L, idx)) {
        return ParseHexColor(lua_tostring(L, idx), outColor);
      }
      if (lua_isnumber(L, idx) && idx + 2 <= top && lua_isnumber(L, idx + 1) && lua_isnumber(L, idx + 2)) {
        outColor = PackRGB(static_cast<int>(lua_tointeger(L, idx)), static_cast<int>(lua_tointeger(L, idx + 1)),
                           static_cast<int>(lua_tointeger(L, idx + 2)));
        return true;
      }
      if (lua_isnumber(L, idx)) {
        outColor = static_cast<std::uint32_t>(lua_tonumber(L, idx));
        return true;
      }
      if (lua_istable(L, idx)) {
        lua_rawgeti(L, idx, 1);
        lua_rawgeti(L, idx, 2);
        lua_rawgeti(L, idx, 3);
        lua_rawgeti(L, idx, 4);
        const bool ok = lua_isnumber(L, -4) && lua_isnumber(L, -3) && lua_isnumber(L, -2);
        if (ok) {
          const int a = lua_isnumber(L, -1) ? static_cast<int>(lua_tointeger(L, -1)) : 255;
          outColor = PackRGBA(static_cast<int>(lua_tointeger(L, -4)), static_cast<int>(lua_tointeger(L, -3)),
                              static_cast<int>(lua_tointeger(L, -2)), a);
        }
        lua_pop(L, 4);
        return ok;
      }
      return false;
    }

    bool ReadTableColorField(lua_State* L, int tableIdx, const char* key, std::uint32_t& outColor) {
      lua_getfield(L, tableIdx, key);
      bool ok = false;
      if (!lua_isnil(L, -1)) {
        ok = ReadColorAt(L, lua_gettop(L), outColor);
      }
      lua_pop(L, 1);
      return ok;
    }

    bool ReadTableIntField(lua_State* L, int tableIdx, const char* key, int& outValue) {
      lua_getfield(L, tableIdx, key);
      const bool ok = lua_isnumber(L, -1) != 0;
      if (ok) outValue = static_cast<int>(lua_tointeger(L, -1));
      lua_pop(L, 1);
      return ok;
    }

    bool ReadTableFloatField(lua_State* L, int tableIdx, const char* key, float& outValue) {
      lua_getfield(L, tableIdx, key);
      const bool ok = lua_isnumber(L, -1) != 0;
      if (ok) outValue = static_cast<float>(lua_tonumber(L, -1));
      lua_pop(L, 1);
      return ok;
    }

    bool ReadTableBoolField(lua_State* L, int tableIdx, const char* key, bool& outValue) {
      lua_getfield(L, tableIdx, key);
      const bool ok = lua_isboolean(L, -1) != 0;
      if (ok) outValue = lua_toboolean(L, -1) != 0;
      lua_pop(L, 1);
      return ok;
    }

    bool ReadTableStringField(lua_State* L, int tableIdx, const char* key, std::string& outValue) {
      lua_getfield(L, tableIdx, key);
      const bool ok = lua_isstring(L, -1) != 0;
      if (ok) outValue = lua_tostring(L, -1);
      lua_pop(L, 1);
      return ok;
    }

    void PushWindow(lua_State* L, UIWindow* window) {
      if (!window) {
        lua_pushnil(L);
        return;
      }
      auto* ud = static_cast<WindowUserdata*>(lua_newuserdata(L, sizeof(WindowUserdata)));
      ud->uid = window->Uid();
      luaL_getmetatable(L, kWindowMeta);
      lua_setmetatable(L, -2);
    }

    UIWindow* CheckWindow(lua_State* L, int idx = 1, bool allowInvalid = false) {
      auto* ud = static_cast<WindowUserdata*>(luaL_checkudata(L, idx, kWindowMeta));
      UIWindow* window = FindLiveWindowByUid(ud->uid);
      if (!window && !allowInvalid) {
        luaL_error(L, "UIWindow handle (uid=%u) is no longer valid (window was closed)", ud->uid);
      }
      return window;
    }

    void SyncColorToComponents(UIWindow* window, std::uint32_t color, bool isText) {
      const std::uint32_t rgb = ColorRGB(color);
      const int r = static_cast<int>(rgb & 0xFF);
      const int g = static_cast<int>((rgb >> 8) & 0xFF);
      const int b = static_cast<int>((rgb >> 16) & 0xFF);
      if (isText) {
        if (auto* st = dynamic_cast<UIStaticText*>(window)) {
          st->SetColor(r, g, b);
        } else if (auto* chk = dynamic_cast<UICheckBox*>(window)) {
          chk->m_color = rgb;
        } else if (auto* edit = dynamic_cast<UIEditCtrl*>(window)) {
          edit->textColor = rgb;
        } else if (auto* list = dynamic_cast<UIListBox*>(window)) {
          list->textColor = rgb;
        }
      } else {
        if (auto* st = dynamic_cast<UIStaticText*>(window)) {
          st->background = rgb;
        } else if (auto* edit = dynamic_cast<UIEditCtrl*>(window)) {
          edit->Background(r, g, b);
        } else if (auto* list = dynamic_cast<UIListBox*>(window)) {
          list->backgroundRed = r;
          list->backgroundGreen = g;
          list->backgroundBlue = b;
          list->transparent = 0;
        } else if (auto* bar2 = dynamic_cast<UIBarGraph2*>(window)) {
          bar2->m_backgroundRed = r;
          bar2->m_backgroundGreen = g;
          bar2->m_backgroundBlue = b;
        }
      }
    }

    // ---- Custom Lua package.loaders entry (data/Interface/..., disk first, GRF fallback) ----
    int LuaInterfaceModuleLoader(lua_State* L) {
      const char* modName = luaL_checkstring(L, 1);
      std::string relPath = modName;
      for (char& ch : relPath) {
        if (ch == '.') ch = '\\';
      }
      relPath += ".lua";

      std::vector<char> bytes;
      std::string resolved;
      if (!ReadResourceBytes(BuildInterfacePath(relPath), bytes, &resolved) &&
          !ReadResourceBytes(relPath, bytes, &resolved)) {
        lua_pushfstring(L, "\n\tno LuaUI module 'data\\%s\\%s'", g_settings.rootFolder.c_str(), relPath.c_str());
        return 1;
      }

      const std::string chunkName = "@" + resolved;
      if (luaL_loadbuffer(L, bytes.data(), bytes.size(), chunkName.c_str()) != 0) {
        return lua_error(L);
      }
      return 1;
    }

    void InstallModuleLoader(lua_State* L) {
      lua_getglobal(L, "package");
      if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return;
      }
      lua_getfield(L, -1, "loaders");
      if (!lua_istable(L, -1)) {
        lua_pop(L, 2);
        return;
      }
      const int len = static_cast<int>(lua_objlen(L, -1));
      for (int i = len; i >= 2; --i) {
        lua_rawgeti(L, -1, i);
        lua_rawseti(L, -2, i + 1);
      }
      lua_pushcfunction(L, LuaInterfaceModuleLoader);
      lua_rawseti(L, -2, 2);
      lua_pop(L, 2);
    }

    // ---- UIWindow methods ----
    int Win_IsValid(lua_State* L) {
      lua_pushboolean(L, CheckWindow(L, 1, true) != nullptr);
      return 1;
    }

    int Win_GetId(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      lua_pushinteger(L, w->geometry.id);
      return 1;
    }

    int Win_GetUid(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      lua_pushnumber(L, static_cast<lua_Number>(w->Uid()));
      return 1;
    }

    int Win_GetName(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const std::string name = GetControlName(w->Uid());
      lua_pushlstring(L, name.c_str(), name.size());
      return 1;
    }

    int Win_SetName(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const char* name = luaL_checkstring(L, 2);
      SetControlName(w->Uid(), name);
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_GetType(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const std::string type = GetCleanTypeName(w);
      lua_pushlstring(L, type.c_str(), type.size());
      return 1;
    }

    int Win_GetParent(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      PushWindow(L, w->parent);
      return 1;
    }

    int Win_GetChildren(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      lua_newtable(L);
      int idx = 1;
      for (UIWindow* child : w->m_children) {
        if (!child) continue;
        PushWindow(L, child);
        lua_rawseti(L, -2, idx++);
      }
      return 1;
    }

    int Win_FindChild(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      UIWindow* found = nullptr;
      if (lua_isnumber(L, 2)) {
        found = FindChildById(w, static_cast<int>(lua_tointeger(L, 2)));
      } else if (lua_isstring(L, 2)) {
        found = FindChildByName(w, lua_tostring(L, 2));
      } else {
        return luaL_argerror(L, 2, "expected integer control ID or string control name");
      }
      PushWindow(L, found);
      return 1;
    }

    int Win_FindChildById(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      PushWindow(L, FindChildById(w, static_cast<int>(luaL_checkinteger(L, 2))));
      return 1;
    }

    int Win_FindChildByName(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      PushWindow(L, FindChildByName(w, luaL_checkstring(L, 2)));
      return 1;
    }

    int Win_FindChildrenByType(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      std::vector<UIWindow*> found;
      CollectChildrenByType(w, luaL_checkstring(L, 2), found);
      lua_newtable(L);
      for (std::size_t i = 0; i < found.size(); ++i) {
        PushWindow(L, found[i]);
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
      }
      return 1;
    }

    int Win_DumpTree(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      DumpWindowTree(w, 0);
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_Move(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const int x = static_cast<int>(luaL_checkinteger(L, 2));
      const int y = static_cast<int>(luaL_checkinteger(L, 3));
      w->Move(x, y);
      if (!w->parent) {
        g_windowMgr.StoreSnapRectangle(w);
      } else {
        w->parent->Invalidate();
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_GetPosition(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      lua_pushinteger(L, w->geometry.x);
      lua_pushinteger(L, w->geometry.y);
      return 2;
    }

    int Win_SetSize(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const int width = std::max(1, static_cast<int>(luaL_checkinteger(L, 2)));
      const int height = std::max(1, static_cast<int>(luaL_checkinteger(L, 3)));
      if (w->geometry.width != width || w->geometry.height != height) {
        w->Resize(width, height);
      }
      if (auto* inv = dynamic_cast<UIItemWnd*>(w)) {
        inv->expandedHeight = height;
        RecalculateInventoryGrid(inv, GetOrCreateStyle(inv->Uid()));
      }
      if (!w->parent) {
        g_windowMgr.StoreSnapRectangle(w);
      } else {
        w->parent->Invalidate();
      }
      w->InvalidateChildren();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_GetSize(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      lua_pushinteger(L, w->geometry.width);
      lua_pushinteger(L, w->geometry.height);
      return 2;
    }

    int Win_SetBounds(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const int x = static_cast<int>(luaL_checkinteger(L, 2));
      const int y = static_cast<int>(luaL_checkinteger(L, 3));
      const int width = std::max(1, static_cast<int>(luaL_checkinteger(L, 4)));
      const int height = std::max(1, static_cast<int>(luaL_checkinteger(L, 5)));
      if (w->geometry.width != width || w->geometry.height != height) {
        w->Resize(width, height);
      }
      w->Move(x, y);
      if (auto* inv = dynamic_cast<UIItemWnd*>(w)) {
        inv->expandedHeight = height;
        RecalculateInventoryGrid(inv, GetOrCreateStyle(inv->Uid()));
      }
      if (!w->parent) {
        g_windowMgr.StoreSnapRectangle(w);
      } else {
        w->parent->Invalidate();
      }
      w->InvalidateChildren();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_GetBounds(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      lua_pushinteger(L, w->geometry.x);
      lua_pushinteger(L, w->geometry.y);
      lua_pushinteger(L, w->geometry.width);
      lua_pushinteger(L, w->geometry.height);
      return 4;
    }

    void ApplyWindowVisibility(UIWindow* w, bool visible) {
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.hasVisibleOverride = true;
      style.visibleOverride = visible;
      if (auto* chk = dynamic_cast<UICheckBox*>(w)) {
        chk->SetHidden(!visible);
      } else {
        w->Show(visible ? WINDOW_VISIBLE : WINDOW_HIDDEN);
      }
      if (w->parent) w->parent->Invalidate();
      w->Invalidate();
    }

    int Win_SetVisible(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const bool visible = lua_toboolean(L, 2) != 0;
      ApplyWindowVisibility(w, visible);
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_Show(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      ApplyWindowVisibility(w, true);
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_Hide(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      ApplyWindowVisibility(w, false);
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_IsVisible(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      lua_pushboolean(L, w->geometry.visible != 0);
      return 1;
    }

    int Win_SetEnabled(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const bool enabled = lua_toboolean(L, 2) != 0;
      if (auto* btn = dynamic_cast<UIButton*>(w)) {
        btn->SetDisabled(enabled ? 0 : 1);
      } else if (auto* chk = dynamic_cast<UICheckBox*>(w)) {
        chk->m_disabled = enabled ? 0 : 1;
      } else if (auto* edit = dynamic_cast<UIEditCtrl*>(w)) {
        edit->disabled = enabled ? 0 : 1;
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetAlpha(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const int alpha = std::clamp(static_cast<int>(luaL_checkinteger(L, 2)), 0, 255);
      w->geometry.targetAlpha = static_cast<std::uint32_t>(alpha);
      w->geometry.currentAlpha = static_cast<std::uint32_t>(alpha);
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_GetAlpha(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      lua_pushinteger(L, static_cast<lua_Integer>(w->geometry.currentAlpha));
      return 1;
    }

    int Win_SetOpacity(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const double opacity = std::clamp(luaL_checknumber(L, 2), 0.0, 1.0);
      const auto alpha = static_cast<std::uint32_t>(opacity * 255.0 + 0.5);
      w->geometry.targetAlpha = alpha;
      w->geometry.currentAlpha = alpha;
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetSizeConstraints(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.hasSizeConstraints = true;
      style.minWidth = std::max(32, static_cast<int>(luaL_checkinteger(L, 2)));
      style.minHeight = std::max(32, static_cast<int>(luaL_checkinteger(L, 3)));
      style.maxWidth = std::max(style.minWidth, static_cast<int>(luaL_optinteger(L, 4, 1600)));
      style.maxHeight = std::max(style.minHeight, static_cast<int>(luaL_optinteger(L, 5, 1200)));
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_Invalidate(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      w->InvalidateChildren();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_ResetStyle(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      ClearWindowStylesRecursive(w);
      RestoreSnapshot(w);
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetBackground(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const char* path = luaL_checkstring(L, 2);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.backgroundPath = path;
      style.backgroundMode = BackgroundMode::Stretch;
      style.backgroundTransparent = false;
      style.backgroundOpacity = 1.0f;
      style.hasBackgroundTint = false;
      style.backgroundTint = 0;
      style.replaceBasePaint = true;

      if (lua_istable(L, 3)) {
        std::string mode;
        if (ReadTableStringField(L, 3, "mode", mode)) {
          if (mode == "direct" || mode == "none") style.backgroundMode = BackgroundMode::Direct;
          else if (mode == "tile") style.backgroundMode = BackgroundMode::Tile;
          else if (mode == "ninepatch" || mode == "nineslice" || mode == "9slice")
            style.backgroundMode = BackgroundMode::NineSlice;
          else if (mode == "cover") style.backgroundMode = BackgroundMode::Cover;
          else if (mode == "contain") style.backgroundMode = BackgroundMode::Contain;
          else style.backgroundMode = BackgroundMode::Stretch;
        }
        bool scale = true;
        if (ReadTableBoolField(L, 3, "scale", scale) && !scale) {
          style.backgroundMode = BackgroundMode::Direct;
        }
        ReadTableBoolField(L, 3, "transparent", style.backgroundTransparent);
        ReadTableBoolField(L, 3, "replacePaint", style.replaceBasePaint);
        float opacity = 1.0f;
        if (ReadTableFloatField(L, 3, "opacity", opacity)) {
          style.backgroundOpacity = std::clamp(opacity, 0.0f, 1.0f);
        }
        if (ReadTableColorField(L, 3, "tint", style.backgroundTint)) {
          style.hasBackgroundTint = true;
        }

        lua_getfield(L, 3, "slice");
        if (lua_istable(L, -1)) {
          const int t = lua_gettop(L);
          lua_rawgeti(L, t, 1);
          if (lua_isnumber(L, -1)) style.backgroundSlice.left = static_cast<int>(lua_tointeger(L, -1));
          lua_pop(L, 1);
          lua_rawgeti(L, t, 2);
          if (lua_isnumber(L, -1)) style.backgroundSlice.top = static_cast<int>(lua_tointeger(L, -1));
          lua_pop(L, 1);
          lua_rawgeti(L, t, 3);
          if (lua_isnumber(L, -1)) style.backgroundSlice.right = static_cast<int>(lua_tointeger(L, -1));
          lua_pop(L, 1);
          lua_rawgeti(L, t, 4);
          if (lua_isnumber(L, -1)) style.backgroundSlice.bottom = static_cast<int>(lua_tointeger(L, -1));
          lua_pop(L, 1);
          ReadTableIntField(L, t, "left", style.backgroundSlice.left);
          ReadTableIntField(L, t, "top", style.backgroundSlice.top);
          ReadTableIntField(L, t, "right", style.backgroundSlice.right);
          ReadTableIntField(L, t, "bottom", style.backgroundSlice.bottom);
        }
        lua_pop(L, 1);
      }

      // Eagerly warm cache so missing paths log immediately during OnApply
      LoadCustomImage(style.backgroundPath);
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_ClearBackground(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.backgroundPath.clear();
      style.backgroundOpacity = 1.0f;
      style.hasBackgroundTint = false;
      style.backgroundTint = 0;
      style.hasBackgroundColor = false;
      style.replaceBasePaint = false;
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetBackgroundColor(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      std::uint32_t color = 0;
      if (!ReadColorAt(L, 2, color)) {
        return luaL_argerror(L, 2, "expected (r,g,b), hex '#RRGGBB', or packed color");
      }
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.hasBackgroundColor = true;
      style.backgroundColor = color;
      if (!dynamic_cast<UIEditCtrl*>(w) && !dynamic_cast<UIListBox*>(w) && !dynamic_cast<UIStaticText*>(w)) {
        style.replaceBasePaint = true;
      }
      SyncColorToComponents(w, color, false);
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetBorder(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      ControlStyle& style = GetOrCreateStyle(w->Uid());

      // Table form: w:SetBorder({ color = "...", thickness = 1, rounded = false, innerColor = "...", innerThickness = 1 })
      // Note: distinguish from an RGB color table { r, g, b } by checking whether index [1] is a number.
      bool isOptionsTable = false;
      if (lua_istable(L, 2)) {
        lua_rawgeti(L, 2, 1);
        isOptionsTable = (lua_isnumber(L, -1) == 0);
        lua_pop(L, 1);
      }

      if (isOptionsTable) {
        std::uint32_t color = 0;
        if (ReadTableColorField(L, 2, "color", color)) {
          style.hasBorder = true;
          style.borderColor = color;
        }
        int thickness = style.borderThickness;
        if (ReadTableIntField(L, 2, "thickness", thickness)) {
          style.borderThickness = std::max(0, thickness);
          if (style.borderThickness == 0) style.hasBorder = false;
        }
        ReadTableBoolField(L, 2, "rounded", style.borderRounded);
        int radius = style.borderRadius;
        if (ReadTableIntField(L, 2, "radius", radius)) {
          style.borderRadius = std::max(0, radius);
        }

        std::uint32_t innerColor = 0;
        if (ReadTableColorField(L, 2, "innerBorderColor", innerColor) ||
            ReadTableColorField(L, 2, "innerColor", innerColor)) {
          style.hasInnerBorder = true;
          style.innerBorderColor = innerColor;
        }
        int innerThick = 1;
        if (ReadTableIntField(L, 2, "innerBorderThickness", innerThick) ||
            ReadTableIntField(L, 2, "innerThickness", innerThick)) {
          style.innerBorderThickness = std::max(0, innerThick);
          if (style.innerBorderThickness == 0) style.hasInnerBorder = false;
        }
      } else {
        std::uint32_t color = 0;
        int nextArg = 3;
        if (lua_isnumber(L, 2) && lua_isnumber(L, 3) && lua_isnumber(L, 4) && lua_gettop(L) >= 4) {
          color = PackRGB(static_cast<int>(lua_tointeger(L, 2)), static_cast<int>(lua_tointeger(L, 3)),
                          static_cast<int>(lua_tointeger(L, 4)));
          nextArg = 5;
        } else if (!ReadColorAt(L, 2, color)) {
          return luaL_argerror(L, 2, "expected color or border options table");
        }
        style.hasBorder = true;
        style.borderColor = color;
        style.borderThickness = std::max(0, static_cast<int>(luaL_optinteger(L, nextArg, 1)));
        style.borderRounded = lua_toboolean(L, nextArg + 1) != 0;

        // Optional 4th+ args: opts table or (innerBorderColor [, innerBorderThickness])
        if (lua_istable(L, nextArg + 2)) {
          std::uint32_t innerColor = 0;
          if (ReadTableColorField(L, nextArg + 2, "innerBorderColor", innerColor) ||
              ReadTableColorField(L, nextArg + 2, "innerColor", innerColor)) {
            style.hasInnerBorder = true;
            style.innerBorderColor = innerColor;
          }
          int innerThick = 1;
          if (ReadTableIntField(L, nextArg + 2, "innerBorderThickness", innerThick) ||
              ReadTableIntField(L, nextArg + 2, "innerThickness", innerThick)) {
            style.innerBorderThickness = std::max(0, innerThick);
            if (style.innerBorderThickness == 0) style.hasInnerBorder = false;
          }
        } else if (!lua_isnoneornil(L, nextArg + 2)) {
          std::uint32_t innerColor = 0;
          if (ReadColorAt(L, nextArg + 2, innerColor)) {
            style.hasInnerBorder = true;
            style.innerBorderColor = innerColor;
            style.innerBorderThickness = std::max(0, static_cast<int>(luaL_optinteger(L, nextArg + 3, 1)));
          }
        }
      }

      if (style.hasBorder) {
        if (auto* edit = dynamic_cast<UIEditCtrl*>(w)) {
          edit->Border(static_cast<int>(style.borderColor & 0xFF), static_cast<int>((style.borderColor >> 8) & 0xFF),
                       static_cast<int>((style.borderColor >> 16) & 0xFF));
        }
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTitleBarVisible(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.hasTitleBarVisible = true;
      style.titleBarVisible = lua_toboolean(L, 2) != 0;
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetBottomBarVisible(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.hasBottomBarVisible = true;
      style.bottomBarVisible = lua_toboolean(L, 2) != 0;
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTitleText(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.hasCustomTitle = true;
      style.customTitle = luaL_checkstring(L, 2);
      if (lua_istable(L, 3)) {
        ReadTableIntField(L, 3, "x", style.titleX);
        ReadTableIntField(L, 3, "y", style.titleY);
        ReadTableColorField(L, 3, "color", style.titleColor);
        ReadTableIntField(L, 3, "fontFamily", style.titleFontFamily);
        ReadTableIntField(L, 3, "fontSize", style.titleFontSize);
        ReadTableBoolField(L, 3, "bold", style.titleBold);
      } else {
        if (lua_isnumber(L, 3)) style.titleX = static_cast<int>(lua_tointeger(L, 3));
        if (lua_isnumber(L, 4)) style.titleY = static_cast<int>(lua_tointeger(L, 4));
        if (!lua_isnoneornil(L, 5)) ReadColorAt(L, 5, style.titleColor);
        if (lua_isnumber(L, 6)) style.titleFontSize = static_cast<int>(lua_tointeger(L, 6));
        if (lua_isboolean(L, 7)) style.titleBold = lua_toboolean(L, 7) != 0;
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetDragBarHeight(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.hasDragBarHeight = true;
      style.dragBarHeight = std::max(0, static_cast<int>(luaL_checkinteger(L, 2)));
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetBitmap(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const char* path = luaL_checkstring(L, 2);
      const int state = static_cast<int>(luaL_optinteger(L, 3, -1));
      const bool resizeToImage = lua_toboolean(L, 4) != 0;

      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.hasCustomBitmaps = true;

      if (dynamic_cast<UICheckBox*>(w)) {
        if (state == 1) {
          style.checkedBitmap = path;
        } else if (state == 0) {
          style.uncheckedBitmap = path;
        } else {
          style.checkedBitmap = path;
          style.uncheckedBitmap = path;
        }
      } else {
        switch (state) {
        case BUTTON_STATE_NORMAL:
          style.normalBitmap = path;
          break;
        case BUTTON_STATE_HOVER:
          style.hoverBitmap = path;
          break;
        case BUTTON_STATE_PRESSED:
          style.pressedBitmap = path;
          break;
        case BUTTON_STATE_DISABLED:
          style.disabledBitmap = path;
          break;
        default:
          style.normalBitmap = path;
          if (style.hoverBitmap.empty()) style.hoverBitmap = path;
          if (style.pressedBitmap.empty()) style.pressedBitmap = path;
          break;
        }
      }

      if (CBitmapRes* bmp = LoadCustomImage(path); bmp && resizeToImage) {
        w->Resize(bmp->image.width, bmp->image.height);
      }
      if (w->parent) w->parent->Invalidate();
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetBitmaps(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.hasCustomBitmaps = true;

      if (dynamic_cast<UICheckBox*>(w)) {
        style.checkedBitmap = luaL_checkstring(L, 2);
        style.uncheckedBitmap = luaL_checkstring(L, 3);
        const bool resizeToImage = lua_toboolean(L, 4) != 0;
        CBitmapRes* bmp = LoadCustomImage(style.checkedBitmap);
        LoadCustomImage(style.uncheckedBitmap);
        if (bmp && resizeToImage) {
          w->Resize(bmp->image.width, bmp->image.height);
        }
      } else {
        style.normalBitmap = luaL_checkstring(L, 2);
        style.hoverBitmap = luaL_optstring(L, 3, style.normalBitmap.c_str());
        style.pressedBitmap = luaL_optstring(L, 4, style.hoverBitmap.c_str());
        if (lua_isstring(L, 5)) {
          style.disabledBitmap = lua_tostring(L, 5);
        }
        const bool resizeToImage = lua_toboolean(L, 6) != 0;
        CBitmapRes* bmp = LoadCustomImage(style.normalBitmap);
        LoadCustomImage(style.hoverBitmap);
        LoadCustomImage(style.pressedBitmap);
        if (!style.disabledBitmap.empty()) LoadCustomImage(style.disabledBitmap);
        if (bmp && resizeToImage) {
          w->Resize(bmp->image.width, bmp->image.height);
        }
      }
      if (w->parent) w->parent->Invalidate();
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetStateBitmap(lua_State* L, int state) {
      UIWindow* w = CheckWindow(L);
      const char* path = luaL_checkstring(L, 2);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.hasCustomBitmaps = true;
      switch (state) {
      case BUTTON_STATE_NORMAL: style.normalBitmap = path; break;
      case BUTTON_STATE_HOVER: style.hoverBitmap = path; break;
      case BUTTON_STATE_PRESSED: style.pressedBitmap = path; break;
      case BUTTON_STATE_DISABLED: style.disabledBitmap = path; break;
      }
      LoadCustomImage(path);
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetNormalBitmap(lua_State* L) { return Win_SetStateBitmap(L, BUTTON_STATE_NORMAL); }
    int Win_SetHoverBitmap(lua_State* L) { return Win_SetStateBitmap(L, BUTTON_STATE_HOVER); }
    int Win_SetPressedBitmap(lua_State* L) { return Win_SetStateBitmap(L, BUTTON_STATE_PRESSED); }
    int Win_SetDisabledBitmap(lua_State* L) { return Win_SetStateBitmap(L, BUTTON_STATE_DISABLED); }

    int Win_SetScaleBitmap(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.scaleBitmap = lua_toboolean(L, 2) != 0;
      if (lua_isboolean(L, 3)) {
        style.bitmapTransparent = lua_toboolean(L, 3) != 0;
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_IsChecked(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      if (dynamic_cast<UICheckBox*>(w)) {
        lua_pushboolean(L, w->geometry.state == CHECKBOX_CHECKED);
      } else {
        lua_pushboolean(L, 0);
      }
      return 1;
    }

    int Win_SetText(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const char* text = luaL_checkstring(L, 2);
      if (auto* st = dynamic_cast<UIStaticText*>(w)) {
        st->SetText(text, st->outline);
      } else if (auto* btn = dynamic_cast<UIButton*>(w)) {
        btn->SetLabel(text);
        btn->SetDrawLabel(1);
      } else if (auto* chk = dynamic_cast<UICheckBox*>(w)) {
        chk->m_text = text;
      } else if (auto* edit = dynamic_cast<UIEditCtrl*>(w)) {
        edit->SetText(text);
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_GetText(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      std::string out;
      if (auto* st = dynamic_cast<UIStaticText*>(w)) {
        out = st->text;
      } else if (auto* btn = dynamic_cast<UIButton*>(w)) {
        out = btn->label;
      } else if (auto* chk = dynamic_cast<UICheckBox*>(w)) {
        out = chk->m_text;
      } else if (auto* edit = dynamic_cast<UIEditCtrl*>(w)) {
        out = edit->text;
      }
      lua_pushlstring(L, out.c_str(), out.size());
      return 1;
    }

    int Win_SetFont(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const int family = static_cast<int>(luaL_checkinteger(L, 2));
      const int size = std::max(6, static_cast<int>(luaL_checkinteger(L, 3)));
      const bool bold = lua_toboolean(L, 4) != 0;
      const bool italic = lua_toboolean(L, 5) != 0;

      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.hasFont = true;
      style.fontFamily = family;
      style.fontSize = size;
      style.fontBold = bold;
      style.fontItalic = italic;

      if (auto* st = dynamic_cast<UIStaticText*>(w)) {
        st->SetFont(family, size, bold ? 1 : 0, italic ? 1 : 0);
      } else if (auto* chk = dynamic_cast<UICheckBox*>(w)) {
        chk->m_fontHeight = size;
      } else if (auto* list2 = dynamic_cast<UIListBox2*>(w)) {
        list2->fontFamily = family;
        list2->fontHeight = size;
        list2->bold = bold ? 1 : 0;
        list2->italic = italic ? 1 : 0;
      } else if (auto* tab = dynamic_cast<UITabControl*>(w)) {
        tab->fontSize = size;
        tab->RecalculateWidths();
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTextColor(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      std::uint32_t color = 0;
      if (!ReadColorAt(L, 2, color)) {
        return luaL_argerror(L, 2, "expected color");
      }
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.hasTextColor = true;
      style.textColor = color;
      SyncColorToComponents(w, color, true);
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetOutlineColor(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      std::uint32_t color = 0;
      if (!ReadColorAt(L, 2, color)) {
        return luaL_argerror(L, 2, "expected color");
      }
      if (auto* st = dynamic_cast<UIStaticText*>(w)) {
        st->outline = 1;
        st->outlineColor = color;
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTooltip(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const char* tip = luaL_checkstring(L, 2);
      if (auto* btn = dynamic_cast<UIButton*>(w)) {
        btn->SetTooltip(tip);
      } else if (auto* chk = dynamic_cast<UICheckBox*>(w)) {
        chk->SetTooltip(tip);
      } else if (auto* sb = dynamic_cast<UIStaticBitmap*>(w)) {
        sb->SetTooltip(tip);
      } else if (auto* st = dynamic_cast<UIStaticText*>(w)) {
        st->tooltip = tip;
        st->tooltipEnabled = tip[0] != '\0' ? 1 : 0;
      } else if (auto* edit = dynamic_cast<UIEditCtrl*>(w)) {
        edit->SetTooltip(tip);
      }
      lua_pushvalue(L, 1);
      return 1;
    }

    // ---- TabControl helpers & methods ----
    void SyncTabGeometry(UITabControl* tab, const TabStyle& ts) {
      if (!tab) return;
      const int count = static_cast<int>(tab->labels.size());
      if (count <= 0) return;

      const bool vertical = (tab->layout == 0 || tab->layout == 2);
      const int spacing = std::max(0, ts.spacing);
      const int fontSize = tab->fontSize > 0 ? tab->fontSize : 11;
      const unsigned char bold = ts.bold ? 1 : 0;

      if (!ts.configured) {
        tab->RecalculateWidths();
        tab->FitToTabs();
        tab->Invalidate();
        if (tab->parent) tab->parent->Invalidate();
        return;
      }

      const int iw = std::max(4, ts.iconWidth);
      const int ih = std::max(4, ts.iconHeight);

      // Compute default per-tab width & height if not explicitly specified
      int cellW = ts.tabWidth;
      int cellH = ts.tabHeight;
      if (vertical) {
        if (cellW <= 0) {
          if (ts.mode == TabDisplayMode::Icon) {
            cellW = iw + 10;
          } else if (ts.mode == TabDisplayMode::Both && ts.horizontalTextInVertical) {
            int maxTextW = 0;
            for (const std::string& lbl : tab->labels) {
              maxTextW = std::max(maxTextW, tab->TextWidth(lbl.c_str(), 0, 0, fontSize, bold, 0));
            }
            cellW = iw + ts.iconGap + maxTextW + 12;
          } else {
            cellW = std::max(tab->tabHeight, iw + 8);
          }
        }
        if (cellH <= 0) {
          if (ts.mode == TabDisplayMode::Icon) {
            cellH = ih + 10;
          } else if (ts.mode == TabDisplayMode::Both && !ts.horizontalTextInVertical) {
            int maxTextH = 0;
            for (const std::string& lbl : tab->labels) {
              maxTextH = std::max(maxTextH, tab->VerticalTextHeight(lbl.c_str(), 0, 0, fontSize, bold));
            }
            cellH = ih + ts.iconGap + maxTextH + 12;
          } else if (ts.horizontalTextInVertical) {
            cellH = std::max(ih + 8, fontSize + 10);
          } else {
            int maxTextH = 0;
            for (const std::string& lbl : tab->labels) {
              maxTextH = std::max(maxTextH, tab->VerticalTextHeight(lbl.c_str(), 0, 0, fontSize, bold));
            }
            cellH = maxTextH + std::max(8, tab->tabPadding);
          }
        }

        tab->tabHeight = cellW;
        tab->widths.resize(static_cast<std::size_t>(count));
        const int stride = cellH + spacing;
        for (int i = 0; i < count; ++i) {
          tab->widths[static_cast<std::size_t>(i)] = stride;
        }
        const int totalH = std::max(1, count * stride - spacing);
        if (tab->geometry.width != cellW || tab->geometry.height != totalH) {
          tab->Resize(cellW, totalH);
        }
      } else {
        // Horizontal (layout 1 = top, layout 3 = bottom)
        if (cellH <= 0) {
          cellH = std::max(fontSize + 10, ts.mode != TabDisplayMode::Text ? ih + 8 : 22);
        }
        if (cellW <= 0) {
          if (ts.mode == TabDisplayMode::Icon) {
            cellW = iw + 12;
          } else {
            int maxTextW = 0;
            for (const std::string& lbl : tab->labels) {
              maxTextW = std::max(maxTextW, tab->TextWidth(lbl.c_str(), 0, 0, fontSize, bold, 0));
            }
            cellW = maxTextW + std::max(12, tab->tabPadding) +
                    (ts.mode == TabDisplayMode::Both ? iw + ts.iconGap + 4 : 0);
          }
        }

        tab->tabHeight = cellH;
        tab->widths.resize(static_cast<std::size_t>(count));
        const int stride = cellW + spacing;
        for (int i = 0; i < count; ++i) {
          tab->widths[static_cast<std::size_t>(i)] = stride;
        }
        const int totalW = std::max(1, count * stride - spacing);
        if (tab->geometry.width != totalW || tab->geometry.height != cellH) {
          tab->Resize(totalW, cellH);
        }
      }

      tab->Invalidate();
      if (tab->parent) tab->parent->Invalidate();
    }

    int ParseTabLayoutArg(lua_State* L, int idx) {
      if (lua_isnumber(L, idx)) {
        return std::clamp(static_cast<int>(lua_tointeger(L, idx)), 0, 3);
      }
      const char* raw = luaL_checkstring(L, idx);
      if (_stricmp(raw, "horizontal") == 0 || _stricmp(raw, "top") == 0) return 1;
      if (_stricmp(raw, "bottom") == 0) return 3;
      if (_stricmp(raw, "right") == 0) return 2;
      return 0; // "vertical" | "left"
    }

    TabDisplayMode ParseTabModeArg(const char* raw) {
      if (!raw) return TabDisplayMode::Text;
      if (_stricmp(raw, "icon") == 0 || _stricmp(raw, "icons") == 0) return TabDisplayMode::Icon;
      if (_stricmp(raw, "both") == 0 || _stricmp(raw, "icon+text") == 0 || _stricmp(raw, "text+icon") == 0) {
        return TabDisplayMode::Both;
      }
      return TabDisplayMode::Text;
    }

    TabTextDirection ParseTabTextDirectionArg(const char* raw) {
      if (!raw) return TabTextDirection::Auto;
      if (_stricmp(raw, "horizontal") == 0 || _stricmp(raw, "normal") == 0 || _stricmp(raw, "deitado") == 0) {
        return TabTextDirection::Horizontal;
      }
      if (_stricmp(raw, "vertical") == 0 || _stricmp(raw, "stacked") == 0 || _stricmp(raw, "empilhado") == 0 ||
          _stricmp(raw, "classic") == 0) {
        return TabTextDirection::Vertical;
      }
      if (_stricmp(raw, "sideways") == 0 || _stricmp(raw, "side") == 0 || _stricmp(raw, "rotate90") == 0 ||
          _stricmp(raw, "90") == 0 || _stricmp(raw, "up") == 0 || _stricmp(raw, "lado") == 0) {
        return TabTextDirection::Rotate90;
      }
      if (_stricmp(raw, "rotate270") == 0 || _stricmp(raw, "270") == 0 || _stricmp(raw, "-90") == 0 ||
          _stricmp(raw, "sideways_down") == 0 || _stricmp(raw, "down") == 0 || _stricmp(raw, "lado_baixo") == 0) {
        return TabTextDirection::Rotate270;
      }
      return TabTextDirection::Auto;
    }

    void ApplyTabColorsTable(lua_State* L, int tableIdx, UITabControl* tab) {
      std::uint32_t col = 0;
      if (ReadTableColorField(L, tableIdx, "activeFill", col)) tab->activeFillColor = ColorRGB(col);
      if (ReadTableColorField(L, tableIdx, "inactiveFill", col)) {
        tab->inactiveFillColor = ColorRGB(col);
        bool keepPerTab = false;
        ReadTableBoolField(L, tableIdx, "keepPerTabColors", keepPerTab);
        if (!keepPerTab) {
          for (std::uint32_t& c : tab->colors) {
            c = tab->inactiveFillColor;
          }
        }
      }
      if (ReadTableColorField(L, tableIdx, "activeBorder", col)) tab->activeBorderColor = ColorRGB(col);
      if (ReadTableColorField(L, tableIdx, "inactiveBorder", col)) tab->inactiveBorderColor = ColorRGB(col);
      if (ReadTableColorField(L, tableIdx, "activeText", col)) tab->activeTextColor = ColorRGB(col);
      if (ReadTableColorField(L, tableIdx, "inactiveText", col)) tab->inactiveTextColor = ColorRGB(col);
      bool skipFill = false;
      if (ReadTableBoolField(L, tableIdx, "skipFill", skipFill)) {
        tab->skipTabFill = skipFill ? 1 : 0;
      }
    }

    void ReadTabIconsTable(lua_State* L, int tableIdx, TabStyle& ts) {
      const int len = static_cast<int>(lua_objlen(L, tableIdx));
      ts.icons.clear();
      ts.icons.resize(static_cast<std::size_t>(std::max(0, len)));
      for (int i = 1; i <= len; ++i) {
        lua_rawgeti(L, tableIdx, i);
        TabIconEntry& entry = ts.icons[static_cast<std::size_t>(i - 1)];
        if (lua_isstring(L, -1)) {
          entry.normalPath = lua_tostring(L, -1);
          LoadCustomImage(entry.normalPath);
        } else if (lua_istable(L, -1)) {
          const int itemIdx = lua_gettop(L);
          if (ReadTableStringField(L, itemIdx, "normal", entry.normalPath)) LoadCustomImage(entry.normalPath);
          if (ReadTableStringField(L, itemIdx, "active", entry.activePath)) LoadCustomImage(entry.activePath);
          if (entry.normalPath.empty()) {
            lua_rawgeti(L, itemIdx, 1);
            if (lua_isstring(L, -1)) {
              entry.normalPath = lua_tostring(L, -1);
              LoadCustomImage(entry.normalPath);
            }
            lua_pop(L, 1);
          }
          if (entry.activePath.empty()) {
            lua_rawgeti(L, itemIdx, 2);
            if (lua_isstring(L, -1)) {
              entry.activePath = lua_tostring(L, -1);
              LoadCustomImage(entry.activePath);
            }
            lua_pop(L, 1);
          }
        }
        lua_pop(L, 1);
      }
    }

    int Win_SetTabColors(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabColors requires a UITabControl");
      luaL_checktype(L, 2, LUA_TTABLE);
      ApplyTabColorsTable(L, 2, tab);
      tab->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTabLayout(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabLayout requires a UITabControl");
      tab->layout = ParseTabLayoutArg(L, 2);
      ControlStyle& style = GetOrCreateStyle(tab->Uid());
      style.tabStyle.configured = true;
      SyncTabGeometry(tab, style.tabStyle);
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTabMode(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabMode requires a UITabControl");
      ControlStyle& style = GetOrCreateStyle(tab->Uid());
      style.tabStyle.configured = true;
      style.tabStyle.mode = ParseTabModeArg(luaL_checkstring(L, 2));
      SyncTabGeometry(tab, style.tabStyle);
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTabTextDirection(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabTextDirection requires a UITabControl");
      ControlStyle& style = GetOrCreateStyle(tab->Uid());
      style.tabStyle.configured = true;
      style.tabStyle.textDirection = ParseTabTextDirectionArg(luaL_checkstring(L, 2));
      SyncTabGeometry(tab, style.tabStyle);
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTabSize(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabSize requires a UITabControl");
      ControlStyle& style = GetOrCreateStyle(tab->Uid());
      style.tabStyle.configured = true;
      style.tabStyle.tabWidth = std::max(0, static_cast<int>(luaL_checkinteger(L, 2)));
      style.tabStyle.tabHeight = std::max(0, static_cast<int>(luaL_checkinteger(L, 3)));
      SyncTabGeometry(tab, style.tabStyle);
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTabIconSize(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabIconSize requires a UITabControl");
      ControlStyle& style = GetOrCreateStyle(tab->Uid());
      style.tabStyle.configured = true;
      style.tabStyle.iconWidth = std::max(4, static_cast<int>(luaL_checkinteger(L, 2)));
      style.tabStyle.iconHeight = std::max(4, static_cast<int>(luaL_optinteger(L, 3, style.tabStyle.iconWidth)));
      SyncTabGeometry(tab, style.tabStyle);
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTabIcon(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabIcon requires a UITabControl");
      const int idx = static_cast<int>(luaL_checkinteger(L, 2));
      const char* normalPath = luaL_checkstring(L, 3);
      const char* activePath = luaL_optstring(L, 4, "");
      if (idx >= 0) {
        ControlStyle& style = GetOrCreateStyle(tab->Uid());
        style.tabStyle.configured = true;
        if (static_cast<std::size_t>(idx) >= style.tabStyle.icons.size()) {
          style.tabStyle.icons.resize(static_cast<std::size_t>(idx) + 1);
        }
        style.tabStyle.icons[static_cast<std::size_t>(idx)].normalPath = normalPath;
        style.tabStyle.icons[static_cast<std::size_t>(idx)].activePath = activePath;
        LoadCustomImage(normalPath);
        if (activePath[0] != '\0') LoadCustomImage(activePath);
        SyncTabGeometry(tab, style.tabStyle);
      }
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTabIcons(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabIcons requires a UITabControl");
      luaL_checktype(L, 2, LUA_TTABLE);
      ControlStyle& style = GetOrCreateStyle(tab->Uid());
      style.tabStyle.configured = true;
      ReadTabIconsTable(L, 2, style.tabStyle);
      SyncTabGeometry(tab, style.tabStyle);
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTabSpacing(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabSpacing requires a UITabControl");
      ControlStyle& style = GetOrCreateStyle(tab->Uid());
      style.tabStyle.configured = true;
      style.tabStyle.spacing = std::max(0, static_cast<int>(luaL_checkinteger(L, 2)));
      SyncTabGeometry(tab, style.tabStyle);
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTabTexts(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabTexts requires a UITabControl");
      luaL_checktype(L, 2, LUA_TTABLE);
      const int len = static_cast<int>(lua_objlen(L, 2));
      for (int i = 1; i <= len && static_cast<std::size_t>(i - 1) < tab->labels.size(); ++i) {
        lua_rawgeti(L, 2, i);
        if (lua_isstring(L, -1)) {
          tab->labels[static_cast<std::size_t>(i - 1)] = lua_tostring(L, -1);
        }
        lua_pop(L, 1);
      }
      if (const ControlStyle* style = FindStyle(tab->Uid()); style && style->tabStyle.configured) {
        SyncTabGeometry(tab, style->tabStyle);
      } else {
        tab->RecalculateWidths();
        tab->FitToTabs();
        tab->Invalidate();
      }
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTabStyle(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabStyle requires a UITabControl");
      luaL_checktype(L, 2, LUA_TTABLE);

      ControlStyle& style = GetOrCreateStyle(tab->Uid());
      TabStyle& ts = style.tabStyle;
      ts.configured = true;

      lua_getfield(L, 2, "layout");
      if (!lua_isnil(L, -1)) {
        tab->layout = ParseTabLayoutArg(L, lua_gettop(L));
      }
      lua_pop(L, 1);

      std::string modeStr;
      if (ReadTableStringField(L, 2, "mode", modeStr)) {
        ts.mode = ParseTabModeArg(modeStr.c_str());
      }
      std::string dirStr;
      if (ReadTableStringField(L, 2, "textDirection", dirStr)) {
        ts.textDirection = ParseTabTextDirectionArg(dirStr.c_str());
      }
      ReadTableIntField(L, 2, "tabWidth", ts.tabWidth);
      ReadTableIntField(L, 2, "tabHeight", ts.tabHeight);
      ReadTableIntField(L, 2, "iconWidth", ts.iconWidth);
      ReadTableIntField(L, 2, "iconHeight", ts.iconHeight);
      ReadTableIntField(L, 2, "iconGap", ts.iconGap);
      ReadTableIntField(L, 2, "spacing", ts.spacing);
      ReadTableBoolField(L, 2, "bold", ts.bold);
      ReadTableBoolField(L, 2, "horizontalTextInVertical", ts.horizontalTextInVertical);

      int fontSize = 0;
      if (ReadTableIntField(L, 2, "fontSize", fontSize) && fontSize >= 6) {
        tab->fontSize = fontSize;
      }

      lua_getfield(L, 2, "texts");
      if (lua_istable(L, -1)) {
        const int tIdx = lua_gettop(L);
        const int len = static_cast<int>(lua_objlen(L, tIdx));
        for (int i = 1; i <= len && static_cast<std::size_t>(i - 1) < tab->labels.size(); ++i) {
          lua_rawgeti(L, tIdx, i);
          if (lua_isstring(L, -1)) {
            tab->labels[static_cast<std::size_t>(i - 1)] = lua_tostring(L, -1);
          }
          lua_pop(L, 1);
        }
      }
      lua_pop(L, 1);

      lua_getfield(L, 2, "icons");
      if (lua_istable(L, -1)) {
        ReadTabIconsTable(L, lua_gettop(L), ts);
      }
      lua_pop(L, 1);

      lua_getfield(L, 2, "colors");
      if (lua_istable(L, -1)) {
        ApplyTabColorsTable(L, lua_gettop(L), tab);
      }
      lua_pop(L, 1);

      SyncTabGeometry(tab, ts);
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTabHeight(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabHeight requires a UITabControl");
      tab->tabHeight = std::max(10, static_cast<int>(luaL_checkinteger(L, 2)));
      if (ControlStyle* style = FindStyle(tab->Uid()); style && style->tabStyle.configured) {
        style->tabStyle.tabHeight = tab->tabHeight;
        SyncTabGeometry(tab, style->tabStyle);
      } else {
        tab->RecalculateWidths();
        tab->FitToTabs();
        tab->Invalidate();
      }
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTabPadding(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabPadding requires a UITabControl");
      tab->tabPadding = std::max(0, static_cast<int>(luaL_checkinteger(L, 2)));
      if (const ControlStyle* style = FindStyle(tab->Uid()); style && style->tabStyle.configured) {
        SyncTabGeometry(tab, style->tabStyle);
      } else {
        tab->RecalculateWidths();
        tab->FitToTabs();
        tab->Invalidate();
      }
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTabFontSize(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabFontSize requires a UITabControl");
      tab->fontSize = std::max(6, static_cast<int>(luaL_checkinteger(L, 2)));
      if (const ControlStyle* style = FindStyle(tab->Uid()); style && style->tabStyle.configured) {
        SyncTabGeometry(tab, style->tabStyle);
      } else {
        tab->RecalculateWidths();
        tab->FitToTabs();
        tab->Invalidate();
      }
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetTabText(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      auto* tab = dynamic_cast<UITabControl*>(w);
      if (!tab) return luaL_error(L, "SetTabText requires a UITabControl");
      const int idx = static_cast<int>(luaL_checkinteger(L, 2));
      const char* label = luaL_checkstring(L, 3);
      if (idx >= 0 && static_cast<std::size_t>(idx) < tab->labels.size()) {
        tab->labels[static_cast<std::size_t>(idx)] = label;
        if (const ControlStyle* style = FindStyle(tab->Uid()); style && style->tabStyle.configured) {
          SyncTabGeometry(tab, style->tabStyle);
        } else {
          tab->RecalculateWidths();
          tab->FitToTabs();
          tab->Invalidate();
        }
      }
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_GetTabCount(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      if (auto* tab = dynamic_cast<UITabControl*>(w)) {
        lua_pushinteger(L, static_cast<lua_Integer>(tab->labels.size()));
      } else {
        lua_pushinteger(L, 0);
      }
      return 1;
    }

    int Win_GetActiveTab(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      if (auto* tab = dynamic_cast<UITabControl*>(w)) {
        lua_pushinteger(L, tab->activeTabIndex);
      } else {
        lua_pushinteger(L, -1);
      }
      return 1;
    }

    // ---- ScrollBar methods ----
    int Win_SetScrollColors(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      luaL_checktype(L, 2, LUA_TTABLE);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.scrollBar.configured = true;
      if (ReadTableColorField(L, 2, "track", style.scrollBar.trackColor)) style.scrollBar.hasTrackColor = true;
      if (ReadTableColorField(L, 2, "thumb", style.scrollBar.thumbColor)) style.scrollBar.hasThumbColor = true;
      if (ReadTableColorField(L, 2, "arrow", style.scrollBar.arrowColor)) style.scrollBar.hasArrowColor = true;
      if (ReadTableColorField(L, 2, "border", style.scrollBar.borderColor)) style.scrollBar.hasBorderColor = true;
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetScrollBitmaps(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      luaL_checktype(L, 2, LUA_TTABLE);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.scrollBar.configured = true;
      if (ReadTableStringField(L, 2, "track", style.scrollBar.trackBitmap)) LoadCustomImage(style.scrollBar.trackBitmap);
      if (ReadTableStringField(L, 2, "thumb", style.scrollBar.thumbBitmap)) LoadCustomImage(style.scrollBar.thumbBitmap);
      if (ReadTableStringField(L, 2, "up", style.scrollBar.upBitmap)) LoadCustomImage(style.scrollBar.upBitmap);
      if (ReadTableStringField(L, 2, "down", style.scrollBar.downBitmap)) LoadCustomImage(style.scrollBar.downBitmap);
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetScrollThickness(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      if (auto* sb = dynamic_cast<UIScrollBar*>(w)) {
        const int thickness = std::max(4, static_cast<int>(luaL_checkinteger(L, 2)));
        sb->thickness = thickness;
        if (sb->vertical) {
          sb->Resize(thickness, sb->geometry.height);
        } else {
          sb->Resize(sb->geometry.width, thickness);
        }
        sb->Invalidate();
      }
      lua_pushvalue(L, 1);
      return 1;
    }

    // ---- ListBox methods ----
    int Win_SetSelectionColor(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      std::uint32_t color = 0;
      if (!ReadColorAt(L, 2, color)) return luaL_argerror(L, 2, "expected color");
      if (auto* list = dynamic_cast<UIListBox*>(w)) {
        list->selectionColor = ColorRGB(color);
        list->Invalidate();
      }
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetLineHeight(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      if (auto* list = dynamic_cast<UIListBox*>(w)) {
        list->lineHeight = std::max(8, static_cast<int>(luaL_checkinteger(L, 2)));
        list->Invalidate();
      }
      lua_pushvalue(L, 1);
      return 1;
    }

    // ---- Progress bar methods ----
    int Win_SetFillColor(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      std::uint32_t color = 0;
      if (!ReadColorAt(L, 2, color)) return luaL_argerror(L, 2, "expected color");
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.barGraph.configured = true;
      style.barGraph.hasFillColor = true;
      style.barGraph.fillColor = color;
      if (auto* bar2 = dynamic_cast<UIBarGraph2*>(w)) {
        bar2->m_fillRed = static_cast<int>(color & 0xFF);
        bar2->m_fillGreen = static_cast<int>((color >> 8) & 0xFF);
        bar2->m_fillBlue = static_cast<int>((color >> 16) & 0xFF);
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetBarBitmaps(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      style.barGraph.configured = true;
      style.barGraph.fillBitmap = luaL_checkstring(L, 2);
      LoadCustomImage(style.barGraph.fillBitmap);
      if (lua_isstring(L, 3)) {
        style.barGraph.bgBitmap = lua_tostring(L, 3);
        LoadCustomImage(style.barGraph.bgBitmap);
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    // ---- Inventory ItemGrid, ItemVisual & ItemCountText ----
    int Win_SetItemGrid(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      luaL_checktype(L, 2, LUA_TTABLE);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      ItemGridStyle& g = style.itemGrid;
      g.configured = true;
      ReadTableIntField(L, 2, "x", g.originX);
      ReadTableIntField(L, 2, "y", g.originY);
      ReadTableIntField(L, 2, "cellWidth", g.cellWidth);
      ReadTableIntField(L, 2, "cellHeight", g.cellHeight);
      if (ReadTableIntField(L, 2, "gapX", g.gapX)) g.gapX = std::max(0, g.gapX);
      if (ReadTableIntField(L, 2, "gapY", g.gapY)) g.gapY = std::max(0, g.gapY);
      ReadTableIntField(L, 2, "iconOffsetX", g.iconOffsetX);
      ReadTableIntField(L, 2, "iconOffsetY", g.iconOffsetY);
      ReadTableIntField(L, 2, "rightMargin", g.rightMargin);
      ReadTableIntField(L, 2, "bottomMargin", g.bottomMargin);
      ReadTableIntField(L, 2, "columns", g.explicitColumns);
      ReadTableIntField(L, 2, "rows", g.explicitRows);
      if (ReadTableIntField(L, 2, "slotBorderThickness", g.slotBorderThickness)) {
        g.slotBorderThickness = std::max(0, g.slotBorderThickness);
      }
      if (ReadTableIntField(L, 2, "slotRadius", g.slotRadius)) {
        g.slotRadius = std::max(0, g.slotRadius);
      }
      if (ReadTableStringField(L, 2, "slotBitmap", g.slotBitmap)) LoadCustomImage(g.slotBitmap);
      if (ReadTableStringField(L, 2, "lockedSlotBitmap", g.lockedSlotBitmap)) LoadCustomImage(g.lockedSlotBitmap);
      if (ReadTableStringField(L, 2, "selectedBitmap", g.selectedBitmap)) LoadCustomImage(g.selectedBitmap);
      if (ReadTableStringField(L, 2, "hoverBitmap", g.hoverBitmap)) LoadCustomImage(g.hoverBitmap);
      if (ReadTableColorField(L, 2, "slotColor", g.slotColor)) g.hasSlotColor = true;
      if (ReadTableColorField(L, 2, "slotBorderColor", g.slotBorderColor)) g.hasSlotBorderColor = true;
      if (ReadTableColorField(L, 2, "hoverColor", g.hoverColor)) g.hasHoverColor = true;
      if (ReadTableColorField(L, 2, "hoverBorderColor", g.hoverBorderColor)) g.hasHoverBorderColor = true;
      if (ReadTableColorField(L, 2, "selectedColor", g.selectedColor)) g.hasSelectedColor = true;
      if (ReadTableColorField(L, 2, "selectedBorderColor", g.selectedBorderColor)) g.hasSelectedBorderColor = true;
      if (ReadTableColorField(L, 2, "panelBgColor", g.panelBgColor)) g.hasPanelBgColor = true;
      if (ReadTableColorField(L, 2, "panelBorderColor", g.panelBorderColor)) g.hasPanelBorderColor = true;
      if (ReadTableIntField(L, 2, "panelRadius", g.panelRadius)) g.panelRadius = std::max(0, g.panelRadius);
      if (ReadTableIntField(L, 2, "panelPadding", g.panelPadding)) g.panelPadding = std::max(0, g.panelPadding);

      if (auto* inv = dynamic_cast<UIItemWnd*>(w)) {
        RecalculateInventoryGrid(inv, style);
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetItemVisual(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      luaL_checktype(L, 2, LUA_TTABLE);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      ItemVisualStyle& v = style.itemVisual;
      v.configured = true;

      int iconSize = v.iconSize;
      if (ReadTableIntField(L, 2, "iconSize", iconSize)) {
        v.iconSize = std::clamp(iconSize, 8, 128);
      }

      std::string shadowStr;
      if (ReadTableStringField(L, 2, "shadowType", shadowStr)) {
        if (_stricmp(shadowStr.c_str(), "drop") == 0) v.shadowType = ItemShadowType::Drop;
        else if (_stricmp(shadowStr.c_str(), "ellipse") == 0 || _stricmp(shadowStr.c_str(), "oval") == 0)
          v.shadowType = ItemShadowType::Ellipse;
        else v.shadowType = ItemShadowType::None;
      }
      ReadTableColorField(L, 2, "shadowColor", v.shadowColor);
      ReadTableIntField(L, 2, "shadowOffsetX", v.shadowOffsetX);
      ReadTableIntField(L, 2, "shadowOffsetY", v.shadowOffsetY);
      int blur = v.shadowBlur;
      if (ReadTableIntField(L, 2, "shadowBlur", blur)) {
        v.shadowBlur = std::clamp(blur, 0, 2);
      }

      ReadTableBoolField(L, 2, "showQuantity", v.showQuantity);
      ReadTableIntField(L, 2, "qtyOffsetX", v.qtyOffsetX);
      ReadTableIntField(L, 2, "qtyOffsetY", v.qtyOffsetY);
      ReadTableIntField(L, 2, "qtyFontFamily", v.qtyFontFamily);
      int qtyFontSize = v.qtyFontSize;
      if (ReadTableIntField(L, 2, "qtyFontSize", qtyFontSize)) {
        v.qtyFontSize = std::max(6, qtyFontSize);
      }
      ReadTableBoolField(L, 2, "qtyBold", v.qtyBold);
      ReadTableColorField(L, 2, "qtyColor", v.qtyColor);
      ReadTableBoolField(L, 2, "qtyOutline", v.qtyOutline);
      ReadTableColorField(L, 2, "qtyOutlineColor", v.qtyOutlineColor);

      std::string alignStr;
      if (ReadTableStringField(L, 2, "qtyAlign", alignStr)) {
        if (_stricmp(alignStr.c_str(), "left") == 0) v.qtyAlign = 0;
        else if (_stricmp(alignStr.c_str(), "center") == 0) v.qtyAlign = 1;
        else v.qtyAlign = 2;
      }

      if (ReadTableColorField(L, 2, "damagedTint", v.damagedTint)) v.hasDamagedTint = true;
      if (ReadTableColorField(L, 2, "unidentifiedTint", v.unidentifiedTint)) v.hasUnidentifiedTint = true;

      // Optional cardSlots badge subtable
      lua_getfield(L, 2, "cardSlots");
      if (lua_istable(L, -1)) {
        const int t = lua_gettop(L);
        ReadTableBoolField(L, t, "enabled", v.cardSlots.enabled);
        ReadTableColorField(L, t, "emptyColor", v.cardSlots.emptyColor);
        ReadTableColorField(L, t, "filledColor", v.cardSlots.filledColor);
        ReadTableColorField(L, t, "borderColor", v.cardSlots.borderColor);
        if (ReadTableIntField(L, t, "size", v.cardSlots.size)) v.cardSlots.size = std::clamp(v.cardSlots.size, 3, 8);
        if (ReadTableIntField(L, t, "gap", v.cardSlots.gap)) v.cardSlots.gap = std::max(0, v.cardSlots.gap);
        ReadTableIntField(L, t, "offsetX", v.cardSlots.offsetX);
        ReadTableIntField(L, t, "offsetY", v.cardSlots.offsetY);
      }
      lua_pop(L, 1);

      // Optional unidentifiedBadge subtable
      lua_getfield(L, 2, "unidentifiedBadge");
      if (lua_istable(L, -1)) {
        const int t = lua_gettop(L);
        ReadTableBoolField(L, t, "enabled", v.unidentifiedBadge.enabled);
        ReadTableStringField(L, t, "text", v.unidentifiedBadge.text);
        ReadTableColorField(L, t, "bgColor", v.unidentifiedBadge.bgColor);
        ReadTableColorField(L, t, "borderColor", v.unidentifiedBadge.borderColor);
        ReadTableColorField(L, t, "textColor", v.unidentifiedBadge.textColor);
        ReadTableIntField(L, t, "offsetX", v.unidentifiedBadge.offsetX);
        ReadTableIntField(L, t, "offsetY", v.unidentifiedBadge.offsetY);
      }
      lua_pop(L, 1);

      // Optional refineBadge subtable
      lua_getfield(L, 2, "refineBadge");
      if (lua_istable(L, -1)) {
        const int t = lua_gettop(L);
        ReadTableBoolField(L, t, "enabled", v.refineBadge.enabled);
        ReadTableColorField(L, t, "color", v.refineBadge.color);
        ReadTableColorField(L, t, "outlineColor", v.refineBadge.outlineColor);
        if (ReadTableIntField(L, t, "fontSize", v.refineBadge.fontSize)) {
          v.refineBadge.fontSize = std::max(7, v.refineBadge.fontSize);
        }
        ReadTableIntField(L, t, "offsetX", v.refineBadge.offsetX);
        ReadTableIntField(L, t, "offsetY", v.refineBadge.offsetY);
      }
      lua_pop(L, 1);

      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetCategoryGrid(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      luaL_checktype(L, 2, LUA_TTABLE);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      CategoryGridStyle& cg = style.categoryGrid;
      cg.enabled = true;
      ReadTableBoolField(L, 2, "enabled", cg.enabled);
      ReadTableIntField(L, 2, "x", cg.x);
      ReadTableIntField(L, 2, "y", cg.y);
      if (ReadTableIntField(L, 2, "width", cg.width)) cg.width = std::max(32, cg.width);
      if (ReadTableIntField(L, 2, "columns", cg.columns)) cg.columns = std::max(1, cg.columns);
      if (ReadTableIntField(L, 2, "rowHeight", cg.rowHeight)) cg.rowHeight = std::max(14, cg.rowHeight);
      if (ReadTableIntField(L, 2, "gapX", cg.gapX)) cg.gapX = std::max(0, cg.gapX);
      if (ReadTableIntField(L, 2, "gapY", cg.gapY)) cg.gapY = std::max(0, cg.gapY);
      if (ReadTableIntField(L, 2, "radius", cg.radius)) cg.radius = std::max(0, cg.radius);
      ReadTableBoolField(L, 2, "hideNativeTabs", cg.hideNativeTabs);
      ReadTableColorField(L, 2, "bgColor", cg.bgColor);
      ReadTableColorField(L, 2, "activeBgColor", cg.activeBgColor);
      ReadTableColorField(L, 2, "hoverBgColor", cg.hoverBgColor);
      ReadTableColorField(L, 2, "borderColor", cg.borderColor);
      ReadTableColorField(L, 2, "activeBorderColor", cg.activeBorderColor);
      ReadTableColorField(L, 2, "textColor", cg.textColor);
      ReadTableColorField(L, 2, "activeTextColor", cg.activeTextColor);
      ReadTableColorField(L, 2, "countColor", cg.countColor);
      ReadTableColorField(L, 2, "activeCountColor", cg.activeCountColor);
      if (ReadTableIntField(L, 2, "fontSize", cg.fontSize)) cg.fontSize = std::max(8, cg.fontSize);
      ReadTableBoolField(L, 2, "bold", cg.bold);
      ReadTableBoolField(L, 2, "showCount", cg.showCount);
      if (ReadTableIntField(L, 2, "iconSize", cg.iconSize)) cg.iconSize = std::clamp(cg.iconSize, 8, 32);

      lua_getfield(L, 2, "categories");
      if (lua_istable(L, -1)) {
        const int arrIdx = lua_gettop(L);
        const int len = static_cast<int>(lua_objlen(L, arrIdx));
        cg.categories.clear();
        cg.categories.reserve(static_cast<std::size_t>(std::max(0, len)));
        for (int i = 1; i <= len; ++i) {
          lua_rawgeti(L, arrIdx, i);
          if (lua_istable(L, -1)) {
            const int t = lua_gettop(L);
            CategoryEntry entry;
            ReadTableStringField(L, t, "id", entry.id);
            ReadTableStringField(L, t, "label", entry.label);
            ReadTableStringField(L, t, "filter", entry.filter);
            if (entry.filter.empty()) entry.filter = entry.id;
            if (ReadTableStringField(L, t, "icon", entry.iconPath)) LoadCustomImage(entry.iconPath);
            if (ReadTableStringField(L, t, "activeIcon", entry.activeIconPath)) LoadCustomImage(entry.activeIconPath);
            cg.categories.push_back(std::move(entry));
          }
          lua_pop(L, 1);
        }
      }
      lua_pop(L, 1);

      if (auto* inv = dynamic_cast<UIItemWnd*>(w)) {
        if (inv->tabs && cg.enabled && cg.hideNativeTabs) {
          inv->tabs->Show(WINDOW_HIDDEN);
        }
        RecalculateInventoryGrid(inv, style);
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetSearchBar(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      luaL_checktype(L, 2, LUA_TTABLE);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      SearchBarStyle& sb = style.searchBar;
      sb.enabled = true;
      ReadTableBoolField(L, 2, "enabled", sb.enabled);
      ReadTableIntField(L, 2, "x", sb.x);
      ReadTableIntField(L, 2, "y", sb.y);
      if (ReadTableIntField(L, 2, "width", sb.width)) sb.width = std::max(40, sb.width);
      if (ReadTableIntField(L, 2, "height", sb.height)) sb.height = std::max(16, sb.height);
      if (ReadTableIntField(L, 2, "radius", sb.radius)) sb.radius = std::max(0, sb.radius);
      ReadTableColorField(L, 2, "bgColor", sb.bgColor);
      ReadTableColorField(L, 2, "focusBgColor", sb.focusBgColor);
      ReadTableColorField(L, 2, "borderColor", sb.borderColor);
      ReadTableColorField(L, 2, "focusBorderColor", sb.focusBorderColor);
      ReadTableColorField(L, 2, "textColor", sb.textColor);
      ReadTableColorField(L, 2, "placeholderColor", sb.placeholderColor);
      ReadTableStringField(L, 2, "placeholder", sb.placeholder);
      if (ReadTableStringField(L, 2, "icon", sb.iconPath)) LoadCustomImage(sb.iconPath);
      if (ReadTableIntField(L, 2, "fontSize", sb.fontSize)) sb.fontSize = std::max(8, sb.fontSize);
      ReadTableBoolField(L, 2, "clearButton", sb.clearButton);

      if (auto* inv = dynamic_cast<UIItemWnd*>(w)) {
        SyncInventorySearchControl(inv, style);
        RecalculateInventoryGrid(inv, style);
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetWeightBar(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      luaL_checktype(L, 2, LUA_TTABLE);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      WeightBarStyle& wb = style.weightBar;
      wb.configured = true;
      ReadTableBoolField(L, 2, "visible", wb.visible);
      ReadTableIntField(L, 2, "x", wb.x);
      ReadTableIntField(L, 2, "y", wb.y);
      if (ReadTableIntField(L, 2, "width", wb.width)) wb.width = std::max(40, wb.width);
      if (ReadTableIntField(L, 2, "height", wb.height)) wb.height = std::max(8, wb.height);
      if (ReadTableStringField(L, 2, "icon", wb.iconPath)) LoadCustomImage(wb.iconPath);
      if (ReadTableIntField(L, 2, "iconSize", wb.iconSize)) wb.iconSize = std::clamp(wb.iconSize, 8, 24);
      ReadTableBoolField(L, 2, "showText", wb.showText);
      ReadTableStringField(L, 2, "textFormat", wb.textFormat);
      ReadTableBoolField(L, 2, "showStatus", wb.showStatus);
      lua_getfield(L, 2, "statusLabels");
      if (lua_istable(L, -1)) {
        const int t = lua_gettop(L);
        ReadTableStringField(L, t, "normal", wb.statusNormal);
        ReadTableStringField(L, t, "warn50", wb.statusWarn50);
        ReadTableStringField(L, t, "warn90", wb.statusWarn90);
      }
      lua_pop(L, 1);
      int bPos = 0;
      if (ReadTableIntField(L, 2, "barX", bPos)) {
        wb.barX = bPos;
        wb.hasBarPos = true;
      }
      if (ReadTableIntField(L, 2, "barY", bPos)) {
        wb.barY = bPos;
        wb.hasBarPos = true;
      }
      if (ReadTableIntField(L, 2, "barWidth", wb.barWidth)) wb.barWidth = std::max(0, wb.barWidth);
      if (ReadTableIntField(L, 2, "barHeight", wb.barHeight)) wb.barHeight = std::max(2, wb.barHeight);
      if (ReadTableIntField(L, 2, "barRadius", wb.barRadius)) wb.barRadius = std::max(0, wb.barRadius);
      ReadTableColorField(L, 2, "trackColor", wb.trackColor);
      ReadTableColorField(L, 2, "normalColor", wb.normalColor);
      ReadTableColorField(L, 2, "warn50Color", wb.warn50Color);
      ReadTableColorField(L, 2, "warn90Color", wb.warn90Color);
      ReadTableColorField(L, 2, "textColor", wb.textColor);
      if (ReadTableColorField(L, 2, "statusColor", wb.statusColor)) wb.hasStatusColor = true;
      if (ReadTableIntField(L, 2, "fontSize", wb.fontSize)) wb.fontSize = std::max(8, wb.fontSize);
      ReadTableBoolField(L, 2, "bold", wb.bold);
      ReadTableStringField(L, 2, "thousandsSeparator", wb.thousandsSeparator);

      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetZenyText(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      luaL_checktype(L, 2, LUA_TTABLE);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      ZenyTextStyle& zt = style.zenyText;
      zt.configured = true;
      ReadTableBoolField(L, 2, "visible", zt.visible);
      ReadTableIntField(L, 2, "x", zt.x);
      ReadTableIntField(L, 2, "y", zt.y);
      if (ReadTableIntField(L, 2, "width", zt.width)) zt.width = std::max(16, zt.width);
      std::string alignStr;
      if (ReadTableStringField(L, 2, "align", alignStr)) {
        if (_stricmp(alignStr.c_str(), "left") == 0) zt.align = 0;
        else if (_stricmp(alignStr.c_str(), "center") == 0) zt.align = 1;
        else zt.align = 2;
      }
      if (ReadTableStringField(L, 2, "icon", zt.iconPath)) LoadCustomImage(zt.iconPath);
      if (ReadTableIntField(L, 2, "iconSize", zt.iconSize)) zt.iconSize = std::clamp(zt.iconSize, 8, 24);
      if (ReadTableIntField(L, 2, "iconGap", zt.iconGap)) zt.iconGap = std::max(0, zt.iconGap);
      ReadTableColorField(L, 2, "color", zt.color);
      if (ReadTableIntField(L, 2, "fontSize", zt.fontSize)) zt.fontSize = std::max(8, zt.fontSize);
      ReadTableBoolField(L, 2, "bold", zt.bold);
      ReadTableStringField(L, 2, "thousandsSeparator", zt.thousandsSeparator);

      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetItemCountText(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      luaL_checktype(L, 2, LUA_TTABLE);
      ControlStyle& style = GetOrCreateStyle(w->Uid());
      ItemCountTextStyle& c = style.itemCountText;
      c.configured = true;
      ReadTableBoolField(L, 2, "visible", c.visible);
      int posVal = 0;
      if (ReadTableIntField(L, 2, "x", posVal)) {
        c.x = posVal;
        c.hasPosition = true;
      }
      if (ReadTableIntField(L, 2, "y", posVal)) {
        c.y = posVal;
        c.hasPosition = true;
      }
      ReadTableIntField(L, 2, "fontFamily", c.fontFamily);
      ReadTableIntField(L, 2, "fontSize", c.fontSize);
      ReadTableBoolField(L, 2, "bold", c.bold);
      ReadTableColorField(L, 2, "color", c.normalColor);
      ReadTableColorField(L, 2, "fullColor", c.fullColor);
      if (ReadTableColorField(L, 2, "maxColor", c.maxColor)) c.hasMaxColor = true;
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    // ---- Decorative visual overlays (no control duplication on reload) ----
    DecorElement& UpsertDecor(ControlStyle& style, const std::string& name) {
      for (DecorElement& d : style.decorations) {
        if (d.name == name) return d;
      }
      style.decorations.push_back(DecorElement{});
      style.decorations.back().name = name;
      return style.decorations.back();
    }

    int Win_SetDecorImage(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const char* name = luaL_checkstring(L, 2);
      const char* path = luaL_checkstring(L, 3);
      const int x = static_cast<int>(luaL_checkinteger(L, 4));
      const int y = static_cast<int>(luaL_checkinteger(L, 5));
      const int width = static_cast<int>(luaL_optinteger(L, 6, 0));
      const int height = static_cast<int>(luaL_optinteger(L, 7, 0));
      const bool transparent = lua_isnoneornil(L, 8) ? true : (lua_toboolean(L, 8) != 0);

      ControlStyle& style = GetOrCreateStyle(w->Uid());
      DecorElement& d = UpsertDecor(style, name);
      d.kind = DecorKind::Image;
      d.imagePath = path;
      d.x = x;
      d.y = y;
      d.width = width;
      d.height = height;
      d.transparent = transparent;
      LoadCustomImage(d.imagePath);
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetDecorRect(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const char* name = luaL_checkstring(L, 2);
      const int x = static_cast<int>(luaL_checkinteger(L, 3));
      const int y = static_cast<int>(luaL_checkinteger(L, 4));
      const int width = static_cast<int>(luaL_checkinteger(L, 5));
      const int height = static_cast<int>(luaL_checkinteger(L, 6));
      std::uint32_t color = 0;
      if (!ReadColorAt(L, 7, color)) return luaL_argerror(L, 7, "expected fill color");

      ControlStyle& style = GetOrCreateStyle(w->Uid());
      DecorElement& d = UpsertDecor(style, name);
      d.kind = DecorKind::Rect;
      d.x = x;
      d.y = y;
      d.width = width;
      d.height = height;
      d.color = color;
      d.hasBorder = false;
      d.borderThickness = 1;
      d.radius = 0;
      if (lua_istable(L, 8)) {
        // Distinguish color table {r,g,b[,a]} from options table { borderColor, borderThickness, radius }
        lua_rawgeti(L, 8, 1);
        const bool isColorArr = (lua_isnumber(L, -1) != 0);
        lua_pop(L, 1);
        if (isColorArr) {
          if (ReadColorAt(L, 8, d.borderColor)) {
            d.hasBorder = true;
            d.borderThickness = std::max(1, static_cast<int>(luaL_optinteger(L, 9, 1)));
            d.radius = std::max(0, static_cast<int>(luaL_optinteger(L, 10, 0)));
          }
        } else {
          if (ReadTableColorField(L, 8, "borderColor", d.borderColor)) d.hasBorder = true;
          if (ReadTableIntField(L, 8, "borderThickness", d.borderThickness)) {
            d.borderThickness = std::max(1, d.borderThickness);
          }
          if (ReadTableIntField(L, 8, "radius", d.radius)) d.radius = std::max(0, d.radius);
        }
      } else if (!lua_isnoneornil(L, 8) && ReadColorAt(L, 8, d.borderColor)) {
        d.hasBorder = true;
        d.borderThickness = std::max(1, static_cast<int>(luaL_optinteger(L, 9, 1)));
        d.radius = std::max(0, static_cast<int>(luaL_optinteger(L, 10, 0)));
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_SetDecorText(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const char* name = luaL_checkstring(L, 2);
      const char* text = luaL_checkstring(L, 3);
      const int x = static_cast<int>(luaL_checkinteger(L, 4));
      const int y = static_cast<int>(luaL_checkinteger(L, 5));

      ControlStyle& style = GetOrCreateStyle(w->Uid());
      DecorElement& d = UpsertDecor(style, name);
      d.kind = DecorKind::Text;
      d.text = text;
      d.x = x;
      d.y = y;
      d.color = 0xFFFFFFFFu;
      d.fontFamily = 0;
      d.fontSize = 12;
      d.bold = false;
      d.italic = false;
      d.align = 0;
      d.width = 0;
      d.hasOutline = false;

      if (lua_istable(L, 6)) {
        ReadTableColorField(L, 6, "color", d.color);
        ReadTableIntField(L, 6, "fontFamily", d.fontFamily);
        ReadTableIntField(L, 6, "fontSize", d.fontSize);
        ReadTableBoolField(L, 6, "bold", d.bold);
        ReadTableBoolField(L, 6, "italic", d.italic);
        ReadTableIntField(L, 6, "width", d.width);
        if (ReadTableColorField(L, 6, "outlineColor", d.outlineColor)) d.hasOutline = true;
        std::string alignStr;
        if (ReadTableStringField(L, 6, "align", alignStr)) {
          if (alignStr == "center") d.align = 1;
          else if (alignStr == "right") d.align = 2;
          else d.align = 0;
        }
      }
      w->Invalidate();
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_RemoveDecor(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      const char* name = luaL_checkstring(L, 2);
      if (ControlStyle* style = FindStyle(w->Uid())) {
        auto& vec = style->decorations;
        vec.erase(std::remove_if(vec.begin(), vec.end(), [&](const DecorElement& d) { return d.name == name; }),
                  vec.end());
        w->Invalidate();
      }
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_ClearDecor(lua_State* L) {
      UIWindow* w = CheckWindow(L);
      if (ControlStyle* style = FindStyle(w->Uid())) {
        style->decorations.clear();
        w->Invalidate();
      }
      lua_pushvalue(L, 1);
      return 1;
    }

    int Win_ToString(lua_State* L) {
      auto* ud = static_cast<WindowUserdata*>(luaL_checkudata(L, 1, kWindowMeta));
      if (UIWindow* w = FindLiveWindowByUid(ud->uid)) {
        const std::string type = GetCleanTypeName(w);
        const std::string name = GetControlName(w->Uid());
        lua_pushfstring(L, "UIWindow<%s name='%s' id=%d uid=%u>", type.c_str(), name.c_str(), w->geometry.id,
                        static_cast<unsigned>(ud->uid));
      } else {
        lua_pushfstring(L, "UIWindow<invalid uid=%u>", static_cast<unsigned>(ud->uid));
      }
      return 1;
    }

    int Win_Equal(lua_State* L) {
      auto* a = static_cast<WindowUserdata*>(luaL_checkudata(L, 1, kWindowMeta));
      auto* b = static_cast<WindowUserdata*>(luaL_checkudata(L, 2, kWindowMeta));
      lua_pushboolean(L, a->uid == b->uid);
      return 1;
    }

    // ---- Global UI.* functions ----
    int UI_GetWindow(lua_State* L) {
      int wid = -1;
      if (lua_isnumber(L, 1)) {
        wid = static_cast<int>(lua_tointeger(L, 1));
      } else if (lua_isstring(L, 1)) {
        wid = WindowIdForFolder(lua_tostring(L, 1));
      } else {
        return luaL_argerror(L, 1, "expected WindowId integer or window folder name");
      }
      UIWindow* w = wid >= 0 ? LookupWindowById(wid) : nullptr;
      if (w) RegisterKnownControlNames(w);
      PushWindow(L, w);
      return 1;
    }

    int UI_GetOpenWindows(lua_State* L) {
      lua_newtable(L);
      int idx = 1;
      for (UIWindow* w : g_windowMgr.rendered) {
        if (!w) continue;
        PushWindow(L, w);
        lua_rawseti(L, -2, idx++);
      }
      return 1;
    }

    int UI_RegisterWindow(lua_State* L) {
      const int wid = static_cast<int>(luaL_checkinteger(L, 1));
      const char* folder = luaL_checkstring(L, 2);
      RegisterWindowFolder(wid, folder);
      return 0;
    }

    int UI_ReloadLayout(lua_State* L) {
      const char* target = luaL_optstring(L, 1, "");
      std::string err;
      const bool ok = ReloadLayout(target, &err);
      lua_pushboolean(L, ok ? 1 : 0);
      if (!ok) {
        lua_pushlstring(L, err.c_str(), err.size());
        return 2;
      }
      return 1;
    }

    int UI_ClearImageCache(lua_State*) {
      ClearImageCache();
      return 0;
    }

    int UI_GetScreenSize(lua_State* L) {
      const int w = g_renderer ? g_renderer->viewport.width : g_windowMgr.screenWidth;
      const int h = g_renderer ? g_renderer->viewport.height : g_windowMgr.screenHeight;
      lua_pushinteger(L, w);
      lua_pushinteger(L, h);
      return 2;
    }

    int UI_ImageExists(lua_State* L) {
      lua_pushboolean(L, ResourceFileExists(luaL_checkstring(L, 1)) ? 1 : 0);
      return 1;
    }

    int UI_FileExists(lua_State* L) {
      const std::string path = luaL_checkstring(L, 1);
      lua_pushboolean(L, (ResourceFileExists(path) || ResourceFileExists(BuildInterfacePath(path))) ? 1 : 0);
      return 1;
    }

    int UI_Log(lua_State* L) {
      LogInfo("[Lua] %s", luaL_checkstring(L, 1));
      return 0;
    }

    int UI_ChatPrint(lua_State* L) {
      const char* msg = luaL_checkstring(L, 1);
      std::uint32_t color = 0x00FFFF;
      if (!lua_isnoneornil(L, 2)) {
        ReadColorAt(L, 2, color);
      }
      ChatPrint(msg, ColorRGB(color));
      return 0;
    }

    int UI_RGB(lua_State* L) {
      const int r = static_cast<int>(luaL_checkinteger(L, 1));
      const int g = static_cast<int>(luaL_checkinteger(L, 2));
      const int b = static_cast<int>(luaL_checkinteger(L, 3));
      lua_pushnumber(L, static_cast<lua_Number>(PackRGB(r, g, b)));
      return 1;
    }

    int UI_RGBA(lua_State* L) {
      const int r = static_cast<int>(luaL_checkinteger(L, 1));
      const int g = static_cast<int>(luaL_checkinteger(L, 2));
      const int b = static_cast<int>(luaL_checkinteger(L, 3));
      const int a = std::clamp(static_cast<int>(luaL_optinteger(L, 4, 255)), 0, 255);
      lua_pushnumber(L, static_cast<lua_Number>(PackRGBA(r, g, b, a)));
      return 1;
    }

    int UI_Hex(lua_State* L) {
      std::uint32_t color = 0;
      if (!ParseHexColor(luaL_checkstring(L, 1), color)) {
        return luaL_argerror(L, 1, "expected '#RRGGBB' or '#RRGGBBAA'");
      }
      lua_pushnumber(L, static_cast<lua_Number>(color));
      return 1;
    }

    int UI_GetWeight(lua_State* L) {
      const int weight = std::max(0, g_session.m_weight);
      const int maxWeight = std::max(0, g_session.m_maxWeight);
      const int percent = (maxWeight > 0) ? (weight * 100 / maxWeight) : 0;
      lua_pushinteger(L, weight);
      lua_pushinteger(L, maxWeight);
      lua_pushinteger(L, percent);
      return 3;
    }

    int UI_GetZeny(lua_State* L) {
      lua_pushinteger(L, g_session.m_zeny);
      return 1;
    }

    void RegisterWindowMetatable(lua_State* L) {
      static const luaL_Reg kMethods[] = {
        {"IsValid", Win_IsValid},
        {"GetId", Win_GetId},
        {"GetUid", Win_GetUid},
        {"GetName", Win_GetName},
        {"SetName", Win_SetName},
        {"GetType", Win_GetType},
        {"GetParent", Win_GetParent},
        {"GetChildren", Win_GetChildren},
        {"FindChild", Win_FindChild},
        {"FindChildById", Win_FindChildById},
        {"FindChildByName", Win_FindChildByName},
        {"FindChildrenByType", Win_FindChildrenByType},
        {"DumpTree", Win_DumpTree},

        {"Move", Win_Move},
        {"SetPosition", Win_Move},
        {"GetPosition", Win_GetPosition},
        {"SetSize", Win_SetSize},
        {"Resize", Win_SetSize},
        {"GetSize", Win_GetSize},
        {"SetBounds", Win_SetBounds},
        {"GetBounds", Win_GetBounds},
        {"SetVisible", Win_SetVisible},
        {"Show", Win_Show},
        {"Hide", Win_Hide},
        {"IsVisible", Win_IsVisible},
        {"SetEnabled", Win_SetEnabled},
        {"SetAlpha", Win_SetAlpha},
        {"GetAlpha", Win_GetAlpha},
        {"SetOpacity", Win_SetOpacity},
        {"SetSizeConstraints", Win_SetSizeConstraints},
        {"Invalidate", Win_Invalidate},
        {"ResetStyle", Win_ResetStyle},

        {"SetBackground", Win_SetBackground},
        {"ClearBackground", Win_ClearBackground},
        {"SetBackgroundColor", Win_SetBackgroundColor},
        {"SetBorder", Win_SetBorder},
        {"SetBorderColor", Win_SetBorder},
        {"SetTitleBarVisible", Win_SetTitleBarVisible},
        {"SetBottomBarVisible", Win_SetBottomBarVisible},
        {"SetTitleText", Win_SetTitleText},
        {"SetDragBarHeight", Win_SetDragBarHeight},

        {"SetBitmap", Win_SetBitmap},
        {"SetBitmaps", Win_SetBitmaps},
        {"SetCheckBitmaps", Win_SetBitmaps},
        {"SetNormalBitmap", Win_SetNormalBitmap},
        {"SetHoverBitmap", Win_SetHoverBitmap},
        {"SetPressedBitmap", Win_SetPressedBitmap},
        {"SetDisabledBitmap", Win_SetDisabledBitmap},
        {"SetScaleBitmap", Win_SetScaleBitmap},
        {"IsChecked", Win_IsChecked},

        {"SetText", Win_SetText},
        {"GetText", Win_GetText},
        {"SetFont", Win_SetFont},
        {"SetTextColor", Win_SetTextColor},
        {"SetOutlineColor", Win_SetOutlineColor},
        {"SetTooltip", Win_SetTooltip},

        {"SetTabColors", Win_SetTabColors},
        {"SetTabLayout", Win_SetTabLayout},
        {"SetTabMode", Win_SetTabMode},
        {"SetTabTextDirection", Win_SetTabTextDirection},
        {"SetTabSize", Win_SetTabSize},
        {"SetTabIconSize", Win_SetTabIconSize},
        {"SetTabIcon", Win_SetTabIcon},
        {"SetTabIcons", Win_SetTabIcons},
        {"SetTabSpacing", Win_SetTabSpacing},
        {"SetTabTexts", Win_SetTabTexts},
        {"SetTabStyle", Win_SetTabStyle},
        {"SetTabHeight", Win_SetTabHeight},
        {"SetTabPadding", Win_SetTabPadding},
        {"SetTabFontSize", Win_SetTabFontSize},
        {"SetTabText", Win_SetTabText},
        {"GetTabCount", Win_GetTabCount},
        {"GetActiveTab", Win_GetActiveTab},

        {"SetScrollColors", Win_SetScrollColors},
        {"SetScrollBitmaps", Win_SetScrollBitmaps},
        {"SetScrollThickness", Win_SetScrollThickness},

        {"SetSelectionColor", Win_SetSelectionColor},
        {"SetLineHeight", Win_SetLineHeight},

        {"SetFillColor", Win_SetFillColor},
        {"SetBarBitmaps", Win_SetBarBitmaps},

        {"SetItemGrid", Win_SetItemGrid},
        {"SetItemVisual", Win_SetItemVisual},
        {"SetItemCountText", Win_SetItemCountText},
        {"SetCategoryGrid", Win_SetCategoryGrid},
        {"SetSearchBar", Win_SetSearchBar},
        {"SetWeightBar", Win_SetWeightBar},
        {"SetZenyText", Win_SetZenyText},

        {"SetDecorImage", Win_SetDecorImage},
        {"SetDecorRect", Win_SetDecorRect},
        {"SetDecorText", Win_SetDecorText},
        {"RemoveDecor", Win_RemoveDecor},
        {"ClearDecor", Win_ClearDecor},
        {nullptr, nullptr},
      };

      luaL_newmetatable(L, kWindowMeta);
      lua_pushcfunction(L, Win_ToString);
      lua_setfield(L, -2, "__tostring");
      lua_pushcfunction(L, Win_Equal);
      lua_setfield(L, -2, "__eq");

      lua_newtable(L);
      luaL_register(L, nullptr, kMethods);
      lua_setfield(L, -2, "__index");
      lua_pop(L, 1);
    }

    void RegisterGlobalApi(lua_State* L) {
      static const luaL_Reg kUIFuncs[] = {
        {"GetWindow", UI_GetWindow},
        {"GetOpenWindows", UI_GetOpenWindows},
        {"RegisterWindow", UI_RegisterWindow},
        {"ReloadLayout", UI_ReloadLayout},
        {"ClearImageCache", UI_ClearImageCache},
        {"GetScreenSize", UI_GetScreenSize},
        {"ImageExists", UI_ImageExists},
        {"FileExists", UI_FileExists},
        {"Log", UI_Log},
        {"ChatPrint", UI_ChatPrint},
        {"RGB", UI_RGB},
        {"RGBA", UI_RGBA},
        {"Hex", UI_Hex},
        {"GetWeight", UI_GetWeight},
        {"GetZeny", UI_GetZeny},
        {nullptr, nullptr},
      };

      lua_newtable(L);
      luaL_register(L, nullptr, kUIFuncs);
      lua_setglobal(L, "UI");
    }

    void SetGlobalInt(lua_State* L, const char* name, int value) {
      lua_pushinteger(L, value);
      lua_setglobal(L, name);
    }

    void RegisterConstants(lua_State* L) {
      // Button states
      SetGlobalInt(L, "BTN_NORMAL", BUTTON_STATE_NORMAL);
      SetGlobalInt(L, "BTN_HOVER", BUTTON_STATE_HOVER);
      SetGlobalInt(L, "BTN_PRESSED", BUTTON_STATE_PRESSED);
      SetGlobalInt(L, "BTN_DISABLED", BUTTON_STATE_DISABLED);

      // Major WindowIds (all match Source/UI/Window/WindowId.h)
      SetGlobalInt(L, "WID_BASICINFOWND", WID_BASICINFOWND);
      SetGlobalInt(L, "WID_CHATWND", WID_CHATWND);
      SetGlobalInt(L, "WID_LOGINWND", WID_LOGINWND);
      SetGlobalInt(L, "WID_ITEMWND", WID_ITEMWND);
      SetGlobalInt(L, "WID_TOOLTIPWND", WID_TOOLTIPWND);
      SetGlobalInt(L, "WID_EQUIPWND", WID_EQUIPWND);
      SetGlobalInt(L, "WID_STATUSWND", WID_STATUSWND);
      SetGlobalInt(L, "WID_ITEMCOLLECTIONWND", WID_ITEMCOLLECTIONWND);
      SetGlobalInt(L, "WID_OPTIONWND", WID_OPTIONWND);
      SetGlobalInt(L, "WID_MINIMAPZOOMWND", WID_MINIMAPZOOMWND);
      SetGlobalInt(L, "WID_ITEMDROPCNTWND", WID_ITEMDROPCNTWND);
      SetGlobalInt(L, "WID_SAYDIALOGWND", WID_SAYDIALOGWND);
      SetGlobalInt(L, "WID_CHOOSEWND", WID_CHOOSEWND);
      SetGlobalInt(L, "WID_MENUWND", WID_MENUWND);
      SetGlobalInt(L, "WID_ITEMSHOPWND", WID_ITEMSHOPWND);
      SetGlobalInt(L, "WID_EXCHANGEWND", WID_EXCHANGEWND);
      SetGlobalInt(L, "WID_ITEMSTOREWND", WID_ITEMSTOREWND);
      SetGlobalInt(L, "WID_MESSENGERGROUPWND", WID_MESSENGERGROUPWND);
      SetGlobalInt(L, "WID_SHORTCUTWND", WID_SHORTCUTWND);
      SetGlobalInt(L, "WID_SKILLLISTWND", WID_SKILLLISTWND);
      SetGlobalInt(L, "WID_GUILDWND", WID_GUILDWND);
      SetGlobalInt(L, "WID_EMOTIONWND", WID_EMOTIONWND);
      SetGlobalInt(L, "WID_PETINFOWND", WID_PETINFOWND);
      SetGlobalInt(L, "WID_HOMUNINFOWND", WID_HOMUNINFOWND);
      SetGlobalInt(L, "WID_MERINFOWND", WID_MERINFOWND);
      SetGlobalInt(L, "WID_ROMAPWND", WID_ROMAPWND);
      SetGlobalInt(L, "WID_ESCOPTIONWND", WID_ESCOPTIONWND);
      SetGlobalInt(L, "WID_HOTKEYWND", WID_HOTKEYWND);
      SetGlobalInt(L, "WID_QUIKSLOTWND", WID_QUIKSLOTWND);
      SetGlobalInt(L, "WID_NAVIGATIONV4WND", WID_NAVIGATIONV4WND);
      SetGlobalInt(L, "WID_QUESTDISPLAY", WID_QUESTDISPLAY);
      SetGlobalInt(L, "WID_RODEXINBOXWND", WID_RODEXINBOXWND);
      SetGlobalInt(L, "WID_ACHIEVEMENTWND", WID_ACHIEVEMENTWND);
      SetGlobalInt(L, "WID_MINIMAPWND", WID_MINIMAPWND);
      SetGlobalInt(L, "WID_BANK_NEWWND", WID_BANK_NEWWND);
      SetGlobalInt(L, "WID_ROUNDBOXTOOLTIPWND", WID_ROUNDBOXTOOLTIPWND);
      SetGlobalInt(L, "WID_NEWSELECTCHARWND", WID_NEWSELECTCHARWND);
      SetGlobalInt(L, "WID_STYLINGSHOPWND", WID_STYLINGSHOPWND);
      SetGlobalInt(L, "WID_REFININGWND", WID_REFININGWND);
      SetGlobalInt(L, "WID_SWAPEQUIPMENTWND", WID_SWAPEQUIPMENTWND);
      SetGlobalInt(L, "WID_MENUICONWND", WID_MENUICONWND);
      SetGlobalInt(L, "WID_CASHSHOP_WND", WID_CASHSHOP_WND);
      SetGlobalInt(L, "WID_RENEWQUESTWND", WID_RENEWQUESTWND);
      SetGlobalInt(L, "WID_BARTERMARKETWND", WID_BARTERMARKETWND);
      SetGlobalInt(L, "WID_GRADEENCHANTWND", WID_GRADEENCHANTWND);
      SetGlobalInt(L, "WID_REPUTEWND", WID_REPUTEWND);
      SetGlobalInt(L, "WID_RUNESYSTEMWND", WID_RUNESYSTEMWND);
      SetGlobalInt(L, "WID_ENCHANTUI", WID_ENCHANTUI);
      SetGlobalInt(L, "WID_GAMESETTINGSUI", WID_GAMESETTINGSUI);

      // Control IDs (all match Source/UI/Window/UIEnums.h)
      SetGlobalInt(L, "ID_OK", ID_OK);
      SetGlobalInt(L, "ID_CANCEL", ID_CANCEL);
      SetGlobalInt(L, "ID_LOGIN", ID_LOGIN);
      SetGlobalInt(L, "ID_YES", ID_YES);
      SetGlobalInt(L, "ID_NO", ID_NO);
      SetGlobalInt(L, "ID_STATUS", ID_STATUS);
      SetGlobalInt(L, "ID_OPTION", ID_OPTION);
      SetGlobalInt(L, "ID_ITEMS", ID_ITEMS);
      SetGlobalInt(L, "ID_EQUIP", ID_EQUIP);
      SetGlobalInt(L, "ID_SKILL", ID_SKILL);
      SetGlobalInt(L, "ID_FRIEND", ID_FRIEND);
      SetGlobalInt(L, "ID_BASE", ID_BASE);
      SetGlobalInt(L, "ID_CLOSE", ID_CLOSE);
      SetGlobalInt(L, "ID_MINI", ID_MINI);
      SetGlobalInt(L, "ID_CHECK", ID_CHECK);
      SetGlobalInt(L, "ID_PLUS", ID_PLUS);
      SetGlobalInt(L, "ID_MINUS", ID_MINUS);
      SetGlobalInt(L, "ID_NEXT", ID_NEXT);
      SetGlobalInt(L, "ID_PREV", ID_PREV);
      SetGlobalInt(L, "ID_MAP", ID_MAP);
      SetGlobalInt(L, "ID_SORT_ITEMS", ID_SORT_ITEMS);
      SetGlobalInt(L, "ID_FIND", ID_FIND);
      SetGlobalInt(L, "ID_ITEM_COMPARE", ID_ITEM_COMPARE);
      SetGlobalInt(L, "ID_TOGGLE_ITEM_TRADE_LOCK", ID_TOGGLE_ITEM_TRADE_LOCK);
      SetGlobalInt(L, "ID_EXTEND_INVENTORY", ID_EXTEND_INVENTORY);
      SetGlobalInt(L, "ID_SWAP_EQUIPMENT", ID_SWAP_EQUIPMENT);
      SetGlobalInt(L, "ID_TAKEOFF_ALL", ID_TAKEOFF_ALL);
      SetGlobalInt(L, "ID_OPEN_COSTUME_EQUIP", ID_OPEN_COSTUME_EQUIP);
      SetGlobalInt(L, "ID_EQUIPMENT_PROPERTIES", ID_EQUIPMENT_PROPERTIES);
      SetGlobalInt(L, "ID_OPEN_GAME_SETTINGS", ID_OPEN_GAME_SETTINGS);
      SetGlobalInt(L, "ID_OPEN_HOTKEY", ID_OPEN_HOTKEY);
    }

    void RunCoreBootstrapScripts(lua_State* L) {
      const char* coreFiles[] = {
        "core\\constants.lua",
        "core\\helpers.lua",
        "core\\api.lua",
      };
      for (const char* rel : coreFiles) {
        std::vector<char> bytes;
        std::string resolved;
        if (!ReadResourceBytes(BuildInterfacePath(rel), bytes, &resolved)) {
          continue;
        }
        const std::string chunkName = "@" + resolved;
        if (luaL_loadbuffer(L, bytes.data(), bytes.size(), chunkName.c_str()) != 0) {
          LogError("syntax error in %s: %s", resolved.c_str(), lua_tostring(L, -1));
          lua_pop(L, 1);
          continue;
        }
        SafePCall(L, 0, 0, resolved.c_str());
      }
    }

    void ClearUserLoadedPackages(lua_State* L) {
      lua_getglobal(L, "package");
      if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return;
      }
      lua_getfield(L, -1, "loaded");
      if (!lua_istable(L, -1)) {
        lua_pop(L, 2);
        return;
      }
      std::vector<std::string> toClear;
      lua_pushnil(L);
      while (lua_next(L, -2) != 0) {
        if (lua_isstring(L, -2)) {
          const std::string key = lua_tostring(L, -2);
          // Keep Lua standard libraries; clear all user/interface modules so edits hot-reload
          if (key != "_G" && key != "package" && key != "string" && key != "table" && key != "math" &&
              key != "io" && key != "os" && key != "debug" && key != "coroutine") {
            toClear.push_back(key);
          }
        }
        lua_pop(L, 1);
      }
      for (const std::string& key : toClear) {
        lua_pushnil(L);
        lua_setfield(L, -2, key.c_str());
      }
      lua_pop(L, 2);
    }

    // Loads (or reloads) data/Interface/<folder>/layout.lua into its own isolated environment table.
    // Returns registry ref (>0) on success, or LUA_NOREF if file doesn't exist or errored.
    int LoadLayoutEnv(const std::string& folder, bool forceReload, bool* fileFoundOut = nullptr,
                      std::string* errorOut = nullptr) {
      if (!g_L) return LUA_NOREF;
      if (fileFoundOut) *fileFoundOut = false;

      if (!forceReload) {
        if (auto it = g_layoutEnvRefs.find(folder); it != g_layoutEnvRefs.end()) {
          if (fileFoundOut) *fileFoundOut = (it->second != LUA_NOREF);
          return it->second;
        }
      } else {
        if (auto it = g_layoutEnvRefs.find(folder); it != g_layoutEnvRefs.end()) {
          if (it->second != LUA_NOREF) {
            luaL_unref(g_L, LUA_REGISTRYINDEX, it->second);
          }
          g_layoutEnvRefs.erase(it);
        }
      }

      const std::string relPath = folder + "\\layout.lua";
      std::vector<char> bytes;
      std::string resolved;
      if (!ReadResourceBytes(BuildInterfacePath(relPath), bytes, &resolved)) {
        g_layoutEnvRefs[folder] = LUA_NOREF;
        return LUA_NOREF;
      }
      if (fileFoundOut) *fileFoundOut = true;

      const std::string chunkName = "@" + resolved;
      if (luaL_loadbuffer(g_L, bytes.data(), bytes.size(), chunkName.c_str()) != 0) {
        const char* err = lua_tostring(g_L, -1);
        const std::string msg = err ? err : "syntax error";
        LogError("failed to compile %s: %s", resolved.c_str(), msg.c_str());
        if (errorOut) *errorOut = msg;
        lua_pop(g_L, 1);
        return LUA_NOREF;
      }

      // Create isolated environment table inheriting from _G
      lua_newtable(g_L); // env
      lua_newtable(g_L); // mt
      lua_pushvalue(g_L, LUA_GLOBALSINDEX);
      lua_setfield(g_L, -2, "__index");
      lua_setmetatable(g_L, -2);

      lua_pushvalue(g_L, -1); // push copy of env for lua_setfenv
      lua_setfenv(g_L, -3);   // sets env on loaded chunk

      // Stack: [chunk, env] -> move chunk on top to call it
      lua_pushvalue(g_L, -2);
      if (!SafePCall(g_L, 0, 1, resolved.c_str(), errorOut)) {
        lua_pop(g_L, 2); // pop original chunk & env
        return LUA_NOREF;
      }

      // Stack: [chunk, env, returnVal]
      // Support both `function OnApply(w)` in env AND `return { OnApply = function(w) ... end }`
      int ref = LUA_NOREF;
      if (lua_istable(g_L, -1)) {
        ref = luaL_ref(g_L, LUA_REGISTRYINDEX); // pops returnVal
        lua_pop(g_L, 2);                        // pops chunk, env
      } else {
        lua_pop(g_L, 1);                        // pop returnVal
        ref = luaL_ref(g_L, LUA_REGISTRYINDEX); // pops env
        lua_pop(g_L, 1);                        // pop chunk
      }

      g_layoutEnvRefs[folder] = ref;
      LogDebug("loaded layout script '%s'", resolved.c_str());
      return ref;
    }

    bool InvokeLayoutCallback(const std::string& folder, const char* funcName, UIWindow* window, int extraArgCount,
                              int arg1 = 0, int arg2 = 0, std::string* errorOut = nullptr) {
      if (!g_L || !window) return false;
      auto it = g_layoutEnvRefs.find(folder);
      if (it == g_layoutEnvRefs.end() || it->second == LUA_NOREF) {
        return false;
      }

      lua_rawgeti(g_L, LUA_REGISTRYINDEX, it->second);
      if (!lua_istable(g_L, -1)) {
        lua_pop(g_L, 1);
        return false;
      }
      lua_getfield(g_L, -1, funcName);
      if (!lua_isfunction(g_L, -1)) {
        lua_pop(g_L, 2);
        return false;
      }

      PushWindow(g_L, window);
      if (extraArgCount >= 1) lua_pushinteger(g_L, arg1);
      if (extraArgCount >= 2) lua_pushinteger(g_L, arg2);

      const std::string ctx = folder + "/layout.lua:" + funcName;
      const bool ok = SafePCall(g_L, 1 + extraArgCount, 0, ctx.c_str(), errorOut);
      lua_pop(g_L, 1); // pop env table
      return ok;
    }

    bool ApplyLayoutToWindow(UIWindow* window, int windowId, const std::string& folder, bool forceReload,
                             std::string* errorOut = nullptr) {
      if (!window || folder.empty()) return false;

      RegisterKnownControlNames(window);
      CaptureSnapshotIfNeeded(window, windowId);

      bool fileFound = false;
      const int envRef = LoadLayoutEnv(folder, forceReload, &fileFound, errorOut);
      if (!fileFound) {
        // No layout file: if reloading after user removed layout.lua, cleanly restore original C++ UI
        if (forceReload) {
          ClearWindowStylesRecursive(window);
          RestoreSnapshot(window);
        }
        return true;
      }
      if (envRef == LUA_NOREF) {
        // Script had compile/runtime error: keep original interface intact
        if (forceReload) {
          ClearWindowStylesRecursive(window);
          RestoreSnapshot(window);
        }
        return false;
      }

      if (forceReload) {
        ClearWindowStylesRecursive(window);
        RestoreSnapshot(window);
      }

      ControlStyle& style = GetOrCreateStyle(window->Uid());
      style.layoutApplied = true;
      g_uidToFolder[window->Uid()] = folder;

      if (!InvokeLayoutCallback(folder, "OnApply", window, 0, 0, 0, errorOut)) {
        // If OnApply threw a runtime error, roll back cleanly to the original interface
        ClearWindowStylesRecursive(window);
        RestoreSnapshot(window);
        return false;
      }

      if (auto* inv = dynamic_cast<UIItemWnd*>(window)) {
        RecalculateInventoryGrid(inv, GetOrCreateStyle(inv->Uid()));
      }
      window->InvalidateChildren();

      if (g_settings.logDebug) {
        LogDebug("applied layout '%s' to window id=%d uid=%u", folder.c_str(), windowId, window->Uid());
        DumpWindowTree(window, 0);
      }
      return true;
    }
  }

  bool InitLuaEngine() {
    if (g_L) return true;
    g_L = luaL_newstate();
    if (!g_L) {
      LogError("failed to create Lua state");
      return false;
    }
    luaL_openlibs(g_L);
    InstallModuleLoader(g_L);
    RegisterWindowMetatable(g_L);
    RegisterGlobalApi(g_L);
    RegisterConstants(g_L);
    RunCoreBootstrapScripts(g_L);
    LogInfo("Lua 5.1.4 UI engine ready");
    return true;
  }

  void ShutdownLuaEngine() {
    if (g_L) {
      lua_close(g_L);
      g_L = nullptr;
    }
    g_layoutEnvRefs.clear();
    g_processedUids.clear();
    g_uidToFolder.clear();
    ClearImageCache();
  }

  void ApplyLayoutIfAvailable(UIWindow* window, int windowId) {
    if (!window || !g_L) return;
    const std::uint32_t uid = window->Uid();
    if (g_processedUids.find(uid) != g_processedUids.end()) {
      return;
    }
    g_processedUids.insert(uid);

    const std::string folder = FolderForWindowId(windowId);
    if (folder.empty()) {
      return;
    }
    ApplyLayoutToWindow(window, windowId, folder, false);
  }

  bool ReloadLayout(const std::string& targetName, std::string* errorOut) {
    if (!g_L && !InitLuaEngine()) {
      if (errorOut) *errorOut = "Lua VM not initialized";
      return false;
    }

    ClearImageCache();
    ClearUserLoadedPackages(g_L);
    RunCoreBootstrapScripts(g_L);

    if (!targetName.empty()) {
      const int wid = WindowIdForFolder(targetName);
      if (wid < 0) {
        if (errorOut) *errorOut = "unknown interface '" + targetName + "'";
        return false;
      }
      // Invalidate cached script even if the window isn't open right now
      if (auto it = g_layoutEnvRefs.find(targetName); it != g_layoutEnvRefs.end()) {
        if (it->second != LUA_NOREF) luaL_unref(g_L, LUA_REGISTRYINDEX, it->second);
        g_layoutEnvRefs.erase(it);
      }
      UIWindow* window = LookupWindowById(wid);
      if (!window) {
        LogInfo("reloaded '%s' cache (window is currently closed; will apply when opened)", targetName.c_str());
        return true;
      }
      return ApplyLayoutToWindow(window, wid, FolderForWindowId(wid), true, errorOut);
    }

    // Reload ALL open windows that have a registered folder
    bool allOk = true;
    std::string lastErr;
    for (UIWindow* w : g_windowMgr.rendered) {
      if (!w) continue;
      const std::string folder = FolderForWindowId(w->geometry.id);
      if (folder.empty()) continue;
      if (!ApplyLayoutToWindow(w, w->geometry.id, folder, true, &lastErr)) {
        allOk = false;
      }
    }
    if (!allOk && errorOut) {
      *errorOut = lastErr;
    }
    return allOk;
  }

  void NotifyWindowResize(UIWindow* window, int width, int height) {
    if (!window) return;
    if (auto it = g_uidToFolder.find(window->Uid()); it != g_uidToFolder.end()) {
      InvokeLayoutCallback(it->second, "OnResize", window, 2, width, height);
    }
  }

  void NotifyWindowStateChange(UIWindow* window, int commandId) {
    if (!window) return;
    if (auto it = g_uidToFolder.find(window->Uid()); it != g_uidToFolder.end()) {
      InvokeLayoutCallback(it->second, "OnStateChange", window, 1, commandId);
    }
  }

  void OnLuaWindowDestroyed(std::uint32_t uid) {
    g_processedUids.erase(uid);
    g_uidToFolder.erase(uid);
  }

  void OnLuaWindowsReset() {
    g_processedUids.clear();
    g_uidToFolder.clear();
  }
}
