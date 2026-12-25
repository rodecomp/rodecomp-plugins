// Login-category previews run the client's own login mode. Every state that would contact a server is answered here
// with neutral local fixtures; the windows, their buttons and the plugins' hooks are the real ones. Each scenario opens
// the screen its setting changes at once, plays the few clicks that show it, and starts over until the user takes over.
//
// The user can click everything in every login scene (the Interface plugins' ones too), so the ways out are closed for
// the whole worker:
// - quitting: CModeMgr::Quit and MM_QUIT (CLoginMode::SendMsg) return to the login window and say what the game does;
// - web pages: ShellExecuteA opens nothing and says so;
// - replays: LMM_START_REPLAY and the two states that open one return to the replay list;
// - servers: CConnection::Connect refuses, as do ws2_32's connect, sendto and gethostbyname for everything else in the
//   process, and CheckConnectionTimeout never reports a server that did not answer;
// - the player's settings: the save functions, and the registry values the exe writes itself (chosen server and slot).
#include "LoginDemo.h"
#include "CameraDemo.h"
#include "RoPlugin.h"

#include "Client/Application/ErrorDialog.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/CLoginMode.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Replay/Replay.h"
#include "Client/Session/Session.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Contents/Configuration/ServiceEnums.h"
#include "Contents/Jobs/JobId.h"
#include "Contents/Tables/MessageTable.h"
#include "Contents/UserData/AccountLinkedUserDataMgr.h"
#include "Contents/UserData/CharacterLinkedUserDataMgr.h"
#include "Network/Connection/Connection.h"
#include "Network/Packets/NoticeEnums.h"
#include "Resource/MSGSTRINGID.h"
#include "Resource/ResourceMgr.h"
#include "UI/Dialogs/UIMessageBox.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Login/UIEmailAddressWnd.h"
#include "UI/Login/UILoginWnd.h"
#include "UI/Login/UINewMakeCharWnd.h"
#include "UI/Login/UINewSelectCharWnd.h"
#include "UI/Login/UIPasswordWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <intrin.h>
#include <string>
#include <windows.h>

namespace preview {
namespace {
  constexpr const char* kOwner = "PreviewScene";
  constexpr std::intptr_t kOpeningButton = 285;  // LoginFlow's OpeningToServiceSelect button id.
  constexpr int kFreeSlot = 3;                   // the first one after the fixture's characters
  const RoHostApi* g_host;
  char g_setting[96];

  bool Is(const char* plugin, const char* name) { return std::strcmp(plugin, name) == 0; }
  bool Edited(const char* key) { return Is(g_setting, key); }

  // ---- What the scenes change in the session, put back before the next one. ----
  struct Saved {
    bool kept;
    int service, passwordMode, slotState, characters, normal, premium, billing, producible, valid;
    bool doram, loginFlag;
    CharacterInfo character;
  } g_saved;

  void Keep() {
    if (g_saved.kept) return;
    g_saved = {true, g_serviceType, g_session.m_passwordWndMode, g_session.characterSlotState, g_session.characterCount,
               g_session.m_normalSlotCount, g_session.m_premiumSlotCount, g_session.m_billingSlotCount,
               g_session.m_producibleSlotCount, g_session.m_validSlotCount, g_session.m_makeableDoram,
               g_session.m_loginModeFlag, g_charInfo};
  }
  void PutBack() {
    if (!g_saved.kept) return;
    g_serviceType = g_saved.service;
    g_session.m_passwordWndMode = g_saved.passwordMode;
    g_session.characterSlotState = g_saved.slotState;
    g_session.characterCount = g_saved.characters;
    g_session.m_normalSlotCount = g_saved.normal;
    g_session.m_premiumSlotCount = g_saved.premium;
    g_session.m_billingSlotCount = g_saved.billing;
    g_session.m_producibleSlotCount = g_saved.producible;
    g_session.m_validSlotCount = g_saved.valid;
    g_session.m_makeableDoram = g_saved.doram;
    g_session.m_loginModeFlag = g_saved.loginFlag;
    g_charInfo = g_saved.character;
    g_saved.kept = false;
  }

