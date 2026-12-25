// CSoundMgr::Update runs on every game frame (CGameMode::Update) and starts with GetExitCodeThread on the music fade
// thread, a kernel call (NtQueryInformationThread) that costs a measurable share of the frame at high frame rates.
// That thread is only created by CSoundMgr::FadeIn and FadeOut. Once its exit code is read as finished (anything but
// STILL_ACTIVE), it cannot change again: a thread's exit code is final, and the handle keeps it until FadeIn or
// FadeOut closes it and creates the next one.
//
// - CSoundMgr::Update: while the fade thread already read as finished is the same handle and no fade is pending, the
//   original would read the same exit code and return at once (`!fadePending || fadeExit != 0`): it is skipped.
//   Any other frame (a pending fade, a new or running thread) runs the original, which polls and may call FadeIn.
// - CSoundMgr::FadeIn, CSoundMgr::FadeOut: they close the thread and create a new one, so polling resumes.
// With /optimize off every Update polls as the game does.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Contents/Sound/SoundMgr.h"

#include <windows.h>

namespace {
  constexpr const char* kName = "FastSoundUpdate";

  void (CSoundMgr::*g_update)();
  void (CSoundMgr::*g_fadeIn)();
  void (CSoundMgr::*g_fadeOut)();

  // The fade thread whose exit code was last read as final; null when none is.
  HANDLE g_finished;

  struct SoundMgrHook : CSoundMgr {
    void UpdateDetour() {
      const bool finished = this->fadeThread != INVALID_HANDLE_VALUE && this->fadeThread == g_finished;
      if (finished && OptimizeSwitch_Enabled() && (!this->fadePending || this->fadeExit != 0)) return;
      (this->*g_update)();
      // FadeIn may have replaced the thread inside Update (it resets g_finished): only a final read is remembered.
      if (this->fadeThread != INVALID_HANDLE_VALUE && this->fadeExit != STILL_ACTIVE) g_finished = this->fadeThread;
    }
    void FadeInDetour() {
      g_finished = nullptr;
      (this->*g_fadeIn)();
    }
    void FadeOutDetour() {
      g_finished = nullptr;
      (this->*g_fadeOut)();
    }
  };
}

// Only the hooks remain; the remembered thread handle is forgotten.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) { g_finished = nullptr; }

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_finished = nullptr;
  return ro::Hook(host, &CSoundMgr::Update, &SoundMgrHook::UpdateDetour, g_update, kName) &&
         ro::Hook(host, &CSoundMgr::FadeIn, &SoundMgrHook::FadeInDetour, g_fadeIn, kName) &&
         ro::Hook(host, &CSoundMgr::FadeOut, &SoundMgrHook::FadeOutDetour, g_fadeOut, kName);
}
