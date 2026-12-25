#include "ActionArgs.h"

#include "Client/Mode/ModeDragState.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Skills/ClientSkills.h"
#include "Contents/Skills/SkillId.h"
#include "Contents/Skills/SkillInfo.h"
#include "Contents/Tables/ForbiddenWords.h"
#include "Contents/World/World.h"
#include "Resource/World/TerrainResource.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Shop/UIMerchantItemMyShopWnd.h"
#include "UI/Shop/UIMerchantItemPurchaseMSGWnd.h"
#include "UI/Shop/UIMerchantItemPurchaseWnd.h"
#include "UI/Shop/UIMerchantItemShopWnd.h"
#include "UI/Shop/UIMerchantShopMakeWnd.h"
#include "UI/Shop/UIMerchantShopTitle.h"
#include "UI/Text/UIStaticText.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace gamecontrol {
namespace {
  UIMerchantItemPurchaseMSGWnd* Confirmation() {
    return static_cast<UIMerchantItemPurchaseMSGWnd*>(g_windowMgr.LookupWindow(WID_MERCHANTITEMPURCHASEMSGWND));
  }

  UIMerchantShopMakeWnd* Setup(bool buying) {
    return buying ? g_windowMgr.buyingShopMakeWnd : g_windowMgr.merchantShopMakeWnd;
  }

  UIMerchantItemMyShopWnd* Own(bool buying) {
    return buying ? g_windowMgr.buyingShopMyItemsWnd : g_windowMgr.merchantItemMyShopWnd;
  }

  UIMerchantItemShopWnd* Offers(bool buying) {
    return buying ? g_windowMgr.buyingShopItemsWnd : g_windowMgr.merchantItemShopWnd;
  }

  UIMerchantItemPurchaseWnd* Basket(bool buying) {
    return buying ? g_windowMgr.buyingShopPurchaseWnd : g_windowMgr.merchantItemPurchaseWnd;
  }

  void RequireIdle(CGameMode& game) {
    if (!game.scene->player || game.scene->player->render.state == ST_DEAD) throw runtime_error("A living player is required.");
    if (game.drag.source != DRAG_NONE || g_windowMgr.LookupWindow(WID_EXCHANGEUI)) throw runtime_error("Finish dragging or trading items first.");
  }

  void RequireAvailable(CGameMode& game) {
    RequireIdle(game);
    if (Setup(false) || Setup(true) || Own(false) || Own(true) || Offers(false) || Offers(true) || Basket(false) || Basket(true) || Confirmation())
      throw runtime_error("Finish the current player shop interaction first.");
  }

  Json Items(const std::list<ITEM_INFO>& items) {
    Json list(jsoncons::json_array_arg);
    for (const auto& item : items) {
      Json cards(jsoncons::json_array_arg);
      for (const auto card : item.cards) cards.push_back(card);
      list.push_back(Json(jsoncons::json_object_arg, {{"index", item.itemIndex}, {"id", item.GetItemId()}, {"name", Utf8(item.DisplayName(0))},
        {"amount", item.quantity}, {"price", item.realPrice}, {"identified", item.identified != 0}, {"refine", item.refiningLevel},
        {"damaged", item.damaged != 0}, {"cards", std::move(cards)}}));
    }
    return list;
  }

