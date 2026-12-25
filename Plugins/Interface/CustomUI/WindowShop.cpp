#include "Controls.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeDragState.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Session/Session.h"
#include "Contents/Items/ItemInfo.h"
#include "UI/Buttons/UIBasicButton.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Items/UIItemBaseWnd.h"
#include "UI/Items/UIItemPurchaseWnd.h"
#include "UI/Items/UIItemShopWnd.h"
#include "UI/Items/UIMerchantItemLogWnd.h"
#include "UI/Shop/UIMerchantItemMyShopWnd.h"
#include "UI/Shop/UIMerchantItemPurchaseMSGWnd.h"
#include "UI/Shop/UIMerchantItemShopWnd.h"
#include "UI/Shop/UIMerchantShopMakeWnd.h"
#include "UI/Text/UIStaticText.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"
#include <ctime>
#include <timeapi.h>

namespace {
  using namespace cui;
  using std::to_string;
  using std::string;

  struct Route { int source = 0, target = 0; bool remove = false; };
  Route Pair(int id) {
    switch (id) {
    case WID_ITEMSHOPWND: return {DRAG_ITEM_NPC_SHOP, g_windowMgr.itemShopWnd->sellMode ? WID_ITEMSELLWND : WID_ITEMPURCHASEWND};
    case WID_ITEMSHOPWND2: return {DRAG_ITEM_NPC_SHOP, WID_ITEMSELLWND2};
    case WID_PARAITEMSHOPWND: return {DRAG_ITEM_NPC_SHOP, WID_PARAITEMPURCHASEWND};
    case WID_ITEMPURCHASEWND: return {DRAG_ITEM_PURCHASE_CART, WID_ITEMSHOPWND, true};
    case WID_PARAITEMPURCHASEWND: return {DRAG_ITEM_PURCHASE_CART, WID_PARAITEMSHOPWND, true};
    case WID_ITEMSELLWND: return {DRAG_ITEM_SELL, WID_ITEMSHOPWND, true};
    case WID_ITEMSELLWND2: return {DRAG_ITEM_SELL, WID_ITEMSHOPWND2, true};
    case WID_MERCHANTITEMSHOPWND: return {DRAG_VENDING_ITEM_SHOP, WID_MERCHANTITEMPURCHASEWND};
    case WID_MERCHANTITEMPURCHASEWND: return {DRAG_VENDING_ITEM_PURCHASE, WID_MERCHANTITEMSHOPWND, true};
    case WID_MERCHANTITEMPURCHASEWND_MODE_1: return {DRAG_BUYINGSTORE_ITEM_PURCHASE, WID_MERCHANTMIRRORITEMWND_MODE_2, true};
    case WID_MERCHANTMIRRORITEMWND_MODE_2: return {DRAG_PURCHASE_MIRROR_LIST, WID_MERCHANTITEMPURCHASEWND_MODE_1};
    case WID_MERCHANTMIRRORITEMWND: return {DRAG_VENDING_SHOP_LIST, WID_MERCHANTSHOPMAKEWND};
    case WID_MERCHANTMIRRORITEMWND_MODE_1: return {DRAG_BUYINGSTORE_SHOP_LIST, WID_MERCHANTSHOPMAKEWND_MODE_1};
    case WID_MERCHANTSHOPMAKEWND: return {DRAG_VENDING_PURCHASE_LIST, WID_MERCHANTMIRRORITEMWND, true};
    case WID_MERCHANTSHOPMAKEWND_MODE_1: return {DRAG_BUYINGSTORE_PURCHASE_LIST, WID_MERCHANTMIRRORITEMWND_MODE_1, true};
    default: return {};
    }
  }
  bool Setup(int id) { return id == WID_MERCHANTSHOPMAKEWND || id == WID_MERCHANTSHOPMAKEWND_MODE_1; }
  bool Selling(int id) { return id == WID_ITEMSELLWND || id == WID_ITEMSELLWND2; }
  bool Own(int id) { return id == WID_MERCHANTITEMMYSHOPWND || id == WID_MERCHANTITEMMYSHOPWND_MODE_1; }
  bool Log(int id) { return id == WID_MERCHANTITEMLOGWND_MODE_0 || id == WID_MERCHANTITEMLOGWND_MODE_1; }
  bool Points() { return g_windowMgr.itemPurchaseWnd && g_windowMgr.itemPurchaseWnd->cashShopMode; }
  const std::list<ITEM_INFO>& Items(UIWindow& w, int id) {
    if (Setup(id)) return static_cast<UIMerchantShopMakeWnd&>(w).items;
    if (id == WID_MERCHANTITEMPURCHASEMSGWND) return g_session.m_merchantHopeToSellItems;
    return static_cast<UIItemBaseWnd&>(w).items;
  }
  bool Eligible(const ITEM_INFO& item) {
    const auto owned = g_session.LookupClientItemByIdentity(item.itemIndex);
    return owned.itemIndex && owned.itemId == item.itemId && owned.quantity >= item.quantity &&
      !g_session.IsSlotItemIdentity(item.itemIndex) && !(owned.placeEtcTab && g_session.hotkeyAndSortOptions[10]);
  }
  // Use the target's DragAndDrop even for the Add/Remove buttons. It owns the stack prompt,
  // including the distinct market, buying store, vending and whole-stack sale paths.
  Action Transfer(int id, const ITEM_INFO& item, bool drop) {
    return [id, index = item.itemIndex, name = item.itemId, drop](UIWindow& w) {
      auto* game = g_modeMgr.GetGameMode();
      const Route route = Pair(id);
      auto* target = Lookup(route.target);
      if (!game || !target || !target->geometry.visible || game->drag.source != DRAG_NONE || Lookup(WID_EXCHANGEUI)) return;
      for (const auto& live : Items(w, id)) {
        if (live.itemIndex != index || live.itemId != name) continue;
        if (Selling(route.target) && !Eligible(live)) return;
        int quantity = live.quantity;
        if (route.source == DRAG_VENDING_ITEM_SHOP || (route.source == DRAG_ITEM_NPC_SHOP && !Selling(route.target))) quantity = 1;
        if (quantity <= 0 || (id == WID_PARAITEMSHOPWND && !live.quantity)) return;
        game->BeginDragItem(route.source, live, quantity, -1);
        if (drop && game->drag.source == route.source) {
          target->RecordDrop(0, 0, game->drag, id);
          game->drag.sourceWindow = target;
          target->DragAndDrop(0, 0, reinterpret_cast<std::intptr_t>(&game->drag));
          FinishDrop();
        }
        return;
      }
    };
  }
  template<class Shop>
  int Remaining(const Shop& w) {
    if (!w.duration) return 0;
    const auto elapsed = timeGetTime() - w.startTick;
    return elapsed >= w.duration ? 0 : (w.duration - elapsed + 999) / 1000;
  }
  string EditKey(const char* type, const ITEM_INFO& item) { return type + to_string(item.itemIndex); }

