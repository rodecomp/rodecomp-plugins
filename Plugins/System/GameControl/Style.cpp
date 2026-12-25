#include "ActionArgs.h"
#include "Contents/Actors/CharacterRender.h"
#include "UI/Buttons/ButtonState.h"
#include "UI/Buttons/UIBasicButton.h"
#include "UI/Items/UIItemCollectionWnd.h"
#include "UI/Items/UIPreviewEquipWnd.h"
#include "UI/Items/UISecondCostumeWnd.h"
#include "UI/Lists/UIComboBoxDefWnd.h"
#include "UI/StylingShop/UIStylingShopWnd.h"
#include "UI/Text/UITextViewer.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace gamecontrol {
namespace {
  bool Visible(const UIWindow* window) {
    return window && window->geometry.visible == WINDOW_VISIBLE;
  }

  bool Enabled(const UIButton* button) {
    return Visible(button) && !button->Disabled();
  }

  void RequireNoDialog() {
    if (g_windowMgr.Top()) throw runtime_error("Answer the current dialog with game_dialog_answer first.");
  }

  bool Left(const Json& args) {
    const auto direction = Text(args, "direction", 5);
    if (direction == "left") return true;
    if (direction == "right") return false;
    throw invalid_argument("direction must be left or right.");
  }

  UIStylingShopWnd* ShopWindow() {
    return static_cast<UIStylingShopWnd*>(g_windowMgr.LookupWindow(WID_STYLINGSHOPWND));
  }

  UIStylingShopWnd& Shop() {
    RequireNoDialog();
    auto* shop = ShopWindow();
    if (!Visible(shop)) throw runtime_error("Open the Styling Shop through the NPC first.");
    return *shop;
  }

  constexpr struct { int id; const char* name; } kTabs[] = {
    {ID_BASE, "basic"}, {STYLINGSHOP_TAB_ACCESSORY, "accessories"},
    {STYLINGSHOP_TAB_COSTUME_CHANGE, "costume"}, {STYLINGSHOP_TAB_FAVORITE, "favorites"}
  };

  bool CostumeAvailable() {
    const int job = g_session.GetDisplayJob();
    return g_session.IsTreeGroupThree(job) || g_session.IsTreeGroupTwo(job);
  }

  UIStylingshopTabParentWnd& Tab(UIStylingShopWnd& shop, int id) {
    for (const auto& [button, tab] : shop.m_tabs) {
      if (button->geometry.id == id) return *tab;
    }
    throw runtime_error("The Styling Shop tab is unavailable.");
  }

  UIStylingshopTabParentWnd& Editable(UIStylingShopWnd& shop) {
    for (const auto& [button, tab] : shop.m_tabs) {
      if (Visible(tab) && button->geometry.id != STYLINGSHOP_TAB_FAVORITE) return *tab;
    }
    throw runtime_error("Choose an editable tab or load a favorite first.");
  }

  UIMyStyleWnd& Favorites(UIStylingShopWnd& shop) {
    return static_cast<UIMyStyleWnd&>(Tab(shop, STYLINGSHOP_TAB_FAVORITE));
  }

  UISlotOfMyStyleWnd* Saved(UIMyStyleWnd& favorites, int slot) {
    return slot >= 0 && slot < 2 ? favorites.m_slots[slot] : nullptr;
  }

  UIMyStyleWnd& OccupiedSlot(UIStylingShopWnd& shop, int slot) {
    auto& favorites = Favorites(shop);
    if (!Visible(&favorites)) throw runtime_error("Select the favorites tab first.");
    if (!Saved(favorites, slot)) throw runtime_error("That favorite slot is empty.");
    return favorites;
  }

  void SelectFavorite(UIMyStyleWnd& favorites, int slot) {
    // ID_SLOT takes a position in the two-column selector rather than a slot number.
    favorites.SendMsg(nullptr, UM_COMMAND, ID_SLOT, slot * (favorites.geometry.width / 2), 0, 0);
    if (favorites.m_selectedSlot != slot) throw runtime_error("The favorite was not selected.");
  }

