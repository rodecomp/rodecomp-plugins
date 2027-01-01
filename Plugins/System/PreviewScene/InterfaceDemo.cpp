#include <d3d9.h>  // before RenderSystemDX9.h

#include "InterfaceDemo.h"
#include "CameraDemo.h"
#include "ChatDemo.h"
#include "Combat.h"
#include "LiveInfo.h"
#include "LocalPlay.h"
#include "RoPlugin.h"
#include "../../Interface/TextDrawHooks/TextDrawHooksApi.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Application/ErrorDialog.h"
#include "Client/Application/Registry.h"
#include "Client/Input/Mouse.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/GameModeEnums.h"
#include "Client/Mode/ModeFade.h"
#include "Client/Mode/ModeDragState.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Replay/Replay.h"
#include "Client/Session/Session.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/ActorPickNode.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Actors/PlayerNameDictionary.h"
#include "Contents/Camera/Camera.h"
#include "Contents/CashEmotion/CashEmotionMgr.h"
#include "Contents/CombatTypes.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Contents/Configuration/ServiceEnums.h"
#include "Contents/Effects/Core/EffectTypes.h"
#include "Contents/Events/RouletteMgr.h"
#include "Contents/Guild/GuildInfo.h"
#include "Contents/Hotkeys/InterfaceHotkey.h"
#include "Contents/Items/ItemType.h"
#include "Contents/Items/NeoPackageItemMgr.h"
#include "Contents/Jobs/JobId.h"
#include "Contents/Map/MapInfoMgr.h"
#include "Contents/Skills/ClientSkills.h"
#include "Contents/Skills/SkillId.h"
#include "Contents/Tables/MessageTable.h"
#include "Contents/World/World.h"
#include "Network/Connection/Connection.h"
#include "Network/Packets/NoticeEnums.h"
#include "Network/Packets/PacketId.h"
#include "Network/TextEncoding.h"
#include "Render/DX9/RenderSystemDX9.h"
#include "Render/DeviceContext/DCSurface.h"
#include "Render/Primitives/AlphaRectangle.h"
#include "Render/Renderer.h"
#include "Render/DX9/DeviceOwnerDX9.h"
#include "Resource/MSGSTRINGID.h"
#include "Resource/ResourceMgr.h"
#include "Script/LuaScript.h"
extern "C" {
#include "../ThirdParty/lua/src/lua.h"
}
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Buttons/UIBmpRadioBtn.h"
#include "UI/CashShop/UICashShopWnd.h"
#include "UI/CashShop/UIMileageWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Edit/UIEditCtrl_Currency.h"
#include "UI/Dialogs/MessageBoxType.h"
#include "UI/Dialogs/UIChooseWnd.h"
#include "UI/Dialogs/UISayDialogWnd.h"
#include "UI/Emotion/UIEmotionWnd.h"
#include "UI/Events/UIRoulletteWnd.h"
#include "UI/GameSettings/GameSettingsUI.h"
#include "UI/GameSettings/UIHotKeyWnd.h"
#include "UI/Gauges/UIBarGraph.h"
#include "UI/Guild/UIGuildHelperWnd.h"
#include "UI/Guild/UIGuildWnd.h"
#include "Contents/Messenger/MessengerMember.h"
#include "Contents/Party/AdventurerAgencyMgr.h"
#include "Script/LuaInstance.h"
#include "UI/Items/UIEquipmentPropertiesWnd.h"
#include "UI/Items/UIItemStoreFindWnd.h"
#include "UI/Items/UIItemStoreWnd.h"
#include "UI/Items/UIItemWnd.h"
#include "UI/Lists/UIComboBoxDefWnd.h"
#include "UI/Lists/UITabControl.h"
#include "UI/Login/UIChangeNameWnd.h"
#include "UI/Login/UILoginWnd.h"
#include "UI/Login/UISelCharForUServerWnd.h"
#include "UI/Party/UISeekPartyListWnd.h"
#include "UI/Rodex/UIRodexComposeWnd.h"
#include "UI/Shop/UIBartermarketWnd.h"
#include "UI/Shop/UIMerchantShopMakeWnd.h"
#include "UI/Shortcuts/UIShortCutWnd.h"
#include "UI/Status/UIBasicInfoWnd.h"
#include "UI/Status/UIStatusWnd.h"
#include "UI/Text/UIBroadcastBalloon.h"
#include "UI/Text/UINameBalloonText.h"
#include "UI/Text/UITagTextViewer.h"
#include "UI/Text/ColoredText.h"
#include "UI/Text/UITransBalloonText.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"

#include <algorithm>
#include <climits>
#include <cstring>
#include <set>
#include <windows.h>
#include <timeapi.h>

extern std::uint32_t g_playTimeNoticeHours;
extern char s_hourlyBannerState;
extern int s_hourlyBannerAlpha;

namespace preview {
namespace {
  constexpr const char* kOwner = "PreviewScene";
  char setting[96];
  bool Is(const char* plugin, const char* name) { return std::strcmp(plugin, name) == 0; }
  bool Edited(const char* name) { return Is(setting, name); }

  bool started;
  unsigned next, talkAt;
  int step;

  int Width() { return g_renderer->viewport.width; }
  int Height() { return g_renderer->viewport.height; }

  void Center(UIWindow* window, int offset = 0, int down = 0) {
    if (!window) return;
    window->Move((std::max)(0, (Width() - window->geometry.width) / 2 + offset),
                 (std::max)(0, (Height() - window->geometry.height) / 2 + down));
  }

  // Puts the window's point (x, y) in the middle of the scene: a close view of one part of a large window.
  void Focus(UIWindow* window, int x, int y) {
    if (window) window->Move(Width() / 2 - x, Height() / 2 - y);
  }

  // Two windows next to each other, together in the middle of the scene.
  void SideBySide(UIWindow* left, UIWindow* right, int down = 0) {
    if (!left || !right) return Center(left ? left : right, 0, down);
    constexpr int gap = 10;
    Center(left, -(right->geometry.width + gap) / 2, down);
    Center(right, (left->geometry.width + gap) / 2, down);
  }

  // Texts of the game, in a window of the game. What explains or measures goes to LiveInfo.
  void Message(const char* title, const char* text, int offset = 0, int down = 0) {
    g_windowMgr.AddMessageBox(text, 0, true, 0, 0, title, 340, 130, nullptr, false);
    Center(g_windowMgr.rendered.back(), offset, down);
  }

  // The game's windows and texts have fixed pixel sizes, small on the preview's surface. A scene about one of them is
  // rendered at a smaller resolution, which the renderer stretches over the same window: the game's own drawing, seen
  // closer. The mouse is already converted from the window's size to the viewport's (Plugin.cpp).
  const RoHostApi* log;
  RenderSystemHolder* (*renderHolder)();
  int nativeWidth, nativeHeight;  // while a close view is on, else 0

  bool ResizeDevice(CRenderSystemBase& system, int width, int height) {
    const int backend = system.Backend();
    if (backend == RENDER_BACKEND_DX7) return false;
    if (backend != RENDER_BACKEND_DX9) {
      using Resize = long (*)(CRenderSystemBase*, unsigned, unsigned, bool);
      const HMODULE core = GetModuleHandleA("RendererCore.dll");
      const auto resize = core ? reinterpret_cast<Resize>(GetProcAddress(core, "RendererCore_Resize")) : nullptr;
      return resize && SUCCEEDED(resize(&system, width, height, system.IsFullscreen()));
    }
    // As LiveResolution: the back buffer's reference goes first, and the reset's render states are the game's again.
    DeviceOwnerDX9& owner = static_cast<CRenderSystemDX9&>(system).Device();
    if (!owner.device || !owner.presentation.Windowed) return false;
    D3DPRESENT_PARAMETERS presentation = owner.presentation;
    presentation.BackBufferWidth = width;
    presentation.BackBufferHeight = height;
    if (owner.backBuffer) {
      owner.backBuffer->Release();
      owner.backBuffer = nullptr;
    }
    const bool resized = SUCCEEDED(owner.device->ResetEx(&presentation, nullptr));
    if (resized) owner.presentation = presentation;
    else owner.device->ResetEx(&owner.presentation, nullptr);
    owner.lastPresent = D3D_OK;
    owner.AcquireBackBuffer();
    owner.state.Initialize(owner.device);
    owner.SetInitialStates();
    owner.UpdateMipmapFiltering();
    return resized;
  }

  // Shows an area of at least width x height game pixels over the whole preview; 0 x 0 for the preview's own size.
  void CloseView(int width, int height) {
    auto* holder = renderHolder ? renderHolder() : nullptr;
    if (!g_renderer || !holder || !holder->system || (!width && !nativeWidth)) return;
    const int fullWidth = nativeWidth ? nativeWidth : Width(), fullHeight = nativeWidth ? nativeHeight : Height();
    // Below 1 in a small preview: the whole area, smaller, rather than windows cut at the edge.
    const double scale = width ? std::clamp((std::min)(double(fullWidth) / width, double(fullHeight) / height), 0.5, 3.0) : 1.0;
    const int targetWidth = static_cast<int>(fullWidth / scale), targetHeight = static_cast<int>(fullHeight / scale);
    if (targetWidth != Width() || targetHeight != Height()) {
      if (!ResizeDevice(*holder->system, targetWidth, targetHeight)) {
        log->Log("%s: the renderer kept %d x %d, no close view of %d x %d", kOwner, Width(), Height(), targetWidth, targetHeight);
        return;
      }
      log->Log("%s: close view of %d x %d in a %d x %d scene", kOwner, targetWidth, targetHeight, fullWidth, fullHeight);
      g_renderer->SetSize(targetWidth, targetHeight);
      g_windowMgr.SetScreenSize(targetWidth, targetHeight);
    }
    nativeWidth = scale != 1.0 ? fullWidth : 0;
    nativeHeight = scale != 1.0 ? fullHeight : 0;
  }

  // Moves the camera, until the user does. The manager sends a new scene's own view around the time the demo starts, so
  // the frame is applied again for a moment.
  unsigned viewDistance, viewTilt;
  // How far above the character's feet the camera looks: a flag floats over the head.
  float viewRise;
  decltype(&CView::Smooth) originalSmooth;
  struct RaisedView : CView {
    void SmoothRaised() {
      camera.desiredTarget.y -= viewRise;
      (this->*originalSmooth)();
    }
  };
  void KeepView(unsigned elapsedMs) {
    if (!viewDistance || elapsedMs > 2000 || UserInControl()) return;
    using SetView = bool (*)(unsigned, unsigned, unsigned, bool);
    const HMODULE scene = GetModuleHandleA("BenchmarkScene.dll");
    const auto view = scene ? reinterpret_cast<SetView>(GetProcAddress(scene, "BenchmarkScene_ViewV1")) : nullptr;
    if (view) view(45, viewDistance, viewTilt, true);
  }

  void Say(CGameMode* mode, const char* text) {
    mode->scene->player->SendMsg(nullptr, AM_CHAT, reinterpret_cast<std::intptr_t>(text), 0, 0, 0, 0, 0);
  }

  // Keep the entire hotkey -> named emotion -> pack lookup path. Answer the final request locally,
  // as ReceiveEmotion does, rather than attempting to contact a server from a replay.
  decltype(&CGameMode::SendMsg) originalEvent;
  constexpr unsigned kFriends[] = {0x7f000003, 0x7f000004};  // FlagEmotes' scene: they answer with the same flag
  bool limitScene;   // only for InputLimits
  bool heldScene;    // only for ShortcutWindow's RepeatHeldKeys
  int uses;          // of the shortcut, in that scene
  struct FlagPreview : CGameMode {
    int Event(int event, int a, int b, int c, int d) {
      // LocalChat::Capture says otherwise when the request leaves.
      if (limitScene && event == MM_REQ_MAKE_GUILD) LiveInfo("name.result", "@name.refused");
      if (heldScene && event == MM_USING_SKILL) LiveInfo("keys.uses", ++uses);
      if (event == MM_REQ_EMOTION && g_modeMgr.GetGameMode() == this && scene && scene->player) {
        scene->player->SendMsg(nullptr, AM_CASH_EMOTION, b, a, 0, 0, 0, 0);
        for (const unsigned aid : kFriends)
          if (auto* friendly = scene->GetGameActorByAID(aid)) friendly->SendMsg(nullptr, AM_CASH_EMOTION, b, a, 0, 0, 0, 0);
        return 0;
      }
      return (this->*originalEvent)(event, a, b, c, d);
    }
  };