  class Shop final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    void PrepareDrop() override {
      auto* game = g_modeMgr.GetGameMode();
      if (!game || game->drag.source != DRAG_ITEM_INVENTORY) return;
      int source, offers;
      if (Selling(Id())) {
        source = DRAG_ITEM_NPC_SHOP; offers = Pair(Id()).target;
      } else if (Id() == WID_MERCHANTITEMPURCHASEWND_MODE_1) {
        source = DRAG_PURCHASE_MIRROR_LIST; offers = WID_MERCHANTMIRRORITEMWND_MODE_2;
      } else if (Id() == WID_MERCHANTSHOPMAKEWND_MODE_1) {
        source = DRAG_BUYINGSTORE_SHOP_LIST; offers = WID_MERCHANTMIRRORITEMWND_MODE_1;
      } else return;
      // Only a live, eligible offer has the server price and remaining sale quantity.
      if (auto* list = Lookup(offers); list && list->geometry.visible) {
        for (const auto& item : Items(*list, offers)) {
          if (item.itemIndex != static_cast<unsigned>(game->drag.id) || !Eligible(item)) continue;
          game->SendMsg(MM_CANCEL_DRAG, 0, 0, 0, 0);
          game->BeginDragItem(source, item, item.quantity, -1);
          return;
        }
      }
    }
    std::uint64_t Stamp(UIWindow& w) const override {
      Hash h;
      h.Add(g_session.m_zeny); h.Add(g_session.m_weight); h.Add(g_session.m_maxWeight);
      h.Add(g_session.m_cashPoints); h.Add(g_session.m_kafraPoints); h.Add(Points()); h.Add(g_windowMgr.dragAllItems);
      for (const auto& item : Items(w, Id())) {
        h.Add(item.itemIndex); h.Add(item.itemId); h.Add(item.quantity); h.Add(item.price); h.Add(item.realPrice);
        h.Add(item.refiningLevel); h.Add(item.grade); h.Add(item.identified); h.Add(item.priceFactor);
        for (auto card : item.cards) h.Add(card);
      }
      if (Setup(Id())) {
        auto& setup = static_cast<UIMerchantShopMakeWnd&>(w);
        h.Add(setup.suspended); h.Add(setup.itemsSet); h.Add(setup.slotCount); h.Add(g_session.m_skipPriceWarning);
        h.Add(setup.actionButton && !setup.actionButton->Disabled());
      } else if (Own(Id())) {
        auto& own = static_cast<UIMerchantItemMyShopWnd&>(w);
        h.Add(own.buyingZeny); h.Add(own.shopOpen); h.Add(Remaining(own)); h.Add(g_session.m_muteSellSound);
      } else if (Id() == WID_MERCHANTITEMSHOPWND || Id() == WID_MERCHANTITEMSHOPWND_MODE_1) {
        auto& shop = static_cast<UIMerchantItemShopWnd&>(w);
        h.Add(shop.buyingZeny); h.Add(Remaining(shop));
      } else if (Log(Id())) {
        for (const auto& entry : static_cast<UIMerchantItemLogWnd&>(w).logs) { h.Add(entry.time); h.Add(entry.name); }
      } else if (Id() == WID_ITEMSHOPWND) h.Add(static_cast<UIItemShopWnd&>(w).sellMode);
      return h.value;
    }
    void Build(Controls& c, UIWindow& w) override {
      const auto& items = Items(w, Id());
      const Route route = Pair(Id());
      const bool setup = Setup(Id()), buying = Id() == WID_MERCHANTSHOPMAKEWND_MODE_1;
      const bool confirm = Id() == WID_MERCHANTITEMPURCHASEMSGWND;
      const bool points = (Id() == WID_ITEMSHOPWND || Id() == WID_ITEMPURCHASEWND) && Points();
      if (setup) {
        auto& s = static_cast<UIMerchantShopMakeWnd&>(w);
        if (s.suspended) {
          c.Label("Choose a location on the map for your assistant."); c.Button("Back", Command(ID_CANCEL)); return;
        }
        c.Field("title", "Store name", ToUtf8(s.titleEdit->Text()), s.titleEdit->maximum);
        if (buying) c.Field("budget", "Zeny limit", ToUtf8(s.zenyLimitEdit->Text()), 10, FieldType::Number);
        if (s.notice) c.Check("Skip high price warning", g_session.m_skipPriceWarning, Command(ID_CHECK));
        c.BeginRow(); c.Button("Help", Command(ID_HELP));
        if (s.actionButton) c.Button("Restore", [this](UIWindow& w) { Command(ID_RESTORE_STORE_INFO)(w); Refresh(); }, !s.actionButton->Disabled());
        c.EndRow();
        c.Label(to_string(items.size()) + " / " + to_string(s.slotCount) + " slots");
      } else if (confirm) {
        auto& box = static_cast<UIMerchantItemPurchaseMSGWnd&>(w);
        for (auto* line : {box.firstLine, box.secondLine, box.thirdLine}) c.Rich(RichText(line->text.c_str()));
      } else if (Own(Id())) {
        auto& own = static_cast<UIMerchantItemMyShopWnd&>(w);
        if (own.title) c.Rich(RichText(own.title->text.c_str()));
        if (own.notice) c.Rich(RichText(own.notice->text.c_str()));
        if (own.buyingShop) c.Label("Budget: " + Grouped(own.buyingZeny) + " z");
        if (own.duration) c.Label(to_string(Remaining(own)) + " seconds left");
        c.Check("Mute sale sound", g_session.m_muteSellSound, Command(ID_CHECK));
        if (own.actionButton) c.Button("Withdraw assistant", Command(ID_CLOSE_OFFLINE_STORE), !own.actionButton->Disabled());
        c.Button(own.shopOpen ? "Dismiss" : "Close store", Command(ID_CLOSE));
      } else if (Id() == WID_MERCHANTITEMSHOPWND || Id() == WID_MERCHANTITEMSHOPWND_MODE_1) {
        auto& shop = static_cast<UIMerchantItemShopWnd&>(w);
        if (shop.notice) c.Rich(RichText(shop.notice->text.c_str()));
        if (shop.buyingShop) c.Label("Buyer budget: " + Grouped(shop.buyingZeny) + " z");
        if (shop.duration) c.Label(to_string(Remaining(shop)) + " seconds left");
      } else if (Selling(route.target)) c.Check("Move full stacks", g_windowMgr.dragAllItems != 0, Command(ID_CHECK, !g_windowMgr.dragAllItems));
      else if (Log(Id())) c.Button("Close", Command(ID_CLOSE));
      if (points) c.Label("Cash: " + Grouped(g_session.m_cashPoints) + " / Points: " + Grouped(g_session.m_kafraPoints));
      else if (!Log(Id())) c.Label(Grouped(g_session.m_zeny) + " z available");
      if (items.empty()) c.Label(route.remove ? "Drag items here or add them from the list." : "No items");
      long long total = 0, weight = 0;
      int i = 0;
      c.BeginList();
      for (const auto& item : items) {
        const auto move = route.source ? Transfer(Id(), item, true) : Action{};
        c.BeginRow();
        c.Item(item, move, 0, -1, {}, route.source ? Transfer(Id(), item, false) : Action{});
        string name = ToUtf8(item.DisplayName(0).c_str());
        if ((Id() != WID_ITEMSHOPWND || Selling(route.target)) && item.quantity >= 0) name += " x" + to_string(item.quantity);
        if (Log(Id())) {
          const auto& logs = static_cast<UIMerchantItemLogWnd&>(w).logs;
          if (i < static_cast<int>(logs.size())) {
            std::tm local{}; char date[32]{};
            if (!_localtime32_s(&local, &logs[i].time)) std::strftime(date, sizeof(date), "%m/%d %H:%M:%S", &local);
            name += "\n" + ToUtf8(logs[i].name.c_str()) + " · " + date + " · " + Grouped(item.price) + " z";
          }
        } else if (!setup && !Setup(route.target) && Id() != WID_ITEMSHOPWND2 && Id() != WID_ITEMSELLWND2) {
          name += "\n";
          if (item.price != item.realPrice) name += Grouped(item.price) + " → ";
          name += Grouped(item.realPrice) + (points ? " points" : " z") + " each";
          total += static_cast<long long>(item.realPrice) * item.quantity;
        }
        if (Id() == WID_PARAITEMPURCHASEWND) weight += static_cast<long long>(item.quantity) *
          (item.uniqueItem ? g_session.GetShopItemPriceFactor(item) : g_session.GetShopItemPriceFactorByItemId(item));
        c.Label(name);
        if (move) c.Button(route.remove ? "Remove" : "Add", move, Id() != WID_PARAITEMSHOPWND || item.quantity != 0);
        c.EndRow();
        if (setup) {
          auto& s = static_cast<UIMerchantShopMakeWnd&>(w);
          c.Field(EditKey("price", item), "Unit price", s.priceEdits[i]->Text(), 10, FieldType::Number);
          if (buying) c.Field(EditKey("count", item), "Wanted", s.quantityEdits[i]->Text(), 5, FieldType::Number);
        }
        ++i;
      }
      c.EndList();
      if (!route.remove && !confirm) return;
      if (!setup && Id() != WID_ITEMSELLWND2) {
        c.Label("Total: " + Grouped(total) + (points ? " points" : " z"));
        c.Label("Weight: " + Grouped(g_session.m_weight) + (weight ? " + " + Grouped(weight) : "") + " / " + Grouped(g_session.m_maxWeight));
      }
      if (points) c.Field("points", "Use secondary points", "0", 10, FieldType::Number);
      c.BeginRow();
      const bool sell = Selling(Id()) || Id() == WID_MERCHANTITEMPURCHASEWND_MODE_1;
      c.Button(setup ? "Open store" : sell ? (Id() == WID_ITEMSELLWND2 ? "Exchange" : "Sell") : confirm ? "Confirm purchase" : "Buy",
        [this, points](UIWindow& w) {
          if (Setup(Id())) {
            auto& s = static_cast<UIMerchantShopMakeWnd&>(w);
            const bool buying = Id() == WID_MERCHANTSHOPMAKEWND_MODE_1;
            const auto title = FromUtf8(Value("title"));
            if (title.size() > static_cast<unsigned>(s.titleEdit->maximum)) return;
            s.titleEdit->SetText(title.c_str());
            if (buying) s.zenyLimitEdit->SetText(Value("budget").c_str());
            int i = 0;
            for (const auto& item : s.items) {
              s.priceEdits[i]->SetText(Value(EditKey("price", item)).c_str());
              if (buying) s.quantityEdits[i]->SetText(Value(EditKey("count", item)).c_str());
              ++i;
            }
          } else if (points) {
            static_cast<UIItemPurchaseWnd&>(w).quantityEdit->SetText(Value("points").c_str());
            Command(ID_APPLY)(w);
          }
          Command(ID_OK)(w);
        }, !items.empty());
      c.Button("Cancel", Command(ID_CANCEL)); c.EndRow();
    }
  };
}

