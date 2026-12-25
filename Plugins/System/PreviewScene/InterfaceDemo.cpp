#include "InterfaceDemo.h"
#include "CameraDemo.h"
#include "Combat.h"
#include "RoPlugin.h"
#include "../../Interface/TextDrawHooks/TextDrawHooksApi.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/GameModeEnums.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Replay/Replay.h"
#include "Client/Session/Session.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/ActorPickNode.h"
#include "Contents/Actors/Pc.h"
#include "Contents/CashEmotion/CashEmotionMgr.h"
#include "Contents/CombatTypes.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Contents/Configuration/ServiceEnums.h"
#include "Contents/Effects/Core/EffectTypes.h"
#include "Contents/Events/RouletteMgr.h"
#include "Contents/Guild/GuildInfo.h"
#include "Contents/Hotkeys/InterfaceHotkey.h"
#include "Contents/Items/ItemType.h"
#include "Contents/Jobs/JobId.h"
#include "Contents/Map/MapInfoMgr.h"
#include "Contents/Skills/ClientSkills.h"
#include "Contents/Skills/SkillId.h"
#include "Contents/Tables/MessageTable.h"
#include "Contents/World/World.h"
#include "Network/Connection/Connection.h"
#include "Network/Packets/NoticeEnums.h"
#include "Network/Packets/PacketId.h"
#include "Render/Primitives/AlphaRectangle.h"
#include "Render/Renderer.h"
#include "Resource/MSGSTRINGID.h"
#include "Resource/ResourceMgr.h"
#include "Script/LuaScript.h"
extern "C" {
#include "../ThirdParty/lua/src/lua.h"
}
#include "UI/CashShop/UICashShopWnd.h"
#include "UI/CashShop/UIMileageWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Edit/UIEditCtrl_Currency.h"
#include "UI/Emotion/UIEmotionWnd.h"
#include "UI/GameSettings/GameSettingsUI.h"
#include "UI/GameSettings/UIHotKeyWnd.h"
#include "UI/Guild/UIGuildHelperWnd.h"
#include "UI/Guild/UIGuildWnd.h"
#include "UI/Items/UIItemStoreFindWnd.h"
#include "UI/Items/UIItemStoreWnd.h"
#include "UI/Lists/UIComboBoxDefWnd.h"
#include "UI/Login/UIChangeNameWnd.h"
#include "UI/Login/UILoginWnd.h"
#include "UI/Login/UISelCharForUServerWnd.h"
#include "UI/Party/UISeekPartyListWnd.h"
#include "UI/Rodex/UIRodexComposeWnd.h"
#include "UI/Shop/UIBartermarketWnd.h"
#include "UI/Shop/UIMerchantShopMakeWnd.h"
#include "UI/Status/UIBasicInfoWnd.h"
#include "UI/Text/UIBroadcastBalloon.h"
#include "UI/Text/UINameBalloonText.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"

#include <algorithm>
#include <climits>
#include <cstring>
#include <windows.h>

extern std::uint32_t g_playTimeNoticeHours;
extern char s_hourlyBannerState;
extern int s_hourlyBannerAlpha;

namespace preview {
namespace {
  constexpr const char* kOwner = "PreviewScene";
  char setting[96];
  bool Is(const char* plugin, const char* name) { return std::strcmp(plugin, name) == 0; }
  bool Edited(const char* name) { return Is(setting, name); }

  int Width() { return g_renderer->viewport.width; }
  int Height() { return g_renderer->viewport.height; }

  void Center(UIWindow* window, int offset = 0) {
    if (!window) return;
    window->Move((std::max)(0, (Width() - window->geometry.width) / 2 + offset),
                 (std::max)(0, (Height() - window->geometry.height) / 2));
  }

  void Message(const char* title, const char* text) {
    g_windowMgr.AddMessageBox(text, 0, true, 0, 0, title, 340, 130, nullptr, false);
  }

  void Say(CGameMode* mode, const char* text) {
    mode->scene->player->SendMsg(nullptr, AM_CHAT, reinterpret_cast<std::intptr_t>(text), 0, 0, 0, 0, 0);
  }

