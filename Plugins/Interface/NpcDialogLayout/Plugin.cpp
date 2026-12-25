// NPC dialog (WID_SAYDIALOGWND, g_windowMgr.sayDialogWnd) and choice menu (WID_CHOOSEWND, g_windowMgr.choose3Wnd)
// layout. Per setting:
// - CenterDialog: UISayDialogWnd::SendMsg(UM_SETSAYDIALOG) on the NPC dialog (ZC_SAY_DIALOG; the overlay dialog of
//   ZC_WAIT_DIALOG is another window and is left alone) moves it to ((viewport width - width) / 2,
//   (viewport height - height) / 2 - 40), clamped to y >= 0.
// - AttachMenu: the menu is put at (dialog x, dialog bottom + 4) after CGameMode::ReceiveWindow17Entries (ZC_MENU_LIST,
//   which (re)creates it) and after each NPC message. Dragging either window (UIFrameWnd::OnMouseMove while it has the
//   capture) moves the other to keep that offset. UIFrameWnd::Move is shared with UIChatRoomWnd::Move by /OPT:ICF and
//   cannot be hooked, so a move by other code (e.g. the saved placement on creation) is followed at the next message
//   or drag instead of at once.
// - ScrollWithMenu: UITagTextViewer::SendMsg ignores the scroll messages (wheel, page up/down) of the NPC dialog's text
//   while that dialog has no Next or Close button, i.e. while a choice menu is shown. The detour clears the parent's
//   window id for the call, so that WID_SAYDIALOGWND test is skipped, as WARP NpcDialogueScrolling's jnz -> jmp.
// - KeepPosition: the saved placement of the choice menu and the NPC dialog only counts when its size is exactly the
//   default (ChooseWndInfo::IsValid 280x120, SayDialogWndInfo::IsValid 280x180); a menu that grew with its options is
//   reset to its default position. The detours accept any saved size that is still on screen (WARP FixSelectMenuReset).
#include "RoPlugin.h"

#include "Client/Mode/CGameMode.h"
#include "Contents/UserData/NormalItemSlots.h"
#include "Render/Renderer.h"
#include "UI/Dialogs/UIChooseWnd.h"
#include "UI/Dialogs/UISayDialogWnd.h"
#include "UI/Text/UITagTextViewer.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIFrameWnd.h"
#include "UI/Window/UIWindowMgr.h"
#include "../../System/GameControl/GameControlApi.h"

#include <cstdint>
#include <cwchar>
#include <iterator>

namespace {
  constexpr const char* kName = "NpcDialogLayout";
  constexpr int kMenuGap = 4;
  constexpr int kDialogLift = 40;

  // Every hook is installed when any option is on; each detour passes through while its option is off, so the panel
  // can switch them live.
  bool g_center, g_attach, g_scroll, g_keep, g_hooked;
  bool g_startup[4];

  int (UITagTextViewer::*g_viewerSendMsg)(UIWindow*, int, std::intptr_t, std::intptr_t, std::intptr_t, std::intptr_t);
  int (ChooseWndInfo::*g_chooseIsValid)() const;
  int (SayDialogWndInfo::*g_sayIsValid)() const;

  // The original rule without the exact-size test: a positive size that fits the viewport at (x, y).
  bool OnScreen(const WindowPlacement& placement) {
    return placement.width > 0 && placement.height > 0 && placement.x >= 0 && placement.y >= 0 &&
           placement.x <= g_renderer->viewport.width - placement.width && placement.y <= g_renderer->viewport.height - placement.height;
  }

  struct ChooseInfoHook : ChooseWndInfo {
    int IsValidDetour() const { return g_keep ? (OnScreen(*this) ? 1 : 0) : (this->*g_chooseIsValid)(); }
  };

  struct SayInfoHook : SayDialogWndInfo {
    int IsValidDetour() const { return g_keep ? (OnScreen(*this) ? 1 : 0) : (this->*g_sayIsValid)(); }
  };

  struct ViewerHook : UITagTextViewer {
    int SendMsgDetour(UIWindow* sender, int message, std::intptr_t a1, std::intptr_t a2, std::intptr_t a3, std::intptr_t a4) {
      const bool scroll = message == UM_SCROLLVERT || message == UM_SCROLLVERTPAGEUP || message == UM_SCROLLVERTPAGEDOWN;
      if (!g_scroll || !scroll || !this->parent || this->parent->geometry.id != WID_SAYDIALOGWND) {
        return (this->*g_viewerSendMsg)(sender, message, a1, a2, a3, a4);
      }
      this->parent->geometry.id = 0;
      const int result = (this->*g_viewerSendMsg)(sender, message, a1, a2, a3, a4);
      this->parent->geometry.id = WID_SAYDIALOGWND;
      return result;
    }
  };

  int (UISayDialogWnd::*g_sayDialogSendMsg)(UIWindow*, int, std::intptr_t, std::intptr_t, std::intptr_t, std::intptr_t);
  void (CGameMode::*g_receiveMenu)(const unsigned char*);
  void (UIFrameWnd::*g_onMouseMove)(int, int);

  // Moves `window` to (x, y) unless it is already there (Move also re-snaps the window).
  void MoveTo(UIWindow* window, int x, int y) {
    if (window->geometry.x != x || window->geometry.y != y) {
      window->Move(x, y);
    }
  }

