#pragma once

class CGameMode;
struct RoHostApi;

namespace preview {
  bool InitPerformanceTiming(const RoHostApi* host);
  bool PerformanceTiming();
  void PerformanceDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs, const RoHostApi* host);
}
