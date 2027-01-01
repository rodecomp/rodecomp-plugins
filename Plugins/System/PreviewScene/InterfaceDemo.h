#pragma once

class CGameMode;
struct RoHostApi;

namespace preview {
  // The hooks of every interface demo, once per worker. Each passes through unless its own demo is running.
  bool InstallInterfaceDemo(const RoHostApi* host);
  // Before each scene, also after an in-place switch: `plugin`'s demo starts from the beginning.
  void StartInterfaceDemo(const char* plugin);
  // Windows' own message sounds have no volume here: they play or they don't.
  void SilenceBeeps(bool on);
  void InterfaceLoginDemo(const char* plugin);
  void InterfaceDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs);

  // Korea defines all nine stock flags: the service of the flag hotkeys, for one call.
  class FlagService {
  public:
    FlagService();
    ~FlagService();
    FlagService(const FlagService&) = delete;
    FlagService& operator=(const FlagService&) = delete;

  private:
    int m_service;
  };
}