  // ---- Isolation. ----
  decltype(&UILoginWnd::SaveLogin) g_saveLogin;
  decltype(&UILoginWnd::LoadLogin) g_loadLogin;
  decltype(&UINewSelectCharWnd::SaveCurrentSlot) g_saveSlot;
  decltype(&CAccountLinkedUserDataMgr::Save) g_saveAccount;
  decltype(&CCharacterLinkedUserDataMgr::Save) g_saveCharacter;
  decltype(&CLoginMode::OnChangeState) g_changeState;
  decltype(&CLoginMode::SendMsg) g_loginEvent;
  decltype(&CLoginMode::CheckConnectionTimeout) g_timeout;
  decltype(&CModeMgr::Quit) g_quit;
  decltype(&UINewSelectCharWnd::SendMsg) g_selectEvent;
  decltype(&UINewMakeCharWnd::UpdatePreviewResources) g_updateLook;
  bool (ResourceMgr::*g_exists)(const char*);
  bool (CConnection::*g_connect)(const ConnectionEndpoint&);
  decltype(&CGameMode::SendMsg) g_worldEvent;
  decltype(&::MessageBoxA) g_messageBox;
  decltype(&::ShellExecuteA) g_shellExecute;
  decltype(&::RegSetValueExA) g_setValue;
  decltype(&::connect) g_socketConnect;
  decltype(&::sendto) g_socketSend;
  decltype(&::gethostbyname) g_resolveHost;

  // Shown over the next login window: a state change closes every open window first.
  char g_notice[400];

  void Message(const char* text) { g_windowMgr.AddMessageBox(text, 0, true, 0, 0, "Preview", 340, 130, nullptr, false); }

  // Where the game would close. The host ends a preview through g_modalImmediate, never through here.
  void StayOpen(const char* why) {
    g_host->Log("%s: login preview stays open: %s", kOwner, why);
    if (!g_notice[0]) std::strcpy(g_notice, "The game closes here.\nThe preview goes on from the login window.");
    if (auto* login = g_modeMgr.GetLoginMode()) login->pendingCursorType = LOGIN_STATE_LOGIN;
  }

  // ---- DisconnectToLogin: the map server's notice, received by a world that never opened. ----
  CGameMode* g_world;
  struct NoWorld : CGameMode {
    int SendMsgDetour(int event, int a, int b, int c, int d) {
      if (this != g_world) return (this->*g_worldEvent)(event, a, b, c, d);
      if (event == MM_QUIT) StayOpen("disconnected");
      else if (event == MM_QUIT_TO_IDENTRY) {
        if (auto* login = g_modeMgr.GetLoginMode()) login->pendingCursorType = LOGIN_STATE_LOGIN;
      }
      return 0;
    }
  };

  // ---- MissingLauncherMessage: the text WinMain's error dialog would get. ----
  bool g_readDialog;
  std::string g_dialogText;
  int WINAPI ReadDialog(HWND window, LPCSTR text, LPCSTR caption, UINT type) {
    if (!g_readDialog) return g_messageBox(window, text, caption, type);
    g_dialogText = text ? text : "";
    return IDOK;
  }

  struct Manager : CModeMgr {
    void QuitDetour() { StayOpen("quit"); }
  };

  HINSTANCE WINAPI OpenPage(HWND, LPCSTR, LPCSTR, LPCSTR, LPCSTR, INT) {
    // The address may be the player's own server's: it stays off the screen and out of the log.
    g_host->Log("%s: login preview opened no web page", kOwner);
    std::strcpy(g_notice, "The game opens the server's web page in your\nbrowser here, and closes.");
    return reinterpret_cast<HINSTANCE>(33);  // above 32: opened
  }

  LSTATUS WINAPI SetRegistryValue(HKEY key, LPCSTR name, DWORD reserved, DWORD type, const BYTE* data, DWORD size) {
    HMODULE caller = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       static_cast<const char*>(_ReturnAddress()), &caller);
    if (caller == GetModuleHandleA(nullptr)) return ERROR_SUCCESS;
    return g_setValue(key, name, reserved, type, data, size);
  }

  int WSAAPI RefuseConnect(SOCKET, const sockaddr*, int) {
    SetLastError(WSAENETUNREACH);  // what WSAGetLastError reads
    return SOCKET_ERROR;
  }
  int WSAAPI RefuseSend(SOCKET, const char*, int, int, const sockaddr*, int) {
    SetLastError(WSAENETUNREACH);
    return SOCKET_ERROR;
  }
  hostent* WSAAPI RefuseLookup(const char*) {
    SetLastError(WSAHOST_NOT_FOUND);
    return nullptr;
  }

  struct LoginForm : UILoginWnd {
    void SaveDetour() {}
    // The empty-registry branch of LoadLogin: never show the player's saved account ID.
    void LoadDetour() {
      this->saveId = 0;
      this->idEdit->SetText("");
      this->passwordEdit->SetText("");
    }
  };
  struct AccountData : CAccountLinkedUserDataMgr {
    void SaveDetour() {}
  };
  struct CharacterData : CCharacterLinkedUserDataMgr {
    void SaveDetour() {}
  };
  struct Offline : CConnection {
    bool ConnectDetour(const ConnectionEndpoint&) {
      g_host->Log("%s: login preview refused a connection", kOwner);
      return false;
    }
  };

