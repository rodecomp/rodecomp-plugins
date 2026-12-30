// CUIResourceMgr::GetShieldResourceName maps a shield item to its sprite type with CSession::GetItemDescription40
// (its only caller), checks the type with CSession::HasJobShieldSprite and names it with CSession::GetRobeName (the
// shield suffixes, also its only use). ShieldTable and ShieldTable_F are loaded with LuaFiles after jobName_F into
// g_session.m_hotkeyScript, the same state as WARP. Then:
// - GetItemDescription40: GetShieldID(item) when it is not 0, else the original;
// - HasJobShieldSprite: for the custom types (5 .. Max_Shield - 1), ValidateShieldID(type, job);
// - GetRobeName: for the custom types, ReqShieldName(type).
// Built-in types (1 .. 4) and per-item sprites (ids above 2000) keep the game's rules. So does everything when the
// client has no ShieldTable files: LuaScript::Call shows an error box for a function that isn't defined, so each one
// is checked first and a missing GetShieldID is logged once.
// ShieldOnTop: SpriteLayerRenderer::QueueQuad keys each layer's quad in `quads` (by insertion order, or by the Lua
// GetLayerPriority) and DrawQueuedLayers draws them in key order, the last on top. After the original queues the
// shield layer's quad, the detour moves that entry to a key range above every other, so the shield is drawn last
// (NEMO MoveShieldToTop, which nudged its depth instead). The Lua table loading above runs whatever this setting is.
extern "C" {
#include "../ThirdParty/lua/src/lua.h"
}

#include "RoPlugin.h"
#include "LuaFilesApi.h"

#include "Client/Session/Session.h"
#include "Script/LuaScript.h"
#include "Contents/Sprites/SpriteLayerDrawing.h"
#include "Contents/Sprites/SpriteLayerOrder.h"

#include <climits>
#include <cstdint>
#include <cstring>
#include <map>

#include <string>

namespace {
  constexpr const char* kName = "CustomShields";
  constexpr int kFirstCustom = 5;

  int (CSession::*g_getItemDescription40)(int);
  bool (CSession::*g_hasJobShieldSprite)(int, int) const;
  std::string (CSession::*g_getRobeName)(unsigned);

  const RoHostApi* g_host;
  bool g_missingLogged;

  bool Defined(LuaScript* script, const char* function) {
    lua_State* state = script->GetState();
    if (!state) return false;
    lua_getglobal(state, function);
    const bool defined = lua_isfunction(state, -1);
    lua_pop(state, 1);
    return defined;
  }

  bool HasShieldTable(LuaScript* script) {
    if (Defined(script, "GetShieldID")) return true;
    if (!g_missingLogged) {
      g_missingLogged = true;
      g_host->Log("%s: GetShieldID is not defined (Lua Files\\DataInfo\\ShieldTable and ShieldTable_F missing or "
                  "failed to load), using the game's own shields", kName);
    }
    return false;
  }

  // Not LuaScript::GlobalInteger: it leaves the value on the Lua stack when it is not a number, so without the
  // ShieldTable files the stack would grow on every call.
  int MaxShield(LuaScript* script) {
    lua_State* state = script->GetState();
    if (!state) return 0;
    lua_getglobal(state, "Max_Shield");
    const int count = static_cast<int>(lua_tonumber(state, -1));
    lua_pop(state, 1);
    return count;
  }

  bool IsCustom(const CSession* session, int type) {
    return type >= kFirstCustom && session->m_hotkeyScript && type < MaxShield(session->m_hotkeyScript);
  }

  struct SessionHook : CSession {
    int GetItemDescription40(int id) {
      int type = 0;
      if (this->m_hotkeyScript && HasShieldTable(this->m_hotkeyScript) &&
          this->m_hotkeyScript->Call("GetShieldID", "d>d", id, &type) && type != 0) {
        return type;
      }
      return (this->*g_getItemDescription40)(id);
    }

    bool HasJobShieldSprite(int job, int shield) const {
      if (!IsCustom(this, shield)) {
        return (this->*g_hasJobShieldSprite)(job, shield);
      }
      bool valid = false;
      return Defined(this->m_hotkeyScript, "ValidateShieldID") &&
             this->m_hotkeyScript->Call("ValidateShieldID", "dd>b", shield, job, &valid) && valid;
    }

    std::string GetRobeName(unsigned robe) {
      if (!IsCustom(this, static_cast<int>(robe))) {
        return (this->*g_getRobeName)(robe);
      }
      const char* name = nullptr;
      if (!Defined(this->m_hotkeyScript, "ReqShieldName") ||
          !this->m_hotkeyScript->Call("ReqShieldName", "d>s", static_cast<int>(robe), &name) || !name) {
        return "";
      }
      return name;
    }
  };
}

namespace {
  constexpr int kShieldKeys = INT_MAX - 1024;
  void (SpriteLayerRenderer::*g_queueQuad)(int, const SpriteQuad*, const std::uint32_t*, int);

  struct LayerHook : SpriteLayerRenderer {
    void QueueQuadDetour(int layer, const SpriteQuad* quad, const std::uint32_t* palette, int blend) {
      if (layer != SPRITE_LAYER_SHIELD) {
        (this->*g_queueQuad)(layer, quad, palette, blend);
        return;
      }
      std::map<int, SpriteLayerQuad>& quads = this->quads;
      const std::size_t before = quads.size();
      (this->*g_queueQuad)(layer, quad, palette, blend);
      if (quads.size() == before) {
        return;
      }
      // Keys are unique and the original inserted one entry: it is the one whose quad bytes, palette and blend are
      // what was passed (memcpy_s of the whole SpriteQuad).
      for (auto it = quads.begin(); it != quads.end(); ++it) {
        if (it->second.palette == palette && it->second.blend == blend && std::memcmp(&it->second.quad, quad, sizeof(SpriteQuad)) == 0) {
          const SpriteLayerQuad entry = it->second;
          quads.erase(it);
          // Other layers get keys size() + 1 or a small Lua priority, so shield entries go to a range of their own at
          // the top, in the order they came (the shield and its outline).
          int key = kShieldKeys;
          while (quads.count(key) != 0) {
            ++key;
          }
          quads.emplace(key, entry);
          return;
        }
      }
    }
  };
}

// Hooks are removed by the host; the Lua rules are removed from LuaFiles.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) { LuaFiles_RemoveAll(); }

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  g_missingLogged = false;
  if (host->version >= 6 && host->SettingBool(kName, "ShieldOnTop") &&
      !ro::Hook(host, &SpriteLayerRenderer::QueueQuad, &LayerHook::QueueQuadDetour, g_queueQuad, kName)) {
    return false;
  }
  LuaFiles_LoadAfter("Lua Files\\DataInfo\\jobName_F", "Lua Files\\DataInfo\\ShieldTable");
  LuaFiles_LoadAfter("Lua Files\\DataInfo\\jobName_F", "Lua Files\\DataInfo\\ShieldTable_F");
  return ro::Hook(host, &CSession::GetItemDescription40, &SessionHook::GetItemDescription40, g_getItemDescription40, kName) &&
         ro::Hook(host, &CSession::HasJobShieldSprite, &SessionHook::HasJobShieldSprite, g_hasJobShieldSprite, kName) &&
         ro::Hook(host, &CSession::GetRobeName, &SessionHook::GetRobeName, g_getRobeName, kName);
}
