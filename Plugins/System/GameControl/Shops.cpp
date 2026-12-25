#include "ActionArgs.h"
#include "UI/Acceptance/UIJoinPartyAcceptWnd.h"
#include "UI/CashShop/UICashShopWnd.h"
#include "UI/Edit/UIEditCtrl_Currency.h"
#include "UI/Items/UIItemSellWnd.h"
#include "UI/Items/UIParaItemShopWnd.h"
#include "UI/Shop/UIBartermarketWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"
#include <timeapi.h>

namespace gamecontrol {
namespace {
  enum class Kind { Closed, Choice, Buy, Sell, Point, Market, Receipt, Barter, Expanded };
  struct Shop {
    Kind kind;
    const char* name;
    UIWindow* target = nullptr;
    UIWindow* offers = nullptr;
  };

  bool Visible(UIWindow* window) { return window && window->geometry.visible; }

  // The chooser remains allocated but hidden while waiting for the server. Market checkout likewise hides its basket.
  Shop CurrentShop() {
    auto& w = g_windowMgr;
    if (Visible(w.chooseSellBuyWnd)) return {Kind::Choice, "choice", w.chooseSellBuyWnd};
    if (Visible(w.paraResultWnd)) return {Kind::Receipt, "receipt", w.paraResultWnd};
    if (Visible(w.barterMarketWnd) && Visible(w.barterItemPurchaseWnd) && g_barterMarketItemMgr)
      return {Kind::Barter, "barter", w.barterItemPurchaseWnd, w.barterMarketWnd};
    if (Visible(w.expandedBarterMarketWnd) && Visible(w.expandedBarterItemPurchaseWnd) && g_expandedBarterMarketItemMgr)
      return {Kind::Expanded, "expanded_barter", w.expandedBarterItemPurchaseWnd, w.expandedBarterMarketWnd};
    if (Visible(w.paraItemShopWnd) && Visible(w.paraItemPurchaseWnd))
      return {Kind::Market, "market", w.paraItemPurchaseWnd, w.paraItemShopWnd};
    if (Visible(w.itemShopWnd)) {
      if (w.itemShopWnd->sellMode && Visible(w.itemSellWnd)) return {Kind::Sell, "sell", w.itemSellWnd, w.itemShopWnd};
      if (!w.itemShopWnd->sellMode && Visible(w.itemPurchaseWnd)) {
        if (w.itemPurchaseWnd->cashShopMode) return {Kind::Point, "point", w.itemPurchaseWnd, w.itemShopWnd};
        return {Kind::Buy, "buy", w.itemPurchaseWnd, w.itemShopWnd};
      }
    }
    return {Kind::Closed, w.chooseSellBuyWnd || w.paraItemPurchaseWnd ? "waiting" : "closed"};
  }

  void Ready(CGameMode& game) {
    if (game.isPlayerDead || game.isInitializing) throw runtime_error("The character cannot shop now.");
    if (game.drag.source != DRAG_NONE || g_windowMgr.Top() || g_windowMgr.LookupWindow(WID_EXCHANGEUI))
      throw runtime_error("Finish the current drag, trade or modal dialog first.");
  }

  void Command(UIWindow* window, int id) { window->SendMsg(nullptr, UM_COMMAND, id, 0, 0, 0); }

  Json Product(const ITEM_INFO& item, unsigned price) {
    Json entry = ItemJson(item);
    entry.insert_or_assign("price", price);
    return entry;
  }

  Json Requirement(int item, int amount, int refine) {
    return Json(jsoncons::json_object_arg, {{"item", item}, {"amount", amount}, {"refine", refine}});
  }

  Json BarterProduct(const BarterMarketItem& item) {
    Json entry = Product(item.ToItemInfo(), 0);
    entry.insert_or_assign("index", item.id);
    entry.insert_or_assign("weight", item.weight);
    Json costs(jsoncons::json_array_arg);
    costs.push_back(Requirement(item.currencyItemId, item.currencyAmount, 0));
    entry.insert_or_assign("requirements", std::move(costs));
    return entry;
  }