  Json State(bool buying) {
    Json result(jsoncons::json_object_arg);
    if (auto* setup = Setup(buying)) {
      result.insert_or_assign("state", setup->suspended ? "placement" : "setup");
      result.insert_or_assign("assistant", setup->itemsSet != 0);
      result.insert_or_assign("slots", setup->slotCount);
      result.insert_or_assign("eligible", Items(g_session.m_merchantMyShopItems));
      result.insert_or_assign("selected", Items(g_session.m_merchantPurchaseSavedItems));
    } else if (auto* own = Own(buying)) {
      result.insert_or_assign("state", "own");
      result.insert_or_assign("assistant", own->shopOpen != 0);
      if (own->shopOpen) result.insert_or_assign("assistant_id", static_cast<unsigned>(own->offlineStoreId));
      if (buying) result.insert_or_assign("budget", own->buyingZeny);
      result.insert_or_assign("items", Items(g_session.m_merchantPurchaseItems));
    } else if (auto* basket = Basket(buying)) {
      result.insert_or_assign("state", "viewing");
      result.insert_or_assign("owner", static_cast<unsigned>(basket->merchantId));
      result.insert_or_assign("store", static_cast<unsigned>(basket->storeId));
      result.insert_or_assign("items", Items(g_session.m_merchantMirrorItems));
      result.insert_or_assign("selected", Items(g_session.m_merchantHopeToSellItems));
      if (buying && Offers(true)) {
        result.insert_or_assign("budget", Offers(true)->buyingZeny);
        result.insert_or_assign("eligible", Items(g_session.m_merchantMyShopItems));
      }
    } else if (auto* confirm = buying ? nullptr : Confirmation()) {
      result.insert_or_assign("state", "confirm");
      result.insert_or_assign("owner", static_cast<unsigned>(confirm->purchaseIndex));
      result.insert_or_assign("store", static_cast<unsigned>(confirm->purchaseAmount));
      result.insert_or_assign("selected", Items(g_session.m_merchantHopeToSellItems));
      result.insert_or_assign("total", g_session.GetMerchantHopeToSellItemTotalPrice());
    } else {
      result.insert_or_assign("state", "closed");
    }
    return result;
  }

  Json Browse(CGameMode& game, const Json& args, bool buying) {
    RequireAvailable(game);
    const auto owner = static_cast<unsigned>(Integer(args, "owner", 1, UINT_MAX));
    if (owner == g_session.m_aid) throw invalid_argument("Cannot trade with yourself.");
    for (auto* actor : game.scene->actors) {
      auto* title = static_cast<UIMerchantShopTitle*>(actor->actorWindows[buying ? 4 : 2]);
      if (!title || title->ownerAid != owner) continue;
      const auto previous = game.merchantShopRequestTick;
      title->OnLBtnDblClk(0, 0);
      if (previous == game.merchantShopRequestTick) throw runtime_error("Shop list request rejected; allow a second between requests.");
      return Ok();
    }
    throw runtime_error("No matching shop sign in sight.");
  }

  Json Begin(CGameMode& game, bool buying) {
    RequireAvailable(game);
    const auto id = buying ? ALL_BUYING_STORE : MC_VENDING;
    const auto* skill = g_session.m_skillBundle.Find(id);
    if (!skill || !skill->available || skill->level <= 0) throw runtime_error("The character cannot use this shop skill.");
    if (game.scene->player->isRiding || game.scene->player->render.state == ST_SIT || game.IsMenuWindowOpen() ||
        g_windowMgr.chatRoomWnd || g_windowMgr.chatRoomMakeWnd || g_windowMgr.LookupWindow(WID_COLLECTIONSYSTEMWND))
      throw runtime_error("Cannot set up a shop in the current state.");
    if (!buying && (g_session.m_sp < 30 || g_session.cartType <= 0)) throw runtime_error("Vending requires a cart and 30 SP.");
    if (!game.ignoreSkillInterval && !g_session.IsRequestReady(id)) throw runtime_error("Shop skill is on cooldown.");
    game.SendMsg(MM_USE_SKILL, id, static_cast<int>(g_session.m_aid), skill->level, 0);
    return Ok();
  }

  // Validate the entire order before changing the shared merchant lists. The game removes source rows on drop.
  struct Line {
    const ITEM_INFO* item;
    int amount;
    int price;
  };

  struct Order {
    Line lines[13];
    int count = 0;
    long long total = 0;

