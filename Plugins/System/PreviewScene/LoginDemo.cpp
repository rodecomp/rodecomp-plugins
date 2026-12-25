// Login-category previews run the client's own login mode. Every state that would contact a server is answered here
// with neutral local fixtures; the windows, their buttons and the plugins' hooks are the real ones.
#include "LoginDemo.h"
#include "RoPlugin.h"

#include "Client/Mode/CLoginMode.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Session/Session.h"
#include "Contents/Jobs/JobId.h"
#include "Contents/UserData/AccountLinkedUserDataMgr.h"
#include "Contents/UserData/CharacterLinkedUserDataMgr.h"
#include "Network/Connection/Connection.h"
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

#include <cstring>
#include <ctime>
#include <windows.h>

namespace preview {
namespace {
  constexpr const char* kOwner = "PreviewScene";
  constexpr std::intptr_t kOpeningButton = 285;  // LoginFlow's OpeningToServiceSelect button id.
  const RoHostApi* g_host;

  // ---- Isolation: nothing typed or chosen in a preview reaches the player's registry or account files. ----
  decltype(&UILoginWnd::SaveLogin) g_saveLogin;
  decltype(&UILoginWnd::LoadLogin) g_loadLogin;
  decltype(&UINewSelectCharWnd::SaveCurrentSlot) g_saveSlot;
  decltype(&CAccountLinkedUserDataMgr::Save) g_saveAccount;
  decltype(&CCharacterLinkedUserDataMgr::Save) g_saveCharacter;
  decltype(&CLoginMode::OnChangeState) g_changeState;
  bool (CConnection::*g_connect)(const ConnectionEndpoint&);

  struct LoginForm : UILoginWnd {
    void SaveDetour() {}
    // The empty-registry branch of LoadLogin: never show the player's saved account ID.
    void LoadDetour() {
      this->saveId = 0;
      this->idEdit->SetText("");
      this->passwordEdit->SetText("");
    }
  };
  struct SelectWindow : UINewSelectCharWnd {
    void SaveSlotDetour() {}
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

  void Publish(CLoginMode& mode) {
    g_session.characterSlotState = g_session.characterCount = mode.characterCount;
    mode.pendingCursorType = LOGIN_STATE_SELECT_CHARACTER;
  }

  struct LocalLogin : CLoginMode {
    void OnChangeStateDetour(int value) {
      switch (value) {
      case LOGIN_STATE_CONNECT_AGENCY:
      case LOGIN_STATE_CONNECT_ACCOUNT_SERVER: {
        // Account accepted: one neutral server, as the account server's list would supply.
        std::memset(this->serverList, 0, sizeof(this->serverList[0]));
        std::strcpy(this->serverList[0].address.name, "Preview");
        std::strcpy(this->serverList[0].domain, "Preview");
        this->serverList[0].address.userCount = SERVER_LOAD_NICE;
        this->serverCount = 1;
        this->selectedServer = 0;
        this->pendingCursorType = LOGIN_STATE_SELECT_SERVER;
        return;
      }
      case LOGIN_STATE_CONNECT_CHARACTER_SERVER: {
        g_session.m_normalSlotCount = 9;
        g_session.m_premiumSlotCount = 0;
        g_session.m_billingSlotCount = 0;
        g_session.m_producibleSlotCount = g_session.m_validSlotCount = 9;
        g_session.m_passwordWndMode = PASSWORDWND_MODE_OK;
        std::memset(this->characters, 0, sizeof(this->characters));
        Character(this->characters[0], 150001, 0, JT_NOVICE, "Novice", 9);
        Character(this->characters[1], 150002, 1, JT_SWORDMAN, "Swordman", 24);
        Character(this->characters[2], 150003, 2, JT_ACOLYTE, "Acolyte", 31);
        // Already reserved for deletion: deletable a day and a bit from now.
        this->characters[2].deleteDate = _time32(nullptr) + 26 * 3600 + 17 * 60;
        this->characterCount = 3;
        Publish(*this);
        return;
      }
      case LOGIN_STATE_REQUEST_CREATE_CHARACTER: {
        if (this->characterCount < 68) {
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
        }
        Publish(*this);
        return;
      }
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
        // Never leave the login screens: stay on the selection.
        Publish(*this);
        return;
      }
      (this->*g_changeState)(value);
    }
  };