  Json BarterProduct(const BarterMarketEntry& item) {
    Json entry = Product(item.ToItemInfo(), item.price);
    entry.insert_or_assign("index", item.id);
    entry.insert_or_assign("weight", item.weight);
    Json costs(jsoncons::json_array_arg);
    for (const auto& cost : item.chunks) costs.push_back(Requirement(cost.itemId, cost.amount, cost.refine));
    entry.insert_or_assign("requirements", std::move(costs));
    return entry;
  }

  Json ShopProduct(const ITEM_INFO& item, bool unlimited) {
    Json entry = Product(item, item.realPrice);
    if (!item.uniqueItem) entry.insert_or_assign("index", Json::null());
    if (unlimited) entry.insert_or_assign("amount", -1);
    return entry;
  }

  long long Total(const std::list<ITEM_INFO>& items) {
    long long total = 0;
    for (const auto& item : items) total += static_cast<long long>(item.realPrice) * item.quantity;
    return total;
  }

  Json Choose(CGameMode& game, int id) {
    Ready(game);
    const Shop shop = CurrentShop();
    if (shop.kind != Kind::Choice) throw runtime_error("No NPC Buy/Sell prompt is open.");
    Command(shop.target, id);
    return Ok();
  }

  void CheckSale(const ITEM_INFO& item, int amount) {
    const auto owned = g_session.LookupClientItemByIdentity(item.itemIndex);
    if (!owned.itemIndex || owned.itemId != item.itemId || owned.quantity < amount || g_session.IsSlotItemIdentity(item.itemIndex) ||
        (owned.placeEtcTab && g_session.hotkeyAndSortOptions[10])) throw runtime_error("Item no longer available for sale.");
  }

  // UM_DROP consumes the live drag, can erase its source row, and reports zero even when it rejects the drop.
  Json ChangeBasket(CGameMode& game, const Json& args, bool sale, bool remove) {
    Ready(game);
    const Shop shop = CurrentShop();
    if (sale ? shop.kind != Kind::Sell : shop.kind != Kind::Buy && shop.kind != Kind::Point && shop.kind != Kind::Market)
      throw runtime_error("Open the corresponding NPC shop first.");
    const auto& basket = sale ? g_session.m_storageItems : g_session.m_purchaseItems;
    const int id = sale && !remove ? 0 : Int(args, "item", 1);
    const int index = sale || Has(args, "index") ? Int(args, "index", 1, USHRT_MAX) : 0;
    const auto& source = remove ? basket : g_session.m_shopItems;
    for (const auto& item : source) {
      if (id && item.GetItemId() != id) continue;
      if (sale || item.uniqueItem) {
        if (!index) throw invalid_argument("Specify the offer index for unique equipment.");
        if (item.itemIndex != static_cast<unsigned>(index)) continue;
      } else if (index) continue;
      const int amount = Has(args, "amount") ? Int(args, "amount", 1, 30000) : remove ? item.quantity : 1;
      if ((remove || sale || shop.kind == Kind::Market) && item.quantity != -1 && amount > item.quantity)
        throw invalid_argument("Quantity exceeds available amount.");
      const auto count = [&] {
        if (sale) return g_session.GetStorageItemNum(index);
        if (index) return g_session.GetPurchaseItemNum(index);
        for (const auto& row : basket) if (row.GetItemId() == id) return row.quantity;
        return 0;
      };
      const int before = count();
      if (!remove) {
        if (amount + before > 30000) throw invalid_argument("Basket quantity would exceed 30000.");
        if (sale) CheckSale(item, amount + before);
        else {
          if (g_session.IsEquipItemType(item.itemType) && before + amount > 1) throw invalid_argument("Buy equipment one at a time.");
          const bool point = shop.kind == Kind::Point;
          if (point && basket.size() >= 10) throw runtime_error("Point shop basket is full.");
          const long long budget = point ? static_cast<long long>(g_session.m_cashPoints) + g_session.m_kafraPoints : g_session.m_zeny;
          const long long total = Total(basket) + static_cast<long long>(item.realPrice) * amount;
          if (total > budget || total > INT_MAX) throw runtime_error("Insufficient funds for this basket.");
          if (shop.kind == Kind::Market) {
            long long weight = static_cast<long long>(item.priceFactor) * amount;
            for (const auto& row : basket)
              weight += static_cast<long long>(row.quantity) * (row.uniqueItem ? g_session.GetShopItemPriceFactor(row) : g_session.GetShopItemPriceFactorByItemId(row));
            if (weight + g_session.m_weight > g_session.m_maxWeight) throw runtime_error("Market basket exceeds the weight limit.");
          }
        }
      }
      const int from = remove ? (sale ? DRAG_ITEM_SELL : DRAG_ITEM_PURCHASE_CART) : DRAG_ITEM_NPC_SHOP;
      game.BeginDragItem(from, item, amount, -1);
      (remove ? shop.offers : shop.target)->SendMsg(nullptr, UM_DROP, remove ? (sale ? 1 : 0) : (shop.kind == Kind::Market ? amount : 0), 0, 0, 0);
      if (game.drag.source != DRAG_NONE) game.SendMsg(MM_CANCEL_DRAG, 0, 0, 0, 0);
      if (count() != before + (remove ? -amount : amount)) throw runtime_error("The client did not apply the requested quantity. Check game_shop_list.");
      return Ok();
    }
    throw invalid_argument("Item or index not found in this list.");
  }

