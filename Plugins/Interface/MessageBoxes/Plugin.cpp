// The exe calls MessageBoxA directly from 160+ sites, so like WARP (which redirects every import reference) this hooks
// user32!MessageBoxA through HookSystem and acts only on calls whose return address is in the exe; other modules'
// boxes pass through.
// - Beep: MessageBeep(Sound) and IDOK. None: IDOK. Icon: the MB_ICONMASK bits of the type are replaced by Icon.
#include "RoPlugin.h"

#include <windows.h>

#include <cstring>
#include <intrin.h>

namespace {
  constexpr const char* kName = "MessageBoxes";

  enum class Mode { Default, Beep, None, Icon };

  struct Named {
    const char* name;
    UINT value;
  };
  constexpr Named kTypes[] = {
    {"OK_DEFAULT", MB_OK},           {"ERROR_STOP", MB_ICONHAND},       {"QUESTION", MB_ICONQUESTION},
    {"WARN_EXCLAMATION", MB_ICONEXCLAMATION}, {"INFO_ASTERISK", MB_ICONASTERISK}, {"SIMPLE_BEEP", 0xFFFFFFFF},
  };

  Mode g_mode;
  UINT g_value;
  decltype(&::MessageBoxA) g_original;

  UINT TypeValue(const char* name) {
    for (const Named& type : kTypes) {
      if (std::strcmp(name, type.name) == 0) {
        return type.value;
      }
    }
    return MB_OK;
  }

  bool CalledByExe(const void* returnAddress) {
    HMODULE module = nullptr;
    return GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              static_cast<const char*>(returnAddress), &module) &&
           module == GetModuleHandleA(nullptr);
  }

  bool ShouldDisplay(UINT& type) {
    switch (g_mode) {
    case Mode::Beep:
      MessageBeep(g_value);
      return false;
    case Mode::None:
      return false;
    case Mode::Icon:
      type = (type & ~MB_ICONMASK) | g_value;
      break;
    default:
      break;
    }
    return true;
  }

  int WINAPI MessageBoxDetour(HWND window, LPCSTR text, LPCSTR caption, UINT type) {
    if (CalledByExe(_ReturnAddress()) && !ShouldDisplay(type)) return IDOK;
    return g_original(window, text, caption, type);
  }
}

// Exercise the same policy without letting a native modal dialog block the embedded client.
RO_PLUGIN_EXPORT const char* PreviewMessageBoxV1() {
  UINT type = MB_OK | MB_ICONWARNING;
  if (!ShouldDisplay(type)) {
    if (g_mode != Mode::Beep) return "Warning suppressed.";
    switch (g_value) {
    case MB_OK: return "Warning replaced by the Windows default sound.";
    case MB_ICONHAND: return "Warning replaced by the Windows error sound.";
    case MB_ICONQUESTION: return "Warning replaced by the Windows question sound.";
    case MB_ICONEXCLAMATION: return "Warning replaced by the Windows warning sound.";
    case MB_ICONASTERISK: return "Warning replaced by the Windows information sound.";
    default: return "Warning replaced by a simple beep.";
    }
  }
  switch (type & MB_ICONMASK) {
  case MB_ICONHAND: return "A client warning would use the error icon.";
  case MB_ICONQUESTION: return "A client warning would use the question icon.";
  case MB_ICONEXCLAMATION: return "A client warning would use the warning icon.";
  case MB_ICONASTERISK: return "A client warning would use the information icon.";
  default: return "A client warning would have no icon.";
  }
}

// Only a HookSystem detour, which the host removes; nothing else to put back.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_mode = Mode::Default;
  g_value = MB_OK;
  const char* mode = host->SettingString(kName, "Mode");
  if (std::strcmp(mode, "Beep") == 0) {
    g_mode = Mode::Beep;
    g_value = TypeValue(host->SettingString(kName, "Sound"));
  } else if (std::strcmp(mode, "None") == 0) {
    g_mode = Mode::None;
  } else if (std::strcmp(mode, "Icon") == 0) {
    g_mode = Mode::Icon;
    g_value = TypeValue(host->SettingString(kName, "Icon"));
  } else {
    host->Log("%s: Mode is Default, nothing to do", kName);
    return true;
  }
  return ro::HookSystem(host, "user32.dll", "MessageBoxA", &MessageBoxDetour, g_original, kName);
}
