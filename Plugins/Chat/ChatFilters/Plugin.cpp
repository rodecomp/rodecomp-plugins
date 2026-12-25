// - NoSwearFilter: ForbiddenWords::Load refuses "manner.txt" (its only file), so g_forbiddenWords stays empty and
//   Contains/Mask never match.
// - NoLookalikeWarning: CSession::IsDifferentName always answers 1 ("clearly different"); its only callers are
//   IsFriendNameDifferent and IsGuildMemberNameDifferent, which gate the MSI_ID_WARNING(_GUILD) lines.
// Loaded into a running game, NoSwearFilter takes the loaded words out of the list; unloading puts them back, or loads
// manner.txt when the game never did. The list's readers (Allows, Mask) walk it within one call and keep nothing.
#include "RoPlugin.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Session/Session.h"
#include "Contents/Tables/ForbiddenWords.h"

#include <cstring>
#include <vector>

namespace {
  constexpr const char* kName = "ChatFilters";

  bool (ForbiddenWords::*g_load)(const char*);
  int (CSession::*g_isDifferentName)(const char*, const char*);

  std::vector<ForbiddenWord> g_words;  // the game's, while they are out of its list
  bool g_taken;
  bool g_refused;  // manner.txt was not loaded

  struct ForbiddenWordsHook : ForbiddenWords {
    bool LoadDetour(const char* name) {
      if (name != nullptr && _stricmp(name, "manner.txt") == 0) {
        g_refused = true;
        return false;
      }
      return (this->*g_load)(name);
    }
  };

  struct SessionHook : CSession {
    int IsDifferentNameDetour(const char*, const char*) { return 1; }
  };
}

RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  if (g_taken) {
    g_words.swap(g_forbiddenWords.words);
  }
  if (g_refused) {
    (g_forbiddenWords.*g_load)("manner.txt");
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  const bool swear = host->SettingBool(kName, "NoSwearFilter");
  const bool lookalike = host->SettingBool(kName, "NoLookalikeWarning");
  if ((swear && !ro::Hook(host, &ForbiddenWords::Load, &ForbiddenWordsHook::LoadDetour, g_load, kName)) ||
      (lookalike && !ro::Hook(host, &CSession::IsDifferentName, &SessionHook::IsDifferentNameDetour, g_isDifferentName, kName))) {
    return false;
  }
  if (swear && hWnd) {  // the game is running: its words are loaded
    g_words.swap(g_forbiddenWords.words);
    g_taken = true;
  }
  return true;
}