  // Preserve native validation feedback without entering the modal input loop. Never acknowledge
  // a rename or a vending transaction during the demonstration.
  decltype(&UIWindowMgr::Confirm) originalConfirm;
  bool validating;
  decltype(&CLoginMode::SendMsg) originalLogin;
  decltype(&UILoginWnd::SaveLogin) originalSave;
  decltype(&UIWindowMgr::CloseWindow) originalClose;
  struct LoginCheck : CLoginMode {
    int Check(int event, int a, int b, int c, int d) {
      if (limitScene && event == LMM_SET_STATE_GET_EMAIL_ADDRESS) LiveInfo("name.result", "@name.accepted");
      if (validating) {
        if (event == LMM_SET_STATE_GET_EMAIL_ADDRESS || event == LMM_ID || event == LMM_PASSWORD || event == LMM_SET_LOGIN_EXTRA) return 0;
      }
      return (this->*originalLogin)(event, a, b, c, d);
    }
  };
  struct LoginForm : UILoginWnd {
    void Save() {
      if (!validating) (this->*originalSave)();
    }
  };
  // Apply in the game's settings, with another graphics mode: the game would restart itself, and LiveResolution would
  // give the manager's child window a frame and move it. The question is shown (LiveResolution changes it), never taken.
  bool ResizesGame(const char* text) {
    if (text != LookupMessage(MSI_GRAPHIC_SETTING_WARNING_RESTART) && text != LookupMessage(MSI_GRAPHIC_SETTING_APPLY)) return false;
    auto* settings = static_cast<CUIGameSettingsUI*>(g_windowMgr.LookupWindow(WID_GAMESETTINGSUI));
    return settings && settings->m_graphicsPage && settings->m_graphicsPage->NeedsRestart();
  }

  struct NamePreview : UIWindowMgr {
    bool Close(int id) {
      if (validating && id == WID_LOGINWND) return false;
      return (this->*originalClose)(id);
    }
    int ConfirmName(const char* text, int type, int accept, int replace, int timeout, const char* caption,
                    int width, int height, unsigned char protect) {
      // An accepted new name is asked for once more; a refusal only has OK.
      if (limitScene) LiveInfo("name.result", type == MESSAGE_BOX_YES_NO ? "@name.accepted" : "@name.refused");
      if (!validating && ResizesGame(text)) {
        Message(caption, text);
        return ID_NO;
      }
      if (!validating) return (this->*originalConfirm)(text, type, accept, replace, timeout, caption, width, height, protect);
      // The game's own caption for these is Korean on every service ("메시지"); the preview's texts are English.
      if (Edited("ExpandLimit")) Message("Inventory", text, 160);
      else if (!Edited("VendingLimit") && !Edited("BuyLimit")) {
        const bool login = Edited("Username") || Edited("Password");
        Message(login ? "Login" : "Name", text, 0, login ? -70 : 50);
      }
      return ID_CANCEL;
    }
  };

  // The service whose names are checked for foreign letters, also for the names the user tries.
  decltype(&UIChangeNameWnd::SendMsg) originalRename;
  struct RenameCheck : UIChangeNameWnd {
    int SendMsgDetour(UIWindow* sender, int message, std::intptr_t a, std::intptr_t b, std::intptr_t c, std::intptr_t d) {
      const int service = g_serviceType;
      if (limitScene && Edited("NonAsciiNames")) g_serviceType = ServiceAmerica;
      const int result = (this->*originalRename)(sender, message, a, b, c, d);
      g_serviceType = service;
      return result;
    }
  };

  // The quadtree owns the post-filter pick rectangles until the next camera render. Draw those exact
  // bounds, not a reconstruction from the setting or an estimate based on sprite dimensions.
  void DrawPicks(const CActorPickNode& node) {
    for (const auto* pick : node.pickInfos) {
      const auto& a = pick->corners[0];
      const auto& b = pick->corners[1];
      const int x = static_cast<int>(a.x), y = static_cast<int>(a.y);
      const int w = static_cast<int>(b.x) - x, h = static_cast<int>(b.y) - y;
      if (w <= 0 || h <= 0) continue;
      DrawAlphaRectangle(x, y, w, h, 0x5500FF90);
      constexpr int edge = 2;
      DrawAlphaRectangle(x, y, w, edge, 0xFF00FF90);
      DrawAlphaRectangle(x, y + h - edge, w, edge, 0xFF00FF90);
      DrawAlphaRectangle(x, y, edge, h, 0xFF00FF90);
      DrawAlphaRectangle(x + w - edge, y, edge, h, 0xFF00FF90);
    }
    for (auto* child : node.children) if (child) DrawPicks(*child);
  }
  decltype(&UIWindowMgr::DrawWindows) originalDraw;
  bool drawingPicks;
  struct PickPreview : UIWindowMgr {
    void DrawPicksAndWindows() {
      if (drawingPicks) DrawPicks(g_actorPickNode);
      (this->*originalDraw)();
    }
  };

  void Stats() {
    // Generated landscapes have no recorded UI. Enable only the local replay's HUD sections.
    auto& options = Replay::Instance().header.options;
    for (auto part : {ReplayRecordOption::BasicInfo, ReplayRecordOption::Equip, ReplayRecordOption::Item,
                      ReplayRecordOption::Party, ReplayRecordOption::Shortcut, ReplayRecordOption::Status}) {
      options.Set(part, 1);
    }
    g_session.m_level = 18;
    g_session.m_jobLevel = 7;
    g_session.hp = 386;
    g_session.maxHp = 480;
    g_session.m_sp = 49;
    g_session.m_maxSp = 98;
    g_session.SetTraitStat(232, 72);
    g_session.SetTraitStat(233, 100);
    g_session.m_exp = 17450;
    g_session.m_nextExp = 24000;
    g_session.m_jobExp = 1320;
    g_session.m_nextJobExp = 3600;
    g_session.m_weight = 460;
    g_session.m_maxWeight = 2300;
    g_session.m_zeny = 126840;
    g_session.m_matk1 = 47;
    g_session.m_matk2 = 122;
  }

  // The scene starts with the game's own windows hidden (HideDefaultWindows). Show the ones the plugin changes.
  bool Uses(const char* plugin, int window) {
    if (Is(plugin, "CustomUI")) return true;
    switch (window) {
    case WID_BASICINFOWND:
      return Is(plugin, "ApBarAllJobs") || Is(plugin, "ExpBars");
    case WID_MENUICONWND: return Is(plugin, "MenuButtons");
    case WID_SHORTCUTWND: return Is(plugin, "ShortcutWindow");
    case WID_NCASH_CALLWND: return Is(plugin, "CashShop") || Is(plugin, "HideFeatures");
    case WID_CHATWND:
      return Is(plugin, "BerserkChat") || (Is(plugin, "KoreanNotices") && Edited("HelpMessage"));
    default: return false;
    }
  }
  void ShowHud(const char* plugin) {
    if (Is(plugin, "Fonts")) {  // Plugin.cpp leaves its windows open
      for (int id : {WID_BASICINFOWND, WID_SHORTCUTWND, WID_QUIKSLOTWND, WID_QUESTDISPLAY, WID_NCASH_CALLWND, WID_MENUICONWND, WID_CHATWND})
        g_windowMgr.ShowWindowsWithId(id, 0);
    }
    for (int id : {WID_BASICINFOWND, WID_MENUICONWND, WID_SHORTCUTWND, WID_NCASH_CALLWND, WID_CHATWND}) {
      if (!Uses(plugin, id)) continue;
      g_windowMgr.ShowWindowsWithId(id, 1);
    }
    // HideFeatures hides the icon when the game asks for it. Not for the basic info: that also reopens the chat and the
    // shortcut bar.
    if (Uses(plugin, WID_NCASH_CALLWND)) g_windowMgr.EnsureWindow(WID_NCASH_CALLWND);
    if (Uses(plugin, WID_BASICINFOWND)) {
      if (auto* info = g_windowMgr.basicInfoWnd) {
        info->SetHeight(info->expandedHeight);
        info->Invalidate();
      }
    }
    // The minimap is drawn only while its zoom buttons exist.
    if (!Is(plugin, "CustomUI")) g_windowMgr.CloseWindow(WID_MINIMAPZOOMWND);
  }

  constexpr int supplies[] = {501, 502, 503, 504, 505, 506, 507, 508, 509, 510, 511, 512, 513, 514, 515, 516, 517, 518, 519, 520, 521, 522};

  ITEM_INFO& AddItem(std::list<ITEM_INFO>& list, int id) {
    ITEM_INFO& item = list.emplace_back();
    item.itemIndex = static_cast<unsigned>(list.size()) + 1;
    item.itemType = TYPE_HEAL;
    item.identified = 1;
    item.quantity = 1 + id % 30;
    item.SetItemId(id);
    char name[256]{};
    int size = sizeof(name);
    item.GetIdDisplayName(name, size, 0);
    item.SetName(name);
    return item;
  }

  void Inventory(const char* plugin) {
    for (int id : supplies) AddItem(g_session.m_inventoryItems, id);
    const bool status = Is(plugin, "NumberFormats");
    if (Edited("TildeForMatk")) {
      Center(g_windowMgr.EnsureWindow(WID_STATUSWND));
      return;
    }
    const bool both = status && !Edited("InventoryLimit");
    if (auto* inventory = g_windowMgr.EnsureWindow(WID_ITEMWND)) {
      inventory->Show(1);
      if (Is(plugin, "InventoryWindow")) inventory->SendMsg(nullptr, UM_RESIZE, 7, Width() * 9 / 10, Height() * 9 / 10, 0);
      static_cast<UIItemWnd*>(inventory)->tabs->SelectTab(0);  // the supplies; the game reopens the last tab used
      inventory->SendMsg(nullptr, UM_REFRESHITEM, 0, 0, 0, 0);
      Center(inventory, both ? -148 : Edited("ExpandLimit") ? -195 : 0);
    }
    if (both) Center(g_windowMgr.EnsureWindow(WID_STATUSWND), 148);
  }

  bool slotsFilled;
  void FillSlots(bool fill) {
    if (!fill && !slotsFilled) return;
    slotsFilled = fill;
    for (int i = 0; i < 9; ++i) {
      // The last slot stays free, for the item AllItems is about.
      const NormalItemSlot slot = fill && i < 8 ? NormalItemSlot{0, static_cast<unsigned>(supplies[i]), 0} : NormalItemSlot{};
      g_session.m_shortcutSlots[i] = slot;
      g_session.m_normalItemSlots[i] = slot;
    }
  }

  // Each call is the next step; returns the time until the one after it.
  unsigned Shortcuts(int step) {
    if (step == 0) {
      for (int id : supplies) AddItem(g_session.m_inventoryItems, id);
      FillSlots(true);
      if (Edited("RepeatHeldKeys")) LearnSkill();
    }
    auto* bar = g_windowMgr.shortCutWnd;
    if (!bar) return UINT_MAX;
    if (step == 0) {
      bar->SendMsg(nullptr, UM_REFRESHITEM, 0, 0, 0, 0);
      Center(bar);
      bar->Move(bar->geometry.x, Height() * 5 / 8);  // below the character, whose skill shows a held key
      if (Edited("AllItems")) {
        auto& card = AddItem(g_session.m_inventoryItems, 4001);
        card.itemType = TYPE_CARD;
        if (auto* inventory = static_cast<UIItemWnd*>(g_windowMgr.EnsureWindow(WID_ITEMWND))) {
          inventory->Show(1);
          inventory->tabs->SelectTab(2);
          inventory->SendMsg(nullptr, UM_REFRESHITEM, 0, 0, 0, 0);
          bar->Move(12, Height() / 2);
          inventory->Move(bar->geometry.x + bar->geometry.width + 20, (Height() - inventory->geometry.height) / 2);
        }
      }
    }
    if (Edited("RepeatHeldKeys")) {
      LiveInfo("hint.keys.hold", "");
      LiveInfo("keys.uses", 0);
      return UINT_MAX;
    }
    if (UserInControl()) return UINT_MAX;
    if (Edited("AllItems")) {
      LiveInfo("hint.mouse.card", "");
      // Drops the card on the free slot, then empties it again.
      if (step % 2 == 0) {
        g_session.m_shortcutSlots[8] = {};
        bar->SendMsg(nullptr, UM_REFRESHITEM, 0, 0, 0, 0);
        return 700;
      }
      ModeDragState drag{};
      drag.source = DRAG_ITEM_INVENTORY;
      drag.id = g_session.m_inventoryItems.back().itemIndex;
      drag.quantity = 1;
      drag.slot = -1;
      bar->DragAndDrop(8 * 29 + 26, 16, reinterpret_cast<std::intptr_t>(&drag));
      return 2800;
    }
    // The bar highlights the slot under the game's mouse, which is the user's while his is over the scene.
    LiveInfo("hint.mouse.slot", "");
    static int x, y;
    if (step == 0) x = y = -100;
    if ((g_mouse.pendingX != x || g_mouse.pendingY != y) && g_mouse.pendingX != -100) return 100;
    const int slot = step / 8 % 8;
    g_mouse.SetX(x = bar->geometry.x + slot * 29 + 26);
    g_mouse.SetY(y = bar->geometry.y + 16);
    return 100;
  }