    Order(const Json& args, bool buying, bool opening, int slots) {
      if (!Has(args, "items") || !args.at("items").is_array() || args.at("items").empty() ||
          args.at("items").size() > static_cast<unsigned>(slots) || args.at("items").size() > 13)
        throw invalid_argument("Supply a nonempty items array within the shop slot limit.");
      const auto& source = opening || buying ? g_session.m_merchantMyShopItems : g_session.m_merchantMirrorItems;
      for (const auto& row : args.at("items").array_range()) {
        if (!row.is_object()) throw invalid_argument("Each item must contain index, id, amount and price.");
        const auto index = static_cast<unsigned>(Int(row, "index", 1, USHRT_MAX));
        const int id = Int(row, "id", 1);
        const int amount = Int(row, "amount", 1, 30000);
        const int price = Int(row, "price", opening || buying ? 1 : 0, opening ? (buying ? 99990000 : 1000000000) : INT_MAX);
        const auto it = std::find_if(source.begin(), source.end(), [index](const ITEM_INFO& item) { return item.itemIndex == index; });
        if (it == source.end() || it->GetItemId() != id || it->quantity <= 0) throw runtime_error("Item is no longer available at this index.");
        for (int i = 0; i < count; ++i) {
          if (lines[i].item == &*it || (buying && lines[i].item->GetItemId() == id)) throw invalid_argument("Duplicate shop row.");
        }
        if (opening && buying) {
          if (amount > 9999 - it->quantity) throw invalid_argument("Requested quantity plus inventory must not exceed 9999.");
        } else if (amount > it->quantity) throw invalid_argument("Amount exceeds available quantity.");
        if (opening && !buying && !it->identified) throw invalid_argument("Cannot vend an unidentified item.");
        if (!opening && it->realPrice != price) throw runtime_error("Price changed; check the current listing.");
        if (!opening && buying) {
          const auto& offers = g_session.m_merchantMirrorItems;
          const auto offer = std::find_if(offers.begin(), offers.end(), [id](const ITEM_INFO& item) { return item.GetItemId() == id; });
          if (offer == offers.end() || amount > offer->quantity || offer->realPrice != it->realPrice)
            throw runtime_error("The buying store does not request that quantity at this price.");
        }
        lines[count++] = {&*it, amount, price};
        total += static_cast<long long>(amount) * price;
      }
    }

    void Drop(CGameMode& game, UIWindow& window, bool buying, bool opening) const {
      const int source = opening ? (buying ? DRAG_BUYINGSTORE_SHOP_LIST : DRAG_VENDING_SHOP_LIST)
                                 : (buying ? DRAG_PURCHASE_MIRROR_LIST : DRAG_VENDING_ITEM_SHOP);
      const auto& selected = opening ? g_session.m_merchantPurchaseSavedItems : g_session.m_merchantHopeToSellItems;
      if (!selected.empty()) throw runtime_error("The selection must be empty; cancel and reopen first.");
      for (int i = 0; i < count; ++i) {
        const auto& line = lines[i];
        const auto index = line.item->itemIndex;
        const int quantity = opening && buying ? line.item->quantity : line.amount;
        game.BeginDragItem(source, *line.item, quantity, -1);
        window.SendMsg(nullptr, UM_DROP, 0, 0, 0, 0);
        if (selected.size() != static_cast<unsigned>(i + 1) || selected.back().itemIndex != index || selected.back().quantity != quantity)
          throw runtime_error("Shop rejected a row; cancel the selection before retrying.");
      }
    }
  };

  void CheckStore(const Json& args, int owner, int store) {
    if (Integer(args, "owner", 1, UINT_MAX) != static_cast<unsigned>(owner) || Integer(args, "store", 0, UINT_MAX) != static_cast<unsigned>(store))
      throw runtime_error("The active shop has changed.");
  }

  Json Trade(CGameMode& game, const Json& args, bool buying) {
    RequireIdle(game);
    auto* basket = Basket(buying);
    auto* shop = Offers(buying);
    if (!basket || !shop || Basket(!buying) || basket->merchantId != shop->ownerAid || Confirmation() || (buying && !g_windowMgr.purchaseMirrorItemWnd))
      throw runtime_error("Open a matching player shop first.");
    CheckStore(args, basket->merchantId, basket->storeId);
    const Order order(args, buying, false, buying ? 5 : 13);
    if (buying && (order.total > shop->buyingZeny || order.total + g_session.m_zeny > INT_MAX)) throw runtime_error("Sale exceeds buyer budget or your Zeny limit.");
    if (!buying && order.total > g_session.m_zeny) throw runtime_error("Not enough Zeny.");
    order.Drop(game, *basket, buying, false);
    if (g_session.GetMerchantHopeToSellItemTotalPrice() != order.total) throw runtime_error("Unexpected shop total; cancel the selection.");
    basket->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
    if (!buying && !Confirmation()) throw runtime_error("The purchase confirmation did not open.");
    return Json(jsoncons::json_object_arg, {{"ok", true}, {"total", order.total}, {"confirmation_required", !buying}});
  }

