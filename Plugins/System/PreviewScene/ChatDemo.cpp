// Chat category, and the chat window the other scenes report in. RO_PREVIEW_SETTING selects the situation the edited
// setting changes. Every line goes through the game's own receive handlers, edits and commands.
#include "ChatDemo.h"
#include "CameraDemo.h"
#include "CharacterDemo.h"
#include "RoPlugin.h"

#include "Archive/PakRegistry.h"
#include "Client/Input/Mouse.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/CLoginMode.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Replay/Replay.h"
#include "Client/Session/Session.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Contents/Configuration/ServiceEnums.h"
#include "Contents/Configuration/ServiceOptions.h"
#include "Contents/Guild/GuildInfo.h"
#include "Contents/Jobs/JobId.h"
#include "Contents/Pet/PetEnums.h"
#include "Contents/Tables/ForbiddenWords.h"
#include "Contents/World/World.h"
#include "File/CommonObject.h"
#include "Network/Connection/Connection.h"
#include "Network/Packets/NoticeEnums.h"
#include "Network/Packets/PacketId.h"
#include "Render/Renderer.h"
#include "UI/Chat/UIChatRoomWnd.h"
#include "UI/Chat/UINewChatWnd.h"
#include "UI/Chat/UIWhisperWnd.h"
#include "UI/Dialogs/UINpcEditDialogWnd.h"
#include "UI/Dialogs/UISayDialogWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/GameSettings/TalkType.h"
#include "UI/Lists/UIChatHisBox.h"
#include "UI/Text/UITagTextViewer.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {
  unsigned step, next, lastElapsed;
  char setting[40];
  bool Edited(const char* key) { return std::strcmp(setting, key) == 0; }
  constexpr unsigned kOther = 0x7f000021;
  constexpr unsigned kPet = 0x7f000022;
  constexpr unsigned kGM = 0x7f000023;

  void Notice(const char* line) {
    g_windowMgr.SendNotice(UIM_PUSHINTOCHATHISTORY, reinterpret_cast<std::intptr_t>(line), 0xFFFF, 0, 0, 0);
  }

  // Use the receive handlers, not pre-coloured notices: ChatColors scopes its remaps to these calls.
  void Chat(CGameMode& mode, unsigned short id, const char* line, unsigned speaker = 0) {
    unsigned char packet[8 + 361];
    const unsigned header = id == ID_ZC_NOTIFY_CHAT || id == ID_ZC_NOTIFY_CHAT_PARTY ? 8 : 4;
    const auto bytes = std::strlen(line) + 1;
    if (bytes > 361) return;
    const auto size = static_cast<unsigned short>(header + bytes);
    std::memcpy(packet, &id, 2);
    std::memcpy(packet + 2, &size, 2);
    if (header == 8) std::memcpy(packet + 4, &speaker, 4);
    std::memcpy(packet + header, line, bytes);
    switch (id) {
    case ID_ZC_NOTIFY_CHAT: mode.ReceiveActorChat(packet); break;
    case ID_ZC_NOTIFY_CHAT_PARTY: mode.ReceivePartyChat(packet); break;
    case ID_ZC_GUILD_CHAT: mode.ReceiveGuildChat(packet); break;
    case ID_ZC_ALLY_CHAT: mode.ReceiveBroadcastText(packet); break;
    case ID_ZC_NOTIFY_PLAYERCHAT: mode.ReceiveBroadcast(packet); break;
    }
  }

  void Conversation(CGameMode& mode) {
    g_monsterJobs.push_back(kGM);
    Chat(mode, ID_ZC_NOTIFY_CHAT, "[GM] : The Poring hunt begins at the south gate!", kGM);
    g_monsterJobs.pop_back();
    Chat(mode, ID_ZC_NOTIFY_CHAT, "Mira : Does anyone need a healer?", kOther);
    Chat(mode, ID_ZC_NOTIFY_PLAYERCHAT, "Preview : We have one spot left!");
    Chat(mode, ID_ZC_GUILD_CHAT, "[Guild] Finn : Meet us by the fountain.");
    Chat(mode, ID_ZC_NOTIFY_CHAT_PARTY, "[Party] Mira : Ready when you are.", kOther);
    Chat(mode, ID_ZC_NOTIFY_CHAT_PARTY, "[Party] Preview : Let's go!", g_session.m_aid);
  }

  // Observe only our synchronous TT_NORMAL calls. The client/plugin chooses the destination and strips
  // the prefix; loop back the corresponding response locally instead of entering a network send path.
  int (CGameMode::*sendMsg)(int, int, int, int, int);
  bool routing;
  bool typing;     // the user's own line, from BeginTyping to EndTyping
  bool chatScene;  // OpenChat ran for this scene
  struct Route : CGameMode {
    int SendMsgDetour(int event, int a, int b, int c, int d) {
      if (typing && event == MM_PROCESS_TALK_TYPE && a != TT_NORMAL && a != TT_UNKNOWN) {
        // The game's own commands can save files, open web pages or leave the scene.
        Notice("The game's own commands are off in the preview.");
        return 1;
      }
      // A typed public line keeps the game's checks up to the packet it builds (AnswerChat). The other channels
      // need a party or a guild the scene does not have.
      if (routing || (typing && event != MM_CHATMSG)) {
        const char* channel = nullptr;
        unsigned short id = 0;
        switch (event) {
        case MM_CHATMSG: channel = "Public"; id = ID_ZC_NOTIFY_PLAYERCHAT; break;
        case MM_CHAT_PARTY: channel = "Party"; id = ID_ZC_NOTIFY_CHAT_PARTY; break;
        case MM_CHAT_GUILD: channel = "Guild"; id = ID_ZC_GUILD_CHAT; break;
        case MM_CHAT_ALLY: channel = "Alliance"; id = ID_ZC_ALLY_CHAT; break;
        }
        if (channel) {
          char line[128];
          std::snprintf(line, sizeof(line), "[%s] Preview : %s", channel, g_windowMgr.chatInputText.c_str());
          Chat(*this, id, line, g_session.m_aid);
          return 1;
        }
      }
      return (this->*sendMsg)(event, a, b, c, d);
    }
  };

  void RouteLine(CGameMode& mode, const char* text) {
    if (!sendMsg) return;
    g_windowMgr.SetChatInputText(text);
    routing = true;
    mode.ExecuteTalkType(TT_NORMAL, nullptr);
    routing = false;
  }

  // An archive GrfSlashCommand names that the client folder lacks: the folder's smallest one opens in its place.
  bool sampleArchives;  // only for GrfSlashCommand
  bool (PakRegistry::*addArchive)(const char*);
  struct Archives : PakRegistry {
    bool AddDetour(const char* name) {
      if (!sampleArchives || !name || GetFileAttributesA(name) != INVALID_FILE_ATTRIBUTES) return (this->*addArchive)(name);
      WIN32_FIND_DATAA found;
      const HANDLE search = FindFirstFileA("*.grf", &found);
      if (search == INVALID_HANDLE_VALUE) return (this->*addArchive)(name);
      std::string smallest;
      std::uint64_t least = UINT64_MAX;
      do {
        const std::uint64_t size = (static_cast<std::uint64_t>(found.nFileSizeHigh) << 32) | found.nFileSizeLow;
        if (size && size < least) {
          least = size;
          smallest = found.cFileName;
        }
      } while (FindNextFileA(search, &found));
      FindClose(search);
      if (smallest.empty()) return (this->*addArchive)(name);
      char line[160];
      std::snprintf(line, sizeof(line), "%.60s is not in the client folder: %.60s stands in for it.", name, smallest.c_str());
      Notice(line);
      return (this->*addArchive)(smallest.c_str());
    }
  };

  void Prefixes(CGameMode& mode) {
    // One temporary party member enables party routing on the otherwise solo replay character.
    g_session.m_partyMembers.emplace_back();
    for (char symbol : {'%', '$', '#', '^', '~', '!', '*'}) {
      // Keep the tested symbol in the message even if the command parser consumes the first one.
      char sample[24];
      std::snprintf(sample, sizeof(sample), "%c(%c) Ready!", symbol, symbol);
      RouteLine(mode, sample);
    }
    g_session.m_partyMembers.pop_back();
  }

  // Substitute a harmless test word at the file-token boundary. The game's real manner.txt loader,
  // ChatFilters' decision to skip it, and the incoming message masking path are unchanged.
  bool (CCommonObject::*loadTokens)(std::vector<char*>&, const char*, int);
  bool sampleWords;  // only for ChatFilters
  char sampleWord[] = "poring";
  struct WordList : CCommonObject {
    bool LoadTokensDetour(std::vector<char*>& tokens, const char* name, int mode) {
      if (sampleWords && name && !_stricmp(name, "manner.txt")) {
        tokens.assign(1, sampleWord);
        return true;
      }
      return (this->*loadTokens)(tokens, name, mode);
    }
  };

  UIWhisperWnd* Whisper(const char* name, char* text) {
    const int previous = g_session.m_autoOpenWhisperWindow;
    g_session.m_autoOpenWhisperWindow = 1;
    g_windowMgr.ShowWhisperFrom(name, text, 0, kOther);
    g_session.m_autoOpenWhisperWindow = previous;
    auto found = g_windowMgr.namedWindows.find(name);
    if (found == g_windowMgr.namedWindows.end()) return nullptr;
    auto* window = static_cast<UIWhisperWnd*>(found->second);
    window->Move(g_renderer->viewport.width - window->geometry.width - 12, 42);
    return window;
  }

  // A whisper from "LiIy" (a capital i) to a player who knows a Lily.
  void Lookalike(bool guild) {
    char whisper[] = "LiIy : Are you still in town?";
    if (guild) {
      Notice("Guild member: Lily. The whisper comes from LiIy, spelled with a capital i.");
      g_guildInfo.m_members.emplace_back().name = "Lily";
      Whisper("LiIy", whisper);
      g_guildInfo.m_members.pop_back();
    } else {
      Notice("Friend: Lily. The whisper comes from LiIy, spelled with a capital i.");
      g_session.m_friends.emplace_back().name = "Lily";
      Whisper("LiIy", whisper);
      g_session.m_friends.pop_back();
    }
  }

  void Filters(CGameMode& mode) {
    if (!Edited("NoLookalikeWarning")) {
      Notice("Sample filter word: poring");
      Chat(mode, ID_ZC_NOTIFY_CHAT_PARTY, "Mira : I found a poring by the gate!", kOther);
    }
    if (!Edited("NoSwearFilter")) Lookalike(step % 2 != 0);
  }

  // The input line, open and with the keyboard, as after Enter.
  void ShowInput(const char* text) {
    auto* chat = g_windowMgr.chatWnd;
    g_windowMgr.inputSuggestionsEnabled = 1;
    chat->ApplyInputLayout();
    g_windowMgr.SetFocus(chat->m_chatEdit);
    chat->m_chatEdit->SetText(text);
    chat->m_chatEdit->MoveCursorToEnd();
  }

  void Style(CGameMode& mode) {
    const int index = static_cast<int>(g_session.m_subChatWnds.size());
    auto& tab = g_session.m_subChatWnds[index];
    tab.name = "Party";
    tab.options[CHAT_MESSAGE_PARTY] = true;
    g_windowMgr.OpenSubChatWindow(index, 12, 42, 282, 116);
    Conversation(mode);
    char whisper[] = "Mira : I'll bring extra potions.";
    Whisper("Mira", whisper);
    ShowInput("Meet you at the gate!");
  }

  void WorldClick(CGameMode& mode) {
    // PreviewScene disables hardware mouse polling; feed a single press/release to ProcessInput.
    const int x = g_mouse.x, y = g_mouse.y;
    g_mouse.x = g_renderer->viewport.width / 2 + 46;
    g_mouse.y = g_renderer->viewport.height / 2;
    g_mouse.buttons[0] = MOUSE_BUTTON_PRESSED;
    mode.ProcessInput();
    g_mouse.buttons[0] = MOUSE_BUTTON_RELEASED;
    mode.ProcessInput();
    g_mouse.buttons[0] = MOUSE_BUTTON_IDLE;
    g_mouse.x = x;
    g_mouse.y = y;
    Notice(g_windowMgr.GetHoverWindow() == g_windowMgr.chatWnd->m_chatEdit ?
           "World click: chat still has focus." : "World click: chat lost focus.");
  }

  void Fill(UIEditCtrl* edit, const char* label) {
    // SetText calls the native Trim virtual on the maximum installed by the OnCreate hook.
    edit->SetText("Meet at the fountain before sunset. Bring potions, a fly wing and enough supplies for the trip. "
                  "We will take the south road past the farms and follow the river to the bridge. "
                  "If you get lost, ask the guard for directions to the old mill. Wait by the red sign until everyone arrives. "
                  "The next stop is the market where we can pick up apples, arrows and a spare shield for the journey home.");
    edit->MoveCursorToEnd();
    char line[80];
    std::snprintf(line, sizeof(line), "%s: %u characters accepted", label, unsigned(edit->text.size()));
    Notice(line);
    // A box shows only the end of a long line: the edited one's whole text goes to the chat as well.
    if (setting[0]) Notice(edit->text.c_str());
  }

  void BoxLimits() {
    const bool all = !setting[0];
    char greeting[] = "Mira : Recruiting for the Poring hunt!";
    if (all || Edited("ChatBox")) {
      ShowInput("");
      Fill(g_windowMgr.chatWnd->m_chatEdit, "Main chat");
    }
    if (all || Edited("ChatRoomBox")) {
      auto* room = static_cast<UIChatRoomWnd*>(g_windowMgr.EnsureWindow(WID_CHATROOMWND));
      room->Move(12, 42);
      if (!step) g_windowMgr.SendNotice(UIM_PUSH_INTO_CHATROOM, reinterpret_cast<std::intptr_t>(greeting), 0x222222, 0, 0, 0);
      Fill(room->edit, "Chat room");
    }
    if (all || Edited("WhisperBox")) {
      if (auto* whisper = Whisper("Mira", greeting)) Fill(whisper->m_edit, "Whisper");
    }
    if (all || Edited("NpcInputBox")) {
      auto* npc = static_cast<UINpcTextEditDialogWnd*>(g_windowMgr.EnsureWindow(WID_NPCTEXTEDITDIALOGWND));
      npc->Move((g_renderer->viewport.width - npc->geometry.width) / 2, all ? 180 : 60);
      Fill(npc->edit, "NPC input");
    }
  }

  void Dialog() {
    // Consume this local packet synchronously, never dispatch an oversized packet to the stock switch.
    // Only the plugin's ReadPacket hook may display a long line; stock receives a bounded sample.
    auto& connection = GetRagConnection();
    if (!connection.m_replayMode || connection.m_input.GetSize()) return;
    struct {
      unsigned short id, size;
      int npc;
      char text[4096];
    } packet;
    packet.id = ID_ZC_SAY_DIALOG;
    packet.size = static_cast<unsigned short>(sizeof(packet));
    packet.npc = 501;
    // Numbered, so the end tells how much of the text was shown.
    std::string story;
    for (int part = 1; story.size() < sizeof(packet.text); ++part)
      story += "Part " + std::to_string(part) + ": the old road follows the river past the mill, over the bridge and on to the hunting grounds. ";
    std::memcpy(packet.text, story.data(), sizeof(packet.text));
    connection.Prepend(sizeof(packet), &packet);
    unsigned short bytes;
    if (!connection.ReadPacket(&packet, &bytes)) return;
    if (packet.id == ID_ZC_SAY_DIALOG) {
      packet.text[2050 - (g_serviceType == ServiceGermany ? 3 : 0)] = 0;
      g_windowMgr.EnsureWindow(WID_SAYDIALOGWND)->SendMsg(nullptr, UM_SETSAYDIALOG,
          reinterpret_cast<std::intptr_t>(packet.text), packet.npc, 0, 0);
    }
    auto* dialog = g_windowMgr.sayDialogWnd;
    if (dialog && !dialog->m_viewer->m_texts.empty()) {
      dialog->Move((g_renderer->viewport.width - dialog->geometry.width) / 2, 32);
      dialog->m_viewer->Layout();
      dialog->m_viewer->m_scrollPos = INT_MAX;  // UpdateScroll stops at the end of the text
      dialog->m_viewer->UpdateScroll();
      char line[80];
      std::snprintf(line, sizeof(line), "NPC dialog: %u bytes displayed", unsigned(dialog->m_viewer->m_texts.back().size()));
      Notice(line);
    }
  }

  void Pet(CGameMode& mode, unsigned step) {
    if (!step) {
      const auto& header = Replay::Instance().header;
      const int x = header.cellX + 2, y = header.cellY;
      const unsigned char pos[] = {static_cast<unsigned char>(x >> 2),
          static_cast<unsigned char>(((x & 3) << 6) | (y >> 4)), static_cast<unsigned char>(((y & 15) << 4) | 3)};
      mode.SpawnStateActor(NPC_PET_TYPE, kPet, 0, 200, 0, 0, 0, JT_PORING,
                           0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, pos, 1, 1, PCSTATE_STAND,
                           1, 0, -1, -1, 0, "Poring", 0);
    }
    // ZC_PET_ACT packs job, action, hunger and sex into successive decimal places. The client
    // picks a localized line from its own PetTalkTable and sends it to the pet and the chat log.
    const int act = step % 2 ? PM_FEEDING : PM_NORMAL;
    const int hunger = step % 2 ? PET_SATISFIED : PET_HUNGER;
    const int data = JT_PORING * 1000 + act * 100 + hunger * 10 + 1;
    const unsigned short id = ID_ZC_PET_ACT;
    unsigned char packet[10];
    std::memcpy(packet, &id, 2);
    std::memcpy(packet + 2, &kPet, 4);
    std::memcpy(packet + 6, &data, 4);
    // The Korean service expects the table's names scrambled. A client folder with a plain one (a translation) is read
    // as the other services do, or the pet would find no line.
    const int service = g_serviceType;
    if (g_session.m_petTalkTable.FindChild("monster_talk_table")) g_serviceType = ServiceAmerica;
    mode.ReceivePetAct(packet);
    g_serviceType = service;
  }

  void Slash(CGameMode& mode) {
    const bool all = !setting[0];
    if (all || Edited("HideBuildInfo")) {
      Notice("/buildinfo");
      mode.ExecuteTalkType(TT_SHOW_BUILD_INFO, nullptr);
    }
    if (all || Edited("Who")) {
      Notice("/who  (sample count, China service)");
      Notice(GetUserCountText(375));
    }
    if (!all && !Edited("UnknownCommands")) return;
    const char command[] = "/meetparty";
    Notice(command);
    std::string parts[3];
    int type;
    g_session.GetTalkType(command, &type, parts);
    if (type == TT_NORMAL) RouteLine(mode, command);
    else if (type == TT_UNKNOWN) mode.ExecuteTalkType(type, parts);
  }

  void ToggleArchive() {
    // Only classify the configured text. Never dispatch user-supplied commands to ExecuteTalkType.
    char command[256];
    const DWORD length = GetEnvironmentVariableA("RO_PREVIEW_CHAT_COMMAND", command, sizeof(command));
    if (!length || length >= sizeof(command)) {
      Notice("GRF command is not active.");
      return;
    }
    ShowInput(command);
    if (std::strcmp(command, g_windowMgr.chatWnd->m_chatEdit->text.c_str()) != 0) {
      Notice("Command exceeds the chat input limit.");
      return;
    }
    Notice(command);
    const std::size_t archives = g_pakRegistry.m_archives.size();
    int type;
    std::string parts[3];
    g_session.GetTalkType(command, &type, parts);
    if (type == TT_UNKNOWN) Notice("Command not recognized.");
    char line[64];
    std::snprintf(line, sizeof(line), "Archives put on top of the game's list: %u", unsigned(g_pakRegistry.m_archives.size() - archives));
    Notice(line);
  }

  // The game keeps detached chats from map to map, and their tabs with them.
  void CloseDetachedChats() {
    while (!g_windowMgr.retainedWindows.empty()) g_windowMgr.ReleaseRetainedWindow(g_windowMgr.retainedWindows.begin()->first);
    g_session.m_subChatWnds.clear();
  }

  void ClearChat() {
    for (auto* tab : g_windowMgr.chatWnd->m_tabs) tab->ResetContents();
  }

  void OpenChat() {
    chatScene = true;
    g_windowMgr.CloseWindow(WID_MINIMAPZOOMWND);
    CloseDetachedChats();
    Replay::Instance().header.options.Set(ReplayRecordOption::Chatting, 1);
    ServiceOptions::Set(TT_NOTALKMSG_ON_OFF, false);
    ServiceOptions::Set(TT_NOTALKMSG2_ON_OFF, false);
    g_session.m_autoSaveChat = 0;
    g_session.m_chatTarget = 0;
    if (g_session.m_noSubChatWnds.empty()) {
      if (g_windowMgr.chatWnd) g_windowMgr.CloseWindow(WID_CHATWND);
      g_session.m_noSubChatWnds[0].name = "Chat";
    }
    for (auto& entry : g_session.m_noSubChatWnds) {
      for (bool& show : entry.second.options) show = true;
    }
    g_windowMgr.SendNotice(UIM_OPENCHATWND, 0, 0, 0, 0, 0);
    auto* chat = g_windowMgr.chatWnd;
    chat->Show(1);
    ClearChat();
    chat->ResizeRows(7);
    chat->Move((g_renderer->viewport.width - chat->geometry.width) / 2,
               g_renderer->viewport.height - chat->geometry.height - 12);
  }
}