  void WindowButtons() {
    if (Edited("EquipAttributeTabs")) {
      if (auto* attributes = static_cast<CUIEquipmentPropertiesWnd*>(g_windowMgr.EnsureWindow(WID_EQUIPMENTPROPERTIESWND))) {
        // "label#value", as the game's own lines: the value column is what the wide tabs narrow.
        attributes->list->data = {"Str#+3", "Dex#+2", "Atk#+15", "MaxHP#+5%", "Aspd#+1", "Fire#Resistance +10%"};
        attributes->list->UpdateScrollBar();
        Center(attributes);
      }
      return;
    }
    if (Edited("TraitButton")) {
      // A click on the button: it opens the trait stats, unless the plugin disables or hides it. The window starts
      // closed, in a new window: the game's own layout has the panel open.
      g_windowMgr.CloseWindow(WID_STATUSWND);
      g_windowMgr.statusWndInfo.Reset();
      if (auto* status = static_cast<UIStatusWnd*>(g_windowMgr.EnsureWindow(WID_STATUSWND))) {
        status->m_extended = 0;
        status->SendMsg(nullptr, UM_COMMAND, ID_TOGGLE_STATUS_EXPAND, 0, 0, 0);
        Center(status);
      }
      return;
    }
    if (Edited("NoEquipSwap") || Edited("NoEquipTitleTab") || Edited("NoEquipAttribute")) {
      Center(g_windowMgr.EnsureWindow(WID_EQUIPWND));
      return;
    }
    // The window draws its member counter only with a member in it.
    MessengerMember self;
    self.accountId = g_session.m_aid;
    self.characterId = 0;
    self.name = "Preview";
    self.map = "prontera.gat";
    self.leader = self.offline = 0;
    self.job = JT_NOVICE;
    self.level = 18;
    g_session.ClearPartyMembers();
    g_session.AddPartyMember(self);
    if (Edited("PartyLimit") || Edited("NoAdventurerAgency")) {
      if (auto* party = g_windowMgr.EnsureWindow(WID_MESSENGERGROUPWND)) {
        party->SendMsg(nullptr, UM_COMMAND, ID_RADIOBTN, 2, 0, 0);
        g_session.RefreshPartyWindows();
        Center(party);
      }
      return;
    }
    auto* equipment = g_windowMgr.EnsureWindow(WID_EQUIPWND);
    auto* status = g_windowMgr.EnsureWindow(WID_STATUSWND);
    auto* party = g_windowMgr.EnsureWindow(WID_MESSENGERGROUPWND);
    if (party) {
      party->SendMsg(nullptr, UM_COMMAND, ID_RADIOBTN, 2, 0, 0);
      g_session.RefreshPartyWindows();
      Center(party, 155);
    }
    if (equipment && status) {
      // Placed for the game's own height: the plugin can make the status window shorter, and the rest must stay put.
      constexpr int stacked = 441;
      const int top = (std::max)(0, (Height() - stacked) / 2);
      const int left = (std::max)(0, Width() / 2 - 300);
      equipment->Move(left, top);
      status->Move(left, top + equipment->geometry.height + 8);
    } else {
      Center(equipment ? equipment : status, -155);
    }
  }

  void Description() {
    if (Edited("HideProbability")) {
      // The help button is only for the packages this client's probability tables list.
      auto* paid = NEO_PACKAGEITEM::CPaidPackageItemMgr::GetInstance();
      const auto found = paid ? std::find_if(paid->m_items.begin(), paid->m_items.end(), [paid](int id) { return paid->IsPaidPackage(id); })
                              : std::set<int>::iterator{};
      if (!paid || found == paid->m_items.end()) {
        LiveInfo("item.probability", "@item.none");
        return;
      }
      auto& package = AddItem(g_session.m_inventoryItems, *found);
      if (auto* window = g_windowMgr.EnsureWindow(WID_ITEMCOLLECTIONWND)) {
        window->SendMsg(nullptr, UM_ITEMEXPLANATION, reinterpret_cast<std::intptr_t>(&package), 0, 0, 0);
        window->Move((Width() - window->geometry.width) / 2, 12);
      }
      return;
    }
    auto& hat = AddItem(g_session.m_inventoryItems, 2201);
    hat.itemType = TYPE_ARMOR;
    hat.location = EQP_HEAD_TOP;
    hat.sprite = 1;
    hat.quantity = 1;
    if (auto* window = g_windowMgr.EnsureWindow(WID_ITEMCOLLECTIONWND)) {
      window->SendMsg(nullptr, UM_ITEMEXPLANATION, reinterpret_cast<std::intptr_t>(&hat), 0, 0, 0);
      window->Move(Width() / 2 - 45, 12);  // its Preview button, at the top left, in the middle of the scene
    }
  }

  // A single record fits both the stock reader and the extended equipment-preview reader. Only
  // the latter carries the sprite and equipment location through to the item explanation.
#pragma pack(push, 1)
  struct ShopHat {
    std::uint16_t type = ID_ZC_ACK_SCHEDULER_CASHITEM, length = 22, count = 1, tab = 0;
    int id = 2201, price = 750;
    std::uint16_t sprite = 1;
    std::uint32_t location = EQP_HEAD_TOP;
  };
  struct TraderHat {
    std::uint16_t type = ID_ZC_PC_CASH_POINT_ITEMLIST, length = 37;
    int cash = 12500, secondary = 780, price = 750, original = 750;
    unsigned char itemType = TYPE_ARMOR;
    int id = 2201;
    std::uint16_t sprite = 1;
    std::uint32_t location = EQP_HEAD_TOP;
    unsigned char padding[6]{};
  };
#pragma pack(pop)
  static_assert(sizeof(ShopHat) == 22 && sizeof(TraderHat) == 37);

  void ExplainHat(const std::list<ITEM_INFO>& items) {
    if (!items.empty()) {
      if (auto* detail = g_windowMgr.EnsureWindow(WID_ITEMCOLLECTIONWND)) {
        detail->SendMsg(nullptr, UM_ITEMEXPLANATION, reinterpret_cast<std::intptr_t>(&items.front()), 0, 0, 0);
        detail->Move((Width() - detail->geometry.width) / 2, 12);
      }
    }
  }

  void Shop(CGameMode* mode, bool search) {
    if (!search && Edited("PreviewInTrader")) {
      TraderHat packet;
      mode->ReceiveCashPointItemList(reinterpret_cast<const unsigned char*>(&packet));
      ExplainHat(g_session.m_shopItems);
      return;
    }
    g_windowMgr.EnsureWindow(WID_NCASH_CALLWND);
    if (!search && (Edited("MoveIcon") || Edited("IconX") || Edited("IconY"))) return;
    if (!search && Edited("PreviewInShop")) {
      ShopHat packet;
      mode->ReceiveSchedulerCashItemList(reinterpret_cast<const unsigned char*>(&packet));
    }
    for (int i = 0; i < 9; ++i) {
      auto& product = AddItem(g_session.cashShopItems[0], supplies[i]);
      product.price = product.realPrice = 120 + 50 * i;
      product.quantity = 1;
      // Include a case-sensitive hit too: the empty-result path runs a blocking Confirm loop.
      if (search && i < 3) {
        constexpr const char* names[] = {"Red potion", "Orange Potion", "Yellow Potion"};
        product.SetName(names[i]);
      }
    }
    auto* shop = static_cast<UICashShopWnd*>(g_windowMgr.EnsureWindow(WID_CASHSHOP_WND));
    if (!shop) return;
    shop->m_cashPoints = 12500;
    shop->m_secondaryPoints = 780;
    shop->m_selectedTab = 0;
    shop->SendMsg(nullptr, UM_REFRESHITEM, 0, 0, 0, 0);
    if (search) {
      shop->m_searchEdit->SetText("potion");
      shop->SendMsg(nullptr, UM_COMMAND, ID_SEARCH, 0, 0, 0);
    } else if (Edited("PreviewInShop")) {
      ExplainHat(g_session.cashShopItems[0]);
    } else if (Edited("BuyLimit")) {
      const auto item = reinterpret_cast<std::intptr_t>(&g_session.cashShopItems[0].front());
      validating = true;
      shop->m_cart->SendMsg(nullptr, UM_ADDITEM, item, 1, 0, 0);
      shop->m_cart->SendMsg(nullptr, UM_ADDITEM, item, 149, 0, 0);
      validating = false;
    }
    // The part the setting changes: the balances, the cart, the tabs, or the search bar with the lists above it.
    constexpr const char* tabs[] = {"ManageTabs", "TabOrder", "UseNames", "Names", "UseTooltips", "Tooltips",
                                    "UseImages", "NormalImages", "SelectedImages", "DisabledImages"};
    constexpr const char* searches[] = {"GlobalClass", "GlobalLevel", "TabSearch", "TabClass", "TabLevel"};
    if (Edited("ZeroSecondaryPoints")) Focus(shop, 560, 430);
    else if (Edited("BuyLimit")) Focus(shop, 560, 150);
    else if (std::any_of(std::begin(tabs), std::end(tabs), Edited)) Focus(shop, 250, 130);
    else if (std::any_of(std::begin(searches), std::end(searches), Edited)) Focus(shop, 260, 420);
    else Center(shop);
  }

  // ---- The tab the game saves for the Cash Shop, in memory: a preview neither shows nor changes the player's. ----
  bool shopScene;
  DWORD keptTab;
  decltype(&::RegCreateKeyExA) originalCreateKey;
  decltype(&::RegSetValueExA) originalSetValue;
  decltype(&::RegQueryValueExA) originalQueryValue;
  constexpr char kKeptTab[] = "NeoCash";

  // Any key that cannot be written: KeepTab counts on it. The game's own may need an administrator.
  LSTATUS WINAPI OpenShopKey(HKEY root, LPCSTR path, DWORD reserved, LPSTR type, DWORD options, REGSAM access,
                             LPSECURITY_ATTRIBUTES security, PHKEY result, LPDWORD disposition) {
    if (shopScene && path && g_subKey && !std::strcmp(path, g_subKey))
      return RegOpenKeyExA(HKEY_CURRENT_USER, "Software", 0, KEY_QUERY_VALUE, result);
    return originalCreateKey(root, path, reserved, type, options, access, security, result, disposition);
  }
  // CashShop answers the write of a shop that opens itself, before or after this detour in the chain. Only a write that
  // went on to Windows, and failed there, is a tab to keep.
  LSTATUS WINAPI KeepTab(HKEY key, LPCSTR name, DWORD reserved, DWORD type, const BYTE* data, DWORD size) {
    const LSTATUS result = originalSetValue(key, name, reserved, type, data, size);
    if (!shopScene || result == ERROR_SUCCESS || !name || std::strcmp(name, kKeptTab) || size != sizeof(keptTab)) return result;
    std::memcpy(&keptTab, data, sizeof(keptTab));
    return ERROR_SUCCESS;
  }
  LSTATUS WINAPI ReadTab(HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type, LPBYTE data, LPDWORD size) {
    if (!shopScene || !name || std::strcmp(name, kKeptTab) || !data || !size || *size < sizeof(keptTab))
      return originalQueryValue(key, name, reserved, type, data, size);
    if (type) *type = REG_DWORD;
    std::memcpy(data, &keptTab, sizeof(keptTab));
    *size = sizeof(keptTab);
    return ERROR_SUCCESS;
  }

