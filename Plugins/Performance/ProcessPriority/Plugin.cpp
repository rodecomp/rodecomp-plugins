// Sets the process to the Priority setting's class (Normal or High) where the game applies g_session.m_priorityClass:
// the startup SetPriorityClass is inline in WinMain, so CModeMgr::Run (its next call, run once) sets it first;
// SetApplicationActive is hooked to set it again after the original when the window becomes active.
// InactivePriority: the game drops to IDLE_PRIORITY_CLASS when its window loses focus (SetApplicationActive(0)) and when
// a window menu or a move/resize starts (inline in WindowProc, WM_ENTERMENULOOP/WM_ENTERSIZEMOVE). Both call
// kernel32!SetPriorityClass with IDLE_PRIORITY_CLASS; the system hook gives exe callers Normal instead (WARP
// Idle2NormalPriority), every other caller and class passes through untouched.
//
// Opt-in scheduling experiments (all Off/Default by default, each through a documented API, resolved at run time so
// the plugin still loads on Windows versions without it):
// PerformanceCores: on a hybrid CPU (GetSystemCpuSetInformation reports more than one EfficiencyClass), the CPU sets
//   of the highest class become soft preferences: SetProcessDefaultCpuSets (Game) or SetThreadSelectedCpuSets on the
//   main thread, which runs RoPlugin_Init (MainThread). CPU sets are not a hard affinity: Windows still runs the
//   threads elsewhere when those cores are busy.
// PowerThrottling Never: SetProcessInformation(ProcessPowerThrottling) turns off EcoQoS execution-speed throttling
//   and the ignoring of timer resolution requests for the process.
// TimerResolution 1ms: timeBeginPeriod(1) for the life of the process (Windows restores it when the process exits).
// Restart-only: its CModeMgr::Run detour stays on the main thread's stack for the whole game, and the startup priority,
// CPU sets, power throttling and timer resolution are applied once for the process.
#include "RoPlugin.h"

#include "Client/Application/ApplicationActivation.h"
#include "Client/Mode/ModeMgr.h"

#include <algorithm>
#include <cstring>
#include <intrin.h>
#include <memory>
#include <windows.h>
#include <timeapi.h>

namespace {
  constexpr const char* kName = "ProcessPriority";

  DWORD g_priorityClass;

  void (CModeMgr::*g_originalRun)(int, const char*);
  decltype(&SetApplicationActive) g_originalSetApplicationActive;
  decltype(&::SetPriorityClass) g_setPriorityClass;

  struct ModeMgrHook : CModeMgr {
    void Run(int mode, const char* name) {
      SetPriorityClass(GetCurrentProcess(), g_priorityClass);
      (this->*g_originalRun)(mode, name);
    }
  };

  void SetApplicationActiveHook(int value) {
    g_originalSetApplicationActive(value);
    if (value != 0) {
      SetPriorityClass(GetCurrentProcess(), g_priorityClass);
    }
  }