namespace cui {
#define SHOP(name, id, key, title) std::unique_ptr<Window> Make##name() { return std::make_unique<Shop>(id, key, title, 290); }
  SHOP(ShopOffers, WID_ITEMSHOPWND, "shopOffers", "Shop items")
  SHOP(ShopBuy, WID_ITEMPURCHASEWND, "shopBuy", "Purchase")
  SHOP(ShopSell, WID_ITEMSELLWND, "shopSell", "Sell items")
  SHOP(MixOffers, WID_ITEMSHOPWND2, "mixOffers", "Eligible items")
  SHOP(MixBasket, WID_ITEMSELLWND2, "mixBasket", "Exchange items")
  SHOP(MarketOffers, WID_PARAITEMSHOPWND, "marketOffers", "Market")
  SHOP(MarketBuy, WID_PARAITEMPURCHASEWND, "marketBuy", "Market basket")
  SHOP(VendSetup, WID_MERCHANTSHOPMAKEWND, "vendSetup", "Open a shop")
  SHOP(BuyerSetup, WID_MERCHANTSHOPMAKEWND_MODE_1, "buyerSetup", "Open a buying store")
  SHOP(VendStock, WID_MERCHANTMIRRORITEMWND, "vendStock", "Cart stock")
  SHOP(BuyerStock, WID_MERCHANTMIRRORITEMWND_MODE_1, "buyerStock", "Wanted items")
  SHOP(BuyerEligible, WID_MERCHANTMIRRORITEMWND_MODE_2, "buyerEligible", "Eligible inventory")
  SHOP(VendShop, WID_MERCHANTITEMSHOPWND, "vendShop", "Merchant")
  SHOP(BuyerShop, WID_MERCHANTITEMSHOPWND_MODE_1, "buyerShop", "Buying store")
  SHOP(VendBasket, WID_MERCHANTITEMPURCHASEWND, "vendBasket", "Purchase basket")
  SHOP(BuyerBasket, WID_MERCHANTITEMPURCHASEWND_MODE_1, "buyerBasket", "Sale basket")
  SHOP(VendConfirm, WID_MERCHANTITEMPURCHASEMSGWND, "vendConfirm", "Review purchase")
  SHOP(VendMine, WID_MERCHANTITEMMYSHOPWND, "vendMine", "My shop")
  SHOP(BuyerMine, WID_MERCHANTITEMMYSHOPWND_MODE_1, "buyerMine", "My buying store")
  SHOP(VendLog, WID_MERCHANTITEMLOGWND_MODE_0, "vendLog", "Sales history")
  SHOP(BuyerLog, WID_MERCHANTITEMLOGWND_MODE_1, "buyerLog", "Purchase history")
#undef SHOP
}
