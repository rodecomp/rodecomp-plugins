#pragma once

struct RoHostApi;

namespace preview {
  // `provider` is PreviewScene's current provider: the same buffer after an in-place switch.
  bool InstallFpsCounter(const RoHostApi* host, const char* provider);
  // A renderer plugin is previewed: the counter is drawn and the preview's frame cap is lifted, or every renderer
  // would show the cap.
  bool FpsCounterShown();
}