  int SecondaryPoints(const Json& args, int total, int primary, int secondary) {
    const int points = Has(args, "points") ? Int(args, "points") : 0;
    if (points > total || points > secondary || total - points > primary || primary > INT_MAX - points)
      throw invalid_argument("The point split exceeds the price or available balances.");
    return points;
  }

  Json Submit(CGameMode& game, Kind kind, const Json& args) {
    Ready(game);
    const Shop shop = CurrentShop();
    if (shop.kind != kind) throw runtime_error("The requested shop is not open.");
    const auto& basket = kind == Kind::Sell ? g_session.m_storageItems : g_session.m_purchaseItems;
    if (basket.empty()) throw runtime_error("The basket is empty.");
    const long long total = Total(basket);
    // GameMode::SendMsg silently discards packets beyond its 2 KiB buffer.
    if (kind == Kind::Sell) {
      for (const auto& item : basket) CheckSale(item, item.quantity);
      if (basket.size() > 511 || !g_session.HasRequiredItems()) throw runtime_error("Sale exceeds available inventory or packet size.");
    } else if (kind == Kind::Point) {
      if (basket.size() > 10 || total > INT_MAX) throw runtime_error("Point shop basket exceeds client limits.");
      const int points = SecondaryPoints(args, static_cast<int>(total), g_session.m_cashPoints, g_session.m_kafraPoints);
      g_windowMgr.itemPurchaseWnd->quantityEdit->SetText(std::to_string(points).c_str());
      Command(shop.target, ID_OK);
      return Json(jsoncons::json_object_arg, {{"buy_pressed", true}, {"submitted", g_session.m_purchaseItems.empty()}});
    } else {
      const unsigned lineSize = kind == Kind::Market ? (basket.front().uniqueItem ? 10 : 8) : 6;
      if (basket.size() > (2048 - 4) / lineSize || total > g_session.m_zeny) throw runtime_error("Basket exceeds available zeny or packet size.");
    }
    Command(shop.target, ID_OK);
    return Json(jsoncons::json_object_arg, {{"submitted", true}, {"total", total}});
  }

