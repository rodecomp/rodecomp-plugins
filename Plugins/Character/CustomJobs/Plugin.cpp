// Custom player jobs from Lua (WARP CustomJobs "Reforged"). With Enabled, the job files PCIds, PCPaths, PCPals,
// PCHands, PCImfs, PCNames and PCFuncs (Lua Files\JobInfo, .lub or .lua) are loaded with LuaFiles after
// DataInfo\PCJobNameGender into g_session.m_hotkeyScript: the state WARP loads them into, after PCJobNameTable exists
// (PCFuncs copies its names). Then:
// - CSession::InitJobNameTable (runs after InitResourceNameTables and InitJobSpriteNames in LoadSessionTables): after
//   the original, every integer key of the Lua tables is written into the client's own tables, at the sprite index
//   the client reads them with (id - 3950 above 3950, as GetSpriteJob):
//   PCPaths -> m_bodyJobNames and m_shieldJobNames (body and shield sprite folders, WARP phase 11),
//   PCImfs -> m_imfNames (head position .imf), PCPals -> m_palJobNames (@dye palettes, phase 11),
//   PCHands -> m_jobSpriteNames (weapon sprite folders, phase 11c);
//   and at the job id: PCNames -> m_jobNameTable, PCNames_M / PCNames_F -> the per-sex name maps (display names,
//   renames of stock jobs too, phases 7 and 9c). Empty strings and non-string values leave the game's entry.
// - CSession::GetSkillFactor / CSession::IsBabyJob: ids in Shrink_Map draw at that scale (hex IEEE float string as in
//   WARP's Scales, or a number) and count as baby jobs (phase 5c, which hard-coded two ids).
// - CSession::IsJobWeaponTypeAllowed: ids from PCPaths above the last official job use Novice's weapon sprite rules
//   instead of the default branch (phase 11c.0, GetEquipViewIndexByJob returned Novice's index).
// WARP's other phases fix its 07-16 exe and need nothing here: this client's sprite tables already hold 28053 entries
// and names 32003 (phases 3, 4, 5, 5b), resolve every id at a consistent index (8, 9c, 10, 11b: custom ids never take
// the costume path, IsSecondJob stays 4332..4349), and load Lua through LuaScript (cj_loadfile, error popup: Load
// shows its own error box); the null actor resource guard (6) patched a crash of WARP's broken table writes.
// HideLoadFailures (phase 6b): ResourceFailures::Report, the three "Resource File Loading fail" chat lines a missing
// file (e.g. a custom job's .imf) prints, returns without them.
extern "C" {
#include "../ThirdParty/lua/src/lua.h"
}

#include "RoPlugin.h"
#include "LuaFilesApi.h"

