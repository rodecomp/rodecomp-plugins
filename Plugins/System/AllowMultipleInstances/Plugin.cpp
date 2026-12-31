// WinMain refuses to start when the "MutexInit" mutex already exists. That check (AcquireInstanceMutex) is inlined
// into WinMain, which no exe hook can reach without copying all of WinMain, so this plugin is the one exception that
// hooks a system function: kernel32!CreateMutexA. The exe's own "MutexInit" becomes an unnamed mutex: this client
// neither stops at another client's nor makes one without this plugin, started meanwhile, quit without a word. Every
// other caller and mutex name passes through untouched.
// Restart-only: WinMain creates the mutex once at startup, before any live load could happen.
#include "RoPlugin.h"

#include <windows.h>

#include <cstring>
#include <intrin.h>

namespace {
  constexpr const char* kName = "AllowMultipleInstances";
  constexpr const char* kMutexName = "MutexInit";

  decltype(&::CreateMutexA) g_original;

  bool CalledByExe(const void* returnAddress) {
    HMODULE module = nullptr;
    return GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              static_cast<const char*>(returnAddress), &module) &&
           module == GetModuleHandleA(nullptr);
  }

  HANDLE WINAPI CreateInstanceMutex(LPSECURITY_ATTRIBUTES attributes, BOOL initialOwner, LPCSTR name) {
    if (name && std::strcmp(name, kMutexName) == 0 && CalledByExe(_ReturnAddress())) name = nullptr;
    return g_original(attributes, initialOwner, name);
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  return ro::HookSystem(host, "kernel32.dll", "CreateMutexA", &CreateInstanceMutex, g_original, kName);
}