  Json Look(const UIDisplayCharacter& display) {
    return Json(jsoncons::json_object_arg, {{"hair", display.head}, {"hair_color", display.headPalette},
      {"body_color", display.bodyStyle}, {"costume", display.job}, {"robe", display.robe}, {"direction", display.direction},
      {"top", display.topAccessory}, {"middle", display.middleAccessory}, {"bottom", display.bottomAccessory},
      {"top_item", display.topAccessory == g_session.m_accessory2 ? 0 : display.topAccessoryItemId},
      {"middle_item", display.middleAccessory == g_session.m_accessory3 ? 0 : display.middleAccessoryItemId},
      {"bottom_item", display.bottomAccessory == g_session.m_accessory ? 0 : display.bottomAccessoryItemId}});
  }

  // UIShowInfoWnd populates both the payment list and the buy button during Paint. Do not
  // use the previous tab's prices or an unpainted favorite's m_buyable during a refresh.
  UIShowInfoWnd* PaymentPanel(UIStylingShopWnd& shop) {
    auto& favorites = Favorites(shop);
    if (!Visible(&favorites)) return Editable(shop).m_showInfo;
    auto* slot = Saved(favorites, favorites.m_selectedSlot);
    return slot ? slot->m_showInfo : nullptr;
  }

  bool CanBuy(const UIStylingShopWnd& shop, const UIShowInfoWnd& info) {
    if (info.m_dirty || info.m_list.empty() || !info.m_buyable || !Enabled(shop.m_buyButton) || shop.m_buyButton->m_argument)
      return false;
    int row = 0;
    for (int type : info.m_list) {
      if (info.m_checks[row++]->geometry.state != CHECKBOX_CHECKED) return false;
      const auto& display = *info.m_display;
      if (type == STYLE_TABLE_BODY_STYLE && !display.m_jobs.count(display.job)) return false;
      // A removed accessory must not be sent as a zero-valued style if its row is still drawn.
      if ((type == STYLE_TABLE_TOP_ACCESSORY && !display.topAccessoryItemId) ||
          (type == STYLE_TABLE_MID_ACCESSORY && !display.middleAccessoryItemId) ||
          (type == STYLE_TABLE_BOTTOM_ACCESSORY && !display.bottomAccessoryItemId)) return false;
    }
    return true;
  }

  void Prices(Json& result, UIStylingShopWnd& shop) {
    auto* info = PaymentPanel(shop);
    result.insert_or_assign("prices_pending", info && info->m_dirty != 0);
    result.insert_or_assign("can_buy", info && CanBuy(shop, *info));
    if (!info || info->m_dirty) return;
    constexpr const char* kinds[] = {"hair_color", "hair", "body_color", "top", "middle", "bottom", "costume"};
    Json changes(jsoncons::json_array_arg);
    long long total = 0;
    int row = 0;
    for (int type : info->m_list) {
      int zeny = 0, item = 0, costume = 0;
      info->GetPayment(type, &zeny, &item, &costume);
      const auto* check = info->m_checks[row++];
      total += zeny;
      changes.push_back(Json(jsoncons::json_object_arg, {{"row", row - 1}, {"change", kinds[type - 1]}, {"zeny", zeny},
        {"item", item}, {"costume_item", costume}, {"checked", check->geometry.state == CHECKBOX_CHECKED},
        {"hint", Utf8(check->m_tooltip)}}));
    }
    result.insert_or_assign("total_zeny", total);
    result.insert_or_assign("changes", std::move(changes));
  }

