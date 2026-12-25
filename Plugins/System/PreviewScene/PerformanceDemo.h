#pragma once

class CGameMode;
struct RoHostApi;

namespace preview {
  bool InitPerformanceTiming(const RoHostApi* host);
  bool PerformanceTiming();
  // The game's earthquake, made about four times stronger through its own message: the ordinary one (1, 0.24, 0.2)
  // moves the picture by a few pixels only.
  void Quake(CGameMode& game, int duration);
  void PerformanceDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs, const RoHostApi* host);
}
