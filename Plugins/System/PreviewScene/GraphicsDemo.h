#pragma once

class CGameMode;
struct RoHostApi;

namespace preview {
  bool InstallGraphicsDemo(const RoHostApi* host);
  void GraphicsDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs);
}