namespace preview {
  void ResetChatDemo() {
    step = next = lastElapsed = 0;
    if (GetEnvironmentVariableA("RO_PREVIEW_SETTING", setting, sizeof(setting)) >= sizeof(setting)) setting[0] = 0;
    OpenChat();
  }

  void ShowChat() { OpenChat(); }
  void ChatNotice(const char* line) { Notice(line); }
  void LookalikeWhisper(bool guild) { Lookalike(guild); }

  bool InstallChatDemo(const RoHostApi* host) {
    return ro::Hook(host, &CCommonObject::LoadTokens, &WordList::LoadTokensDetour, loadTokens, "PreviewScene") &&
           ro::Hook(host, &PakRegistry::Add, &Archives::AddDetour, addArchive, "PreviewScene") &&
           ro::HookVirtual<&CGameMode::SendMsg>(host, &Route::SendMsgDetour, sendMsg, "PreviewScene") &&
           InstallCharacterDemo(host);
  }

  bool BeginTyping() {
    auto* chat = g_windowMgr.chatWnd;
    if (!chatScene || !chat || !g_windowMgr.modalWindows.empty()) return false;
    const auto* focus = g_windowMgr.GetHoverWindow();
    if (focus && focus->parent != chat) return false;
    g_session.m_partyMembers.emplace_back();  // party routing, as in Prefixes
    typing = true;
    return true;
  }