  Json ChangeBarter(CGameMode& game, const Json& args, bool remove) {
    Ready(game);
    const Shop shop = CurrentShop();
    const int index = Int(args, "index");
    const bool expanded = shop.kind == Kind::Expanded;
    if (!expanded && shop.kind != Kind::Barter) throw runtime_error("No barter market is open.");
    const auto count = [&] { return expanded ? g_expandedBarterMarketItemMgr->GetValueById(index) : g_barterMarketItemMgr->GetAllItemValueById(index); };
    const int before = count();
    const int amount = Has(args, "amount") ? Int(args, "amount", 1, 30000) : remove ? before : 1;
    if (remove ? !amount || amount > before : amount + before > 30000) throw invalid_argument("Invalid barter quantity.");
    const auto validate = [&](int type, int stock) {
      if (remove) return;
      if (stock != -1 && amount > stock) throw invalid_argument("Insufficient offer stock.");
      if (amount + before > 1 && (g_session.IsEquipItemType(type) || g_session.IsShadowItemType(type)))
        throw invalid_argument("Exchange equipment one at a time.");
    };
    if (expanded) {
      const auto& mgr = *g_expandedBarterMarketItemMgr;
      const auto& rows = remove ? mgr.entries : mgr.items;
      const auto it = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.id == index; });
      if (it == rows.end()) throw invalid_argument("Unknown expanded barter index.");
      validate(it->itemType, it->value);
      if (!remove) {
        if (mgr.total + static_cast<long long>(it->price) * amount > g_session.m_zeny) throw runtime_error("Not enough zeny.");
        for (const auto& cost : it->chunks) {
          long long needed = static_cast<long long>(cost.amount) * amount;
          for (const auto& existing : mgr.chunks) if (existing.itemId == cost.itemId && existing.refine == cost.refine) needed += existing.amount;
          if (needed > g_session.GetInventoryItemCount(cost.itemId)) throw runtime_error("Not enough exchange materials.");
        }
      }
      game.BeginDragBarterEntry(remove ? DRAG_EXPANDED_BARTER : DRAG_BARTER_MARKET, *it, amount, -1);
    } else {
      const auto& mgr = *g_barterMarketItemMgr;
      const auto& rows = remove ? mgr.allItems : mgr.items;
      const auto it = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.id == index; });
      if (it == rows.end()) throw invalid_argument("Unknown barter index.");
      validate(it->itemType, it->value);
      if (!remove) {
        const auto cost = mgr.totals.find(it->currencyItemId);
        const long long needed = static_cast<long long>(amount) * it->currencyAmount + (cost == mgr.totals.end() ? 0 : cost->second);
        if (needed > g_windowMgr.barterItemPurchaseWnd->GetInventoryItemCount(it->currencyItemId)) throw runtime_error("Not enough exchange currency.");
      }
      game.BeginDragBarterItem(remove ? DRAG_ITEM_PURCHASE_CART : DRAG_BARTER_MARKET, *it, amount, -1);
    }
    (remove ? shop.offers : shop.target)->SendMsg(nullptr, UM_DROP, 0, 0, 0, 0);
    if (game.drag.source != DRAG_NONE) game.SendMsg(MM_CANCEL_DRAG, 0, 0, 0, 0);
    if (count() != before + (remove ? -amount : amount)) throw runtime_error("The client rejected this exchange. Check stock, materials and weight.");
    return Ok();
  }

  UICashShopWnd& Cash(CGameMode& game) {
    Ready(game);
    if (!Visible(g_windowMgr.cashShopWnd)) throw runtime_error("The Cash Shop is not open.");
    return *g_windowMgr.cashShopWnd;
  }

  const ITEM_INFO* CartItem(const UICashShopWnd& shop, int id) {
    for (const auto& item : shop.m_cart->m_cartItems) if (item.GetItemId() == id) return &item;
    return nullptr;
  }

  bool SelectableTab(int tab) { return tab != CASHSHOP_TAB_BARGAIN && tab != CASHSHOP_TAB_SEARCH; }
}

