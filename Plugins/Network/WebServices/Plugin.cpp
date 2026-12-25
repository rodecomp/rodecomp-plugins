// The game's web services and its browser (NEMO RemoveHardcodedHttpIP, ChangeMerchantStoreUrl, EnableRagHTTPEmblem,
// UseDefaultBrowser).
// - ServiceUrl: CSession::ResolveAccountServiceBase gives the base URL of the HTTP service every web feature uses
//   (emblem upload/download, merchant store save/load, user data, adventurer agency): the Lua global AssistAddr, else
//   AssistAddrTbl[<server ip>:<port>], else "" (the features stay off). With the setting it returns the setting. This
//   client has no hardcoded service address (NEMO's patches remove one older clients had); a server that does not run
//   the service keeps it empty, which also covers HTTP emblems.
// - MerchantStorePaths: the merchant store's URLs are the service base plus "/MerchantStore/save" and "/load" (set in
//   an inlined InitializeServiceUrls); CMCStoreInfoBackup::SaveUrl / LoadUrl, their only readers, return the base
//   plus the configured paths instead.
// - DefaultBrowser: CWebBrowser::Navigate (the in-game browser: /web, the cash shop's links, NPC URLs) opens the
//   address with the system's default browser instead (ShellExecute "open"), and the built-in window stays closed.
#include "RoPlugin.h"

#include "Client/Browser/WebBrowser.h"
#include "Client/Session/Session.h"
#include "Contents/Store/MCStoreInfoBackup.h"

#include <windows.h>
#include <shellapi.h>

#include <string>

namespace {
  constexpr const char* kName = "WebServices";

  std::string g_serviceUrl;
  std::string g_savePath;
  std::string g_loadPath;

  std::string (CSession::*g_resolveBase)();
  std::string (CMCStoreInfoBackup::*g_saveUrl)() const;
  std::string (CMCStoreInfoBackup::*g_loadUrl)() const;
  bool (CWebBrowser::*g_navigate)(std::string);

  struct SessionHook : CSession {
    std::string ResolveDetour() {
      return g_serviceUrl;
    }
  };

  std::string StoreUrl(const std::string& path) {
    const std::string base = g_session.ResolveAccountServiceBase();
    return base.empty() ? std::string() : base + path;
  }

  struct StoreHook : CMCStoreInfoBackup {
    std::string SaveUrlDetour() const {
      return StoreUrl(g_savePath);
    }
    std::string LoadUrlDetour() const {
      return StoreUrl(g_loadPath);
    }
  };

  struct BrowserHook : CWebBrowser {
    bool NavigateDetour(std::string address) {
      if (address.empty()) {
        return (this->*g_navigate)(address);
      }
      return reinterpret_cast<INT_PTR>(ShellExecuteA(nullptr, "open", address.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
    }
  };
}

// Only the hooks, which the host removes; Init sets every string again.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_serviceUrl = host->SettingString(kName, "ServiceUrl");
  while (!g_serviceUrl.empty() && g_serviceUrl.back() == '/') {
    g_serviceUrl.pop_back();
  }
  g_savePath = host->SettingString(kName, "MerchantStoreSavePath");
  g_loadPath = host->SettingString(kName, "MerchantStoreLoadPath");
  const bool paths = g_savePath != "/MerchantStore/save" || g_loadPath != "/MerchantStore/load";
  const bool browser = host->SettingBool(kName, "DefaultBrowser");
  if (g_serviceUrl.empty() && !paths && !browser) {
    host->Log("%s: every setting is the game's, nothing to do", kName);
    return true;
  }
  if (!g_serviceUrl.empty()) {
    host->Log("%s: web services at %s", kName, g_serviceUrl.c_str());
  }
  return (g_serviceUrl.empty() || ro::Hook(host, &CSession::ResolveAccountServiceBase, &SessionHook::ResolveDetour, g_resolveBase, kName)) &&
         (!paths || (ro::Hook(host, &CMCStoreInfoBackup::SaveUrl, &StoreHook::SaveUrlDetour, g_saveUrl, kName) &&
                     ro::Hook(host, &CMCStoreInfoBackup::LoadUrl, &StoreHook::LoadUrlDetour, g_loadUrl, kName))) &&
         (!browser || ro::Hook(host, &CWebBrowser::Navigate, &BrowserHook::NavigateDetour, g_navigate, kName));
}