  // Keep the entire hotkey -> named emotion -> pack lookup path. Answer the final request locally,
  // as ReceiveEmotion does, rather than attempting to contact a server from a replay.
  decltype(&CGameMode::SendMsg) originalEvent;
  struct FlagPreview : CGameMode {
    int Event(int event, int a, int b, int c, int d) {
      if (event == MM_REQ_EMOTION && g_modeMgr.GetGameMode() == this && scene && scene->player) {
        scene->player->SendMsg(nullptr, AM_CASH_EMOTION, b, a, 0, 0, 0, 0);
        return 0;
      }
      return (this->*originalEvent)(event, a, b, c, d);
    }
  };

  // Preserve native validation feedback without entering the modal input loop. Never acknowledge
  // a rename or a vending transaction during the demonstration.
  decltype(&UIWindowMgr::Confirm) originalConfirm;
  bool validating;
  bool loginAccepted;
  decltype(&CLoginMode::SendMsg) originalLogin;
  decltype(&UILoginWnd::SaveLogin) originalSave;
  decltype(&UIWindowMgr::CloseWindow) originalClose;
  struct LoginCheck : CLoginMode {
    int Check(int event, int a, int b, int c, int d) {
      if (validating) {
        if (event == LMM_SET_STATE_GET_EMAIL_ADDRESS) loginAccepted = true;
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
    return settings && settings->m_graphicsPage && settings->m_graphicsPage->IsModified();
  }

  struct NamePreview : UIWindowMgr {
    bool Close(int id) {
      if (validating && id == WID_LOGINWND) return false;
      return (this->*originalClose)(id);
    }
    int ConfirmName(const char* text, int type, int accept, int replace, int timeout, const char* caption,
                    int width, int height, unsigned char protect) {
      if (!validating && ResizesGame(text)) {
        Message(caption, text);
        return ID_NO;
      }
      if (!validating) return (this->*originalConfirm)(text, type, accept, replace, timeout, caption, width, height, protect);
      if (!Edited("VendingLimit") && !Edited("BuyLimit")) Message(caption, text);
      return ID_CANCEL;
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
      if (w > 0 && h > 0) DrawAlphaRectangle(x, y, w, h, 0x6600FF90);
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
    if (auto* info = static_cast<UIBasicInfoWnd*>(g_windowMgr.EnsureWindow(WID_BASICINFOWND))) {
      info->Show(1);
      info->SetHeight(info->expandedHeight);
      info->Invalidate();
    }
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
    if (Is(plugin, "ShortcutWindow")) {
      for (int i = 0; i < 9; ++i) {
        const NormalItemSlot slot{0, static_cast<unsigned>(supplies[i]), 0};
        g_session.m_shortcutSlots[i] = slot;
        g_session.m_normalItemSlots[i] = slot;
      }
      if (auto* bar = g_windowMgr.EnsureWindow(WID_SHORTCUTWND)) {
        bar->Show(1);
        bar->SendMsg(nullptr, UM_REFRESHITEM, 0, 0, 0, 0);
        bar->OnMouseHover(52, 16);
      }
      return;
    }
    const bool status = Is(plugin, "NumberFormats");
    if (auto* inventory = g_windowMgr.EnsureWindow(WID_ITEMWND)) {
      inventory->Show(1);
      if (Is(plugin, "InventoryWindow")) inventory->SendMsg(nullptr, UM_RESIZE, 7, Width() * 2 / 3, Height() * 2 / 3, 0);
      inventory->SendMsg(nullptr, UM_REFRESHITEM, 0, 0, 0, 0);
      Center(inventory, status ? -170 : 0);
    }
    if (status) Center(g_windowMgr.EnsureWindow(WID_STATUSWND), 170);
  }

  void WindowButtons() {
    if (Edited("EquipAttributeTabs")) {
      g_windowMgr.EnsureWindow(WID_EQUIPMENTPROPERTIESWND);
      return;
    }
    if (Edited("TraitButton")) {
      Center(g_windowMgr.EnsureWindow(WID_STATUSWND));
      return;
    }
    if (Edited("NoEquipSwap") || Edited("NoEquipTitleTab") || Edited("NoEquipAttribute")) {
      Center(g_windowMgr.EnsureWindow(WID_EQUIPWND));
      return;
    }
    if (Edited("PartyLimit") || Edited("NoAdventurerAgency")) {
      if (auto* party = g_windowMgr.EnsureWindow(WID_MESSENGERGROUPWND)) {
        party->SendMsg(nullptr, UM_COMMAND, ID_RADIOBTN, 2, 0, 0);
        Center(party);
      }
      return;
    }
    auto* equipment = g_windowMgr.EnsureWindow(WID_EQUIPWND);
    auto* status = g_windowMgr.EnsureWindow(WID_STATUSWND);
    auto* party = g_windowMgr.EnsureWindow(WID_MESSENGERGROUPWND);
    if (party) {
      party->SendMsg(nullptr, UM_COMMAND, ID_RADIOBTN, 2, 0, 0);
      Center(party, 155);
    }
    if (equipment && status) {
      const int top = (std::max)(0, (Height() - equipment->geometry.height - status->geometry.height - 8) / 2);
      const int left = (std::max)(0, Width() / 2 - 300);
      equipment->Move(left, top);
      status->Move(left, top + equipment->geometry.height + 8);
    } else {
      Center(equipment ? equipment : status, -155);
    }
  }

  void Description() {
    auto& hat = AddItem(g_session.m_inventoryItems, 2201);
    hat.itemType = TYPE_ARMOR;
    hat.location = EQP_HEAD_TOP;
    hat.sprite = 1;
    hat.quantity = 1;
    if (auto* window = g_windowMgr.EnsureWindow(WID_ITEMCOLLECTIONWND)) {
      window->SendMsg(nullptr, UM_ITEMEXPLANATION, reinterpret_cast<std::intptr_t>(&hat), 0, 0, 0);
      Center(window);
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
        Center(detail, 130);
      }
    }
  }

  void Shop(CGameMode* mode, bool search) {
    if (!search && Edited("PreviewInTrader")) {
      TraderHat packet;
      mode->ReceivePendingItem1718List(reinterpret_cast<const unsigned char*>(&packet));
      ExplainHat(g_session.m_shopItems);
      return;
    }
    g_windowMgr.EnsureWindow(WID_NCASH_CALLWND);
    if (!search && (Edited("MoveIcon") || Edited("IconX") || Edited("IconY"))) return;
    if (!search && Edited("PreviewInShop")) {
      ShopHat packet;
      mode->ReceiveTypedItemList(reinterpret_cast<const unsigned char*>(&packet));
    }
    for (int i = 0; i < 9; ++i) {
      auto& product = AddItem(g_session.inventoryCategories[0], supplies[i]);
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
      ExplainHat(g_session.inventoryCategories[0]);
    } else if (Edited("BuyLimit")) {
      const auto item = reinterpret_cast<std::intptr_t>(&g_session.inventoryCategories[0].front());
      validating = true;
      shop->m_cart->SendMsg(nullptr, UM_ADDITEM, item, 1, 0, 0);
      shop->m_cart->SendMsg(nullptr, UM_ADDITEM, item, 149, 0, 0);
      validating = false;
    }
  }

  void Storage() {
    for (int id : supplies) AddItem(g_session.m_cartItems, id);
    auto* store = static_cast<UIItemStoreWnd*>(g_windowMgr.EnsureWindow(WID_ITEMSTOREWND));
    if (!store) return;
    store->SendMsg(nullptr, UM_SETCOUNTINFO, g_session.m_cartItems.size(), 600, 0, 0);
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
        window->taxEdits[0]->SetText("99");
        window->SendMsg(window->taxEdits[0], UM_COMMAND, ID_PAYRATE_EDIT, 0, 0, 0);
        Center(window);
      }
    } else {
      for (int i = 0; i < 2; ++i) {
        auto& member = g_guildInfo.m_members.emplace_back();
        member.accountId = 700 + i;
        member.characterId = 800 + i;
        member.name = i ? "Mia" : "Avery";
        member.positionId = rank.positionId;
        member.positionName = rank.name;
        member.level = 18 + i;
        member.head = 1;
        member.lastOfflineTime = i ? 0 : 1735732800;
      }
      Center(g_windowMgr.EnsureWindow(WID_GUILDMEMBERMANAGEWND));
    }
  }

