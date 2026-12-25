// CSession::GetTalkType: the configured command toggles the GRF and reports talk type -1, which ExecuteTalkType's
// default case (GameSettings::ToggleOption) ignores, with offset -1 so the chat input is left alone. On, the GRF is
// added with PakRegistry::Add (newest archive is searched first); off, the restore list is added again on top, as WARP
// does. The state is saved in HKCU\Software\rodecomp-plugins\GrfSlashCommand and applied after CSession::Init.
// Loaded into a running game, the saved state is applied at once. Unloading takes the archives it added out of the game's
// list and closes them, as PakRegistry's destructor does; reads copy, so nothing keeps pointing into an archive.
#include "RoPlugin.h"
#include "../../System/PreviewScene/ProviderApi.h"

#include "Archive/PakRegistry.h"
#include "Client/Application/ApplicationWindow.h"
#include "Client/Session/Session.h"
#include "Contents/World/WorldModelLoading.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"

#include <windows.h>

#include <cstring>
#include <string>
#include <vector>

namespace {
  constexpr const char* kName = "GrfSlashCommand";
  constexpr const char* kKey = "Software\\rodecomp-plugins\\GrfSlashCommand";

  std::string g_command;
  std::string g_grf;
  std::vector<std::string> g_restore;
  bool g_enabled;
  bool g_preview;

  int (CSession::*g_getTalkType)(const char*, int*, std::string*);
  void (CSession::*g_init)();

  bool LoadState() {
    DWORD value = 0;
    DWORD size = sizeof(value);
    return RegGetValueA(HKEY_CURRENT_USER, kKey, "Enabled", RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS && value != 0;
  }

  void SaveState() {
    const DWORD value = g_enabled ? 1 : 0;
    RegSetKeyValueA(HKEY_CURRENT_USER, kKey, "Enabled", REG_DWORD, &value, sizeof(value));
  }

  std::vector<CGPak*> g_added;

  void Erase(void* added) {
    auto& archives = g_pakRegistry.m_archives;
    for (auto it = archives.begin(); it != archives.end(); ++it) {
      if (it->second == added) {
        delete it->first;
        delete it->second;
        archives.erase(it);
        return;
      }
    }
  }

  // Takes one archive out of the game's list while nothing reads it.
  void Remove(CGPak* added) {
    if (hObject) {
      WaitForSingleObject(hObject, INFINITE);  // the game's model loading thread
    }
    using Change = void (*)(void (*)(void*), void*);
    const HMODULE prefetch = GetModuleHandleW(L"ResourcePrefetch.dll");  // its readers; it may not be loaded
    if (const auto change = prefetch ? reinterpret_cast<Change>(GetProcAddress(prefetch, "ResourcePrefetch_ChangeArchives")) : nullptr) {
      change(&Erase, added);
    } else {
      Erase(added);
    }
  }

  bool Add(const std::string& name) {
    const bool opened = g_pakRegistry.Add(name.c_str());
    CGPak* archive = g_pakRegistry.m_archives.front().second;
    if (opened) {
      g_added.push_back(archive);
    } else {
      Remove(archive);  // the game keeps it in the list, and a lookup in an archive that did not open crashes
    }
    return opened;
  }

  bool Apply() {
    if (g_enabled) {
      return Add(g_grf);
    }
    bool ok = true;
    for (auto it = g_restore.rbegin(); it != g_restore.rend(); ++it) {
      ok = Add(*it) && ok;
    }
    return ok;
  }

  struct SessionHook : CSession {
    int GetTalkTypeDetour(const char* text, int* talkType, std::string* parts) {
      if (text != nullptr && _stricmp(text, g_command.c_str()) == 0) {
        g_enabled = !g_enabled;
        const bool ok = Apply();
        if (!g_preview) SaveState();
        const std::string message = g_grf + (g_enabled ? " on" : " off") + (ok ? ", applied on the next map load." : ": a GRF failed to open.");
        g_windowMgr.SendNotice(UIM_PUSHINTOCHATHISTORY, reinterpret_cast<std::intptr_t>(message.c_str()), 0x00FFFF, 0, 0, 0);
        *talkType = -1;
        return -1;
      }
      return (this->*g_getTalkType)(text, talkType, parts);
    }

    void InitDetour() {
      (this->*g_init)();
      if (g_enabled) {
        Apply();
      }
    }
  };
}

RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  for (CGPak* archive : g_added) {
    Remove(archive);
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_command = host->SettingString(kName, "Command");
  g_grf = host->SettingString(kName, "Grf");
  if (g_command.size() < 2 || g_command[0] != '/' || g_grf.empty()) {
    host->Log("%s: Command must start with / and Grf must be set", kName);
    return false;
  }
  const int count = host->SettingCount(kName, "Restore");
  for (int i = 0; i < count; ++i) {
    g_restore.emplace_back(host->SettingItem(kName, "Restore", i));
  }
  // Preview toggles use the real archives, but never inherit or update the player's switch.
  g_preview = preview::Interactive() || GetEnvironmentVariableW(L"RO_PREVIEW_PRIVATE_REPLAY", nullptr, 0) != 0;
  g_enabled = !g_preview && LoadState();
  if (!ro::Hook(host, &CSession::GetTalkType, &SessionHook::GetTalkTypeDetour, g_getTalkType, kName) ||
      !ro::Hook(host, &CSession::Init, &SessionHook::InitDetour, g_init, kName)) {
    return false;
  }
  if (hWnd && g_enabled) {  // the game is running: CSession::Init has run
    Apply();
  }
  return true;
}