  void AttachMenuToDialog() {
    UIWindow* dialog = g_windowMgr.sayDialogWnd;
    UIWindow* menu = g_windowMgr.choose3Wnd;
    if (dialog && menu) {
      MoveTo(menu, dialog->geometry.x, dialog->geometry.y + dialog->geometry.height + kMenuGap);
    }
  }

  void AttachDialogToMenu() {
    UIWindow* dialog = g_windowMgr.sayDialogWnd;
    UIWindow* menu = g_windowMgr.choose3Wnd;
    if (dialog && menu) {
      MoveTo(dialog, menu->geometry.x, menu->geometry.y - dialog->geometry.height - kMenuGap);
    }
  }

  struct SayDialogHook : UISayDialogWnd {
    int SendMsgDetour(UIWindow* sender, int message, std::intptr_t a, std::intptr_t b, std::intptr_t c, std::intptr_t d) {
      const int result = (this->*g_sayDialogSendMsg)(sender, message, a, b, c, d);
      if (message == UM_SETSAYDIALOG && this == g_windowMgr.sayDialogWnd) {
        if (g_center && g_renderer && g_renderer->viewport.width > 0 && g_renderer->viewport.height > 0) {
          const int x = (g_renderer->viewport.width - this->geometry.width) / 2;
          const int y = (g_renderer->viewport.height - this->geometry.height) / 2 - kDialogLift;
          MoveTo(this, x, y < 0 ? 0 : y);
        }
        if (g_attach) {
          AttachMenuToDialog();
        }
      }
      return result;
    }
  };

  struct GameModeHook : CGameMode {
    void ReceiveMenuDetour(const unsigned char* packet) {
      (this->*g_receiveMenu)(packet);
      if (g_attach) {
        AttachMenuToDialog();
      }
    }
  };

  struct FrameHook : UIFrameWnd {
    void OnMouseMoveDetour(int x, int y) {
      (this->*g_onMouseMove)(x, y);
      const UIFrameWnd* self = this;
      if (!g_attach || g_windowMgr.Capture() != self) {
        return;
      }
      if (self == g_windowMgr.sayDialogWnd) {
        AttachMenuToDialog();
      } else if (self == g_windowMgr.choose3Wnd) {
        AttachDialogToMenu();
      }
    }
  };

  using gamecontrol::ControlKind;
  template <bool* Flag>
  constexpr gamecontrol::PanelControl Option(const wchar_t* label) {
    return {label, ControlKind::Toggle, nullptr, 0, 1, [](CGameMode&) { return int(*Flag); },
            [](CGameMode&, int v) { *Flag = v != 0; }};
  }
  const gamecontrol::PanelControl controls[] = {
    Option<&g_center>(L"Centre the dialog"),
    Option<&g_attach>(L"Attach the choice menu"),
    Option<&g_scroll>(L"Scroll text while choosing"),
    Option<&g_keep>(L"Keep saved positions"),
    {L"Restore startup values", ControlKind::Action, nullptr, 0, 0, nullptr,
     [](CGameMode&, int) {
       g_center = g_startup[0];
       g_attach = g_startup[1];
       g_scroll = g_startup[2];
       g_keep = g_startup[3];
     }},
  };
  const gamecontrol::ExtensionPanel panel = {
    L"NPC dialog", L"Layout of the NPC dialog and choice menu; applies at the next NPC message.", controls,
    unsigned(std::size(controls)), [](CGameMode&, wchar_t* text, unsigned size) {
      swprintf_s(text, size, L"NPC dialog %ls  |  Choice menu %ls", g_windowMgr.sayDialogWnd ? L"open" : L"closed",
                 g_windowMgr.choose3Wnd ? L"open" : L"closed");
    }};
}

RO_PLUGIN_EXPORT const gamecontrol::ExtensionPanel* GameControl_GetPanelV1() { return g_hooked ? &panel : nullptr; }

// Only the hooks remain, which the host removes; the windows they moved belong to the game mode. g_hooked is cleared
// so a later load with every option off shows no panel.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) { g_hooked = false; }

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_center = host->SettingBool(kName, "CenterDialog");
  g_attach = host->SettingBool(kName, "AttachMenu");
  g_scroll = host->SettingBool(kName, "ScrollWithMenu");
  g_keep = host->SettingBool(kName, "KeepPosition");
  g_startup[0] = g_center;
  g_startup[1] = g_attach;
  g_startup[2] = g_scroll;
  g_startup[3] = g_keep;
  if (!g_center && !g_attach && !g_scroll && !g_keep) {
    host->Log("%s: every option off, nothing to do", kName);
    return true;
  }
  g_hooked =
    ro::HookVirtual<&UISayDialogWnd::SendMsg>(host, &SayDialogHook::SendMsgDetour, g_sayDialogSendMsg, kName) &&
    ro::Hook(host, &CGameMode::ReceiveWindow17Entries, &GameModeHook::ReceiveMenuDetour, g_receiveMenu, kName) &&
    ro::HookVirtual<&UIFrameWnd::OnMouseMove>(host, &FrameHook::OnMouseMoveDetour, g_onMouseMove, kName) &&
    ro::HookVirtual<&UITagTextViewer::SendMsg>(host, &ViewerHook::SendMsgDetour, g_viewerSendMsg, kName) &&
    ro::Hook(host, &ChooseWndInfo::IsValid, &ChooseInfoHook::IsValidDetour, g_chooseIsValid, kName) &&
    ro::Hook(host, &SayDialogWndInfo::IsValid, &SayInfoHook::IsValidDetour, g_sayIsValid, kName);
  return g_hooked;
}