  UIAccessoryShowCase& Gallery(UIStylingShopWnd& shop) {
    auto& tab = Tab(shop, STYLINGSHOP_TAB_ACCESSORY);
    if (!Visible(&tab)) throw runtime_error("Select the accessories tab first.");
    for (auto* child : tab.m_children) {
      if (auto* gallery = dynamic_cast<UIAccessoryShowCase*>(child); Visible(gallery)) return *gallery;
    }
    throw runtime_error("The accessory gallery is unavailable.");
  }

  // Use the buttons created after the client's Doram filter, not raw Lua table indices.
  UIAccBitmapButton* Offer(UIWindow* child) {
    if (child->geometry.id != ID_BUTTON1) return nullptr;
    auto* button = dynamic_cast<UIAccBitmapButton*>(child);
    return Enabled(button) ? button : nullptr;
  }

  UIAccBitmapButton& Accessory(UIAccessoryShowCase& gallery, const Json& args) {
    const int slot = Int(args, "slot", STYLING_ACCESSORY_TOP, STYLING_ACCESSORY_LOW);
    const int item = Int(args, "item", 1);
    for (auto* child : gallery.m_children) {
      auto* button = Offer(child);
      if (button && button->m_slot == slot && button->m_itemId == item) return *button;
    }
    throw invalid_argument("No such accessory in that slot; check game_style.");
  }

  Json DisplayCommand(int command) {
    auto& display = *Editable(Shop()).m_display;
    display.SendMsg(nullptr, UM_COMMAND, command, 0, 0, 0);
    return Look(display);
  }
}

Json StyleState(CGameMode&, const Json&) {
  auto* shop = ShopWindow();
  if (!Visible(shop)) return Json(jsoncons::json_object_arg, {{"open", false}});
  auto& basic = static_cast<UIBasicStylingWnd&>(Tab(*shop, ID_BASE));
  auto& favorites = Favorites(*shop);
  Json result(jsoncons::json_object_arg, {{"open", true}, {"zeny", g_session.m_zeny},
    {"palette_count", basic.m_paletteButtons.size()}, {"costume_available", CostumeAvailable()},
    {"selected_slot", favorites.m_selectedSlot}});
  for (const auto& tab : kTabs) {
    auto& page = Tab(*shop, tab.id);
    if (!Visible(&page)) continue;
    result.insert_or_assign("tab", tab.name);
    if (tab.id != STYLINGSHOP_TAB_FAVORITE) result.insert_or_assign("preview", Look(*page.m_display));
    if (tab.id == STYLINGSHOP_TAB_ACCESSORY) {
      Json offers(jsoncons::json_array_arg);
      auto& gallery = Gallery(*shop);
      result.insert_or_assign("scroll", gallery.scrollPosition);
      result.insert_or_assign("max_scroll", gallery.contentHeight - gallery.viewHeight);
      for (auto* child : gallery.m_children) {
        if (auto* button = Offer(child)) {
          offers.push_back(Json(jsoncons::json_object_arg, {{"slot", button->m_slot}, {"item", button->m_itemId},
            {"name", Utf8(button->m_tooltip)}}));
        }
      }
      result.insert_or_assign("accessories", std::move(offers));
    }
    break;
  }
  Json costumes(jsoncons::json_array_arg);
  for (const auto& entry : basic.m_display->m_jobs) {
    costumes.push_back(Json(jsoncons::json_object_arg, {{"id", entry.first}, {"name", Utf8(g_session.GetJobName(entry.first, -1))}}));
  }
  result.insert_or_assign("costumes", std::move(costumes));
  Json saved(jsoncons::json_array_arg);
  for (int i = 0; i < 2; ++i) {
    if (auto* slot = favorites.m_slots[i]) {
      saved.push_back(Json(jsoncons::json_object_arg, {{"slot", i}, {"preview", Look(*slot->m_display)}}));
    }
  }
  result.insert_or_assign("favorites", std::move(saved));
  Prices(result, *shop);
  return result;
}

