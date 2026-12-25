#pragma once

class CLoginMode;
struct RoHostApi;

namespace preview {
  // Keeps every login-screen preview offline and open, and away from the player's saved IDs, selected slot, account
  // files, browser and replays, whatever the user clicks.
  bool InstallLoginDemo(const RoHostApi* host);
  // Before each scene, also after an in-place switch.
  void StartLoginDemo();
  // Drives the real login, server, character selection, creation and deletion windows with local fixtures.
  void LoginDemo(CLoginMode* mode, const char* plugin, unsigned elapsedMs);
}