Json ShopList(CGameMode&, const Json&) {
  const Shop shop = CurrentShop();
  Json result(jsoncons::json_object_arg, {{"mode", shop.name}, {"zeny", g_session.m_zeny}});
  if (g_windowMgr.chooseSellBuyWnd) result.insert_or_assign("npc", g_windowMgr.chooseSellBuyWnd->identity);
  if (!shop.target || shop.kind == Kind::Choice) return result;
  Json offers(jsoncons::json_array_arg), basket(jsoncons::json_array_arg);
  long long total = 0;
  if (shop.kind == Kind::Barter) {
    for (const auto& item : g_barterMarketItemMgr->items) offers.push_back(BarterProduct(item));
    for (const auto& item : g_barterMarketItemMgr->allItems) basket.push_back(BarterProduct(item));
  } else if (shop.kind == Kind::Expanded) {
    for (const auto& item : g_expandedBarterMarketItemMgr->items) offers.push_back(BarterProduct(item));
    for (const auto& item : g_expandedBarterMarketItemMgr->entries) basket.push_back(BarterProduct(item));
    total = g_expandedBarterMarketItemMgr->total;
  } else {
    if (shop.kind == Kind::Point) {
      result.insert_or_assign("cash", g_session.m_cashPoints);
      result.insert_or_assign("points", g_session.m_kafraPoints);
    }
    if (shop.kind != Kind::Receipt) {
      for (const auto& item : g_session.m_shopItems) {
        Json entry = ShopProduct(item, shop.kind == Kind::Buy || shop.kind == Kind::Point);
        if (shop.kind == Kind::Market) entry.insert_or_assign("weight", item.priceFactor);
        offers.push_back(std::move(entry));
      }
    }
    const auto& rows = shop.kind == Kind::Receipt ? g_windowMgr.paraResultWnd->items : shop.kind == Kind::Sell ? g_session.m_storageItems : g_session.m_purchaseItems;
    for (const auto& item : rows) basket.push_back(ShopProduct(item, false));
    total = Total(rows);
  }
  result.insert_or_assign("offers", std::move(offers));
  result.insert_or_assign(shop.kind == Kind::Receipt ? "receipt" : "basket", std::move(basket));
  result.insert_or_assign("total", total);
  return result;
}

Json ShopChooseBuy(CGameMode& game, const Json&) { return Choose(game, ID_BUY); }
Json ShopChooseSell(CGameMode& game, const Json&) { return Choose(game, ID_SELL); }
Json ShopAdd(CGameMode& game, const Json& args) { return ChangeBasket(game, args, false, false); }
Json ShopAddSale(CGameMode& game, const Json& args) { return ChangeBasket(game, args, true, false); }
Json ShopRemove(CGameMode& game, const Json& args) { return ChangeBasket(game, args, CurrentShop().kind == Kind::Sell, true); }
Json ShopBuy(CGameMode& game, const Json& args) { return Submit(game, Kind::Buy, args); }
Json ShopSell(CGameMode& game, const Json& args) { return Submit(game, Kind::Sell, args); }
Json ShopPointBuy(CGameMode& game, const Json& args) { return Submit(game, Kind::Point, args); }
Json MarketBuy(CGameMode& game, const Json& args) { return Submit(game, Kind::Market, args); }
Json BarterAdd(CGameMode& game, const Json& args) { return ChangeBarter(game, args, false); }
Json BarterRemove(CGameMode& game, const Json& args) { return ChangeBarter(game, args, true); }

Json BarterBuy(CGameMode& game, const Json&) {
  Ready(game);
  const Shop shop = CurrentShop();
  // Purchase() performs the native inventory/slot/refinement checks, cancelling the shop on failure.
  if (shop.kind == Kind::Barter) {
    auto& mgr = *g_barterMarketItemMgr;
    if (mgr.allItems.empty() || mgr.allItems.size() > (2048 - 4) / 14) throw runtime_error("Empty or oversized barter basket.");
    if (!g_windowMgr.barterItemPurchaseWnd->Purchase()) throw runtime_error("The client cancelled the exchange.");
    game.SendMsg(MM_NPC_BARTER_MARKET_PURCHASE, 0, 0, 0, 0);
    game.SendMsg(MM_RELEASE_QUEST, 0, 0, 0, 0);
    mgr.Clear();
  } else if (shop.kind == Kind::Expanded) {
    auto& mgr = *g_expandedBarterMarketItemMgr;
    if (mgr.entries.empty() || mgr.entries.size() > (2048 - 4) / 12 || mgr.total > g_session.m_zeny)
      throw runtime_error("Empty, oversized or unaffordable expanded barter basket.");
    if (!g_windowMgr.expandedBarterItemPurchaseWnd->Purchase()) throw runtime_error("The client cancelled the exchange.");
    game.SendMsg(MM_NPC_EXPANDED_BARTER_MARKET_PURCHASE, 0, 0, 0, 0);
    game.SendMsg(MM_RELEASE_QUEST, 0, 0, 0, 0);
    mgr.Clear();
  } else throw runtime_error("No barter market is open.");
  return Json(jsoncons::json_object_arg, {{"submitted", true}});
}