Json StyleTab(CGameMode&, const Json& args) {
  auto& shop = Shop();
  const auto name = Text(args, "tab", 11);
  for (const auto& tab : kTabs) {
    if (name != tab.name) continue;
    if (tab.id == STYLINGSHOP_TAB_COSTUME_CHANGE && !CostumeAvailable())
      throw runtime_error("The costume tab is unavailable for this job.");
    for (const auto& [window, page] : shop.m_tabs) {
      if (window->geometry.id != tab.id) continue;
      auto* button = static_cast<UIStylingShopButton*>(window);
      if (!Enabled(button)) throw runtime_error("The requested tab is disabled.");
      button->SetState(BUTTON_STATE_PRESSED);
      shop.SendMsg(button, UM_COMMAND, tab.id, button->Argument(), 0, 0);
      if (!Visible(page)) throw runtime_error("The client refused the requested tab.");
      return Ok();
    }
  }
  throw invalid_argument("tab must be basic, accessories, costume or favorites.");
}

Json StyleHair(CGameMode&, const Json& args) {
  return DisplayCommand(Bool(args, "previous", false) ? STYLINGSHOP_BUTTON_HEAD_PREV : STYLINGSHOP_BUTTON_HEAD_NEXT);
}
Json StyleBodyColor(CGameMode&, const Json& args) {
  return DisplayCommand(Bool(args, "previous", false) ? ID_PREVIEW : ID_NEXTVIEW);
}
Json StyleRotate(CGameMode&, const Json& args) {
  return DisplayCommand(Left(args) ? ID_LEFT : ID_RIGHT);
}
Json StyleReset(CGameMode&, const Json&) {
  return DisplayCommand(ID_CANCEL);
}
Json StyleHairColor(CGameMode&, const Json& args) {
  auto& basic = static_cast<UIBasicStylingWnd&>(Tab(Shop(), ID_BASE));
  if (!Visible(&basic)) throw runtime_error("Select the basic tab first.");
  const int color = Int(args, "color", 0, basic.m_paletteButtons.size());
  auto* button = color ? basic.m_paletteButtons[color - 1] : basic.m_defaultPaletteButton;
  if (!Enabled(button)) throw runtime_error("That palette button is disabled.");
  button->SetState(BUTTON_STATE_PRESSED);
  basic.SendMsg(button, UM_COMMAND, STYLINGSHOP_BUTTON_PALETTE, 0, 0, 0);
  if (basic.m_display->headPalette != color) throw runtime_error("That hairstyle cannot use this dye.");
  return Look(*basic.m_display);
}
Json StyleCostume(CGameMode&, const Json& args) {
  auto& tab = Tab(Shop(), STYLINGSHOP_TAB_COSTUME_CHANGE);
  if (!Visible(&tab) || !CostumeAvailable()) throw runtime_error("Select an available costume tab first.");
  if (tab.m_display->m_jobs.size() < 2) throw runtime_error("There are no alternate costumes for this job.");
  const int command = Bool(args, "previous", false) ? STYLINGSHOP_BUTTON_JOB_PREV : STYLINGSHOP_BUTTON_JOB_NEXT;
  tab.SendMsg(nullptr, UM_COMMAND, command, 0, 0, 0);
  return Look(*tab.m_display);
}
Json StyleAccessoryScroll(CGameMode&, const Json& args) {
  auto& gallery = Gallery(Shop());
  if (!gallery.wheelScroll || !gallery.scrollBar) throw runtime_error("The accessory gallery does not scroll.");
  const int position = Int(args, "position", 0, gallery.contentHeight - gallery.viewHeight);
  gallery.SendMsg(nullptr, UM_SCROLLVERT, position - gallery.scrollPosition, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"scroll", gallery.scrollPosition}});
}
Json StyleAccessory(CGameMode&, const Json& args) {
  auto& shop = Shop();
  auto& gallery = Gallery(shop);
  auto& button = Accessory(gallery, args);
  gallery.SendMsg(&button, UM_COMMAND, ID_BUTTON1, button.Argument(), 0, 0);
  return Look(*Tab(shop, STYLINGSHOP_TAB_ACCESSORY).m_display);
}
Json StyleAccessoryInfo(CGameMode&, const Json& args) {
  auto& gallery = Gallery(Shop());
  auto& button = Accessory(gallery, args);
  auto* info = g_windowMgr.itemCollectionWnd;
  // Reopening the same item toggles its description off.
  if (!Visible(info) || info->m_item.GetItemId() != button.m_itemId) {
    gallery.SendMsg(&button, UM_BMP_RBTN_UP, ID_BUTTON1, button.Argument(), 0, 0);
    info = g_windowMgr.itemCollectionWnd;
  }
  if (!Visible(info) || info->m_item.GetItemId() != button.m_itemId) throw runtime_error("Cannot open the accessory description.");
  Json lines(jsoncons::json_array_arg);
  for (const auto& line : info->m_viewer->lines) lines.push_back(Utf8(line));
  return Json(jsoncons::json_object_arg, {{"item", button.m_itemId}, {"name", Utf8(button.m_tooltip)}, {"lines", std::move(lines)}});
}

