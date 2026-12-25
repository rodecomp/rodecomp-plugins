#pragma once

struct RoHostApi;

namespace litwindows {
  constexpr const char* kName = "LitWindows";
  extern const RoHostApi* g_host;

  bool Install();
  // RoPlugin_Shutdown, after the bases dropped the callbacks: the map's windows and masks are dropped.
  void Uninstall();

  // The settings that act on every frame, for the GameControl panel. Game thread.
  struct LiveSettings {
    bool enabled, all, fireflies;  // enabled, fireflies: as at startup, read only
    float chance, brightness, duskDelay, flicker;
    int flies;
    float flySpeed, flySize;
  };
  LiveSettings Live();
  void SetLive(const LiveSettings& live);
}
