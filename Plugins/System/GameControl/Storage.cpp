#include "ActionArgs.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Skills/SkillId.h"
#include "Contents/Skills/SkillInfo.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Edit/ItemFilterEnums.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Items/UIItemStoreComboBox.h"
#include "UI/Items/UIItemStoreFindWnd.h"
#include "UI/Items/UIItemStoreWnd.h"
#include "UI/Items/UIItemWnd.h"
#include "UI/Items/UISelectCartWnd.h"
#include "UI/Lists/UITabControl.h"
#include "UI/Shop/UIMerchantItemWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace gamecontrol {
namespace {
  bool Visible(const UIWindow* window) {
    return window && window->geometry.visible != WINDOW_HIDDEN;
  }

  UIItemStoreWnd& Store() {
    if (!Visible(g_windowMgr.itemStoreWnd)) throw runtime_error("Open storage in game first.");
    return *g_windowMgr.itemStoreWnd;
  }

  bool Writable() {
    return !g_session.m_guildStorageInUse && (!g_session.m_guildStorageOpen || g_session.m_guildStoragePermission);
  }

  void RequireCart() {
    // This is the cart check used by UIBasicInfoWnd and the Change Cart skill.
    if (g_session.cartType <= 0) throw runtime_error("No pushcart is equipped.");
  }

  UIItemWnd& InventoryWindow() {
    if (!Visible(g_windowMgr.itemWnd)) throw runtime_error("Open the inventory first with game_inventory_open.");
    return *g_windowMgr.itemWnd;
  }

  UIItemWnd& PersonalTab() {
    auto& inventory = InventoryWindow();
    if (inventory.categoryFilter != INVENTORY_ITEM_TAB_PRIVATE) throw runtime_error("Select inventory tab 3 (personal) first.");
    return inventory;
  }

  Json Contents(const std::list<ITEM_INFO>& items, bool personalOnly = false) {
    Json list(jsoncons::json_array_arg);
    for (const auto& item : items) {
      if (!item.itemIndex || item.quantity <= 0 || (personalOnly && !item.placeEtcTab)) continue;
      Json entry = ItemJson(item);
      entry.insert_or_assign("pending", item.flagged != 0);
      list.push_back(std::move(entry));
    }
    return list;
  }

  const ITEM_INFO& SourceItem(const std::list<ITEM_INFO>& items, const Json& arguments) {
    const auto index = static_cast<std::uint32_t>(Int(arguments, "index", 1, 0xffff));
    for (const auto& item : items) {
      if (item.itemIndex != index || item.quantity <= 0) continue;
      if (item.flagged) throw runtime_error("A request for this item is already pending.");
      return item;
    }
    throw runtime_error("No item at that index in the source container. Refresh its item list.");
  }

  // UIItemStoreWnd refreshes from GetCartItemInfoBySequence; UIMerchantItemWnd uses
  // GetMerchantShopItemInfoBySequence. The session's names do not match the visible containers.
  enum class Bag { Inventory, Storage, Cart, Personal };

  Json Transfer(CGameMode& game, const Json& arguments, Bag from, Bag to, int message) {
    if (from == Bag::Storage || to == Bag::Storage) {
      Store();
      if (!Writable()) throw runtime_error("Guild storage is in use or read-only.");
    }
    if (from == Bag::Cart || to == Bag::Cart) {
      RequireCart();
      if (game.IsMenuWindowOpen() || g_windowMgr.merchantShopMakeWnd || g_windowMgr.merchantItemMyShopWnd)
        throw runtime_error("Close the item menu or vending shop before moving cart items.");
    }
    if (g_windowMgr.LookupWindow(WID_EXCHANGEUI) || g_windowMgr.sayDialogWnd || g_windowMgr.choose3Wnd)
      throw runtime_error("Finish the trade or NPC dialog before moving items.");
    const auto& item = SourceItem(from == Bag::Inventory ? g_session.m_inventoryItems :
                                  from == Bag::Storage ? g_session.m_cartItems : g_session.m_merchantShopItems, arguments);
    if (from == Bag::Inventory) {
      if (item.itemIndex == g_session.equippedArrowIndex) throw runtime_error("Unequip the ammunition first.");
      if (item.placeEtcTab && g_session.m_blockPrivateTab) throw runtime_error("The personal tab is locked for transfers.");
    }
    const int amount = Has(arguments, "amount") ? Int(arguments, "amount", 1, item.quantity) : item.quantity;
    // As in the quick transfers in UIItemWindows.cpp, only ordinary transfers consume the readiness flag.
    if (to != Bag::Personal) {
      if (!game.inventoryChanged) throw runtime_error("Waiting for the previous inventory transfer.");
      game.inventoryChanged = 0;
    }
    game.SendMsg(message, static_cast<int>(item.itemIndex), amount, 0, 0);
    return Json(jsoncons::json_object_arg, {{"requested", true}, {"amount", amount}});
  }