  // ---- Local answers for the server states. ----
  void Character(CharacterInfo& c, std::uint32_t gid, int slot, short job, const char* name, short level) {
    c = {};
    c.gid = gid;
    c.job = job;
    c.level = level;
    c.jobLevel = level > 10 ? 10 : level;
    c.hp = c.maxHp = 40 + level * 12;
    c.sp = c.maxSp = 11 + level * 3;
    c.speed = 150;
    c.head = static_cast<short>(1 + slot * 3);
    c.headPalette = static_cast<short>(slot);
    c.slot = static_cast<unsigned char>(slot);
    c.sex = 1;
    for (auto& stat : c.stats) stat = 5;
    std::strncpy(c.name, name, sizeof(c.name) - 1);
    std::strncpy(c.mapName, "prontera.rsw", sizeof(c.mapName) - 1);
  }

  // The account's character list, as the character server would send it.
  void Roster(CLoginMode& mode) {
    Keep();
    g_session.m_normalSlotCount = 9;
    g_session.m_premiumSlotCount = 0;
    g_session.m_billingSlotCount = 0;
    g_session.m_producibleSlotCount = g_session.m_validSlotCount = 9;
    g_session.m_passwordWndMode = PASSWORDWND_MODE_OK;
    std::memset(mode.characters, 0, sizeof(mode.characters));
    Character(mode.characters[0], 150001, 0, JT_NOVICE, "Novice", 9);
    Character(mode.characters[1], 150002, 1, JT_SWORDMAN, "Swordman", 24);
    Character(mode.characters[2], 150003, 2, JT_ACOLYTE, "Acolyte", 31);
    // Already reserved for deletion: deletable a day and a bit from now.
    mode.characters[2].deleteDate = _time32(nullptr) + 26 * 3600 + 17 * 60;
    mode.characterCount = kFreeSlot;
    g_session.characterSlotState = g_session.characterCount = mode.characterCount;
  }

  void Publish(CLoginMode& mode) {
    g_session.characterSlotState = g_session.characterCount = mode.characterCount;
    mode.pendingCursorType = LOGIN_STATE_SELECT_CHARACTER;
  }

  // One neutral server, as the account server's list would supply.
  void Server(CLoginMode& mode) {
    std::memset(mode.serverList, 0, sizeof(mode.serverList[0]));
    std::strcpy(mode.serverList[0].address.name, "Preview");
    std::strcpy(mode.serverList[0].domain, "Preview");
    mode.serverList[0].address.userCount = SERVER_LOAD_NICE;
    mode.serverCount = 1;
    mode.selectedServer = 0;
    mode.pendingCursorType = LOGIN_STATE_SELECT_SERVER;
  }

  // A job the client can draw; the lists indexed by it have no entry below 0.
  bool Drawable(int job, int sex) {
    return job >= 0 && job < JT_2004_JOB_LAST && !g_session.IsListedId(job, sex) &&
           ResourceMgr::Instance().Exists(g_session.GetBodySprName(job, sex, job, 0).c_str());
  }

  struct LocalLogin : CLoginMode {
    void TimeoutDetour(int) {}

    int SendMsgDetour(int event, int a, int b, int c, int d) {
      if (event == MM_QUIT && !g_modalImmediate) {
        StayOpen("MM_QUIT");
        return 0;
      }
      if (event == LMM_START_REPLAY) {
        this->BackToReplays();
        return 0;
      }
      return (this->*g_loginEvent)(event, a, b, c, d);
    }

    void BackToReplays() {
      g_host->Log("%s: login preview plays no replay", kOwner);
      Replay::Instance().CloseFile();
      this->pendingCursorType = LOGIN_STATE_SELECT_REPLAY;
    }