  // RememberTab: another tab is chosen, the shop is closed, and opened again. Once the user takes over, a shop he closes
  // opens again by itself.
  UICashShopWnd* OpenShop() {
    auto* shop = static_cast<UICashShopWnd*>(g_windowMgr.EnsureWindow(WID_CASHSHOP_WND));
    if (!shop) return nullptr;
    shop->m_cashPoints = 12500;
    shop->m_secondaryPoints = 780;
    Center(shop);
    return shop;
  }
  void ReopenShop(unsigned due) {
    constexpr int kChosen = 3;
    const auto reopen = [] {
      if (const auto* shop = OpenShop()) LiveInfo("shop.reopened", shop->m_selectedTab ? "@shop.last" : "@shop.first");
    };
    auto* shop = static_cast<UICashShopWnd*>(g_windowMgr.LookupWindow(WID_CASHSHOP_WND));
    if (UserInControl()) {
      if (!shop) reopen();
      next = due + 600;
      return;
    }
    switch (step++ % 4) {
    case 0:
      if (step == 1) {
        for (int tab : {0, kChosen}) {
          auto& items = g_session.cashShopItems[tab];
          items.clear();
          for (int i = 0; i < 6; ++i) {
            auto& product = AddItem(items, supplies[tab * 3 + i]);
            product.price = product.realPrice = 120 + 50 * i;
            product.quantity = 1;
          }
        }
      }
      g_windowMgr.CloseWindow(WID_CASHSHOP_WND);
      keptTab = 0;
      OpenShop();
      next = due + 1300;
      break;
    case 1:
      if (shop) shop->SendMsg(shop->m_tabButtons.at(kChosen), UM_COMMAND, ID_RADIOBTN, 0, 0, 0);
      next = due + 1500;
      break;
    case 2:
      g_windowMgr.CloseWindow(WID_CASHSHOP_WND);
      next = due + 700;
      break;
    default:
      reopen();
      next = due + 3500;
    }
  }

  // The CashShop plugin's own controls, by the ids it gives them; absent while their settings are off.
  void ShopControls() {
    auto* shop = static_cast<UICashShopWnd*>(g_windowMgr.LookupWindow(WID_CASHSHOP_WND));
    if (!shop) return;
    constexpr int classButton = 30101, scopeButton = 30102;
    const auto click = [shop](int id) {
      for (auto* control : shop->m_children) {
        if (control->geometry.id != id) continue;
        shop->SendMsg(control, UM_COMMAND, id, 0, 0, 0);
        return true;
      }
      return false;
    };
    if (Edited("GlobalClass")) click(classButton);
    else if (Edited("TabSearch")) click(scopeButton);
    else if ((Edited("TabClass") || Edited("TabLevel")) && click(scopeButton)) {
      shop->SendMsg(shop, UM_COMBOBOX_SELECTED, 1, 0, 0, 0);  // "Current tab", where these two filters apply
      if (Edited("TabClass")) click(classButton);
    }
  }

  // The first tab's tooltip, as with the mouse over it.
  void ShopTooltip(CGameMode* mode) {
    auto* shop = static_cast<UICashShopWnd*>(g_windowMgr.LookupWindow(WID_CASHSHOP_WND));
    if (!shop) return;
    const auto found = shop->m_tabButtons.find(0);
    if (found == shop->m_tabButtons.end() || !found->second) return;
    auto* tab = static_cast<UIBmpRadioBtn*>(found->second);
    int x = 0, y = -20;
    tab->ToScreen(x, y);
    mode->ShowTooltip(tab->m_tooltip.c_str(), x, y, -1, false, true);
  }

  void Storage() {
    for (int id : supplies) AddItem(g_session.m_storageItems, id);
    auto* store = static_cast<UIItemStoreWnd*>(g_windowMgr.EnsureWindow(WID_ITEMSTOREWND));
    if (!store) return;
    store->m_hideCapacity = 1;  // the server's list has arrived; until then the window shows its loading notice
    store->SendMsg(nullptr, UM_SETCOUNTINFO, g_session.m_storageItems.size(), 600, 0, 0);
    store->SendMsg(nullptr, UM_REFRESHITEM, 0, 0, 0, 0);
    Center(store, -170);
    if (auto* find = static_cast<UIItemStoreFindWnd*>(g_windowMgr.EnsureWindow(WID_ITEMSTOREFINDWND))) {
      store->m_searchWindow = find;
      store->searchEdit->SetText("potion");
      find->SetTitle("potion");
      find->SetSearchText("potion");
      find->SendMsg(nullptr, UM_RESIZE, 7, 300, 320, 0);
      find->SendMsg(nullptr, UM_REFRESHITEM, ID_FIND, 0, 0, 0);
      Center(find, 165);
    }
  }

  void Barter() {
    auto* market = static_cast<UIExpandedBartermarketWnd*>(g_windowMgr.EnsureWindow(WID_EXPANDEDBARTERMARKETWND));
    if (!market) return;
    for (int i = 0; i < 4; ++i) {
      auto& entry = market->entries.emplace_back();
      entry.name = std::to_string(501 + i);
      entry.value = 10;
      entry.itemType = TYPE_HEAL;
      entry.price = 12500 * (1 << (i * 3));
      entry.chunks.push_back({512, 0, 3 + i, 0});
    }
    market->UpdateScrollBar();
    Center(market);
  }

  void Guild() {
    g_guildInfo.guildName = "Prontera Scouts";
    g_guildInfo.masterName = "Preview";
    g_guildInfo.isMaster = 1;
    auto& rank = g_guildInfo.positions.emplace_back();
    rank.positionId = rank.id = 1;
    rank.name = "Scout";
    rank.tax = 10;
    if (Edited("GuildExpLimit")) {
      auto* window = static_cast<UIGuildPositionManageWnd*>(g_windowMgr.EnsureWindow(WID_GUILDPOSITIONMANAGEWND));
      if (window && window->taxEdits[0]) {
        window->taxEdits[0]->SetText("100");  // cut to 10 by the game's two-digit field
        if (std::strcmp(window->taxEdits[0]->Text(), "100") != 0) window->taxEdits[0]->SetText("99");
        window->SendMsg(window->taxEdits[0], UM_COMMAND, ID_PAYRATE_EDIT, 0, 0, 0);
        Center(window);
      }
    } else {
      for (int i = 0; i < 2; ++i) {
        auto& member = g_guildInfo.m_members.emplace_back();
        member.accountId = 700 + i;
        member.characterId = 800 + i;
        g_playerNameDictionary->Set(member.characterId, i ? "Mia" : "Avery");  // where the window takes the names from
        member.positionId = rank.positionId;
        member.positionName = rank.name;
        member.level = 18 + i;
        member.head = 1;
        member.lastOfflineTime = i ? 0 : 1735732800;
      }
      Center(g_windowMgr.EnsureWindow(WID_GUILDMEMBERMANAGEWND));
    }
  }

  // The adventurer agency's board, with a few parties as its service would list them.
  void Agency() {
    if (g_adventurerAgencyMgr) {
      constexpr struct { const char *name, *memo; int low, high; } parties[] = {
        {"Avery", "Poring hunt at the south gate", 10, 25}, {"Mia", "Payon Cave, healer wanted", 15, 30},
        {"Finn", "Orc Dungeon, all welcome", 14, 40}, {"Lily", "Culvert for beginners", 8, 22}};
      for (const auto& party : parties) {
        auto& entry = g_adventurerAgencyMgr->entries.emplace_back();
        entry.characterName = party.name;
        entry.memo = party.memo;
        entry.minimumLevel = party.low;
        entry.maximumLevel = party.high;
        entry.type = 1;
        entry.accountId = entry.characterId = 900 + static_cast<unsigned>(g_adventurerAgencyMgr->entries.size());
        entry.tanker = entry.dealer = true;
      }
    }
    auto* board = g_windowMgr.EnsureWindow(WID_ADVENPARTYBOARDWND);
    if (board) board->SendMsg(nullptr, UM_REFRESH, 0, 0, 0, 0);
    Center(board);
  }

  void Mail() {
    auto* mail = static_cast<UIRodexComposeWnd*>(g_windowMgr.EnsureWindow(WID_RODEXCOMPOSEWND));
    if (!mail) return;
    mail->m_recipientEdit->SetText("Avery");
    mail->m_titleEdit->SetText("Supplies for the road");
    mail->m_zeny->SetText("10000");
    for (int i = 0; i < 3; ++i) g_session.mailAttachments[i] = AddItem(mail->m_items, 501 + i);
    Center(mail);
  }

  void Vending() {
    g_session.m_vendingSlotCount = 5;
    auto* shop = static_cast<UIMerchantShopMakeWnd*>(g_windowMgr.EnsureWindow(WID_MERCHANTSHOPMAKEWND));
    if (!shop) return;
    shop->titleEdit->SetText("Trading supplies");
    AddItem(shop->items, 505);
    shop->UpdateLayout();
    auto* price = shop->priceEdits[0];
    g_windowMgr.SetFocus(price);
    shop->editIndex = 0;
    shop->previousPriceLength = 0;
    price->SetText("1500000000");
    validating = true;
    shop->OnProcess();
    validating = false;
    Center(shop);
  }

  void Name(CGameMode* mode) {
    mode->EnsureNameBalloon(mode->nameBalloon);
    CActorNameCard card;
    card.name = "Preview";
    card.partyName = "Expedition";
    card.guildName = "Prontera Scouts";
    card.clanName = "Ranger";
    // The game writes the party and the guild only while this flag is off, which the server decides on Korea.
    const int service = g_serviceType;
    const bool shortNames = g_serviceFlag05;
    g_serviceType = ServiceKorea;
    g_serviceFlag05 = false;
    mode->nameBalloon->SetName(card, false, 0);
    g_serviceFlag05 = shortNames;
    g_serviceType = service;
    // As when the mouse is over the character: the game places it this frame, and drops it on one without this.
    mode->balloonActorId = g_session.m_aid;
    mode->isNameBalloonPlaced = 0;
  }

  // TranslateHotkey reads the physical Alt key asynchronously. Supply the translated Alt+E
  // chord only during this call; Ctrl+Alt itself is local to this worker's keyboard queue.
  bool enteringAltGr;
  decltype(&UIWindowMgr::TranslateHotkey) originalTranslate;
  struct AltGrPreview : UIWindowMgr {
    int Translate(int key, int data) {
      if (!enteringAltGr) return (this->*originalTranslate)(key, data);
      keyCode = key;
      modifierKey = VK_MENU;
      return HOTKEY_ASSIGN_CHECK_CONFLICT;
    }
  };

  void AltGr() {
    g_session.m_emotionHotkeys.resize(10);
    auto* window = static_cast<UIEmotionWnd*>(g_windowMgr.EnsureWindow(WID_EMOTIONWND));
    if (!window) return;
    Center(window, -130);
    auto* edit = window->m_edits[0];
    edit->SetText("");
    g_windowMgr.SetFocus(edit);
    BYTE saved[256];
    if (!GetKeyboardState(saved)) return;
    BYTE chord[256]{};
    chord[VK_CONTROL] = chord[VK_MENU] = 0x80;
    if (!SetKeyboardState(chord)) return;
    enteringAltGr = true;
    g_windowMgr.ProcessKeyDown('E', 0x120001, 1);
    enteringAltGr = false;
    SetKeyboardState(saved);
    WindowProc(hWnd, WM_CHAR, '@', 1);
    if (auto* inventory = g_windowMgr.LookupWindow(WID_ITEMWND)) Center(inventory, 200);
  }

  void Cutin(CGameMode* mode) {
    // The local client supplies the Kafra illustrations. Do not send missing files to Load().
    for (const char* file : {"kafra_01.bmp", "kafra_02.bmp", "kafra_03.bmp", "kafra_04.bmp", "kafra_05.bmp", "kafra_06.bmp"}) {
      if (!ResourceMgr::Instance().Exists(std::string("유저인터페이스\\Illust\\") + file)) continue;
      mode->SendMsg(MM_SHOW_IMAGE, reinterpret_cast<int>(file), ILLUSTRATION_BOTTOM_LEFT_INSET, 0, 0);
      Center(g_windowMgr.EnsureWindow(WID_ITEMWND), 180);
      return;
    }
    log->Log("%s: this client has no Kafra picture", kOwner);
  }