  // ---- Driving the real windows. ----
  UILoginWnd* LoginWindow() { return static_cast<UILoginWnd*>(g_windowMgr.LookupWindow(WID_LOGINWND)); }
  UINewSelectCharWnd* SelectWindow() { return g_windowMgr.newSelectCharWnd; }
  UINewMakeCharWnd* MakeWindow() { return static_cast<UINewMakeCharWnd*>(g_windowMgr.LookupWindow(WID_NEWMAKECHARWND)); }
  UIWindow* Modal() { return g_windowMgr.modalWindows.empty() ? nullptr : g_windowMgr.modalWindows.back(); }

  void Credentials(CLoginMode*) {
    if (auto* w = LoginWindow()) {
      w->idPlaceholder = w->passwordPlaceholder = false;
      w->idEdit->SetText("preview");
      w->passwordEdit->SetText("preview1");
    }
  }
  void LoginButton(CLoginMode*) {
    if (auto* w = LoginWindow()) w->SendMsg(nullptr, UM_COMMAND, ID_LOGIN, 0, 0, 0);
  }
  void LoginCancel(CLoginMode*) {
    if (auto* w = LoginWindow()) w->SendMsg(nullptr, UM_COMMAND, ID_CANCEL, 0, 0, 0);
  }
  void Opening(CLoginMode*) {
    if (auto* w = LoginWindow()) w->SendMsg(nullptr, UM_COMMAND, kOpeningButton, 0, 0, 0);
  }
  void PickServer(CLoginMode* mode) {
    // LoginFlow's AutoSelectSingleServer may already have picked it.
    if (mode->cursorType == LOGIN_STATE_SELECT_SERVER && g_windowMgr.LookupWindow(WID_SELECTSERVERWND))
      mode->SendMsg(LMM_SELECTSVR, 0, 0, 0, 0);
  }
  void Yes(CLoginMode*) {
    if (Modal()) g_windowMgr.modalResponse = ID_YES;
  }
  void SelectCancel(CLoginMode*) {
    if (auto* w = SelectWindow()) w->SendMsg(nullptr, UM_COMMAND, ID_CANCEL, 0, 0, 0);
  }
  void SelectSecond(CLoginMode*) {
    auto* w = SelectWindow();
    if (w && w->m_slotButtons2.size() > 1) w->SendMsg(w->m_slotButtons2[1], UM_COMMAND, ID_SLOT, 0, 0, 0);
  }
  void Delete(CLoginMode*) {
    if (auto* w = SelectWindow()) w->SendMsg(nullptr, UM_COMMAND, ID_DELETE, 0, 0, 0);
  }
  void Email(CLoginMode*) {
    // Confirm's box is replayMessageBoxWnd; the only other modal the deletion flow opens is RunEmailAddress's prompt.
    UIWindow* top = Modal();
    if (top && top != g_windowMgr.replayMessageBoxWnd) {
      auto* prompt = static_cast<UIEmailAddressWnd*>(top);
      prompt->m_edit->SetText("preview@example.com");
      prompt->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
    }
  }
  void Make(CLoginMode* mode) {
    auto* w = SelectWindow();
    if (w && mode->characterCount < w->m_slotsPerPage) w->SendMsg(nullptr, UM_COMMAND, ID_MAKE, mode->characterCount, 0, 0);
  }
  template <int Style>
  void Hair(CLoginMode*) {
    if (auto* w = MakeWindow()) w->SendMsg(w->m_hairStyleButtons[Style], UM_COMMAND, MAKECHAR_BUTTON_HAIR_STYLE, 0, 0, 0);
  }
  template <int Colour>
  void Dye(CLoginMode*) {
    if (auto* w = MakeWindow()) w->SendMsg(w->m_hairColorButtons[Colour], UM_COMMAND, ID_RADIOBTN, 0x1EF, 0, 0);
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
  };
  template <unsigned N>
  constexpr Scenario Of(const Step (&steps)[N]) { return {steps, N}; }

