#pragma once

class CGameMode;

namespace preview {
  void CameraDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs);
  // The user clicked, scrolled or typed: the scripted input stops until the next scene switch.
  void TakeCameraControl();
  bool UserInControl();
  void ReleaseCameraControl();
}