    void OnChangeStateDetour(int value) {
      switch (value) {
      case LOGIN_STATE_CONNECT_AGENCY:
      case LOGIN_STATE_CONNECT_ACCOUNT_SERVER:
        Server(*this);
        return;
      case LOGIN_STATE_CONNECT_CHARACTER_SERVER:
        Roster(*this);
        Publish(*this);
        return;
      case LOGIN_STATE_REQUEST_CREATE_CHARACTER:
        Keep();
        if (this->characterCount < 68 && Drawable(g_charInfo.job, g_charInfo.sex)) {
          CharacterInfo& c = this->characters[this->characterCount];
          c = g_charInfo;
          c.gid = 150001 + this->characterCount;
          c.level = c.jobLevel = 1;
          c.hp = c.maxHp = 40;
          c.sp = c.maxSp = 11;
          c.speed = 150;
          c.deleteDate = 0;
          std::strncpy(c.mapName, "prontera.rsw", sizeof(c.mapName) - 1);
          ++this->characterCount;
        } else {
          // What a server answers to a job it does not know, and the client's message for it.
          g_windowMgr.Confirm(LookupMessage(MSI_CHARACTER_CREATION_DENIED), 1, true, false, 0, "Message", 280, 120, 0);
        }
        Publish(*this);
        return;
      case LOGIN_STATE_REQUEST_DELETE_CHARACTER:
        for (int i = 0; i < this->characterCount; ++i) {
          if (this->characters[i].slot != g_charInfo.slot) continue;
          std::memmove(&this->characters[i], &this->characters[i + 1], (this->characterCount - i - 1) * sizeof(CharacterInfo));
          std::memset(&this->characters[--this->characterCount], 0, sizeof(CharacterInfo));
          break;
        }
        Publish(*this);
        return;
      case LOGIN_STATE_REQUEST_SELECT_CHARACTER:
      case LOGIN_STATE_CONNECT_ZONE_SERVER:
      case LOGIN_STATE_REQUEST_SELECT_MAP:
        // Never leave the login screens: stay on the selection.
        Publish(*this);
        return;
      case LOGIN_STATE_OPEN_REPLAY:
      case LOGIN_STATE_PLAY_REPLAY:
        this->BackToReplays();
        return;
      }
      // The original deletes every open window but keeps this pointer, which the next click or Escape would use. The game
      // never leaves a login screen with the rename window open; InputLimits' scene does.
      g_windowMgr.changeNameWnd = nullptr;
      (this->*g_changeState)(value);
      if (value == LOGIN_STATE_LOGIN && g_notice[0]) {
        Message(g_notice);
        g_notice[0] = '\0';
      }
    }
  };

  struct SelectWindowHook : UINewSelectCharWnd {
    void SaveSlotDetour() {}

    // Reserving a deletion and taking it back: the server's answer to the packet the original sends.
    int SendMsgDetour(UIWindow* sender, int message, std::intptr_t a, std::intptr_t b, std::intptr_t c, std::intptr_t d) {
      auto* login = g_modeMgr.GetLoginMode();
      if (message != UM_COMMAND || (a != SELECTCHAR_BUTTON_DELETE && a != SELECTCHAR_BUTTON_CANCEL_DELETE) || !login)
        return (this->*g_selectEvent)(sender, message, a, b, c, d);
      for (int i = 0; i < login->characterCount; ++i) {
        if (login->characters[i].slot == g_charInfo.slot)
          login->characters[i].deleteDate = a == SELECTCHAR_BUTTON_DELETE ? _time32(nullptr) + 24 * 3600 : 0;
      }
      this->UpdateCharacterInfo();
      this->Invalidate();
      return 0;
    }
  };

  // ---- Missing hair palettes: the game reports the file and then crashes drawing the character. ----
  // HairColourGuard only acts when a palette is missing and the stock data has all of them, so its scene leaves out one
  // colour of every style.
  bool g_missingColour;
  constexpr int kMissingColour = 3;

  struct Files : ResourceMgr {
    bool ExistsDetour(const char* name) {
      if (g_missingColour && name) {
        char end[16];
        const int length = std::snprintf(end, sizeof(end), "_%d.pal", kMissingColour);
        const std::size_t size = std::strlen(name);
        if (size > static_cast<std::size_t>(length) && !std::strcmp(name + size - length, end)) return false;
      }
      return (this->*g_exists)(name);
    }
  };

  // Over the creation window's lower edge, clear of the character. Tracked, so that only one is open at a time.
  void Note(const UIWindow& window, const char* text) {
    if (!g_windowMgr.messageBoxes.empty()) return;
    g_windowMgr.AddMessageBox(text, 0, true, 0, 0, "Preview", 400, 120, nullptr, true);
    auto* box = g_windowMgr.messageBoxes.back();
    box->Move(box->geometry.x - 60, window.geometry.y + window.geometry.height - 130);
  }

  struct MakeWindowHook : UINewMakeCharWnd {
    void UpdateLookDetour() {
      (this->*g_updateLook)();
      if (this->m_view.headPalette <= 0 || ResourceMgr::Instance().Exists(this->m_view.headPaletteName.c_str())) return;
      this->m_view.headPalette = 0;
      char text[200];
      std::snprintf(text, sizeof(text), "Hair colour %d has no palette file for this style.\nThe game shows an error and crashes here.",
                    this->m_character.headPalette + 1);
      Note(*this, text);
    }
  };

