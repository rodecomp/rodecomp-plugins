#pragma once

class CGameMode;
struct RoHostApi;

namespace preview {
  // The hooks of every chat demo, once per worker. Each passes through unless its own demo is running.
  bool InstallChatDemo(const RoHostApi* host);
  // Before each scene, also after an in-place switch.
  void StartChatDemo(const char* plugin);
  void ResetChatDemo();
  void ChatDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs);
  // The chat for a scene of another category, empty at the bottom of the screen, and a line of the scene's in it.
  void ShowChat();
  void ChatNotice(const char* line);
  // A whisper from a name that looks like a friend's or a guild member's.
  void LookalikeWhisper(bool guild);
  // Around the game's handling of Enter (LocalPlay). False when Enter is not for the chat of a chat scene.
  bool BeginTyping();
  void EndTyping();
  // Shows the public line in a packet the game sends while a typed line is handled.
  void AnswerChat(int bytes, const void* packet);
}