  // `due`: when this step was planned, from which the next one is.
  void UiTweaks(CGameMode* mode, bool first, unsigned due, unsigned& next) {
    if (Edited("RodexTax")) Mail();
    else if (Edited("GuildExpLimit") || Edited("HideZeroLastLogin")) Guild();
    else if (Edited("EnglishArrows")) {
      // Wider than the scene: its right part, with the arrow keys.
      if (auto* guide = g_windowMgr.EnsureWindow(WID_HOTKEYGUIDEWND)) Focus(guide, guide->geometry.width - Width() / 2 + 8, guide->geometry.height / 2);
    }
    else if (Edited("ChatAltGr")) {
      LiveInfo("hint.keys.altgr", "");
      AltGr();
    }
    else if (Edited("VendingLimit")) Vending();
    else if (Edited("PlainNameBrackets")) {
      Name(mode);
      next = due;  // on every frame
    } else if (Edited("SkillShoutSuffix")) {
      mode->SendMsg(MM_MAKE_SKILL_USED_MSG, SM_BASH, reinterpret_cast<int>(mode->scene->player), g_session.m_aid, 0);
      next = due + 2600;
    } else if (Edited("MvpDropIdentified")) {
      ITEM_INFO prize;
      prize.SetItemId(2201);
      prize.identified = 0;
      const char* suffix = LookupMessage(MSI_YOU_RECEIVE_MVP_ITEM2);
      const std::string name = prize.DisplayName(0);
      const std::string line = LookupMessage(MSI_YOU_RECEIVE_MVP_ITEM) + name + suffix;
      // The line and colour of CGameMode::ReceiveMvpItem, which the exe inlines.
      OpenChatWindow();
      g_windowMgr.SendNotice(UIM_PUSHINTOCHATHISTORY, reinterpret_cast<std::intptr_t>(line.c_str()), 0xFFFF00, 0, 0, 0);
    } else if (Edited("EmoteCoin")) {
      Center(g_windowMgr.EnsureWindow(WID_CASHEMOTIONLISTWND), -170);
      if (g_cashEmotionMgr) {
        auto& coin = AddItem(g_session.m_inventoryItems, g_cashEmotionMgr->purchaseItemId);
        if (auto* item = g_windowMgr.EnsureWindow(WID_ITEMCOLLECTIONWND)) {
          item->SendMsg(nullptr, UM_ITEMEXPLANATION, reinterpret_cast<std::intptr_t>(&coin), 0, 0, 0);
          Center(item, 190);
        }
      }
    } else if (Edited("CloseCutinOnEsc")) {
      if (first) {
        LiveInfo("hint.keys.esc", "");
        Cutin(mode);
        if (g_windowMgr.illustWnd) next = due + 2000;
      } else if (!UserInControl()) g_windowMgr.ProcessFixedKey(VK_ESCAPE, 1);
    } else if (Edited("AgencyLevelsBelow") || Edited("AgencyLevelsAbove")) Agency();
    else {
      Mail();
      Guild();
      SideBySide(g_windowMgr.LookupWindow(WID_RODEXCOMPOSEWND), g_windowMgr.LookupWindow(WID_GUILDMEMBERMANAGEWND));
    }
  }

  // The booking windows ask the service's ExternalSettings for regions. A client whose script lacks
  // queryRegionInfo shows a modal Lua error, so never open them without it.
  bool LuaFunction(const char* name) {
    lua_State* state = g_session.m_hotkeyScript ? g_session.m_hotkeyScript->GetState() : nullptr;
    if (!state) return false;
    lua_getglobal(state, name);
    const bool defined = lua_isfunction(state, -1);
    lua_pop(state, 1);
    return defined;
  }

  // One region with one map, for a client whose ExternalSettings has none. A nil name ends the window's loops.
  int RegionInfo(lua_State* state) {
    const bool found = lua_tonumber(state, 1) == 1;
    lua_pushnumber(state, found ? 1 : 0);
    if (found) lua_pushstring(state, "Rune-Midgarts");
    else lua_pushnil(state);
    return 2;
  }
  int MapInfo(lua_State* state) {
    const bool found = lua_tonumber(state, 1) == 1 && lua_tonumber(state, 2) == 1;
    lua_pushnumber(state, 0);
    lua_pushnumber(state, 0);
    if (found) lua_pushstring(state, "Prontera");
    else lua_pushnil(state);
    for (int i = 0; i < 3; ++i) lua_pushnumber(state, 0);
    return 6;
  }
  bool regionsAdded;
  void AddRegions(bool add) {
    if (add == regionsAdded) return;
    lua_State* state = g_session.m_hotkeyScript ? g_session.m_hotkeyScript->GetState() : nullptr;
    if (!state) return;
    if (add) lua_pushcfunction(state, RegionInfo);
    else lua_pushnil(state);
    lua_setglobal(state, "queryRegionInfo");
    if (add) lua_pushcfunction(state, MapInfo);
    else lua_pushnil(state);
    lua_setglobal(state, "queryMapInfo");
    regionsAdded = add;
  }

  void Booking() {
    if (!LuaFunction("queryRegionInfo")) AddRegions(true);
    if (!LuaFunction("queryRegionInfo")) return;
    auto* party = static_cast<UISeekPartyListWnd*>(g_windowMgr.EnsureWindow(WID_SEEKPARTYLISTWND));
    if (!party) return;
    Center(party, 25);  // the names of the open job list across the middle of the scene
    int category = 2;
    for (int i = 2; i <= 8; ++i) {
      const auto& jobs = party->m_jobOptions[i];
      if (std::any_of(jobs.begin(), jobs.end(), [](const auto& job) { return job.empty(); })) {
        category = i;
        break;
      }
    }
    party->m_jobCategoryCombo->Select(category);
    party->SelectJobCategory(category);
    party->m_jobCombo->dropdownHeight = 210;
    party->m_jobCombo->OnLBtnUp(0, 0);
  }

  void Dialogue(CGameMode* mode, bool coded = false) {
    constexpr int npc = 7001;
    if (auto* dialog = g_windowMgr.EnsureWindow(WID_SAYDIALOGWND)) {
      const char* lines[] = {"[Kafra Employee]", "Welcome to ^3059B5Prontera^000000!", "We can store your belongings, save your location or send you to another town.",
                             "Travel fees depend on your destination.", "Do you have a Kafra ticket?", "Please choose a service below."};
      for (const char* line : lines) dialog->SendMsg(nullptr, UM_SETSAYDIALOG, reinterpret_cast<std::intptr_t>(line), npc, 0, 0);
    }
    constexpr char options[] = "Save position:Open storage:Rent a cart:^2255CCTravel^000000 to ^2255CCGeffen^000000:Payon:Morroc:Service guide:Cancel";
    // One option with a code per word: its letters are few, its characters many.
    constexpr char colors[] = "Save position:^CC2222Go ^22AA22to ^2255CCGeffen ^CC7700by ^8833CCthe ^CC2222west ^22AA22gate^000000:Payon:Cancel";
    static_assert(sizeof(colors) <= sizeof(options));
    // ZC_MENU_LIST length includes its terminating NUL. The receiver builds the real choice window.
    struct Menu { std::uint16_t type, length; int id; char text[sizeof(options)]; } menu{0xb7, 8 + sizeof(options), npc, {}};
    if (coded) {
      menu.length = 8 + sizeof(colors);
      std::memcpy(menu.text, colors, sizeof(colors));
    } else std::memcpy(menu.text, options, sizeof(options));
    mode->ReceiveMenuList(reinterpret_cast<const unsigned char*>(&menu));
  }

  // Where the NPC windows were before the demo moved them: the session keeps both placements from scene to scene.
  bool placementsSaved;
  ChooseWndInfo savedMenu;
  SayDialogWndInfo savedDialog;
  void RestorePlacements() {
    if (!placementsSaved) return;
    placementsSaved = false;
    // Windows still open store their place once more when the next scene deletes them.
    if (auto* menu = g_windowMgr.choose3Wnd) menu->m_placement = nullptr;
    if (auto* dialog = g_windowMgr.sayDialogWnd) dialog->m_placement = nullptr;
    g_windowMgr.chooseWndInfo = savedMenu;
    g_windowMgr.sayDialogWndInfo = savedDialog;
  }

  // Each call is the next step. The first opens the dialog; the later ones do what the edited setting is about.
  unsigned NpcLayout(CGameMode* mode, int step) {
    if (step == 0) {
      placementsSaved = true;
      savedMenu = g_windowMgr.chooseWndInfo;
      savedDialog = g_windowMgr.sayDialogWndInfo;
      Dialogue(mode);
      if (Edited("ScrollWithMenu")) {
        // Enough text for the wheel to have somewhere to go.
        LiveInfo("hint.wheel.npc", "");
        const char* lines[] = {"Storage costs 40 zeny each time you open it.", "A cart is for merchants only.", "Your save point is where you return after a defeat.",
                               "Geffen lies to the west, past the bridge.", "Payon is hidden in the forest to the south-east.", "Morroc stands in the desert to the south-west.",
                               "Alberta is the port for every ship to the islands.", "Izlude is a short walk from the south gate."};
        if (auto* dialog = g_windowMgr.sayDialogWnd)
          for (const char* line : lines) dialog->SendMsg(nullptr, UM_SETSAYDIALOG, reinterpret_cast<std::intptr_t>(line), 7001, 0, 0);
        return UINT_MAX;
      }
      return 1200;
    }
    if (UserInControl()) return UINT_MAX;
    if (Edited("KeepPosition")) {
      // Left at the bottom right after growing to its options, closed, then opened by the NPC again.
      if (step % 2) {
        if (auto* menu = g_windowMgr.choose3Wnd) {
          menu->Move(Width() - menu->geometry.width - 40, Height() - menu->geometry.height - 40);
          menu->StoreInfo();
        }
        return 900;
      }
      g_windowMgr.CloseWindow(WID_CHOOSEWND);
      g_windowMgr.CloseWindow(WID_SAYDIALOGWND);
      Dialogue(mode);
      return 2600;
    }
    return UINT_MAX;
  }

  bool EditsCost() { return Edited("GoldCost") || Edited("SilverCost") || Edited("BronzeCost"); }

  // The player's coins go from 0 to 12, one at a time: Start lights up when they reach the cost.
  void CountCoins(int coins) {
    auto* wheel = g_windowMgr.roulletteWnd;
    if (!g_rouletteMgr || !wheel) return;
    g_rouletteMgr->SetPoints(Edited("GoldCost") ? coins : 0, Edited("SilverCost") ? coins : 0, Edited("BronzeCost") ? coins : 0);
    // The window only ever brings the button in; put it back where a new window has it.
    if (coins == 0) wheel->m_startButton->Move(-100, -100);
    wheel->Invalidate();
  }

  void Roulette() {
    if (!g_rouletteMgr) return;
    g_rouletteMgr->Reset();
    if (EditsCost()) g_rouletteMgr->SetPoints(0, 0, 0);
    else g_rouletteMgr->SetPoints(12, 9, 1);
    for (short row = 0; row < 7; ++row) {
      for (short column = 0; column < 9 - row; ++column) {
        RouletteSlot slot;
        slot.row = row;
        slot.column = column;
        slot.itemId = supplies[2 * row + column];
        slot.count = row + 1;
        g_rouletteMgr->AddItem(slot);
      }
    }
    g_windowMgr.EnsureWindow(WID_ROULLETTEWND);
  }

  // One long-lived line of the game's own bold text, as an achievement's: the dialogs have none.
  void BoldText(CGameMode* mode) {
    mode->achievementBalloonTick = timeGetTime();
    if (mode->achievementBalloon) return;
    auto* balloon = mode->achievementBalloon = new UIAchBalloonText();
    balloon->CreateWithSize(Width(), 50);
    g_windowMgr.AddRenderedAtBack(balloon);
    balloon->WrapText("Achievement complete: First steps", 72);
    balloon->m_fontHeight = 20;
    balloon->m_textColor = 0xFFFFFF;
    balloon->m_outlineColor = 0;
    balloon->Move(0, 8);
  }

