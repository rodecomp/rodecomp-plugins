// /graphics lists the settings registered by loaded effects. Edits apply live and persist in each owner's manifest.
#pragma once

struct RoHostApi;

namespace enhanced {
  // CSession::GetTalkType (hooked): recognises /graphics and dispatches /windows.
  bool InstallPanel(const RoHostApi* host);
  // Closes the panel if it is open: its rows index settings that just moved.
  void ClosePanel();
}
