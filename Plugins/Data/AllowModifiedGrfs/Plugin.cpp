// The client checks the files it reads against RagHash.dat (Gravity's list of its own files); a file not in it, or
// changed, sets the GameGuard error "The client file has been tampered with ( 0 )", which closes the client.
// - CGGHashMgr::VerifyBuffer: PakRegistry::ReadArchive checks every file read from a GRF. A translated or repacked
//   data.grf fails it, so the detour accepts every archive file.
// - CGGHashMgr::VerifyPendingFiles: CGameMode / CLoginMode check the sky map files queued in g_session.skyMapNames
//   through the hash directly; the detour clears the queue without checking.
// Loose files (CGGHashMgr::VerifyFile) are ReadDataFolderFirst's.
// Restart-only: the archives the game opened at startup stay loaded, so once the hooks are gone the next read of a modified file closes the game.
#include "RoPlugin.h"

#include "Client/Session/Session.h"
#include "Utility/Hash/GGHashMgr.h"

namespace {
  constexpr const char* kName = "AllowModifiedGrfs";

  bool (CGGHashMgr::*g_verifyBuffer)(const char*, const unsigned char*, unsigned int);
  void (CGGHashMgr::*g_verifyPendingFiles)();

  struct HashMgrHook : CGGHashMgr {
    bool VerifyBufferDetour(const char*, const unsigned char*, unsigned int) {
      return true;
    }

    void VerifyPendingFilesDetour() {
      g_session.skyMapNames.clear();
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  return ro::Hook(host, &CGGHashMgr::VerifyBuffer, &HashMgrHook::VerifyBufferDetour, g_verifyBuffer, kName) &&
         ro::Hook(host, &CGGHashMgr::VerifyPendingFiles, &HashMgrHook::VerifyPendingFilesDetour, g_verifyPendingFiles, kName);
}