  Json CartChoices() {
    Json types(jsoncons::json_array_arg);
    if (Visible(g_windowMgr.selectCartWnd)) {
      for (int type : g_windowMgr.selectCartWnd->cartTypes) types.push_back(type);
    }
    return types;
  }
}

Json StorageState(CGameMode& game, const Json&) {
  if (!Visible(g_windowMgr.itemStoreWnd)) return Json(jsoncons::json_object_arg, {{"open", false}});
  const auto& store = Store();
  return Json(jsoncons::json_object_arg, {{"open", true}, {"guild", g_session.m_guildStorageOpen != 0},
    {"writable", Writable()}, {"transfer_ready", game.inventoryChanged != 0}, {"count", store.m_itemCount},
    {"capacity", store.m_capacity}, {"items", Contents(g_session.m_cartItems)}});
}

Json CartState(CGameMode& game, const Json&) {
  const bool equipped = g_session.cartType > 0;
  Json result(jsoncons::json_object_arg, {{"equipped", equipped}, {"open", Visible(g_windowMgr.merchantItemWnd)},
    {"selection_open", Visible(g_windowMgr.selectCartWnd)}, {"choices", CartChoices()}});
  if (equipped) {
    result.insert_or_assign("count", g_session.cartCount);
    result.insert_or_assign("capacity", g_session.cartMaxCount);
    result.insert_or_assign("weight", g_session.cartWeight);
    result.insert_or_assign("max_weight", g_session.cartMaxWeight);
    result.insert_or_assign("transfer_ready", game.inventoryChanged != 0);
    result.insert_or_assign("items", Contents(g_session.m_merchantShopItems));
  }
  return result;
}

Json PersonalInventory(CGameMode&, const Json&) {
  Json result(jsoncons::json_object_arg, {{"open", Visible(g_windowMgr.itemWnd)}, {"locked", g_session.m_blockPrivateTab},
    {"sorted", g_session.m_sortPrivateTab}, {"drop_locked", g_session.m_lockItemDrop},
    {"inventory_capacity", 100 + g_session.extraInventorySlots}, {"items", Contents(g_session.m_inventoryItems, true)}});
  if (Visible(g_windowMgr.itemWnd)) result.insert_or_assign("active_tab", g_windowMgr.itemWnd->categoryFilter);
  return result;
}

