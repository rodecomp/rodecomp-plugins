// PakRegistry::Read (every resource read, from CFile::Open) tries the loose file first; on a miss the original tries
// the archives, then the loose file again. Exists is not hooked: its result does not depend on the order.
// CGGHashMgr::VerifyFile: ReadLooseResource checks every loose file against RagHash.dat (Gravity's list of its own
// files) and a file not in it sets the GameGuard error "The client file has been tampered with ( 0 )", which closes
// the client at the login screen. Loose files are what this plugin is for, so the detour accepts them; archive reads
// (VerifyBuffer) keep the check.
#include "RoPlugin.h"

#include "Archive/PakRegistry.h"
#include "Utility/Hash/GGHashMgr.h"

namespace {
  constexpr const char* kName = "ReadDataFolderFirst";

  void* (PakRegistry::*g_original)(const char*, std::uint32_t*, bool);
  bool (CGGHashMgr::*g_verifyFile)(const char*);

  struct PakRegistryHook : PakRegistry {
    void* ReadDetour(const char* filename, std::uint32_t* size, bool option) {
      if (void* loose = this->ReadLooseResource(filename, size)) {
        return loose;
      }
      return (this->*g_original)(filename, size, option);
    }
  };

  struct HashMgrHook : CGGHashMgr {
    bool VerifyFileDetour(const char*) {
      return true;
    }
  };
}

// Only the hooks, which the host removes.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  return ro::Hook(host, &PakRegistry::Read, &PakRegistryHook::ReadDetour, g_original, kName) &&
         ro::Hook(host, &CGGHashMgr::VerifyFile, &HashMgrHook::VerifyFileDetour, g_verifyFile, kName);
}
