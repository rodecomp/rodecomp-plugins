#pragma once

struct RoHostApi;

namespace preview {
  // The scene is a replay, where the game ignores what a player types or casts. These keys take the game's normal path
  // instead, and the preview answers in the server's place: skill hotkeys, flag hotkeys and Enter in the chat.
  // Nothing is sent: CConnection::Send still drops every packet of a replay.
  bool InstallLocalPlay(const RoHostApi* host);
  // Before each scene: takes back the skill of LearnSkill.
  void StartLocalPlay();
  // A skill the character can use on itself, in the first shortcut slot (F1).
  void LearnSkill();

  // The game's playing state instead of its replay state, for one call.
  class Playing {
  public:
    Playing();
    ~Playing();
    Playing(const Playing&) = delete;
    Playing& operator=(const Playing&) = delete;

  private:
    int m_replaying;
  };
}