Json StorageDeposit(CGameMode& game, const Json& arguments) {
  return Transfer(game, arguments, Bag::Inventory, Bag::Storage, MM_ADD_ITEM_TO_STORE);
}
Json StorageWithdraw(CGameMode& game, const Json& arguments) {
  return Transfer(game, arguments, Bag::Storage, Bag::Inventory, MM_MOVE_ITEM_FROM_STORE_TO_BODY);
}
Json CartDeposit(CGameMode& game, const Json& arguments) {
  return Transfer(game, arguments, Bag::Inventory, Bag::Cart, MM_MOVE_ITEM_FROM_BODY_TO_CART);
}
Json CartWithdraw(CGameMode& game, const Json& arguments) {
  return Transfer(game, arguments, Bag::Cart, Bag::Inventory, MM_MOVE_ITEM_FROM_CART_TO_BODY);
}
Json StorageToCart(CGameMode& game, const Json& arguments) {
  return Transfer(game, arguments, Bag::Storage, Bag::Cart, MM_MOVE_ITEM_FROM_STORE_TO_CART);
}
Json CartToStorage(CGameMode& game, const Json& arguments) {
  return Transfer(game, arguments, Bag::Cart, Bag::Storage, MM_MOVE_ITEM_FROM_CART_TO_STORE);
}
// The two shift-click messages are named backwards: source 0/1 is storage, source 2 is the cart.
Json StorageToPersonal(CGameMode& game, const Json& arguments) {
  return Transfer(game, arguments, Bag::Storage, Bag::Personal, MM_MOVE_ITEM_TO_PERSONAL);
}
Json CartToPersonal(CGameMode& game, const Json& arguments) {
  return Transfer(game, arguments, Bag::Cart, Bag::Personal, MM_MOVE_ITEM_TO_PERSONAL_FROM_STORAGE);
}

Json InventoryPersonal(CGameMode& game, const Json& arguments) {
  const auto& item = SourceItem(g_session.m_inventoryItems, arguments);
  if (!Has(arguments, "personal")) throw invalid_argument("Specify personal as true or false.");
  const bool personal = Bool(arguments, "personal", false);
  if (personal == (item.placeEtcTab != 0)) throw runtime_error("The item is already on that tab.");
  // Shift-click passes the current tab, not the desired tab.
  game.SendMsg(MM_INVENTORY_TAB, static_cast<int>(item.itemIndex), item.placeEtcTab != 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"requested", true}});
}

Json StorageClose(CGameMode&, const Json&) {
  // Let the window close the search and auxiliary tabs before requesting server closure.
  Store().SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"requested", true}});
}

Json StorageSearch(CGameMode&, const Json& arguments) {
  auto& store = Store();
  const auto text = Text(arguments, "name", store.searchEdit->maximum);
  store.searchEdit->SetText(text.c_str());
  store.SendMsg(nullptr, UM_COMMAND, ID_FIND, 0, 0, 0);
  if (!Visible(g_windowMgr.itemStoreFindWnd)) throw runtime_error("The storage search window did not open.");
  return Json(jsoncons::json_object_arg, {{"items", Contents(g_windowMgr.itemStoreFindWnd->items)}});
}

Json StorageSearchClose(CGameMode&, const Json&) {
  Store();
  if (!Visible(g_windowMgr.itemStoreFindWnd)) throw runtime_error("Storage search is not open.");
  g_windowMgr.itemStoreFindWnd->SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0);
  return Ok();
}

Json StorageSort(CGameMode&, const Json& arguments) {
  auto& store = Store();
  const int order = Int(arguments, "order", 0, 2);
  store.sortCombo->Select(order);
  store.SendMsg(store.sortCombo, UM_COMBOBOX_SELECTED, order, 0, 0, 0);
  return Ok();
}

Json StorageTab(CGameMode&, const Json& arguments) {
  auto& store = Store();
  const int tab = Int(arguments, "tab", 0, 7);
  const bool open = Bool(arguments, "open", true);
  if (!store.tabs[tab]) throw runtime_error("The storage tab is unavailable.");
  store.SetTabChecked(tab, open);
  if (Visible(store.m_tabWindows[tab]) != open) throw runtime_error("Could not change the storage tab.");
  return Ok();
}