  void Mail() {
    auto* mail = static_cast<UIRodexComposeWnd*>(g_windowMgr.EnsureWindow(WID_RODEXCOMPOSEWND));
    if (!mail) return;
    mail->m_recipientEdit->SetText("Avery");
    mail->m_titleEdit->SetText("Supplies for the road");
    mail->m_zeny->SetText("10000");
    for (int i = 0; i < 3; ++i) g_session.selectionItems[i] = AddItem(mail->m_items, 501 + i);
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
    const int service = g_serviceType;
    g_serviceType = ServiceKorea;
    mode->nameBalloon->SetName(card, false, 0);
    g_serviceType = service;
    mode->nameBalloon->Move((Width() - mode->nameBalloon->geometry.width) / 2, Height() / 2 + 25);
    mode->nameBalloon->Show(1);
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
    if (auto* inventory = g_windowMgr.LookupWindow(WID_ITEMWND)) Center(inventory, 210);
  }

  void Cutin(CGameMode* mode) {
    // The local client supplies the Kafra illustrations. Do not send missing files to Load().
    for (const char* file : {"kafra_01.bmp", "kafra_02.bmp", "kafra_03.bmp", "kafra_04.bmp", "kafra_05.bmp", "kafra_06.bmp"}) {
      if (!ResourceMgr::Instance().Exists(std::string("유저인터페이스\\Illust\\") + file)) continue;
      mode->SendMsg(MM_SHOW_IMAGE, reinterpret_cast<int>(file), ILLUSTRATION_BOTTOM_LEFT_INSET, 0, 0);
      Center(g_windowMgr.EnsureWindow(WID_ITEMWND), 180);
      return;
    }
    Message("NPC portrait", "No Kafra portrait is available in this client's archives.");
  }