  void EndTyping() {
    typing = false;
    g_session.m_partyMembers.pop_back();
  }

  void AnswerChat(int bytes, const void* packet) {
    if (!typing || bytes <= 4 || bytes > 364) return;
    std::uint16_t type;
    std::memcpy(&type, packet, sizeof(type));
    auto* game = g_modeMgr.GetGameMode();
    if (type != ID_CZ_MOVE_ITEM_FROM_BODY_TO_STORE || !game) return;  // this client's public chat packet
    char line[361];
    std::memcpy(line, static_cast<const char*>(packet) + 4, bytes - 4);
    line[bytes - 4] = 0;
    Chat(*game, ID_ZC_NOTIFY_PLAYERCHAT, line);
  }

  void StartChatDemo(const char* plugin) {
    StartCharacterDemo(plugin);
    chatScene = false;
    g_windowMgr.inputSuggestionsEnabled = 0;  // the input line starts closed, whatever the last scene's user did
    CloseDetachedChats();
    sampleArchives = std::strcmp(plugin, "GrfSlashCommand") == 0;
    // The leaving plugin has put the game's words back by now. The new one decides whether the sample is loaded.
    std::erase_if(g_forbiddenWords.words, [](const ForbiddenWord& word) { return word.text == sampleWord; });
    sampleWords = std::strcmp(plugin, "ChatFilters") == 0;
    if (sampleWords) g_forbiddenWords.Load("manner.txt");
  }