  // ---- Driving the real windows. ----
  UILoginWnd* LoginWindow() { return static_cast<UILoginWnd*>(g_windowMgr.LookupWindow(WID_LOGINWND)); }
  UINewSelectCharWnd* SelectWindow() { return g_windowMgr.newSelectCharWnd; }
  UINewMakeCharWnd* MakeWindow() { return static_cast<UINewMakeCharWnd*>(g_windowMgr.LookupWindow(WID_NEWMAKECHARWND)); }
  UIWindow* Modal() { return g_windowMgr.modalWindows.empty() ? nullptr : g_windowMgr.modalWindows.back(); }

  // The screens a scenario opens with.
  void ToLogin(CLoginMode* mode) { mode->pendingCursorType = LOGIN_STATE_LOGIN; }
  void ToServers(CLoginMode* mode) { Server(*mode); }
  void ToSelection(CLoginMode* mode) {
    Roster(*mode);
    Publish(*mode);
  }
  void ToSelectionFromLauncher(CLoginMode* mode) {
    ToSelection(mode);
    // The login window sets this flag, and Cancel then goes back to it anyway. A game started by a launcher that logged
    // in never showed that window: this is the case the setting is for.
    g_session.m_loginModeFlag = false;
  }
  void ToCreation(CLoginMode* mode) {
    Roster(*mode);
    g_session.m_makeableDoram = true;
    std::memset(&g_charInfo, 0, sizeof(g_charInfo));
    g_charInfo.slot = kFreeSlot;
    mode->pendingCursorType = LOGIN_STATE_CREATE_CHARACTER;
  }

  void Credentials(CLoginMode*) {
    if (auto* w = LoginWindow()) {
      w->idPlaceholder = w->passwordPlaceholder = false;
      w->idEdit->SetText("preview");
      w->passwordEdit->SetText("preview1");
    }
  }
  template <int Button>
  void Login(CLoginMode*) {
    if (auto* w = LoginWindow()) w->SendMsg(nullptr, UM_COMMAND, Button, 0, 0, 0);
  }
  template <int Answer>
  void Reply(CLoginMode*) {
    if (Modal()) g_windowMgr.modalResponse = Answer;
  }
  void SelectCancel(CLoginMode*) {
    if (auto* w = SelectWindow()) w->SendMsg(nullptr, UM_COMMAND, ID_CANCEL, 0, 0, 0);
  }
  // A slot with a character only: clicking a free one opens the creation window.
  template <int Slot>
  void Select(CLoginMode* mode) {
    auto* w = SelectWindow();
    if (w && Slot < mode->characterCount) w->SendMsg(w->m_slotButtons2[Slot], UM_COMMAND, ID_SLOT, 0, 0, 0);
  }
  void Delete(CLoginMode*) {
    if (auto* w = SelectWindow()) w->SendMsg(nullptr, UM_COMMAND, ID_DELETE, 0, 0, 0);
  }
  UIEmailAddressWnd* Prompt() { return dynamic_cast<UIEmailAddressWnd*>(Modal()); }
  void TypeAnswer(CLoginMode*) {
    if (auto* prompt = Prompt()) prompt->m_edit->SetText(g_host->SettingBool("CharacterDeletion", "UseEmail") ? "preview@example.com" : "900101");
  }
  void SendAnswer(CLoginMode*) {
    if (auto* prompt = Prompt()) prompt->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
  }
  template <int Style>
  void Hair(CLoginMode*) {
    if (auto* w = MakeWindow()) w->SendMsg(w->m_hairStyleButtons[Style], UM_COMMAND, MAKECHAR_BUTTON_HAIR_STYLE, 0, 0, 0);
  }
  template <int Colour>
  void Dye(CLoginMode*) {
    if (auto* w = MakeWindow()) w->SendMsg(w->m_hairColorButtons[Colour], UM_COMMAND, ID_RADIOBTN, 0x1EF, 0, 0);
  }
  // Archives list some styles whose sprite cannot be opened at the login screen (43 to 45 in the stock data).
  template <int Style, int Cell>
  void UnreadableHair(CLoginMode* mode) {
    auto* w = MakeWindow();
    if (!w || g_host->SettingInt("CharCreation", "HairStyles") < Style) return;
    const short before = w->m_character.head;
    Hair<Cell>(mode);
    if (w->m_character.head != before) return;  // these archives have it
    char text[200];
    std::snprintf(text, sizeof(text), "Hair style %d has no sprite the game can read.\nThe plugin refuses it and keeps style %d;\nthe game would crash here.",
                  Style, before);
    Note(*w, text);
  }
  // CharCreation's tenth swatch, which turns the page of colours.
  void MoreColours(CLoginMode*) {
    auto* w = MakeWindow();
    if (!w) return;
    for (UIWindow* child : w->m_children) {
      if (child->geometry.x != 727 || child->geometry.y != 330) continue;
      w->SendMsg(child, UM_COMMAND, ID_RADIOBTN, 0x1EF, 0, 0);
      return;
    }
    if (g_host->SettingInt("CharCreation", "HairColours") > 9)
      Note(*w, "The game's files have only 9 colour swatches, so\nonly 9 are offered. A server's files can add more.");
  }
  // WinMain runs this before it sets the service's own message: the game's text is still empty then.
  void MissingLauncher(CLoginMode*) {
    const char* const saved = g_runPatcherMessage;
    g_runPatcherMessage = "";
    g_readDialog = true;
    ShowErrorDialog(g_runPatcherMessage, 0);
    g_readDialog = false;
    g_runPatcherMessage = saved;
    const std::string text = "^808080Started without the launcher, the game shows this and closes:^000000\n\n" +
                             (g_dialogText.empty() ? std::string("^808080(an empty message)") : g_dialogText);
    g_windowMgr.AddMessageBox(text.c_str(), 0, true, 0, 0, "Error", 400, 150, nullptr, false);
  }
  void HideLogin(CLoginMode*) {
    auto* w = LoginWindow();
    if (!w) return;
    w->Show(0);
    if (w->backgroundWindow) w->backgroundWindow->Show(0);  // a window of its own
  }
  void Disconnect(CLoginMode*) {
    // Never initialised or run, so it has nothing to end; kept for the worker's life.
    if (!g_world) g_world = new CGameMode();
    constexpr unsigned char packet[] = {0x81, 0x00, BAN_SERVER_SHUTDOWN};
    g_world->ReceiveNotifyBan(packet);
  }
  void SecondRace(CLoginMode*) {
    if (auto* w = MakeWindow()) w->SendMsg(w->m_raceViews[CREATION_RACE_DORAM], UM_COMMAND, ID_SLOT, 0, 0, 0);
  }
  void Gender(CLoginMode*) {
    if (auto* w = MakeWindow()) w->SendMsg(w->m_genderButtons[w->m_character.sex ? 0 : 1], UM_COMMAND, MAKECHAR_BUTTON_GENDER, 0, 0, 0);
  }
  void Name(CLoginMode*) {
    if (auto* w = MakeWindow()) w->m_nameEdit->SetText("Newcomer");
  }
  void Create(CLoginMode*) {
    if (auto* w = MakeWindow()) w->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
  }