  // A speech balloon in one of the game's custom fonts, from a Russian client: the letters are Cyrillic only when the
  // font uses that service's charset.
  void CustomFontText(CGameMode* mode) {
    const auto font = g_session.chatFont;
    const int service = g_serviceType;
    g_session.chatFont = TEXT_FONT_STYLE_RIX_SQUIRREL;
    mode->scene->player->render.font = TEXT_FONT_STYLE_RIX_SQUIRREL;
    g_serviceType = ServiceRussia;
    Say(mode, "Preview : Prontera, \xCF\xF0\xE8\xE2\xE5\xF2!");
    if (auto* balloon = mode->scene->player->actorWindows[0]) balloon->Update(0);
    g_serviceType = service;
    g_session.chatFont = font;
  }

  // Each call is the next step; returns the time until the one after it.
  unsigned FontText(CGameMode* mode, bool first) {
    if (Edited("TrueTypeFonts") || Edited("CustomFontsCharset")) {
      CustomFontText(mode);
      return 2600;
    }
    if (Edited("Charset") || Edited("TextLanguage")) {
      // The same bytes are other letters in each character set.
      LiveInfo("font.sample", "@font.letters");
      Message("Letters", "Prontera 0123456789\n\xC0\xC1\xC2\xC3\xC4\xC5 \xC8\xC9\xCA\xCB \xE0\xE1\xE2\xE3\xE4\xE5 \xE8\xE9\xEA\xEB");
      return UINT_MAX;
    }
    if (Edited("CodePage")) {
      // As the game reads a name from its UTF-8 files.
      LiveInfo("font.sample", "@font.names");
      const std::string text = FromUtf8("Caf\xC3\xA9 \xC3\x89t\xC3\xA9 Ni\xC3\xB1o", g_textCodePage);
      Message("Names", text.c_str());
      return UINT_MAX;
    }
    if (first) {
      Dialogue(mode);
      if (auto* dialog = g_windowMgr.sayDialogWnd) dialog->Move(16, Height() - dialog->geometry.height - 16);
      if (auto* menu = g_windowMgr.choose3Wnd) menu->Move(Width() - menu->geometry.width - 16, Height() - menu->geometry.height - 16);
    }
    BoldText(mode);
    return 500;
  }

  // The banner of a Korean map name on an English client, whose font has no Korean letters: garbled without the plugin.
  void KoreanBanner() {
    auto* info = g_mapInfoMgr ? g_mapInfoMgr->FindMapInfo("prontera.rsw") : nullptr;
    if (!info) return;
    const auto sign = info->m_sign;
    const int service = g_serviceType;
    const signed char language = g_language;
    LiveInfo("banner.name", "@banner.korean");
    info->m_sign = {"The Capital of Rune-Midgarts", "\xC7\xC1\xB7\xD0\xC5\xD7\xB6\xF3"};
    g_serviceType = ServiceAmerica;
    g_language = LANGUAGE_ENGLISH;
    g_mapInfoMgr->ShowMapName("prontera.rsw");
    g_language = language;
    g_serviceType = service;
    info->m_sign = sign;
  }

  // Items on the ground: smaller on screen than the game's least click area, unlike the characters around them.
  void GroundItems(CGameMode* mode) {
#pragma pack(push, 1)
    struct {
      std::uint16_t type = ID_ZC_ITEM_ENTRY;
      std::uint32_t aid;
      int item;
      unsigned char identified = 1;
      std::int16_t x, y, amount = 1;
      unsigned char subX = 6, subY = 6;
    } packet;
#pragma pack(pop)
    static_assert(sizeof(packet) == 0x13);
    const auto& header = Replay::Instance().header;
    constexpr struct { int item, x, y; } drops[] = {{501, 3, -3}, {909, 0, -4}, {512, 4, 0}, {4001, -3, -5}, {713, 5, -5}};
    packet.aid = 0x7f000100;
    // The camera looks along the diagonal: (y, x) is the same place on the other half of the picture.
    for (const auto& drop : drops) {
      for (const bool mirrored : {false, true}) {
        ++packet.aid;
        packet.item = drop.item;
        packet.x = static_cast<std::int16_t>(header.cellX + (mirrored ? drop.y : drop.x));
        packet.y = static_cast<std::int16_t>(header.cellY + (mirrored ? drop.x : drop.y));
        mode->ReceiveItemEntry(reinterpret_cast<const unsigned char*>(&packet));
      }
    }
  }

  // An actor standing at this offset from the player.
  void Place(CGameMode* mode, unsigned char type, unsigned aid, short job, int dx, int dy, const char* name) {
    const auto& header = Replay::Instance().header;
    const int x = header.cellX + dx, y = header.cellY + dy;
    const unsigned char position[] = {static_cast<unsigned char>(x >> 2), static_cast<unsigned char>(((x & 3) << 6) | (y >> 4)),
                                      static_cast<unsigned char>(((y & 15) << 4) | 3)};
    mode->SpawnStandingActor(type, aid, 0, 200, 0, 0, 0, job, type == PC_TYPE ? 1 : 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                          type == PC_TYPE ? 1 : 0, position, 1, 1, PCSTATE_STAND, 1, 0, -1, -1, 0, name, type == PC_TYPE ? job : 0);
  }

  // The hourly notice, as CGameMode::ProcessIncomingPackets posts it.
  void PostPlayTime(CGameMode* mode) {
    if (auto* balloon = mode->EnsureBroadcastBalloon()) {
      BroadcastBalloonMessage notice;
      notice.lines.emplace_back("1 \xBD\xC3\xB0\xA3\xC0\xCC \xB0\xE6\xB0\xFA\xC7\xDF\xBD\xC0\xB4\xCF\xB4\xD9.", 0x62B0FF);
      notice.lines.emplace_back("\xB0\xFA\xB5\xB5\xC7\xD1 \xB0\xD4\xC0\xD3\xC0\xCC\xBF\xEB\xC0\xBA \xC1\xA4\xBB\xF3\xC0\xFB\xC0\xCE "
                                "\xC0\xCF\xBB\xF3\xBB\xFD\xC8\xB0\xBF\xA1 \xC1\xF6\xC0\xE5\xC0\xBB \xC1\xD9 \xBC\xF6 "
                                "\xC0\xD6\xBD\xC0\xB4\xCF\xB4\xD9.", 0x62B0FF);
      balloon->AddMessage(0, notice);
    }
  }

  // Korean words the exe writes itself, where players meet them: the title of the game's questions, and the hourly
  // notice above them. The same question on both sides of the middle, where the manager's slider starts.
  void KoreanWords(CGameMode* mode) {
    for (const int offset : {-175, 175}) Message("\xB8\xDE\xBD\xC3\xC1\xF6", LookupMessage(MSI_DO_YOU_REALLY_WANT_TO_QUIT), offset, 60);
    PostPlayTime(mode);
  }

  void Rewrite(UIWindow*, bool, int&, int&, const char*& text, void*) {
    if (Is(text, "Poring")) text = "Poring (Lv. 1)";
  }

  // The game's own error boxes are Windows ones, which a hidden worker cannot show: keep what one says for a game window.
  decltype(&::MessageBoxA) originalBox;
  bool raising;
  std::string raised, raisedCaption;
  UINT raisedType;
  int WINAPI KeepMessageBox(HWND window, LPCSTR text, LPCSTR caption, UINT type) {
    if (!raising) return originalBox(window, text, caption, type);
    raised = text ? text : "";
    raisedCaption = caption ? caption : "Error";
    raisedType = type;
    return IDOK;
  }
  void ReportError(bool shown) { LiveInfo("error.box", shown ? "@error.shown" : "@error.hidden"); }

  // Each error is raised by the game's own code, from a script or a file that does not exist.
  void GameError() {
    if (Edited("EntryQueue")) {
      LiveInfo("error.box", "@error.never");
      return;
    }
    raised.clear();
    raising = true;
    if (Edited("Lua")) {
      LiveInfo("error.cause", "@error.lua");
      CLuaInstance script;
      script.Execute("PreviewMissingFunction");
    } else {
      const bool palette = Edited("Palette");
      LiveInfo("error.cause", palette ? "@error.palette" : "@error.file");
      auto& resources = ResourceMgr::Instance();
      const int type = resources.FindType(palette ? "pal" : "wav");
      if (type >= 0) resources.m_prototypes[type]->Load(palette ? "preview_missing.pal" : "preview_missing.wav");
    }
    raising = false;
    ReportError(!raised.empty());
    if (!raised.empty()) Message(raisedCaption.c_str(), raised.c_str());
  }

  void TextHooks() {
    const auto dll = GetModuleHandleA("TextDrawHooks.dll");
    if (dll) {
      auto add = reinterpret_cast<decltype(&TextDrawHooks_AddRewriter)>(GetProcAddress(dll,
          "?TextDrawHooks_AddRewriter@@YA_NP6AXPAVUIWindow@@_NAAH2AAPBDPAX@Z4@Z"));
      if (add) add(Rewrite, nullptr);
    }
    Message("Poring", "A small pink monster found outside Prontera.");
  }

  decltype(&::MessageBeep) originalBeep;
  bool beeped;
  bool beepsSilenced;
  UINT beepType;
  BOOL WINAPI HearBeep(UINT type) {
    if (raising) {
      beeped = true;
      beepType = type;
    }
    return beepsSilenced ? TRUE : originalBeep(type);
  }

  // A warning from the game's own error dialog function: MessageBoxes decides what is left of it.
  void MessagePolicy() {
    raised.clear();
    beeped = false;
    raising = true;
    ShowErrorDialog("Audio System Init Failed", MB_OK | MB_ICONWARNING);
    raising = false;
    const bool shown = !raised.empty();
    LiveInfo("box.shown", shown ? "@box.yes" : "@box.no");
    if (shown) {
      const char* icon = "@box.plain";
      switch (raisedType & MB_ICONMASK) {
      case MB_ICONHAND: icon = "@box.error"; break;
      case MB_ICONQUESTION: icon = "@box.question"; break;
      case MB_ICONEXCLAMATION: icon = "@box.warning"; break;
      case MB_ICONASTERISK: icon = "@box.information"; break;
      }
      LiveInfo("box.icon", icon);
      Message(raisedCaption.c_str(), raised.c_str());
    }
    if (beeped) {
      const char* sound = "@box.beep";
      switch (beepType) {
      case MB_OK: sound = "@box.default"; break;
      case MB_ICONHAND: sound = "@box.error"; break;
      case MB_ICONQUESTION: sound = "@box.question"; break;
      case MB_ICONEXCLAMATION: sound = "@box.warning"; break;
      case MB_ICONASTERISK: sound = "@box.information"; break;
      }
      LiveInfo("box.sound", sound);
    }
  }

  // The guild request leaves only for a name the client accepts.
  decltype(&CConnection::Send) originalSend;
  struct LocalChat : CConnection {
    bool Capture(int bytes, const void* data) {
      if (limitScene && bytes >= 2) {
        std::uint16_t type;
        std::memcpy(&type, data, sizeof(type));
        if (type == ID_CZ_REQ_MAKE_GUILD) LiveInfo("name.result", "@name.accepted");
      }
      return (this->*originalSend)(bytes, data);
    }
  };

  void GuildName() {
    auto* window = static_cast<UICreateGuildWnd*>(g_windowMgr.EnsureWindow(WID_CREATEGUILDWND_MODE_0));
    if (!window) return;
    OpenChatWindow();  // where the game says why it refuses a name
    LiveInfo("hint.keys.guild", "");
    Center(window, 0, -75);
    window->m_nameEdit->SetText("Prontera Scouts");
    window->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
  }

  // A public line in the Berserk state, as the player writes it.
  void Berserk(CGameMode* mode, int step) {
    if (!step) {
      g_activeSkillEffects.push_back({EFST_BERSERK, 0, 0, 0, 0, 0, 0});
      OpenChatWindow();
      LiveInfo("hint.keys.chat", "");
    }
    const bool sent = SendPublicLine(mode, step % 2 ? "I need a healer!" : "Berserk is active! Cover me!");
    LiveInfo("berserk.chat", sent ? "@berserk.sent" : "@berserk.blocked");
  }