Json ShopClose(CGameMode& game, const Json&) {
  Ready(game);
  const Shop shop = CurrentShop();
  if (!shop.target) throw runtime_error("No NPC shop is ready to close.");
  Command(shop.target, shop.kind == Kind::Receipt ? ID_OK : ID_CANCEL);
  return Ok();
}

Json CashShopOpen(CGameMode& game, const Json&) {
  Ready(game);
  if (!g_windowMgr.basicInfoWnd || g_windowMgr.cashShopWnd || !g_session.IsNavigationActive()) throw runtime_error("Cannot open the Cash Shop right now.");
  game.SendMsg(MM_REQUEST_CASH_SHOP, 0, 0, 0, 0);
  return Ok();
}

Json CashShopList(CGameMode&, const Json&) {
  const auto* shop = g_windowMgr.cashShopWnd;
  if (!Visible(g_windowMgr.cashShopWnd)) return Json(jsoncons::json_object_arg, {{"open", false}});
  Json tabs(jsoncons::json_array_arg), offers(jsoncons::json_array_arg), cart(jsoncons::json_array_arg);
  for (const auto& [tab, button] : shop->m_tabButtons) if (button && SelectableTab(tab)) tabs.push_back(tab);
  for (const auto& item : shop->m_items) {
    Json entry = Product(item, item.price);
    entry.insert_or_assign("limit", item.purchaseCount || shop->m_selectedTab == CASHSHOP_TAB_ACCOUNT_LIMITED ? Json(item.purchaseCount) : Json::null());
    offers.push_back(std::move(entry));
  }
  for (const auto& item : shop->m_cart->m_cartItems) cart.push_back(Product(item, item.price));
  return Json(jsoncons::json_object_arg, {{"open", true}, {"tabs", std::move(tabs)}, {"tab", shop->m_selectedTab},
    {"page", shop->m_pageCount ? shop->m_page + 1 : 0}, {"pages", shop->m_pageCount}, {"offers", std::move(offers)},
    {"cash", shop->m_cashPoints}, {"points", shop->m_secondaryPoints}, {"cart", std::move(cart)}, {"total", shop->m_totalPrice},
    {"provider_checkout", g_session.m_launchPassCommandLine}});
}

Json CashShopTab(CGameMode& game, const Json& args) {
  auto& shop = Cash(game);
  const int tab = Int(args, "tab");
  const auto it = shop.m_tabButtons.find(tab);
  if (!SelectableTab(tab) || it == shop.m_tabButtons.end() || !it->second) throw invalid_argument("Unknown Cash Shop tab.");
  shop.SendMsg(it->second, UM_COMMAND, ID_RADIOBTN, 0, 0, 0);
  return Ok();
}

Json CashShopSearch(CGameMode& game, const Json& args) {
  auto& shop = Cash(game);
  const auto query = Text(args, "text", shop.m_searchEdit->maximum);
  // Avoid the blocking 'nothing found' modal: the client's search only covers categories 0 through 7.
  for (int tab = CASHSHOP_TAB_NEW; tab <= CASHSHOP_TAB_ETC; ++tab) {
    for (const auto& item : g_session.inventoryCategories[tab]) {
      if (item.displayName.find(query) == std::string::npos) continue;
      shop.m_searchEdit->SetText(query.c_str());
      Command(&shop, ID_SEARCH);
      if (shop.m_selectedTab != CASHSHOP_TAB_SEARCH) throw runtime_error("The client did not select the search results.");
      return Ok();
    }
  }
  throw invalid_argument("No Cash Shop products match that name.");
}

Json CashShopPage(CGameMode& game, const Json& args) {
  auto& shop = Cash(game);
  if (!shop.m_pageCount) throw runtime_error("Empty Cash Shop category.");
  const int page = Int(args, "page", 1, shop.m_pageCount) - 1;
  if (page != shop.m_page) {
    shop.m_page = page;
    shop.LayoutPage();
  }
  return Ok();
}