  struct Step {
    unsigned at;
    void (*run)(CLoginMode*);
  };
  struct Scenario {
    const Step* steps;
    unsigned count;
    unsigned period;  // ms until it starts over; 0: the screen stays as the last step left it
  };
  template <unsigned N>
  constexpr Scenario Of(const Step (&steps)[N], unsigned period) { return {steps, N, period}; }

  constexpr Step kLoginForm[] = {{0, ToLogin}, {150, Credentials}};
  constexpr Step kServers[] = {{0, ToServers}};
  constexpr Step kLauncher[] = {{0, ToLogin}, {150, HideLogin}, {200, MissingLauncher}};
  constexpr Step kDisconnect[] = {{0, ToLogin}, {150, HideLogin}, {200, Disconnect}, {1800, Reply<ID_OK>}};
  constexpr Step kLoggingIn[] = {{0, ToLogin}, {150, Credentials}, {700, Login<ID_LOGIN>}};
  constexpr Step kCancel[] = {{0, ToLogin}, {150, Credentials}, {700, Login<ID_CANCEL>}};
  constexpr Step kCancelButton[] = {{0, ToLogin}, {150, Credentials}, {3500, Login<ID_CANCEL>}};
  constexpr Step kOpening[] = {{0, ToLogin}, {150, Credentials}, {700, Login<kOpeningButton>}};
  constexpr Step kSignUp[] = {{0, ToLogin}, {150, Credentials}, {700, Login<ID_MAKEACCOUNT>}, {4500, Reply<ID_NO>}};
  constexpr Step kLeaveSelection[] = {{0, ToSelectionFromLauncher}, {200, Select<0>}, {500, SelectCancel}, {3600, Reply<ID_YES>}};

  constexpr Step kDeletion[] = {{0, ToSelection}, {200, Select<1>}, {400, Delete}, {800, Reply<ID_YES>}, {2000, TypeAnswer},
                                {4500, SendAnswer}};
  constexpr Step kReserved[] = {{0, ToSelection}, {200, Select<2>}};