  bool CalledByExe(const void* returnAddress) {
    HMODULE module = nullptr;
    return GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              static_cast<const char*>(returnAddress), &module) &&
           module == GetModuleHandleA(nullptr);
  }

  BOOL WINAPI SetPriorityClassDetour(HANDLE process, DWORD priorityClass) {
    if (priorityClass == IDLE_PRIORITY_CLASS && CalledByExe(_ReturnAddress())) {
      priorityClass = NORMAL_PRIORITY_CLASS;
    }
    return g_setPriorityClass(process, priorityClass);
  }

  template <class Function>
  Function Kernel32(const char* name) {
    return reinterpret_cast<Function>(GetProcAddress(GetModuleHandleA("kernel32.dll"), name));
  }

  void PreferPerformanceCores(const RoHostApi* host, bool wholeGame) {
    const auto getInformation = Kernel32<decltype(&GetSystemCpuSetInformation)>("GetSystemCpuSetInformation");
    const auto setProcess = Kernel32<decltype(&SetProcessDefaultCpuSets)>("SetProcessDefaultCpuSets");
    const auto setThread = Kernel32<decltype(&SetThreadSelectedCpuSets)>("SetThreadSelectedCpuSets");
    if (!getInformation || !setProcess || !setThread) {
      host->Log("%s: PerformanceCores needs Windows 10 CPU sets, left to Windows", kName);
      return;
    }
    ULONG length = 0;
    getInformation(nullptr, 0, &length, GetCurrentProcess(), 0);
    if (length == 0) {
      host->Log("%s: PerformanceCores: no CPU set information (error %lu), left to Windows", kName, GetLastError());
      return;
    }
    const auto buffer = std::make_unique<unsigned char[]>(length);
    if (!getInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buffer.get()), length, &length,
                        GetCurrentProcess(), 0)) {
      host->Log("%s: PerformanceCores: GetSystemCpuSetInformation error %lu, left to Windows", kName, GetLastError());
      return;
    }
    // Two passes over the variable-size records: the class range, then the ids of the top class.
    BYTE lowest = 0xFF, highest = 0;
    ULONG total = 0;
    for (ULONG at = 0; at < length;) {
      const auto* info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buffer.get() + at);
      if (info->Type == CpuSetInformation) {
        lowest = std::min(lowest, info->CpuSet.EfficiencyClass);
        highest = std::max(highest, info->CpuSet.EfficiencyClass);
        ++total;
      }
      at += info->Size;
    }
    if (total == 0 || lowest == highest) {
      host->Log("%s: PerformanceCores: %lu logical processors of one class, not a hybrid CPU, left to Windows", kName, total);
      return;
    }
    const auto ids = std::make_unique<ULONG[]>(total);
    ULONG count = 0;
    for (ULONG at = 0; at < length;) {
      const auto* info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buffer.get() + at);
      if (info->Type == CpuSetInformation && info->CpuSet.EfficiencyClass == highest) {
        ids[count++] = info->CpuSet.Id;
      }
      at += info->Size;
    }
    const BOOL done = wholeGame ? setProcess(GetCurrentProcess(), ids.get(), count)
                                : setThread(GetCurrentThread(), ids.get(), count);
    if (done) {
      host->Log("%s: %s prefers the %lu performance-class logical processors of %lu (efficiency class %u)", kName,
                wholeGame ? "the game" : "the main thread", count, total, highest);
    } else {
      host->Log("%s: PerformanceCores: CPU set error %lu, left to Windows", kName, GetLastError());
    }
  }

  void DisablePowerThrottling(const RoHostApi* host) {
    const auto setInformation = Kernel32<decltype(&SetProcessInformation)>("SetProcessInformation");
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
#ifdef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
    state.ControlMask |= PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
#endif
    state.StateMask = 0;  // controlled and off: never throttled
    if (setInformation && setInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state))) {
      host->Log("%s: power throttling off", kName);
    } else {
      host->Log("%s: PowerThrottling: not supported here (error %lu), left to Windows", kName,
                setInformation ? GetLastError() : ERROR_PROC_NOT_FOUND);
    }
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  const char* priority = host->SettingString(kName, "Priority");
  g_priorityClass = std::strcmp(priority, "Normal") == 0 ? NORMAL_PRIORITY_CLASS : HIGH_PRIORITY_CLASS;
  const bool inactiveNormal = std::strcmp(host->SettingString(kName, "InactivePriority"), "Normal") == 0;
  host->Log("%s: %s priority, %s when inactive", kName, priority, inactiveNormal ? "Normal" : "Idle");
  const char* cores = host->SettingString(kName, "PerformanceCores");
  if (std::strcmp(cores, "Off") != 0) {
    PreferPerformanceCores(host, std::strcmp(cores, "Game") == 0);
  }
  if (std::strcmp(host->SettingString(kName, "PowerThrottling"), "Never") == 0) {
    DisablePowerThrottling(host);
  }
  if (std::strcmp(host->SettingString(kName, "TimerResolution"), "1ms") == 0) {
    const MMRESULT result = timeBeginPeriod(1);
    host->Log(result == TIMERR_NOERROR ? "%s: 1 ms timer resolution" : "%s: TimerResolution: timeBeginPeriod(1) refused",
              kName);
  }
  return ro::Hook(host, &CModeMgr::Run, &ModeMgrHook::Run, g_originalRun, kName) &&
         ro::Hook(host, &SetApplicationActive, &SetApplicationActiveHook, g_originalSetApplicationActive, kName) &&
         (!inactiveNormal || ro::HookSystem(host, "kernel32.dll", "SetPriorityClass", &SetPriorityClassDetour, g_setPriorityClass, kName));
}