  Json Open(CGameMode& game, const Json& args, bool buying) {
    RequireIdle(game);
    auto* setup = Setup(buying);
    if (!setup || setup->suspended || Setup(!buying) || Basket(true) || (buying ? !g_windowMgr.buyingShopMirrorItemWnd : !g_windowMgr.merchantMirrorItemWnd))
      throw runtime_error("An active shop setup window is required.");
    if (g_windowMgr.chatRoomWnd || g_windowMgr.chatRoomMakeWnd || g_windowMgr.HasTitleAtActorCell(g_session.m_aid))
      throw runtime_error("Leave the chat room or move off the occupied shop cell.");
    const auto title = Text(args, "title", 36);
    if (title.find_first_of("\r\n") != title.npos || !g_forbiddenWords.Allows(title.c_str())) throw invalid_argument("Invalid shop title.");
    const int budget = buying ? Int(args, "budget", 1, g_session.m_zeny) : 0;
    const Order order(args, buying, true, setup->slotCount);
    if (!buying && order.total + g_session.m_zeny > INT_MAX) throw runtime_error("Sales would exceed the Zeny limit.");
    order.Drop(game, *setup, buying, true);
    setup->titleEdit->SetText(title.c_str());
    if (buying) setup->zenyLimitEdit->SetText(std::to_string(budget).c_str());
    for (int i = 0; i < order.count; ++i) {
      setup->priceEdits[i]->SetText(std::to_string(order.lines[i].price).c_str());
      if (buying) setup->quantityEdits[i]->SetText(std::to_string(order.lines[i].amount).c_str());
    }
    const bool assistant = setup->itemsSet != 0;
    setup->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
    if (assistant && (!Setup(buying) || !Setup(buying)->suspended)) throw runtime_error("Shop setup did not enter placement mode.");
    if (!assistant && !buying && !g_session.m_merchantPurchaseSavedItems.empty()) throw runtime_error("Vending setup was not submitted.");
    if (!assistant && buying && g_session.storeTitle != title) throw runtime_error("Buying store setup was not submitted.");
    return Json(jsoncons::json_object_arg, {{"ok", true}, {"placement_required", assistant}});
  }

  Json Cancel(bool buying) {
    if (!buying && Confirmation()) Confirmation()->SendMsg(nullptr, UM_COMMAND, ID_CANCEL, 0, 0, 0);
    else if (auto* basket = Basket(buying)) basket->SendMsg(nullptr, UM_COMMAND, ID_CANCEL, 0, 0, 0);
    else if (auto* setup = Setup(buying)) {
      // In placement mode the first Cancel only returns to the editor.
      if (setup->suspended) setup->SendMsg(nullptr, UM_COMMAND, ID_CANCEL, 0, 0, 0);
      setup->SendMsg(nullptr, UM_COMMAND, ID_CANCEL, 0, 0, 0);
    } else throw runtime_error("No matching setup or trade to cancel.");
    return Ok();
  }

  Json Close(bool buying) {
    auto* own = Own(buying);
    if (!own) throw runtime_error("Your shop window is not open.");
    const bool assistant = own->shopOpen != 0;
    own->SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0);
    return Json(jsoncons::json_object_arg, {{"ok", true}, {"assistant_still_active", assistant}});
  }
}