Json CartOpen(CGameMode&, const Json&) {
  RequireCart();
  if (g_windowMgr.LookupWindow(WID_MERGEITEMWND)) throw runtime_error("Close the item merge window first.");
  if (!Visible(g_windowMgr.EnsureWindow(WID_MERCHANTITEMWND))) throw runtime_error("Cannot open the cart now.");
  return Ok();
}
Json CartClose(CGameMode&, const Json&) {
  if (!g_windowMgr.CloseWindow(WID_MERCHANTITEMWND)) throw runtime_error("The cart window is not open.");
  return Ok();
}
Json CartRemove(CGameMode& game, const Json&) {
  RequireCart();
  if (g_windowMgr.merchantShopMakeWnd || g_windowMgr.merchantItemMyShopWnd) throw runtime_error("Close vending first.");
  constexpr int uninstallCart = 6; // UIEquipWnd::UpdateCharacterView, UNINSTALLATION_CART
  game.SendMsg(MM_REQ_CARTOFF, uninstallCart, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"requested", true}});
}
Json CartChange(CGameMode& game, const Json&) {
  RequireCart();
  if (g_windowMgr.selectCartWnd) throw runtime_error("Cart selection is already open; check game_cart.");
  const CSkillInfo* skill = g_session.m_skillBundle.Find(MC_CHANGECART);
  if (!skill || !skill->available || skill->level <= 0 || g_session.m_sp < 40)
    throw runtime_error("Change Cart requires the learned skill and 40 SP.");
  game.SendMsg(MM_USE_SKILL, MC_CHANGECART, static_cast<int>(g_session.m_aid), skill->level, 0);
  if (!Visible(g_windowMgr.selectCartWnd)) throw runtime_error("Cannot use Change Cart now.");
  return Json(jsoncons::json_object_arg, {{"choices", CartChoices()}});
}
Json CartSelect(CGameMode&, const Json& arguments) {
  auto* window = g_windowMgr.selectCartWnd;
  if (!Visible(window)) throw runtime_error("Cart selection is not open.");
  const int type = Int(arguments, "type", 0, 255);
  for (int offered : window->cartTypes) {
    if (type != offered) continue;
    window->SendMsg(nullptr, UM_COMMAND, 9000 + type, 0, 0, 0);
    return Json(jsoncons::json_object_arg, {{"requested", true}});
  }
  throw invalid_argument("That cart type was not offered; check game_cart.");
}
Json CartCancel(CGameMode&, const Json&) {
  if (!Visible(g_windowMgr.selectCartWnd)) throw runtime_error("Cart selection is not open.");
  g_windowMgr.selectCartWnd->SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0);
  return Ok();
}

Json InventoryOpen(CGameMode&, const Json&) {
  if (!Visible(g_windowMgr.EnsureWindow(WID_ITEMWND))) throw runtime_error("Cannot open inventory now.");
  return Ok();
}
Json InventoryClose(CGameMode&, const Json&) {
  if (!g_windowMgr.CloseWindow(WID_ITEMWND)) throw runtime_error("Inventory is not open.");
  return Ok();
}
Json InventoryTab(CGameMode&, const Json& arguments) {
  auto& inventory = InventoryWindow();
  const int tab = Int(arguments, "tab", 0, 3);
  inventory.tabs->SelectTab(tab);
  if (inventory.categoryFilter != tab) throw runtime_error("This inventory tab is unavailable.");
  return Ok();
}
Json PersonalLock(CGameMode&, const Json&) {
  PersonalTab().SendMsg(nullptr, UM_COMMAND, ID_TOGGLE_ITEM_TRADE_LOCK, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"locked", g_session.m_blockPrivateTab}});
}
Json PersonalSort(CGameMode&, const Json&) {
  PersonalTab().SendMsg(nullptr, UM_COMMAND, ID_SORT_ITEMS, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"sorted", g_session.m_sortPrivateTab}});
}
Json InventoryDropLock(CGameMode&, const Json&) {
  auto& inventory = InventoryWindow();
  const bool locked = !g_session.m_lockItemDrop;
  inventory.lockDropBox->SetChecked(locked);
  if (g_session.m_lockItemDrop != locked) throw runtime_error("The drop lock is unavailable.");
  return Json(jsoncons::json_object_arg, {{"drop_locked", g_session.m_lockItemDrop}});
}
Json InventoryExpand(CGameMode&, const Json&) {
  InventoryWindow().SendMsg(nullptr, UM_COMMAND, ID_EXTEND_INVENTORY, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"requested", true}});
}
}