Json StyleFavoriteAdd(CGameMode&, const Json&) {
  auto& shop = Shop();
  auto& display = *Editable(shop).m_display;
  auto& favorites = Favorites(shop);
  if (favorites.m_slots[0] && favorites.m_slots[1]) throw runtime_error("Both favorite slots are full.");
  shop.RefreshFavoriteButton();
  if (!Enabled(display.m_favoriteButton) || display.m_favoriteButton->m_argument) throw runtime_error("This look is already saved.");
  display.SendMsg(display.m_favoriteButton, UM_COMMAND, ID_BOOKMARK, 0, 0, 0);
  return Ok();
}
Json StyleFavoriteSelect(CGameMode&, const Json& args) {
  const int slot = Int(args, "slot", 0, 1);
  auto& favorites = OccupiedSlot(Shop(), slot);
  SelectFavorite(favorites, slot);
  return Look(*favorites.m_slots[slot]->m_display);
}
Json StyleFavoriteLoad(CGameMode&, const Json& args) {
  auto& shop = Shop();
  const int slot = Int(args, "slot", 0, 1);
  auto& favorites = OccupiedSlot(shop, slot);
  SelectFavorite(favorites, slot);
  favorites.SendMsg(nullptr, UM_REFRESH_PAGES, 0, 0, 0, 0);
  return Look(*Editable(shop).m_display);
}
Json StyleFavoriteRotate(CGameMode&, const Json& args) {
  const int slot = Int(args, "slot", 0, 1);
  auto& favorites = OccupiedSlot(Shop(), slot);
  auto* button = Left(args) ? favorites.rotateLeftButtons[slot] : favorites.rotateRightButtons[slot];
  if (!Enabled(button)) throw runtime_error("This favorite cannot be rotated.");
  favorites.SendMsg(button, UM_COMMAND, button->geometry.id, 0, 0, 0);
  return Look(*favorites.m_slots[slot]->m_display);
}
Json StyleFavoriteDelete(CGameMode&, const Json& args) {
  const int slot = Int(args, "slot", 0, 1);
  auto& favorites = OccupiedSlot(Shop(), slot);
  auto* button = favorites.deleteStyleButtons[slot];
  if (!Enabled(button)) throw runtime_error("This favorite cannot be deleted.");
  favorites.SendMsg(button, UM_COMMAND, ID_CLOSE, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"requested", true}});
}
Json StylePaymentToggle(CGameMode&, const Json& args) {
  auto* info = PaymentPanel(Shop());
  if (!info || info->m_dirty || info->m_list.empty()) throw runtime_error("Wait for a look with payment rows in game_style.");
  const int row = Int(args, "row", 0, info->m_list.size() - 1);
  auto* check = info->m_checks[row];
  if (!Visible(check) || check->m_disabled || check->m_hidden) throw runtime_error("The payment checkbox is unavailable.");
  // DrawPayments recalculates affordability and checkbox states on the next paint.
  check->SetChecked(check->geometry.state == CHECKBOX_UNCHECKED);
  return Json(jsoncons::json_object_arg, {{"prices_pending", true}});
}
Json StyleBuy(CGameMode&, const Json&) {
  auto& shop = Shop();
  auto* info = PaymentPanel(shop);
  if (!info) throw runtime_error("Select a saved look before buying from favorites.");
  if (info->m_dirty) throw runtime_error("Wait a frame for prices and review game_style before buying.");
  if (!CanBuy(shop, *info)) throw runtime_error("No payable look is selected. Check game_style for costs and requirements.");
  // Recheck the balance and coupons in case inventory changed since the panel was drawn.
  int row = 0, total = 0;
  for (int type : info->m_list) {
    int zeny = 0, item = 0, costume = 0;
    info->GetPayment(type, &zeny, &item, &costume);
    if (zeny < 0 || zeny > INT_MAX - total || !info->CheckPayment(row, zeny ? total + zeny : 0, item, 0)) {
      info->Invalidate();
      throw runtime_error("The required zeny or coupon is unavailable.");
    }
    total += zeny;
    ++row;
  }
  shop.SendMsg(shop.m_buyButton, UM_COMMAND, ID_BUY, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"requested", true}});
}
Json StyleClose(CGameMode&, const Json&) {
  Shop().SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0);
  return Ok();
}