  constexpr Step kLoginFrame[] = {{1200, Credentials}};
  constexpr Step kToSelection[] = {{1200, Credentials}, {2600, LoginButton}, {4600, PickServer}};
  constexpr Step kBackToLogin[] = {{1200, Credentials}, {2600, LoginButton}, {4600, PickServer},
                                   {7000, SelectCancel}, {8600, Yes}};
  constexpr Step kServerList[] = {{1200, Credentials}, {2600, LoginCancel}};
  constexpr Step kOpening[] = {{1200, Credentials}, {2600, Opening}};
  constexpr Step kServiceSelect[] = {{1200, Credentials}, {2600, LoginButton}};
  constexpr Step kCreation[] = {{1200, Credentials}, {2600, LoginButton}, {4600, PickServer}, {6400, Make},
                                {7800, Hair<4>}, {8600, Hair<11>}, {9400, Hair<22>}, {10400, Dye<3>}, {11200, Dye<6>},
                                {12200, Gender}, {13400, Name}, {14600, Create}};
  constexpr Step kDeletion[] = {{1200, Credentials}, {2600, LoginButton}, {4600, PickServer}, {7400, SelectSecond},
                                {8800, Delete}, {10200, Yes}, {11400, Email}};

  bool Is(const char* plugin, const char* name) { return std::strcmp(plugin, name) == 0; }

  Scenario Choose(const char* plugin) {
    char setting[96] = "";
    const DWORD length = GetEnvironmentVariableA("RO_PREVIEW_SETTING", setting, sizeof(setting));
    if (length >= sizeof(setting)) setting[0] = '\0';
    if (Is(plugin, "CharCreation")) return Of(kCreation);
    if (Is(plugin, "CharacterDeletion")) return Of(kDeletion);
    if (Is(plugin, "ClientInfo")) return Of(kServerList);
    if (Is(plugin, "LoginFlow")) {
      if (Is(setting, "OpeningToServiceSelect")) return Of(kOpening);
      if (Is(setting, "MissingLauncherMessage") || Is(setting, "StartScreen")) return Of(kLoginFrame);
      return Of(kToSelection);
    }
    if (Is(plugin, "LoginScreen")) {
      // DirectRegister would open a browser and quit: show the window it changes, never press Sign Up.
      if (Is(setting, "DirectRegister") || Is(setting, "DisconnectToLogin")) return Of(kLoginFrame);
      if (Is(setting, "ReplayButton")) return Of(kServiceSelect);
      return Of(kBackToLogin);
    }
    return Of(kLoginFrame);
  }

  Scenario g_scenario;
  unsigned g_next;
  unsigned g_previous;
  bool g_chosen;
}

bool InstallLoginDemo(const RoHostApi* host) {
  g_host = host;
  // Chained, not replaced: the Interface demo also hooks SaveLogin. These detours end each chain.
  return ro::Hook(host, &UILoginWnd::SaveLogin, &LoginForm::SaveDetour, g_saveLogin, kOwner) &&
         ro::Hook(host, &UILoginWnd::LoadLogin, &LoginForm::LoadDetour, g_loadLogin, kOwner) &&
         ro::Hook(host, &UINewSelectCharWnd::SaveCurrentSlot, &SelectWindow::SaveSlotDetour, g_saveSlot, kOwner) &&
         ro::Hook(host, &CAccountLinkedUserDataMgr::Save, &AccountData::SaveDetour, g_saveAccount, kOwner) &&
         ro::Hook(host, &CCharacterLinkedUserDataMgr::Save, &CharacterData::SaveDetour, g_saveCharacter, kOwner) &&
         ro::HookVirtual<&CLoginMode::OnChangeState>(host, &LocalLogin::OnChangeStateDetour, g_changeState, kOwner) &&
         ro::HookVirtual<&CConnection::Connect>(host, &Offline::ConnectDetour, g_connect, kOwner);
}

void StartLoginDemo() {
  g_chosen = false;
  g_next = g_previous = 0;
}

void LoginDemo(CLoginMode* mode, const char* plugin, unsigned elapsedMs) {
  if (!g_chosen) {
    g_scenario = Choose(plugin);
    g_chosen = true;
  }
  if (elapsedMs < g_previous) g_next = 0;  // the scene restarted
  g_previous = elapsedMs;
  // A step may open a modal box (Confirm, the e-mail prompt) whose loop pumps frames and calls back here, so the
  // index advances before the step runs and the nested calls answer the box.
  if (g_next < g_scenario.count && elapsedMs >= g_scenario.steps[g_next].at) g_scenario.steps[g_next++].run(mode);
}

}  // namespace preview