  void UiTweaks(CGameMode* mode, bool first, unsigned elapsedMs, unsigned& next) {
    if (Edited("RodexTax")) Mail();
    else if (Edited("GuildExpLimit") || Edited("HideZeroLastLogin")) Guild();
    else if (Edited("EnglishArrows")) g_windowMgr.EnsureWindow(WID_HOTKEYGUIDEWND);
    else if (Edited("ChatAltGr")) AltGr();
    else if (Edited("VendingLimit")) Vending();
    else if (Edited("PlainNameBrackets")) {
      Name(mode);
      next = elapsedMs + 30;
    } else if (Edited("SkillShoutSuffix")) {
      mode->SendMsg(MM_MAKE_SKILL_USED_MSG, SM_BASH, reinterpret_cast<int>(mode->scene->player), g_session.m_aid, 0);
      next = elapsedMs + 2600;
    } else if (Edited("MvpDropIdentified")) {
      ITEM_INFO prize;
      prize.SetItemId(2201);
      prize.identified = 0;
      const char* suffix = LookupMessage(MSI_YOU_RECEIVE_MVP_ITEM2);
      const std::string name = prize.DisplayName(0);
      const std::string line = LookupMessage(MSI_YOU_RECEIVE_MVP_ITEM) + name + suffix;
      Message("MVP", line.c_str());
    } else if (Edited("EmoteCoin")) {
      Center(g_windowMgr.EnsureWindow(WID_CASHEMOTIONLISTWND));
      if (g_cashEmotionMgr) {
        auto& coin = AddItem(g_session.m_inventoryItems, g_cashEmotionMgr->purchaseItemId);
        if (auto* item = g_windowMgr.EnsureWindow(WID_ITEMCOLLECTIONWND)) {
          item->SendMsg(nullptr, UM_ITEMEXPLANATION, reinterpret_cast<std::intptr_t>(&coin), 0, 0, 0);
          Center(item, 275);
        }
      }
    } else if (Edited("CloseCutinOnEsc")) {
      if (first) {
        Cutin(mode);
        if (g_windowMgr.illustWnd) next = elapsedMs + 2000;
      } else if (!UserInControl()) g_windowMgr.ProcessHotkeyAction(VK_ESCAPE, 1);
    } else Center(g_windowMgr.EnsureWindow(WID_ADVENPARTYBOARDWND));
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

  void Booking() {
    if (!LuaFunction("queryRegionInfo")) {
      Message("Party booking", "This client's ExternalSettings has no queryRegionInfo, so the booking window cannot open.");
      return;
    }
    auto* party = static_cast<UISeekPartyListWnd*>(g_windowMgr.EnsureWindow(WID_SEEKPARTYLISTWND));
    if (!party) return;
    Center(party);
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

  void Dialogue(CGameMode* mode) {
    constexpr int npc = 7001;
    if (auto* dialog = g_windowMgr.EnsureWindow(WID_SAYDIALOGWND)) {
      const char* lines[] = {"[Kafra Employee]", "Welcome to ^3059B5Prontera^000000!", "We can store your belongings, save your location or send you to another town.",
                             "Travel fees depend on your destination.", "Do you have a Kafra ticket?", "Please choose a service below."};
      for (const char* line : lines) dialog->SendMsg(nullptr, UM_SETSAYDIALOG, reinterpret_cast<std::intptr_t>(line), npc, 0, 0);
    }
    constexpr char options[] = "Save position:Open storage:Rent a cart:^2255CCTravel^000000 to ^2255CCGeffen^000000:Payon:Morroc:Alberta:Izlude:Check points:Use a ticket:Service guide:Cancel";
    // ZC_MENU_LIST length includes its terminating NUL. The receiver builds the real choice window.
    struct Menu { std::uint16_t type, length; int id; char text[sizeof(options)]; } menu{0xb7, 8 + sizeof(options), npc, {}};
    std::memcpy(menu.text, options, sizeof(options));
    mode->ReceiveWindow17Entries(reinterpret_cast<const unsigned char*>(&menu));
  }

  void Roulette() {
    if (!g_rouletteMgr) return;
    g_rouletteMgr->Reset();
    if (Edited("GoldCost")) g_rouletteMgr->SetPoints(10, 0, 0);
    else if (Edited("SilverCost")) g_rouletteMgr->SetPoints(0, 10, 0);
    else if (Edited("BronzeCost")) g_rouletteMgr->SetPoints(0, 0, 1);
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

  void Rewrite(UIWindow*, bool, int&, int&, const char*& text, void*) {
    if (Is(text, "Poring")) text = "Poring (Lv. 1)";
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

  void MessagePolicy() {
    const auto dll = GetModuleHandleA("MessageBoxes.dll");
    if (dll) {
      auto probe = reinterpret_cast<const char* (*)()>(GetProcAddress(dll, "PreviewMessageBoxV1"));
      if (probe) Message("Message box policy", probe());
    } else {
      Message("Message box policy", "MessageBoxes is not loaded. The client handles warnings normally.");
    }
  }

  void GuildFlag(CGameMode* mode) {
    const auto& header = Replay::Instance().header;
    const int x = header.cellX + 3, y = header.cellY;  // beside the player on screen, not behind
    const unsigned char position[] = {static_cast<unsigned char>(x >> 2), static_cast<unsigned char>(((x & 3) << 6) | (y >> 4)),
                                      static_cast<unsigned char>(((y & 15) << 4) | 3)};
    mode->SpawnStateActor(NPC_TYPE, 0x7f000002, 0, 200, 0, 0, 0, JT_GUILD_FLAG,
                          0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, position, 1, 1, PCSTATE_STAND,
                          1, 0, -1, -1, 0, "Guild Flag", 0);
  }

  // MM_CHATMSG formats the public line after checking Berserk. Capture only that synchronous
  // request and display its actual text locally, with no server connection or chat log.
  decltype(&CConnection::Send) originalSend;
  bool sendingChat;
  bool checkingGuild;
  bool submittedGuild;
  char publicLine[361];
  struct LocalChat : CConnection {
    bool Capture(int bytes, const void* data) {
      if (checkingGuild) {
        if (bytes >= 2) {
          std::uint16_t type;
          std::memcpy(&type, data, sizeof(type));
          submittedGuild = type == ID_CZ_REQ_MAKE_GUILD;
        }
        return true;
      }
      if (!sendingChat) return (this->*originalSend)(bytes, data);
      if (bytes > 4 && bytes <= 364) {
        std::uint16_t type;
        std::memcpy(&type, data, sizeof(type));
        if (type == ID_CZ_MOVE_ITEM_FROM_BODY_TO_STORE) {
          std::memcpy(publicLine, static_cast<const char*>(data) + 4, bytes - 4);
          publicLine[bytes - 4] = 0;
        }
      }
      return true;
    }
  };

  void GuildName() {
    auto* window = static_cast<UICreateGuildWnd*>(g_windowMgr.EnsureWindow(WID_CREATEGUILDWND_MODE_0));
    if (!window) return;
    window->Move(Width() / 2 - 75, Height() / 2 - 165);
    window->m_nameEdit->SetText("Prontera Scouts");
    checkingGuild = true;
    window->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
    checkingGuild = false;
    Message("Guild name", submittedGuild ? "The client accepted Prontera Scouts. Nothing was sent." : "The client rejected Prontera Scouts.");
  }

  void Berserk(CGameMode* mode) {
    g_activeSkillEffects.push_back({EFST_BERSERK, 0, 0, 0, 0, 0, 0});
    g_windowMgr.SetChatInputText("Berserk is active! Cover me!");
    sendingChat = true;
    mode->SendMsg(MM_CHATMSG, 0, 0, 0, 0);
    sendingChat = false;
    g_windowMgr.ClearChatInputText();
    if (publicLine[0]) Say(mode, publicLine);
    else Message("Berserk", "No public chat message left the client while Berserk was active.");
  }

  bool started;
  unsigned next, talkAt;
  int flag;

  void PlayTime(CGameMode* mode) {
    // Replay skips the network branch that normally posts this message. The plugin's packet hook
    // still marks the hour as seen. Only deliver the notice if that hook left it pending.
    if (g_playTimeNoticeHours != 0) {
      Message("Play time", "The client suppressed the one-hour notice.");
      return;
    }
    if (auto* balloon = mode->EnsureBroadcastBalloon()) {
      BroadcastBalloonMessage notice;
      notice.lines.emplace_back("1 \xBD\xC3\xB0\xA3\xC0\xCC \xB0\xE6\xB0\xFA\xC7\xDF\xBD\xC0\xB4\xCF\xB4\xD9.", 0x62B0FF);
      balloon->AddMessage(0, notice);
    }
  }
}

bool InstallInterfaceDemo(const RoHostApi* host) {
  return ro::HookVirtual<&CGameMode::SendMsg>(host, &FlagPreview::Event, originalEvent, kOwner) &&
         ro::Hook(host, &CConnection::Send, &LocalChat::Capture, originalSend, kOwner) &&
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
  started = loginAccepted = submittedGuild = false;
  next = talkAt = 0;
  flag = 0;
  publicLine[0] = 0;
  drawingPicks = Is(plugin, "ClickArea");
  // What the previous demo left where CLoginMode::Initialize does not reset it. Its UIWindowMgr::Shutdown deletes the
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
  if (!Is(plugin, "DisableDoram") && !Is(plugin, "RemovePremiumService") && !Is(plugin, "InputLimits") && !Is(plugin, "BalloonText")) return;
  if (auto* login = static_cast<UILoginWnd*>(g_windowMgr.LookupWindow(WID_LOGINWND))) {
    if (Is(plugin, "InputLimits") && (Edited("Username") || Edited("Password"))) {
      login->idEdit->SetText(Edited("Username") ? "Mia" : "Preview");
      login->passwordEdit->SetText(Edited("Password") ? "abc" : "sample");
      validating = true;
      login->SendMsg(nullptr, UM_COMMAND, ID_LOGIN, 0, 0, 0);
      validating = false;
      if (loginAccepted) Message("Login", "The client accepted the sample lengths. No connection was made.");
      return;
    }
    login->Show(0);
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
    std::memcpy(novice.name, "Preview", sizeof("Preview"));
    for (auto& stat : novice.stats) stat = 9;
    login->characterCount = g_session.characterCount = 1;
    if (auto* select = static_cast<UISelCharForUServerWnd*>(g_windowMgr.EnsureWindow(WID_SELCHARFORUSERVERWND)))
      select->UpdateCharInfoBalloon(68, 160, 0xFFFFFF);
  } else if (Is(plugin, "DisableDoram")) {
    g_windowMgr.EnsureWindow(WID_NEWMAKECHARWND);
  } else if (Is(plugin, "RemovePremiumService")) {
    g_session.m_normalSlotCount = 1;
    g_session.m_premiumSlotCount = 2;
    g_session.m_billingSlotCount = 6;
    g_session.m_validSlotCount = g_session.m_producibleSlotCount = 9;
    g_windowMgr.EnsureWindow(WID_NEWSELECTCHARWND);
  } else if (auto* rename = static_cast<UIChangeNameWnd*>(g_windowMgr.EnsureWindow(WID_CHANGENAMEWND))) {
    rename->SendMsg(nullptr, UM_SETINFO, reinterpret_cast<std::intptr_t>(&g_charInfo), 0, 0, 0);
    rename->m_edit->SetText(Edited("NonAsciiNames") ? "Mia\xE9" : "Mia");
    rename->Move((Width() - rename->geometry.width) / 2, Height() / 2 - 160);
    validating = true;
    const int service = g_serviceType;
    if (Edited("NonAsciiNames")) g_serviceType = ServiceAmerica;
    rename->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
    g_serviceType = service;
    validating = false;
  }
}

void InterfaceDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs) {
  static unsigned last;
  if (elapsedMs < last) StartInterfaceDemo(plugin);  // the scene restarted
  last = elapsedMs;
  if (!mode->scene || !mode->scene->player || elapsedMs < next) return;
  const bool first = !started;
  started = true;
  next = UINT_MAX;
  if (first) Stats();
  if (Is(plugin, "ExpBars")) {
    // Exercise both bar renderers across a level's progress without changing the level cap.
    g_session.m_exp = 24000LL * ((elapsedMs + 7200) % 10000) / 10000;
    g_session.m_jobExp = 3600LL * ((elapsedMs + 4300) % 12000) / 12000;
    if (g_windowMgr.basicInfoWnd) g_windowMgr.basicInfoWnd->Invalidate();
    next = elapsedMs + 100;
  } else if (Is(plugin, "ApBarAllJobs")) {
    mode->SendMsg(mode->playerGaugeWindow ? MM_REFRESH_PLAYERGAGE : MM_TOGGLE_PLAYERGAGE, 0, 0, 0, 0);
  } else if (Is(plugin, "MenuButtons")) {
    if (auto* menu = g_windowMgr.EnsureWindow(WID_MENUICONWND)) menu->Show(1);
  } else if (Is(plugin, "NumberFormats") && Edited("BarterZenySeparators")) {
    Barter();
  } else if (Is(plugin, "InventoryWindow") || Is(plugin, "NumberFormats") || Is(plugin, "ShortcutWindow") || Is(plugin, "CustomUI")) {
    Inventory(plugin);
    if (Is(plugin, "InventoryWindow") && Edited("ExpandLimit")) {
      const std::uint16_t packet[] = {0xb18, 150};
      mode->ReceiveExtraInventorySlots(reinterpret_cast<const unsigned char*>(packet));
    }
  } else if (Is(plugin, "InputLimits") && Edited("GuildNameSpaces")) {
    GuildName();
  } else if (Is(plugin, "ItemDescription")) {
    Description();
  } else if (Is(plugin, "CaseInsensitiveSearch")) {
    if (first && !Edited("CashShop")) {
      Storage();
      if (!Edited("Storage")) next = elapsedMs + 4000;
    } else {
      g_windowMgr.CloseWindow(WID_ITEMSTOREFINDWND);
      g_windowMgr.CloseWindow(WID_ITEMSTOREWND);
      Shop(mode, true);
    }
  } else if (Is(plugin, "CashShop")) {
    Shop(mode, false);
  } else if (Is(plugin, "HideFeatures")) {
    g_windowMgr.EnsureWindow(WID_NCASH_CALLWND);
    if (Edited("ShowRoulette")) return;
    if (first && !Edited("Roulette")) {
      if (!g_windowMgr.EnsureWindow(WID_CASHSHOP_WND)) Message("Cash Shop", "The client did not open the Cash Shop.");
      if (!Edited("CashShop")) next = elapsedMs + 3500;
    } else {
      g_windowMgr.CloseWindow(WID_CASHSHOP_WND);
      Roulette();
      if (!g_windowMgr.roulletteWnd) Message("Roulette", "The client did not open the Roulette window.");
    }
  } else if (Is(plugin, "HideWindows")) {
    if (!g_windowMgr.EnsureWindow(WID_ROMAPWND)) Message("World View", "The client did not open the World View map.");
  } else if (Is(plugin, "GoldPcPoints")) {
    auto* window = first ? g_windowMgr.EnsureWindow(WID_MILEAGEWND) : g_windowMgr.LookupWindow(WID_MILEAGEWND);
    if (auto* points = static_cast<UIMileageWnd*>(window)) {
      if (first) {
        points->SendMsg(nullptr, UM_SETINFO, 1, 300, 1820, 1);
        points->Show(1);
        Center(points);
      }
      mode->ShowTooltip(points->m_tooltip.c_str(), Width() / 2 - 120, Height() / 2 + 50, -1, false, true);
      next = elapsedMs + 45;
    }
  } else if (Is(plugin, "BookingJobFilter")) {
    Booking();
  } else if (Is(plugin, "WindowButtons")) {
    WindowButtons();
  } else if (Is(plugin, "UiTweaks")) {
    UiTweaks(mode, first, elapsedMs, next);
  } else if (Is(plugin, "TranslateText")) {
    Center(g_windowMgr.EnsureWindow(WID_MACROREPORTERWND));
    Message("\xB8\xDE\xBD\xC3\xC1\xF6", "\xBD\xC5\xB0\xED \xB3\xBB\xBF\xEB\xC0\xBB \xC0\xD4\xB7\xC2\xC7\xCF\xBC\xBC\xBF\xE4.");
  } else if (Is(plugin, "NpcDialogLayout") || Is(plugin, "NpcSelectMenu") || Is(plugin, "Fonts")) {
    Dialogue(mode);
  } else if (Is(plugin, "IgnoreErrors")) {
    g_windowMgr.EnsureWindow(WID_RENEWQUESTWND);
    constexpr const char* error = "Not found Quest Info = 999999";
    // Confirm returns zero only when IgnoreErrors handles the missing quest. Bound the normal
    // modal wait and keep its message in the nonmodal client viewer for the rest of the preview.
    if (g_windowMgr.Confirm(error, 0, true, false, 150, "Quest", 300, 120, 0)) Message("Quest", error);
    else Message("Quest", "The missing quest notice was sent to debug output.");
  } else if (Is(plugin, "MessageBoxes")) {
    MessagePolicy();
  } else if (Is(plugin, "TextDrawHooks")) {
    TextHooks();
  } else if (Is(plugin, "BalloonText")) {
    if (std::strncmp(setting, "Name", 4) == 0 || Edited("VerticalNameWidth")) {
      Name(mode);
      next = elapsedMs + 30;
      return;
    }
    if (elapsedMs >= talkAt) {
      Say(mode, "Preview : Welcome to Prontera!");
      talkAt = elapsedMs + 2600;
    }
    mode->ShowTooltip("^66CCFFProntera^FFFFFF\nCapital of Rune-Midgarts", Width() / 2 + 60, Height() / 2, -1, true, false);
    next = elapsedMs + 45;
  } else if (Is(plugin, "BerserkChat")) {
    if (first) Berserk(mode);
    else if (publicLine[0]) Say(mode, publicLine);
    if (publicLine[0]) next = elapsedMs + 2600;
  } else if (Is(plugin, "FlagEmotes")) {
    if (UserInControl()) return;  // the flags are the user's from now on
    const FlagService service;
    g_windowMgr.SendFlagEffect(HK_FLAG_1 + 200 + flag);
    flag = (flag + 1) % 9;
    next = elapsedMs + 2700;
  } else if (Is(plugin, "GuildFlags")) {
    GuildFlag(mode);
  } else if (Is(plugin, "ClickArea")) {
    const auto& header = Replay::Instance().header;
    if (!Spawn(*mode, 1002, header.cellX + 3, header.cellY)) Message("Click area", "The client could not place the Poring.");
  } else if (Is(plugin, "ScreenFade")) {
    mode->fadeInRequested = 1;
    next = elapsedMs + 3150;
  } else if (Is(plugin, "KoreanText")) {
    if (g_mapInfoMgr) g_mapInfoMgr->ShowMapName("prontera.rsw");
    next = elapsedMs + 5000;
  } else if (Is(plugin, "KoreanNotices")) {
    if (first) {
      g_session.m_loginAcceptTime = GetTickCount() - 3601000u;
      g_playTimeNoticeHours = 0;
      s_hourlyBannerState = 1;
      s_hourlyBannerAlpha = 220;
      next = elapsedMs + 350;
    } else PlayTime(mode);
  } else if (Is(plugin, "Roulette")) {
    if (first) Roulette();
    if (Edited("CloseOnEsc")) {
      if (first) next = elapsedMs + 2200;
      else if (!UserInControl()) g_windowMgr.ProcessHotkeyAction(VK_ESCAPE, 1);
    } else if (g_rouletteMgr && g_windowMgr.roulletteWnd && !Edited("GoldCost") && !Edited("SilverCost") && !Edited("BronzeCost")) {
      if (!first && !g_rouletteMgr->m_spinning) {
        g_rouletteMgr->SetResult(3, 0, 0);
        g_rouletteMgr->StartSpin(461, 341, Width() / 2 - 320, Height() / 2 - 240);
      }
      next = elapsedMs + (first ? 800 : 5000);
    }
  }
}
}
