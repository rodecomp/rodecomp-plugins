#pragma once

class CGameMode;
struct RoHostApi;

namespace preview {
  // The hooks of every character demo, once per worker. Each passes through unless a demo needs it.
  bool InstallCharacterDemo(const RoHostApi* host);
  // Before each scene of any category, also after an in-place switch: takes back what the last one changed.
  void StartCharacterDemo(const char* plugin);
  void CharacterDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs);
  // Shift as the game reads it, held by a script until the user takes over.
  void HoldShift(bool held);
  // The player's walk requests go unanswered: a script's own clicks must not leave the scene.
  void HoldPlace(bool held);
}