  // The World View, and the numbers of the setting: the plugin keeps their windows from opening.
  void BlockedWindows() {
    LiveInfo("window.map", g_windowMgr.EnsureWindow(WID_ROMAPWND) ? "@window.open" : "@window.blocked");
    if (!GetModuleHandleA("HideWindows.dll")) return;
    std::string blocked;
    for (int i = 0, count = log->SettingCount("HideWindows", "WindowIds"); i < count; ++i) {
      const int id = static_cast<int>(log->SettingItemInt("HideWindows", "WindowIds", i));
      if (!g_windowMgr.EnsureWindow(id)) blocked += (blocked.empty() ? "" : ", ") + std::to_string(id);
    }
    if (!blocked.empty()) LiveInfo("window.numbers", blocked.c_str());
  }

  void PlayTime(CGameMode* mode) {
    // Replay skips the network branch that normally posts this message. The plugin's packet hook
    // still marks the hour as seen. Only deliver the notice if that hook left it pending.
    const bool hidden = g_playTimeNoticeHours != 0;
    LiveInfo("notice.playtime", hidden ? "@notice.hidden" : "@notice.shown");
    if (hidden) return;
    PostPlayTime(mode);
    // Below the hourly banner, which covers the notice's own place on a screen as small as the preview's.
    if (mode->broadcastBalloon) mode->broadcastBalloon->Move(0, 165);
  }