  constexpr Step kCreation[] = {{0, ToCreation}, {150, Name}};
  constexpr Step kCreationTour[] = {{0, ToCreation}, {150, Name}, {1200, Hair<4>}, {2000, Hair<11>}, {2800, Hair<22>},
                                    {3600, Dye<3>}, {4400, Dye<6>}, {5200, Gender}, {6000, SecondRace}};
  constexpr Step kMoreStyles[] = {{0, ToCreation}, {150, Name}, {500, Hair<23>}, {800, Hair<1>}, {2000, Hair<7>},
                                  {2800, UnreadableHair<44, 20>}};
  // The first colour before MoreColours: the window stops repainting the character once a note has the focus.
  constexpr Step kMoreColours[] = {{0, ToCreation}, {150, Name}, {600, Dye<2>}, {1600, MoreColours}, {2400, Dye<2>}};
  constexpr Step kGuard[] = {{0, ToCreation}, {150, Name}, {300, Dye<6>}, {900, Dye<kMissingColour>}};
  constexpr Step kSecondRace[] = {{0, ToCreation}, {150, Name}, {400, SecondRace}};
  constexpr Step kSecondStyles[] = {{0, ToCreation}, {150, Name}, {300, SecondRace}, {500, Hair<0>}, {700, Hair<3>},
                                    {2000, Hair<7>}};
  constexpr Step kCreate[] = {{0, ToCreation}, {150, Name}, {500, Create}, {900, Select<kFreeSlot>}, {4500, Reply<ID_OK>}};

  Scenario Choose(const char* plugin) {
    if (Is(plugin, "CharCreation")) {
      if (Edited("CenterWindow") || Edited("HideBackdrop") || Edited("NameHeight")) return Of(kCreation, 0);
      if (Edited("HairStyles")) return Of(kMoreStyles, 6000);
      if (Edited("HairColours")) return Of(kMoreColours, 6000);
      if (Edited("HairColourGuard")) return Of(kGuard, 6000);
      if (Edited("JobId")) return Of(kCreate, 6500);
      if (Edited("SecondJob")) return Of(kSecondRace, 0);
      if (Edited("SecondHairLimit")) return Of(kSecondStyles, 5000);
      return Of(kCreationTour, 8000);
    }
    if (Is(plugin, "CharacterDeletion")) return Edited("Countdown") ? Of(kReserved, 0) : Of(kDeletion, 7000);
    if (Is(plugin, "ClientInfo")) {
      // The list opens by itself, once per start of the game: any jump to another screen would pass it by.
      if (Edited("ServerListFirst")) return {};
      if (Edited("LoginCancelButton") && !g_host->SettingBool("ClientInfo", "LoginCancelButton")) return Of(kLoginForm, 0);
      return Edited("LoginCancelButton") ? Of(kCancelButton, 6500) : Of(kCancel, 5000);
    }
    if (Is(plugin, "LoginFlow")) {
      if (Edited("StartScreen")) return {};
      if (Edited("MissingLauncherMessage")) return Of(kLauncher, 0);
      return Edited("AutoSelectSingleServer") ? Of(kLoggingIn, 5000) : Of(kOpening, 5000);
    }
    if (Is(plugin, "LoginScreen")) {
      if (Edited("DirectRegister")) return Of(kSignUp, 6000);
      if (Edited("ReplayButton")) return Of(kServers, 0);
      if (Edited("DisconnectToLogin")) return Of(kDisconnect, 5500);
      return Of(kLeaveSelection, 6500);
    }
    return Of(kLoginForm, 0);
  }

  // The service type the setting is about, when the player's own already behaves that way.
  void ChooseService(const char* plugin) {
    const int type = g_serviceType;
    int wanted = type;
    if (Is(plugin, "LoginBackground")) {
      // Draws the official services' overlay on the others.
      if (type != ServiceJapan && type != ServiceIndonesia && type != ServiceAustralia && type != ServiceChile && type != ServiceUae)
        wanted = ServiceFrance;
    } else if (Is(plugin, "CharacterDeletion")) {
      if (type == ServiceAmerica || type == ServiceGermany || type == ServiceBrazil) wanted = ServiceKorea;
    } else if (Is(plugin, "LoginScreen") && Edited("DirectRegister")) {
      wanted = ServiceKorea;
    }
    if (wanted == type) return;
    Keep();
    g_serviceType = wanted;
  }

  Scenario g_scenario;
  unsigned g_next;
  unsigned g_previous;
  unsigned g_begin;
  bool g_chosen;
}