Json CashShopRefresh(CGameMode& game, const Json&) {
  auto& shop = Cash(game);
  if (shop.m_selectedTab != CASHSHOP_TAB_ACCOUNT_LIMITED) throw runtime_error("Select the account-limited tab first.");
  if (timeGetTime() - g_session.m_limitedSaleRequestTick < 5000U) throw runtime_error("Wait five seconds between refreshes.");
  Command(&shop, ID_REFRESH);
  return Ok();
}

Json CashShopAdd(CGameMode& game, const Json& args) {
  auto& shop = Cash(game);
  const int id = Int(args, "item", 1);
  const int amount = Has(args, "amount") ? Int(args, "amount", 1, 100) : 1;
  for (const auto& item : shop.m_items) {
    if (item.GetItemId() != id) continue;
    const auto* current = CartItem(shop, id);
    if (!current && shop.m_cart->m_cartItems.size() >= (g_session.m_launchPassCommandLine ? 1U : 8U)) throw runtime_error("Remove a cart line first.");
    if (current && (current->price != item.price || current->bindOnEquip != item.bindOnEquip)) throw runtime_error("Remove the other offer for this product first.");
    const int quantity = amount + (current ? current->quantity : 0);
    if (quantity > 100 || ((item.purchaseCount || shop.m_selectedTab == CASHSHOP_TAB_ACCOUNT_LIMITED) && quantity > item.purchaseCount) ||
        (current && current->purchaseCount && quantity > current->purchaseCount)) throw invalid_argument("Quantity exceeds the sale limit.");
    if (shop.m_totalPrice + static_cast<long long>(amount) * item.price > INT_MAX) throw invalid_argument("Cart total exceeds client limits.");
    shop.m_cart->SendMsg(&shop, UM_ADDITEM, reinterpret_cast<std::intptr_t>(&item), amount, 0, 0);
    const auto* added = CartItem(shop, id);
    if (!added || added->quantity != quantity) throw runtime_error("The client did not add the requested quantity.");
    return Ok();
  }
  throw invalid_argument("Product not listed in this category.");
}

Json CashShopRemove(CGameMode& game, const Json& args) {
  auto& shop = Cash(game);
  const int id = Int(args, "item", 1);
  const auto* item = CartItem(shop, id);
  if (!item) throw invalid_argument("Product is not in the cart.");
  const int amount = Has(args, "amount") ? Int(args, "amount", 1, item->quantity) : item->quantity;
  if (amount == item->quantity) shop.m_cart->SendMsg(&shop, UM_DECITEM, id, 0, 0, 0);
  else shop.m_cart->SendMsg(&shop, UM_ADDITEM, reinterpret_cast<std::intptr_t>(item), -amount, 0, 0);
  return Ok();
}

Json CashShopClear(CGameMode& game, const Json&) {
  Command(&Cash(game), ID_RESET_CART);
  return Ok();
}

Json CashShopBuy(CGameMode& game, const Json& args) {
  auto& shop = Cash(game);
  if (shop.m_cart->m_cartItems.empty()) throw runtime_error("Empty Cash Shop cart.");
  if (g_session.m_launchPassCommandLine) {
    if (Has(args, "points")) throw invalid_argument("Provider checkout does not accept a point split.");
    const auto count = g_session.GetNumInventoryItems() + g_session.CountDistinctEquippedItems() + g_session.CountDistinctCostumeItems();
    if (g_session.m_weight > g_session.m_maxWeight * 0.7f || count + shop.m_cart->m_cartItems.front().quantity > g_session.extraInventorySlots + 100)
      throw runtime_error("Insufficient inventory capacity for provider checkout.");
  } else {
    const int points = SecondaryPoints(args, shop.m_totalPrice, shop.m_cashPoints, shop.m_secondaryPoints);
    shop.m_pointsEdit->SetText(std::to_string(points).c_str());
  }
  // The game owns confirmation and provider authorization. The button result is not a payment acknowledgement.
  Command(&shop, ID_BUY);
  return Json(jsoncons::json_object_arg, {{"buy_pressed", true}});
}

Json CashShopClose(CGameMode& game, const Json&) {
  Command(&Cash(game), ID_CLOSE);
  return Ok();
}
}