  // How much of the game's screen a scene needs, in game pixels; the rest of the window is room to show it larger.
  // {0, 0}: the preview's own size, for scenes about the whole screen or the world.
  struct Area { int width, height; };
  Area SceneArea(const char* plugin) {
    if (Is(plugin, "ApBarAllJobs")) return {620, 398};  // the window above the character and its own gauge
    if (Is(plugin, "DisableDoram")) return {460, 345};
    if (Is(plugin, "BalloonText")) {
      return std::strncmp(setting, "CharInfo", 8) == 0 ? Area{420, 315} : Area{480, 308};
    }
    // The chat scenes: wide enough for a detached chat and a whisper window side by side.
    for (const char* chat : {"AllianceChatKey", "ChatBoxLimits", "ChatColors", "ChatFilters", "ChatRepeat", "ChatWindowStyle",
                             "GrfSlashCommand", "PetTalkMarker", "SlashCommands"})
      if (Is(plugin, chat)) return {620, 398};
    if (Is(plugin, "BerserkChat")) return {620, 398};
    if (Is(plugin, "KoreanNotices")) return {620, 398};
    if (Is(plugin, "BookingJobFilter")) return {600, 385};
    if (Is(plugin, "CaseInsensitiveSearch")) return {760, 560};
    if (Is(plugin, "CashShop")) {
      if (Edited("MoveIcon") || Edited("IconX") || Edited("IconY")) return {598, 383};
      if (Edited("PreviewInShop") || Edited("PreviewInTrader")) return {400, 256};
      if (Edited("RememberTab")) return {760, 560};
      return setting[0] ? Area{540, 346} : Area{760, 560};
    }
    if (Is(plugin, "ExpBars")) return {400, 256};
    if (Is(plugin, "Fonts")) return {680, 436};
    if (Is(plugin, "GoldPcPoints") || Is(plugin, "IgnoreErrors") || Is(plugin, "MessageBoxes") || Is(plugin, "TextDrawHooks")) return {400, 256};
    if (Is(plugin, "HideFeatures")) return Edited("GravityImages") ? Area{0, 0} : Area{760, 560};
    // Room around the 640 x 497 window: near an edge the game snaps it there, and the wheel's marker misses its cells.
    if (Is(plugin, "Roulette")) return {700, 540};
    if (Is(plugin, "InputLimits")) return Edited("GuildNameSpaces") ? Area{620, 398} : Area{640, 480};
    if (Is(plugin, "InventoryWindow")) return {700, 449};
    if (Is(plugin, "ItemDescription")) return {560, 256};
    if (Is(plugin, "MenuButtons")) return {400, 256};
    // Wide enough for the centred dialog to be clearly apart from the game's place, and for the whole menu below it.
    if (Is(plugin, "NpcDialogLayout") || Is(plugin, "NpcSelectMenu")) return {900, 577};
    if (Is(plugin, "NumberFormats")) return {610, 392};
    if (Is(plugin, "ShortcutWindow")) return {620, 398};
    if (Is(plugin, "TranslateText")) return {700, 449};
    if (Is(plugin, "WindowButtons")) return {660, 465};
    if (Is(plugin, "UiTweaks")) return setting[0] ? Area{720, 462} : Area{830, 533};  // two windows side by side
    return {0, 0};
  }
}

void SilenceBeeps(bool on) { beepsSilenced = on; }

bool InstallInterfaceDemo(const RoHostApi* host) {
  log = host;
  // The header's inline copy would have its own empty static in this DLL.
  renderHolder = reinterpret_cast<decltype(renderHolder)>(host->Resolve("?GetRenderSystemHolder@@YAPAURenderSystemHolder@@XZ"));
  return ro::HookVirtual<&CGameMode::SendMsg>(host, &FlagPreview::Event, originalEvent, kOwner) &&
         ro::Hook(host, &CConnection::Send, &LocalChat::Capture, originalSend, kOwner) &&
         ro::Hook(host, &CView::Smooth, &RaisedView::SmoothRaised, originalSmooth, kOwner) &&
         ro::HookSystem(host, "user32.dll", "MessageBoxA", &KeepMessageBox, originalBox, kOwner) &&
         ro::HookSystem(host, "user32.dll", "MessageBeep", &HearBeep, originalBeep, kOwner) &&
         ro::HookSystem(host, "advapi32.dll", "RegCreateKeyExA", &OpenShopKey, originalCreateKey, kOwner) &&
         ro::HookSystem(host, "advapi32.dll", "RegSetValueExA", &KeepTab, originalSetValue, kOwner) &&
         ro::HookSystem(host, "advapi32.dll", "RegQueryValueExA", &ReadTab, originalQueryValue, kOwner) &&
         ro::HookVirtual<&UIChangeNameWnd::SendMsg>(host, &RenameCheck::SendMsgDetour, originalRename, kOwner) &&
         ro::Hook(host, &UIWindowMgr::TranslateHotkey, &AltGrPreview::Translate, originalTranslate, kOwner) &&
         ro::HookVirtual<&CLoginMode::SendMsg>(host, &LoginCheck::Check, originalLogin, kOwner) &&
         ro::Hook(host, &UILoginWnd::SaveLogin, &LoginForm::Save, originalSave, kOwner) &&
         ro::Hook(host, &UIWindowMgr::CloseWindow, &NamePreview::Close, originalClose, kOwner) &&
         ro::Hook(host, &UIWindowMgr::Confirm, &NamePreview::ConfirmName, originalConfirm, kOwner) &&
         ro::Hook(host, &UIWindowMgr::DrawWindows, &PickPreview::DrawPicksAndWindows, originalDraw, kOwner);
}

FlagService::FlagService() : m_service(g_serviceType) { g_serviceType = ServiceKorea; }
FlagService::~FlagService() { g_serviceType = m_service; }

void StartInterfaceDemo(const char* plugin) {
  if (GetEnvironmentVariableA("RO_PREVIEW_SETTING", setting, sizeof(setting)) >= sizeof(setting)) setting[0] = 0;
  started = false;
  shopScene = Is(plugin, "CashShop") || Is(plugin, "HideFeatures") || Is(plugin, "CaseInsensitiveSearch");
  keptTab = 0;
  limitScene = Is(plugin, "InputLimits");
  heldScene = Is(plugin, "ShortcutWindow") && Edited("RepeatHeldKeys");
  next = talkAt = 0;
  step = uses = 0;
  RestorePlacements();
  AddRegions(false);
  FillSlots(false);
  g_session.m_mileageWndActive = 0;  // set by GoldPcPoints' window: the game opens it again on every map
  if (g_adventurerAgencyMgr) g_adventurerAgencyMgr->entries.clear();
  drawingPicks = Is(plugin, "ClickArea");
  const Area area = SceneArea(plugin);
  CloseView(area.width, area.height);
  viewDistance = 0;
  viewTilt = 22;
  viewRise = 0;
  if (Is(plugin, "FlagEmotes")) viewDistance = 150, viewRise = 14;
  else if (Is(plugin, "ClickArea")) viewDistance = 200, viewTilt = 45;
  else if (Is(plugin, "GuildFlags")) viewDistance = 285, viewRise = 12;  // the whole banner
  // What the previous demo left where CLoginMode::Initialize does not reset it. Its UIWindowMgr::DestroyAllWindows deletes the
  // rename window without clearing changeNameWnd, since the game never leaves the login screen with that window open.
  g_windowMgr.CloseWindow(WID_CHANGENAMEWND);
  std::erase_if(g_activeSkillEffects, [](const ActiveSkillEffect& effect) { return effect.id == EFST_BERSERK; });
  s_hourlyBannerState = 0;
  s_hourlyBannerAlpha = 0;
  if (const auto dll = GetModuleHandleA("TextDrawHooks.dll")) {
    const auto remove = reinterpret_cast<decltype(&TextDrawHooks_RemoveRewriter)>(GetProcAddress(dll,
        "?TextDrawHooks_RemoveRewriter@@YA_NP6AXPAVUIWindow@@_NAAH2AAPBDPAX@Z4@Z"));
    if (remove) remove(Rewrite, nullptr);
  }
}

void InterfaceLoginDemo(const char* plugin) {
  if (!Is(plugin, "DisableDoram") && !Is(plugin, "InputLimits") && !Is(plugin, "BalloonText")) return;
  if (auto* login = static_cast<UILoginWnd*>(g_windowMgr.LookupWindow(WID_LOGINWND))) {
    if (Is(plugin, "InputLimits") && (Edited("Username") || Edited("Password"))) {
      login->idEdit->SetText(Edited("Username") ? "Mia" : "Preview");
      login->passwordEdit->SetText(Edited("Password") ? "abc" : "sample");
      LiveInfo("hint.keys.login", "");
      validating = true;
      login->SendMsg(nullptr, UM_COMMAND, ID_LOGIN, 0, 0, 0);
      validating = false;
      return;
    }
    login->Show(0);
    if (login->backgroundWindow) login->backgroundWindow->Show(0);  // a window of its own
  }
  if (Is(plugin, "BalloonText")) {
    auto* login = g_modeMgr.GetLoginMode();
    if (!login) return;
    auto& novice = login->characters[0];
    novice = {};
    novice.gid = 2;
    novice.level = 18;
    novice.jobLevel = 7;
    novice.head = 1;
    novice.hp = novice.maxHp = 480;
    novice.sp = novice.maxSp = 98;
    novice.exp = 17450;
    if (Edited("CharInfoColorCodes")) std::memcpy(novice.name, "^66CCFFPreview", sizeof("^66CCFFPreview"));
    else std::memcpy(novice.name, "Preview", sizeof("Preview"));
    for (auto& stat : novice.stats) stat = 9;
    login->characterCount = g_session.characterCount = 1;
    if (auto* select = static_cast<UISelCharForUServerWnd*>(g_windowMgr.EnsureWindow(WID_SELCHARFORUSERVERWND)))
      select->UpdateCharInfoBalloon(68, 160, 0xFFFFFF);
  } else if (Is(plugin, "DisableDoram")) {
    Focus(g_windowMgr.EnsureWindow(WID_NEWMAKECHARWND), 200, 230);  // the two races, on its left
  } else if (auto* rename = static_cast<UIChangeNameWnd*>(g_windowMgr.EnsureWindow(WID_CHANGENAMEWND))) {
    rename->SendMsg(nullptr, UM_SETINFO, reinterpret_cast<std::intptr_t>(&g_charInfo), 0, 0, 0);
    // Bj\xF8rn in the client's Korean codepage, which has no accented Latin letters.
    rename->m_edit->SetText(Edited("NonAsciiNames") ? "Bj\xA9\xAArn" : "Mia");
    Center(rename, 0, -90);
    LiveInfo("hint.keys.name", "");
    validating = true;
    rename->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
    validating = false;
  }
}

void InterfaceDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs) {
  static unsigned last;
  if (elapsedMs < last) StartInterfaceDemo(plugin);  // the scene restarted
  last = elapsedMs;
  KeepView(elapsedMs);
  if (!mode->scene || !mode->scene->player || elapsedMs < next) return;
  const bool first = !started;
  started = true;
  // Steps follow their plan, not the frame they ran in: two clients side by side stay at the same step, and one that
  // was ready later catches up. The refreshes of a window that does not change just follow the frames.
  const unsigned due = next;
  next = UINT_MAX;
  if (first) {
    Stats();
    ShowHud(plugin);
  }
  if (Is(plugin, "ExpBars")) {
    // Progress within one level, never near empty: the bars' colours stay visible at any moment.
    g_session.m_exp = 24000LL * (55 + elapsedMs / 200 % 41) / 100;
    g_session.m_jobExp = 3600LL * (45 + elapsedMs / 240 % 41) / 100;
    if (auto* info = g_windowMgr.basicInfoWnd) {
      if (first && std::strncmp(setting, "BottomBar", 9) != 0) Center(info);
      else if (first) info->Show(0);
      // The bars keep their own copy, which the game sets when the server sends new experience.
      info->baseExpBar->SetValues(g_session.m_exp, g_session.m_nextExp);
      info->jobExpBar->SetValues(g_session.m_jobExp, g_session.m_nextJobExp);
      info->Invalidate();
    }
    next = elapsedMs - elapsedMs % 40 + 40;  // both bars change on multiples of 40 ms
  } else if (Is(plugin, "ApBarAllJobs")) {
    mode->SendMsg(mode->playerGaugeWindow ? MM_REFRESH_PLAYERGAGE : MM_TOGGLE_PLAYERGAGE, 0, 0, 0, 0);
    if (auto* info = g_windowMgr.basicInfoWnd) info->Move((Width() - info->geometry.width) / 2, 0);
  } else if (Is(plugin, "MenuButtons")) {
    if (auto* menu = g_windowMgr.EnsureWindow(WID_MENUICONWND)) {
      menu->Show(1);
      Center(menu);
    }
  } else if (Is(plugin, "NumberFormats") && Edited("BarterZenySeparators")) {
    Barter();
  } else if (Is(plugin, "ShortcutWindow")) {
    const unsigned wait = Shortcuts(step++);
    if (wait != UINT_MAX) next = due + wait;
  } else if (Is(plugin, "InventoryWindow") || Is(plugin, "NumberFormats") || Is(plugin, "CustomUI")) {
    Inventory(plugin);
    if (Is(plugin, "InventoryWindow") && !Edited("ExpandLimit")) LiveInfo("hint.mouse.resize", "");
    if (Is(plugin, "InventoryWindow") && Edited("ExpandLimit")) {
      const std::uint16_t packet[] = {0xb18, 150};
      mode->ReceiveExtraInventorySlots(reinterpret_cast<const unsigned char*>(packet));
      // The game's own question before an expansion names the current limit and the next one.
#pragma pack(push, 1)
      struct { std::int16_t type; unsigned char result; int item; } offer{0, INVENTORY_EXPANSION_SUCCESS, 25793};
#pragma pack(pop)
      validating = true;
      mode->ReceiveInventoryExpansionOffer(reinterpret_cast<const unsigned char*>(&offer));
      validating = false;
    }
  } else if (Is(plugin, "InputLimits") && Edited("GuildNameSpaces")) {
    GuildName();
  } else if (Is(plugin, "ItemDescription")) {
    Description();
  } else if (Is(plugin, "CaseInsensitiveSearch")) {
    LiveInfo("hint.keys.search", "");
    if (first && !Edited("CashShop")) {
      Storage();
      if (!Edited("Storage")) next = due + 4000;
    } else {
      g_windowMgr.CloseWindow(WID_ITEMSTOREFINDWND);
      g_windowMgr.CloseWindow(WID_ITEMSTOREWND);
      Shop(mode, true);
    }
  } else if (Is(plugin, "CashShop") && Edited("RememberTab")) {
    ReopenShop(due);
  } else if (Is(plugin, "CashShop")) {
    if (first) {
      Shop(mode, false);
      ShopControls();
    }
    if (Edited("UseTooltips") || Edited("Tooltips")) {
      ShopTooltip(mode);
      next = elapsedMs + 45;
    }
  } else if (Is(plugin, "HideFeatures")) {
    g_windowMgr.EnsureWindow(WID_NCASH_CALLWND);
    if (Edited("ShowRoulette")) return;
    if (first && !Edited("Roulette")) {
      Shop(mode, false);
      LiveInfo("feature.shop", g_windowMgr.LookupWindow(WID_CASHSHOP_WND) ? "@window.open" : "@window.blocked");
      if (!Edited("CashShop")) next = due + 3500;
    } else {
      g_windowMgr.CloseWindow(WID_CASHSHOP_WND);
      Roulette();
      LiveInfo("feature.roulette", g_windowMgr.roulletteWnd ? "@window.open" : "@window.blocked");
    }
  } else if (Is(plugin, "HideWindows")) {
    BlockedWindows();
  } else if (Is(plugin, "GoldPcPoints")) {
    auto* window = first ? g_windowMgr.EnsureWindow(WID_MILEAGEWND) : g_windowMgr.LookupWindow(WID_MILEAGEWND);
    if (auto* points = static_cast<UIMileageWnd*>(window)) {
      if (first) {
        points->SendMsg(nullptr, UM_SETINFO, 1, 300, 1820, 1);
        points->Show(1);
        Center(points, 0, -30);
      }
      mode->ShowTooltip(points->m_tooltip.c_str(), Width() / 2 - 120, Height() / 2 + 20, -1, false, true);
      next = elapsedMs + 45;
    }
  } else if (Is(plugin, "BookingJobFilter")) {
    Booking();
  } else if (Is(plugin, "WindowButtons")) {
    WindowButtons();
  } else if (Is(plugin, "UiTweaks")) {
    UiTweaks(mode, first, due, next);
  } else if (Is(plugin, "TranslateText")) {
    KoreanWords(mode);
  } else if (Is(plugin, "NpcDialogLayout")) {
    const unsigned wait = NpcLayout(mode, step++);
    if (wait != UINT_MAX) next = due + wait;
  } else if (Is(plugin, "NpcSelectMenu")) {
    Dialogue(mode, Edited("IgnoreColorCodes"));
  } else if (Is(plugin, "Fonts")) {
    const unsigned wait = FontText(mode, first);
    if (wait != UINT_MAX) next = due + wait;
  } else if (Is(plugin, "IgnoreErrors") && (Edited("Lua") || Edited("Palette") || Edited("Resource") || Edited("EntryQueue"))) {
    GameError();
  } else if (Is(plugin, "IgnoreErrors")) {
    constexpr const char* error = "Not found Quest Info = 999999";
    LiveInfo("error.cause", "@error.quest");
    // Confirm returns zero only when IgnoreErrors handles the missing quest. Bound the normal
    // modal wait and keep its message in the nonmodal client viewer for the rest of the preview.
    const bool shown = g_windowMgr.Confirm(error, 0, true, false, 150, "Quest", 300, 120, 0) != 0;
    ReportError(shown);
    if (shown) Message("Quest", error);
  } else if (Is(plugin, "MessageBoxes")) {
    MessagePolicy();
  } else if (Is(plugin, "TextDrawHooks")) {
    TextHooks();
  } else if (Is(plugin, "BalloonText")) {
    // EnsureNameBalloon chooses from a bool (0 or 1); the vertical boxes are NAME_BALLOON_LEFT and RIGHT, 2 and 3.
    if (Edited("VerticalNameWidth")) LiveInfo("vertical.box", "@vertical.never");
    if (std::strncmp(setting, "Name", 4) == 0 || Edited("VerticalNameWidth")) {
      Name(mode);
      next = elapsedMs;
      return;
    }
    // Text with colour codes is drawn without its shadow, so only the setting about the codes uses them. The game reads
    // them in the tooltip, which asks for it, and not in the speech balloon.
    const bool codes = Edited("TooltipColorCodes");
    const bool tooltip = std::strncmp(setting, "Tooltip", 7) == 0;
    if (!tooltip && elapsedMs >= talkAt) {
      Say(mode, codes ? "Preview : Welcome to ^66CCFFProntera^FFFFFF!" : "Preview : Welcome to Prontera!");
      talkAt = elapsedMs - elapsedMs % 2600 + 2600;
    }
    mode->ShowTooltip(codes ? "^66CCFFProntera^FFFFFF\nCapital of Rune-Midgarts" : "Prontera\nCapital of Rune-Midgarts",
                      tooltip ? Width() / 2 - 80 : Width() / 2 + 30, Height() / 2 + 20, -1, codes, false);
    next = elapsedMs + 45;
  } else if (Is(plugin, "BerserkChat")) {
    if (!first && UserInControl()) return;  // the chat is the user's from now on
    Berserk(mode, step++);
    next = due + 2600;
  } else if (Is(plugin, "FlagEmotes")) {
    LiveInfo("hint.keys.flags", "");
    if (first) {
      Place(mode, PC_TYPE, kFriends[0], JT_SWORDMAN, 2, -1, "Avery");
      Place(mode, PC_TYPE, kFriends[1], JT_ACOLYTE, -1, 2, "Mia");
    }
    if (UserInControl()) return;  // the flags are the user's from now on
    const FlagService service;
    const unsigned turn = elapsedMs / 2700;  // a missed flag leaves nothing behind
    g_windowMgr.SendFlagEmotion(HK_FLAG_1 + 200 + static_cast<int>(turn % 9));
    next = (turn + 1) * 2700;
  } else if (Is(plugin, "GuildFlags")) {
    // On both sides of the player on screen, not behind.
    Place(mode, NPC_TYPE, 0x7f000002, JT_GUILD_FLAG, 3, 0, "Guild Flag");
    Place(mode, NPC_TYPE, 0x7f000005, JT_GUILD_FLAG, 0, 3, "Guild Flag");
  } else if (Is(plugin, "ClickArea")) {
    const auto& header = Replay::Instance().header;
    LiveInfo("click.boxes", "@click.where");
    if (!Spawn(*mode, JT_PORING, header.cellX + 3, header.cellY)) log->Log("%s: the client could not place the Poring", kOwner);
    Place(mode, NPC_MOB_TYPE, 0x7f000006, JT_PORING, 0, 3, "Poring");
    GroundItems(mode);
  } else if (Is(plugin, "ScreenFade")) {
    // Not through fadeInRequested: at the game's 255 ms the plugin hooks nothing, and Plugin.cpp's own hook drops
    // every request to keep the scene changes instant.
    constexpr unsigned period = 3150;
    g_modeFadeTick = timeGetTime() - elapsedMs % period;
    next = elapsedMs - elapsedMs % period + period;
  } else if (Is(plugin, "KoreanText")) {
    KoreanBanner();
    next = elapsedMs - elapsedMs % 5000 + 5000;
  } else if (Is(plugin, "KoreanNotices") && !Edited("HelpMessage")) {
    if (first) {
      g_session.m_loginAcceptTime = GetTickCount() - 3601000u;
      g_playTimeNoticeHours = 0;
      s_hourlyBannerState = 1;
      s_hourlyBannerAlpha = 220;
      next = due + 350;
    } else PlayTime(mode);
  } else if (Is(plugin, "Roulette")) {
    if (first) Roulette();
    if (Edited("CloseOnEsc")) {
      // Open, Esc, a pause, and again. For the user it only opens again.
      LiveInfo("hint.keys.esc", "");
      if (step % 2 == 0) {
        if (!g_windowMgr.roulletteWnd) Roulette();
      } else if (!UserInControl()) g_windowMgr.ProcessFixedKey(VK_ESCAPE, 1);
      next = due + (step++ % 2 ? 2400 : 1600);
    } else if (EditsCost()) {
      if (!UserInControl()) {
        const unsigned turn = elapsedMs / 200;
        CountCoins((std::min)(static_cast<int>(turn % 24), 12));
        next = (turn + 1) * 200;
      }
    } else if (g_rouletteMgr && g_windowMgr.roulletteWnd) {
      if (!first && !g_rouletteMgr->m_spinning) {
        g_rouletteMgr->SetResult(3, 0, 0);
        g_rouletteMgr->StartSpin(461, 341, Width() / 2 - 320, Height() / 2 - 240);
      }
      next = due + (first ? 800 : 5000);
    }
  }
}
}
