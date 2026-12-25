#pragma once

class CGameMode;

namespace preview {
  void CameraDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs);
  // The user clicked, scrolled or typed: the scripted input stops until the next scene switch.
  void TakeCameraControl();
  bool UserInControl();
  // The scripts may act again. keepView: the camera stays where the user left it (UserHasView) until the next release.
  void ReleaseCameraControl(bool keepView = false);
  // The user chose the view: scenes must not frame theirs.
  bool UserHasView();
}
