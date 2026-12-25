// Hooks LuaScript::Load: the registered "before" files are loaded into the same LuaScript first, the name is swapped
// for its registered replacement, then the registered extra files are loaded after it. Loads of the extra files go through the hook too, so they chain. A failed
// load of a name registered with LuaFiles_IgnoreFailure is logged with OutputDebugStringA and reported as success.
#include "RoPlugin.h"
#include "LuaFilesApi.h"

#include "Script/LuaScript.h"

#include <intrin.h>
#include <string>
#include <utility>
#include <vector>
#include <windows.h>

namespace {
  constexpr const char* kName = "LuaFiles";

  // Each rule remembers the module that registered it (the caller's DLL), so LuaFiles_RemoveAll drops one
  // dependent's rules when it unloads.
  struct Rule {
    std::string first, second;
    HMODULE owner;
  };
  std::vector<Rule> g_replacements;
  std::vector<Rule> g_extras;
  std::vector<Rule> g_befores;
  std::vector<Rule> g_ignored;

  HMODULE Caller(void* address) { return ro::CallerModule(address); }

  bool (LuaScript::*g_original)(const char*, bool, bool);

  bool Same(const std::string& a, const char* b) {
    return lstrcmpiA(a.c_str(), b) == 0;
  }

  struct LuaScriptHook : LuaScript {
    bool Load(const char* name, bool resourcePath, bool looseOnly) {
      for (const auto& before : g_befores) {
        if (Same(before.first, name)) {
          this->Load(before.second.c_str(), resourcePath, looseOnly);
        }
      }
      const char* loaded = name;
      for (auto it = g_replacements.rbegin(); it != g_replacements.rend(); ++it) {
        if (Same(it->first, name)) {
          loaded = it->second.c_str();
          break;
        }
      }
      bool result = (this->*g_original)(loaded, resourcePath, looseOnly);
      if (!result) {
        for (const auto& ignored : g_ignored) {
          if (Same(ignored.first, name)) {
            OutputDebugStringA(("LuaFiles: failed to load " + std::string(loaded) + ", ignored").c_str());
            result = true;
            break;
          }
        }
      }
      for (const auto& extra : g_extras) {
        if (Same(extra.first, name)) {
          this->Load(extra.second.c_str(), resourcePath, looseOnly);
        }
      }
      return result;
    }
  };
}

LUAFILES_API void LuaFiles_Replace(const char* original, const char* replacement) {
  g_replacements.push_back({original, replacement, Caller(_ReturnAddress())});
}

LUAFILES_API void LuaFiles_LoadAfter(const char* original, const char* extra) {
  g_extras.push_back({original, extra, Caller(_ReturnAddress())});
}

LUAFILES_API void LuaFiles_LoadBefore(const char* original, const char* extra) {
  g_befores.push_back({original, extra, Caller(_ReturnAddress())});
}

LUAFILES_API void LuaFiles_IgnoreFailure(const char* name) {
  g_ignored.push_back({name, {}, Caller(_ReturnAddress())});
}

LUAFILES_API void LuaFiles_RemoveAll() {
  const HMODULE owner = Caller(_ReturnAddress());
  for (auto* rules : {&g_replacements, &g_extras, &g_befores, &g_ignored}) {
    std::erase_if(*rules, [owner](const Rule& rule) { return rule.owner == owner; });
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  return ro::Hook(host, &LuaScript::Load, &LuaScriptHook::Load, g_original, kName);
}

// Dependents are unloaded first and have removed their rules; drop anything left.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  for (auto* rules : {&g_replacements, &g_extras, &g_befores, &g_ignored}) rules->clear();
}