namespace {
  UISecondCostumeWnd& DressRoom() {
    RequireNoDialog();
    if (!Visible(g_windowMgr.secondCostumeWnd)) throw runtime_error("Open the Dress Room in game first.");
    return *g_windowMgr.secondCostumeWnd;
  }

  UIPreviewEquipWnd* FittingWindow() {
    return static_cast<UIPreviewEquipWnd*>(g_windowMgr.LookupWindow(WID_PREVIEWEQUIPWND));
  }

  UIPreviewEquipWnd& Fitting() {
    RequireNoDialog();
    auto* window = FittingWindow();
    if (!Visible(window) || !window->m_render) throw runtime_error("Try on an item with game_equipment_preview_try first.");
    return *window;
  }

  bool CanTry(const UIItemCollectionWnd* info) {
    // The client creates this button only for identified, previewable, non-effect gear.
    return Visible(info) && Enabled(info->m_withdrawButton) && info->m_withdrawButton->geometry.id == ID_PREVIEW;
  }
}

Json DressRoomState(CGameMode&, const Json&) {
  auto* room = g_windowMgr.secondCostumeWnd;
  if (!Visible(room)) return Json(jsoncons::json_object_arg, {{"open", false}});
  Json choices(jsoncons::json_array_arg), selected(jsoncons::json_array_arg);
  for (int tab = 0; tab < 4; ++tab) {
    const auto& entries = room->m_entries[tab];
    const int index = room->m_selected[tab];
    if (index >= 0 && static_cast<std::size_t>(index) < entries.size()) {
      selected.push_back(Json(jsoncons::json_object_arg, {{"tab", tab}, {"index", index},
        {"name", Utf8(entries[index].name)}, {"value", entries[index].value}}));
    }
    if (room->m_tab != tab) continue;
    for (std::size_t i = 0; i < entries.size(); ++i) {
      choices.push_back(Json(jsoncons::json_object_arg, {{"index", i}, {"name", Utf8(entries[i].name)}, {"value", entries[i].value}}));
    }
  }
  return Json(jsoncons::json_object_arg, {{"open", true}, {"tab", room->m_tab}, {"direction", room->m_direction},
    {"selected", std::move(selected)}, {"choices", std::move(choices)}});
}
Json DressRoomTab(CGameMode&, const Json& args) {
  auto& room = DressRoom();
  const int tab = Int(args, "tab", 0, 3);
  room.m_typeCombo->Select(tab);
  room.SendMsg(room.m_typeCombo, UM_COMBOBOX_SELECTED, tab, 0, 0, 0);
  return Ok();
}
Json DressRoomSelect(CGameMode&, const Json& args) {
  auto& room = DressRoom();
  const auto& entries = room.m_entries[room.m_tab];
  if (entries.empty()) throw runtime_error("There are no choices in this category.");
  const int index = Int(args, "index", 0, entries.size() - 1);
  auto& list = *room.m_list;
  if (list.verticalOverflow) list.SendMsg(nullptr, UM_SCROLLVERT, index - list.topLine, 0, 0, 0);
  list.SendMsg(nullptr, UM_SETCURITEM, index, 0, 0, 0);
  room.SendMsg(&list, UM_COMMAND, ID_SELECT_ITEM, index, 0, 0);
  return Json(jsoncons::json_object_arg, {{"name", Utf8(entries[index].name)}, {"value", entries[index].value}});
}
Json DressRoomRotate(CGameMode&, const Json& args) {
  auto& room = DressRoom();
  room.SendMsg(nullptr, UM_COMMAND, Left(args) ? ID_LEFT : ID_RIGHT, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"direction", room.m_direction}});
}
Json DressRoomReset(CGameMode&, const Json&) {
  auto& room = DressRoom();
  room.SelectSavedEntries();
  room.RefreshList(room.m_tab);
  return Ok();
}
Json DressRoomClose(CGameMode&, const Json&) {
  DressRoom().SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0);
  return Ok();
}