  void ChatDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs) {
    if (!mode->scene || !mode->scene->player) return;
    if (elapsedMs < lastElapsed) ResetChatDemo();  // the scene restarted for another setting
    lastElapsed = elapsedMs;
    if (elapsedMs < next) return;
    // The windows are the user's from the first click or key on.
    if (next && UserInControl()) return;
    next = elapsedMs + 4000;
    const auto again = [] { if (step) ClearChat(); };
    if (!std::strcmp(plugin, "ChatColors")) again(), Conversation(*mode);
    else if (!std::strcmp(plugin, "AllianceChatKey")) again(), Prefixes(*mode);
    else if (!std::strcmp(plugin, "ChatFilters")) again(), Filters(*mode);
    else if (!std::strcmp(plugin, "SlashCommands")) again(), Slash(*mode);
    else if (!std::strcmp(plugin, "PetTalkMarker")) {
      Pet(*mode, step);
    } else if (!std::strcmp(plugin, "ChatWindowStyle")) {
      if (!step) Style(*mode);
      else if (!setting[0] || Edited("KeepFocus")) {
        if (step % 2) WorldClick(*mode);
        else ShowInput("Meet you at the gate!");
      }
      next = elapsedMs + 1500;
    } else if (!std::strcmp(plugin, "ChatBoxLimits")) {
      again();
      if (Edited("NpcDialog")) Dialog();
      else BoxLimits();
    } else if (!std::strcmp(plugin, "GrfSlashCommand")) {
      // On, then off. Not in a loop: each use puts one more archive on the game's list.
      ToggleArchive();
      next = step ? UINT_MAX : elapsedMs + 1200;
    } else if (!std::strcmp(plugin, "ChatRepeat")) {
      if (!step) ClearChat();
      const bool refused = CGameMode::ShowRestrictedNotice(static_cast<int>(step));
      if (!refused) Chat(*mode, ID_ZC_NOTIFY_PLAYERCHAT, "Preview : Looking for a healer!");
      if (!refused && step < 129) next = elapsedMs + (step < 5 ? 200 : 0);
      else {
        char summary[72];
        std::snprintf(summary, sizeof(summary), refused ? "%u identical lines accepted." : "%u identical lines accepted, none refused.",
                      step + (refused ? 0u : 1u));
        Notice(summary);
        step = 0;
        return;
      }
    }
    ++step;
  }
}