#include "Client/Session/Session.h"
#include "Contents/Jobs/JobId.h"
#include "Resource/ResourceFailures.h"
#include "Script/LuaScript.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {
  constexpr const char* kName = "CustomJobs";
  constexpr const char* kFiles[] = {"PCIds", "PCPaths", "PCPals", "PCHands", "PCImfs", "PCNames", "PCFuncs"};

  std::deque<std::string> g_strings;
  std::map<int, float> g_scales;
  std::set<int> g_customJobs;

  // Calls `visit(id, value)` for each integer key of global table `table` (value on the stack top).
  template <class Visit>
  void ForEach(lua_State* state, const char* table, Visit visit) {
    lua_getglobal(state, table);
    if (lua_type(state, -1) == LUA_TTABLE) {
      lua_pushnil(state);
      while (lua_next(state, -2)) {
        if (lua_type(state, -2) == LUA_TNUMBER) {
          visit(static_cast<int>(lua_tointeger(state, -2)));
        }
        lua_pop(state, 1);
      }
    }
    lua_pop(state, 1);
  }

  // The value on the stack top as a kept string, or null when it is not a non-empty string.
  const char* KeepString(lua_State* state) {
    if (lua_type(state, -1) != LUA_TSTRING) {
      return nullptr;
    }
    const char* text = lua_tostring(state, -1);
    return text[0] != '\0' ? g_strings.emplace_back(text).c_str() : nullptr;
  }

  int SpriteIndex(int id) {
    return id > JOB_SPRITE_INDEX_OFFSET ? id - JOB_SPRITE_INDEX_OFFSET : id;
  }

  void FillSprites(lua_State* state, const char* table, std::vector<const char*>& first, std::vector<const char*>* second) {
    ForEach(state, table, [&](int id) {
      const int index = SpriteIndex(id);
      const char* name = index >= 0 ? KeepString(state) : nullptr;
      if (!name) {
        return;
      }
      if (static_cast<unsigned>(index) < first.size()) {
        first[index] = name;
      }
      if (second && static_cast<unsigned>(index) < second->size()) {
        (*second)[index] = name;
      }
    });
  }

  void FillNames(lua_State* state, const char* table, std::map<unsigned, const char*>& names) {
    ForEach(state, table, [&](int id) {
      if (const char* name = id >= 0 ? KeepString(state) : nullptr) {
        names[static_cast<unsigned>(id)] = name;
      }
    });
  }

  float ParseScale(lua_State* state) {
    if (lua_type(state, -1) == LUA_TNUMBER) {
      return static_cast<float>(lua_tonumber(state, -1));
    }
    if (lua_type(state, -1) != LUA_TSTRING) {
      return 0.0f;
    }
    const std::uint32_t bits = static_cast<std::uint32_t>(std::strtoul(lua_tostring(state, -1), nullptr, 16));
    float scale;
    std::memcpy(&scale, &bits, sizeof(scale));
    return scale;
  }

  void (CSession::*g_initJobNameTable)();
  float (CSession::*g_getSkillFactor)(int) const;
  bool (CSession::*g_isBabyJob)(int) const;
  bool (CSession::*g_isJobWeaponTypeAllowed)(int, std::int64_t) const;

  struct SessionHook : CSession {
    void InitJobNameTable() {
      (this->*g_initJobNameTable)();
      lua_State* state = this->m_hotkeyScript ? this->m_hotkeyScript->GetState() : nullptr;
      if (!state) {
        return;
      }
      FillSprites(state, "PCPaths", this->m_bodyJobNames, &this->m_shieldJobNames);
      FillSprites(state, "PCImfs", this->m_imfNames, nullptr);
      FillSprites(state, "PCPals", this->m_palJobNames, nullptr);
      FillSprites(state, "PCHands", this->m_jobSpriteNames, nullptr);

      std::vector<const char*>& names = this->m_jobNameTable;
      ForEach(state, "PCNames", [&](int id) {
        const char* name = id >= 0 && static_cast<unsigned>(id) < names.size() ? KeepString(state) : nullptr;
        if (name) {
          names[id] = name;
        }
      });
      FillNames(state, "PCNames_M", this->m_jobNameTableMan);
      FillNames(state, "PCNames_F", this->m_jobNameTableWoman);

      g_scales.clear();
      ForEach(state, "Shrink_Map", [&](int id) {
        const float scale = ParseScale(state);
        if (scale > 0.0f) {
          g_scales[id] = scale;
        }
      });
      g_customJobs.clear();
      ForEach(state, "PCPaths", [&](int id) {
        if (id > JT_2004_JOB_LAST && id < JT_MER_BEGIN) {
          g_customJobs.insert(id);
        }
      });
    }

    float GetSkillFactor(int job) const {
      const auto found = g_scales.find(job);
      return found != g_scales.end() ? found->second : (this->*g_getSkillFactor)(job);
    }

    bool IsBabyJob(int job) const {
      return g_scales.count(job) != 0 || (this->*g_isBabyJob)(job);
    }

    bool IsJobWeaponTypeAllowed(int job, std::int64_t weaponType) const {
      return (this->*g_isJobWeaponTypeAllowed)(g_customJobs.count(job) != 0 ? JT_NOVICE : job, weaponType);
    }
  };

  void (ResourceFailures::*g_report)(std::string, std::string);

  struct FailuresHook : ResourceFailures {
    void ReportDetour(std::string, std::string) {}
  };
}

// Hooks are removed by the host; the Lua rules are removed from LuaFiles.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) { LuaFiles_RemoveAll(); }

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  if (!host->SettingBool(kName, "Enabled")) {
    host->Log("%s: Enabled off, nothing to do", kName);
    return true;
  }
  if (host->SettingBool(kName, "HideLoadFailures") &&
      !ro::Hook(host, &ResourceFailures::Report, &FailuresHook::ReportDetour, g_report, kName)) {
    return false;
  }
  for (const char* file : kFiles) {
    const std::string name = std::string("Lua Files\\JobInfo\\") + file;
    LuaFiles_LoadAfter("Lua Files\\DataInfo\\PCJobNameGender", name.c_str());
  }
  return ro::Hook(host, &CSession::InitJobNameTable, &SessionHook::InitJobNameTable, g_initJobNameTable, kName) &&
         ro::Hook(host, &CSession::GetSkillFactor, &SessionHook::GetSkillFactor, g_getSkillFactor, kName) &&
         ro::Hook(host, &CSession::IsBabyJob, &SessionHook::IsBabyJob, g_isBabyJob, kName) &&
         ro::Hook(host, &CSession::IsJobWeaponTypeAllowed, &SessionHook::IsJobWeaponTypeAllowed, g_isJobWeaponTypeAllowed, kName);
}