// Installed in login workers only (RoPlugin_Init), for every plugin they show.
bool InstallLoginDemo(const RoHostApi* host) {
  g_host = host;
  // Chained, not replaced: the Interface demo also hooks SaveLogin and SendMsg. These detours end each chain.
  return ro::Hook(host, &UILoginWnd::SaveLogin, &LoginForm::SaveDetour, g_saveLogin, kOwner) &&
         ro::Hook(host, &UILoginWnd::LoadLogin, &LoginForm::LoadDetour, g_loadLogin, kOwner) &&
         ro::Hook(host, &UINewSelectCharWnd::SaveCurrentSlot, &SelectWindowHook::SaveSlotDetour, g_saveSlot, kOwner) &&
         ro::Hook(host, &CAccountLinkedUserDataMgr::Save, &AccountData::SaveDetour, g_saveAccount, kOwner) &&
         ro::Hook(host, &CCharacterLinkedUserDataMgr::Save, &CharacterData::SaveDetour, g_saveCharacter, kOwner) &&
         ro::HookVirtual<&CLoginMode::OnChangeState>(host, &LocalLogin::OnChangeStateDetour, g_changeState, kOwner) &&
         ro::HookVirtual<&CLoginMode::SendMsg>(host, &LocalLogin::SendMsgDetour, g_loginEvent, kOwner) &&
         ro::Hook(host, &CLoginMode::CheckConnectionTimeout, &LocalLogin::TimeoutDetour, g_timeout, kOwner) &&
         ro::Hook(host, &CModeMgr::Quit, &Manager::QuitDetour, g_quit, kOwner) &&
         ro::HookVirtual<&UINewSelectCharWnd::SendMsg>(host, &SelectWindowHook::SendMsgDetour, g_selectEvent, kOwner) &&
         ro::Hook(host, &UINewMakeCharWnd::UpdatePreviewResources, &MakeWindowHook::UpdateLookDetour, g_updateLook, kOwner) &&
         ro::Hook(host, static_cast<bool (ResourceMgr::*)(const char*)>(&ResourceMgr::Exists), &Files::ExistsDetour, g_exists, kOwner) &&
         ro::HookVirtual<&CConnection::Connect>(host, &Offline::ConnectDetour, g_connect, kOwner) &&
         ro::HookVirtual<&CGameMode::SendMsg>(host, &NoWorld::SendMsgDetour, g_worldEvent, kOwner) &&
         ro::HookSystem(host, "user32.dll", "MessageBoxA", &ReadDialog, g_messageBox, kOwner) &&
         ro::HookSystem(host, "shell32.dll", "ShellExecuteA", &OpenPage, g_shellExecute, kOwner) &&
         ro::HookSystem(host, "advapi32.dll", "RegSetValueExA", &SetRegistryValue, g_setValue, kOwner) &&
         ro::HookSystem(host, "ws2_32.dll", "connect", &RefuseConnect, g_socketConnect, kOwner) &&
         ro::HookSystem(host, "ws2_32.dll", "sendto", &RefuseSend, g_socketSend, kOwner) &&
         ro::HookSystem(host, "ws2_32.dll", "gethostbyname", &RefuseLookup, g_resolveHost, kOwner);
}

void StartLoginDemo() {
  PutBack();
  g_chosen = g_missingColour = false;
  g_next = g_previous = g_begin = 0;
  g_notice[0] = '\0';
}

void LoginDemo(CLoginMode* mode, const char* plugin, unsigned elapsedMs) {
  if (!g_chosen) {
    if (GetEnvironmentVariableA("RO_PREVIEW_SETTING", g_setting, sizeof(g_setting)) - 1 >= sizeof(g_setting) - 1) g_setting[0] = '\0';
    ChooseService(plugin);
    g_missingColour = Is(plugin, "CharCreation") && Edited("HairColourGuard");
    g_scenario = Choose(plugin);
    g_chosen = true;
  }
  if (elapsedMs < g_previous) g_next = g_begin = 0;  // the scene restarted
  g_previous = elapsedMs;
  if (UserInControl()) return;  // the screens are the user's from now on
  if (g_next < g_scenario.count) {
    // A step may open a modal box (Confirm, the e-mail prompt) whose loop pumps frames and calls back here, so the
    // index advances before the step runs and the nested calls answer the box.
    if (elapsedMs - g_begin >= g_scenario.steps[g_next].at) g_scenario.steps[g_next++].run(mode);
  } else if (g_scenario.period && elapsedMs - g_begin >= g_scenario.period) {
    if (Modal()) {
      g_windowMgr.modalResponse = ID_CANCEL;
      return;
    }
    g_next = 0;
    g_begin = elapsedMs;
  }
}

}  // namespace preview