Json EquipmentPreviewState(CGameMode&, const Json&) {
  const auto* window = FittingWindow();
  const auto* info = g_windowMgr.itemCollectionWnd;
  Json result(jsoncons::json_object_arg, {{"open", Visible(window)}, {"can_try", CanTry(info)}});
  if (Visible(info)) result.insert_or_assign("description_item", info->m_item.GetItemId());
  if (Visible(window) && window->m_render) {
    const auto& render = *window->m_render;
    result.insert_or_assign("direction", render.GetActionIndex());
    result.insert_or_assign("top", render.GetUpperHeadgear());
    result.insert_or_assign("middle", render.GetMiddleHeadgear());
    result.insert_or_assign("bottom", render.GetLowerHeadgear());
    result.insert_or_assign("robe", render.GetRobe());
  }
  return result;
}
Json EquipmentPreviewTry(CGameMode& game, const Json& args) {
  RequireNoDialog();
  auto* info = g_windowMgr.itemCollectionWnd;
  if (!CanTry(info)) throw runtime_error("Open the description of an item with a Preview button first.");
  info->SendMsg(info->m_withdrawButton, UM_COMMAND, ID_PREVIEW, 0, 0, 0);
  if (!Visible(FittingWindow())) throw runtime_error("The client could not open the equipment preview.");
  return EquipmentPreviewState(game, args);
}
Json EquipmentPreviewRotate(CGameMode&, const Json& args) {
  auto& window = Fitting();
  auto* button = Left(args) ? window.m_leftButton : window.m_rightButton;
  if (!Enabled(button)) throw runtime_error("The preview rotation control is unavailable.");
  window.SendMsg(button, UM_COMMAND, button->geometry.id, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"direction", window.m_render->GetActionIndex()}});
}
Json EquipmentPreviewReset(CGameMode&, const Json&) {
  auto& window = Fitting();
  if (!Enabled(window.m_actionButton)) throw runtime_error("The preview reset control is unavailable.");
  window.SendMsg(window.m_actionButton, UM_COMMAND, ID_RESET, 0, 0, 0);
  return Ok();
}
Json EquipmentPreviewClose(CGameMode&, const Json&) {
  Fitting().SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0);
  return Ok();
}
}