Json PlayerShops(CGameMode& game, const Json&) {
  Json shops(jsoncons::json_array_arg);
  for (auto* actor : game.scene->actors) {
    for (int slot : {2, 4}) {
      auto* title = static_cast<UIMerchantShopTitle*>(actor->actorWindows[slot]);
      if (!title) continue;
      int x, y;
      game.WorldCell(actor->placement.position.x, actor->placement.position.z, x, y);
      shops.push_back(Json(jsoncons::json_object_arg, {{"owner", title->ownerAid}, {"buying", title->buyingShop != 0},
        {"title", Utf8(title->label->tooltip)}, {"x", x}, {"y", y}}));
    }
  }
  return Json(jsoncons::json_object_arg, {{"shops", std::move(shops)}});
}

Json VendingList(CGameMode&, const Json&) { return State(false); }
Json BuyingStoreList(CGameMode&, const Json&) { return State(true); }
Json VendingBrowse(CGameMode& game, const Json& args) { return Browse(game, args, false); }
Json BuyingStoreBrowse(CGameMode& game, const Json& args) { return Browse(game, args, true); }
Json VendingBegin(CGameMode& game, const Json&) { return Begin(game, false); }
Json BuyingStoreBegin(CGameMode& game, const Json&) { return Begin(game, true); }
Json VendingOpen(CGameMode& game, const Json& args) { return Open(game, args, false); }
Json BuyingStoreOpen(CGameMode& game, const Json& args) { return Open(game, args, true); }
Json VendingBuy(CGameMode& game, const Json& args) { return Trade(game, args, false); }
Json BuyingStoreSell(CGameMode& game, const Json& args) { return Trade(game, args, true); }
Json VendingCancel(CGameMode&, const Json&) { return Cancel(false); }
Json BuyingStoreCancel(CGameMode&, const Json&) { return Cancel(true); }
Json VendingClose(CGameMode&, const Json&) { return Close(false); }
Json BuyingStoreClose(CGameMode&, const Json&) { return Close(true); }

Json VendingConfirm(CGameMode& game, const Json& args) {
  RequireIdle(game);
  auto* confirm = Confirmation();
  if (!confirm || g_session.m_merchantHopeToSellItems.empty()) throw runtime_error("No purchase awaits confirmation.");
  CheckStore(args, confirm->purchaseIndex, confirm->purchaseAmount);
  if (Int(args, "total", 0, g_session.m_zeny) != g_session.GetMerchantHopeToSellItemTotalPrice()) throw runtime_error("Purchase total changed.");
  confirm->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
  return Ok();
}

Json ShopAssistantPlace(CGameMode& game, const Json& args) {
  RequireIdle(game);
  auto* setup = Setup(Bool(args, "buying", false));
  if (!setup || !setup->itemsSet || !setup->suspended || g_session.m_merchantPurchaseSavedItems.empty()) throw runtime_error("No assistant awaits placement.");
  const int x = Int(args, "x", 0, SHRT_MAX), y = Int(args, "y", 0, SHRT_MAX);
  if (!game.scene->terrain || !game.scene->terrain->Walkable(x, y)) throw invalid_argument("Select a walkable shop cell.");
  // ProcessGroundClick passes the picked column and row to SetSelection in this order.
  setup->SetSuspended(0);
  setup->SetSelection(static_cast<short>(x), static_cast<short>(y));
  setup->SendShopRequest();
  return Ok();
}

Json ShopAssistantWithdraw(CGameMode& game, const Json& args) {
  const bool buying = Bool(args, "buying", false);
  auto* own = Own(buying);
  const auto id = Integer(args, "assistant_id", 1, UINT_MAX);
  if (!own || !own->shopOpen || static_cast<unsigned>(own->offlineStoreId) != id) throw runtime_error("Open your matching assistant shop first.");
  // ID_CLOSE_OFFLINE_STORE after confirmation, unlike ID_CLOSE which only dismisses this window.
  game.SendMsg(MM_CLOSE_OFFLINE_STORE, own->offlineStoreId, 0, 0, 0);
  game.SendMsg(MM_RELEASE_QUEST, 0, 0, 0, 0);
  g_windowMgr.CloseWindow(buying ? WID_MERCHANTITEMMYSHOPWND_MODE_1 : WID_MERCHANTITEMMYSHOPWND);
  return Ok();
}
}
