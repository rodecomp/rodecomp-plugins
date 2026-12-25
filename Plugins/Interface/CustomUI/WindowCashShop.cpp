#include "Controls.h"
#include "Client/Session/Session.h"
#include "Contents/Items/ItemInfo.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Buttons/UIRadioBtn.h"
#include "UI/Edit/UIEditCtrl_Currency.h"
#include "UI/CashShop/UICashShopWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Shop/UISerachStoreInfoWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"
#include <climits>

namespace {
  using namespace cui;
  using std::to_string;

  constexpr const char* tabs[] = {"New", "Popular", "Limited", "Rental", "Permanent", "Buffs", "Recovery", "Other", "Bargain", "Account limit", "Results"};

  class StoreSearch final : public ControlsWindow {
  public:
    StoreSearch() : ControlsWindow(WID_SEARCH_STORE_INFO, "storeSearch", "Store search", 430) {}
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UISerachStoreInfoWnd&>(window);
      Hash h; h.Add(w.m_page); h.Add(w.m_searchType); h.Add(w.m_partialMatch); h.Add(w.m_searchPending); h.Add(w.m_statusText);
      h.Add(g_session.storeSearchCount); h.Add(g_session.m_storeSearchHasNext);
      for (const auto& r : g_session.storeSearchResults) { h.Add(r.storeId); h.Add(r.price); h.Add(r.quantity); h.Add(r.item.itemId); }
      return h.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UISerachStoreInfoWnd&>(window);
      c.BeginRow();
      c.Tab("Sellers", w.m_searchType == 0, [](UIWindow& w) { auto& s = static_cast<UISerachStoreInfoWnd&>(w); s.SendMsg(s.m_radios[0], UM_COMMAND, ID_RADIOBTN, 0, 0, 0); });
      c.Tab("Buyers", w.m_searchType == 1, [](UIWindow& w) { auto& s = static_cast<UISerachStoreInfoWnd&>(w); s.SendMsg(s.m_radios[1], UM_COMMAND, ID_RADIOBTN, 0, 0, 0); });
      c.EndRow();
      const char* labels[] = {"Card", "Item", "Minimum price", "Maximum price"};
      const auto find = [this](UIWindow& window) {
        auto& s = static_cast<UISerachStoreInfoWnd&>(window);
        for (int i = 0; i < 4; ++i) {
          const auto value = FromUtf8(Value("edit" + to_string(i)));
          if (value.size() > static_cast<unsigned>(s.m_edits[i]->maximum)) return;
          s.m_edits[i]->SetText(value.c_str());
        }
        Command(ID_FIND)(window);
      };
      for (int i : {1, 0, 2, 3}) c.Field("edit" + to_string(i), labels[i], ToUtf8(w.m_edits[i]->Text()), w.m_edits[i]->maximum,
                                         i > 1 ? FieldType::Number : FieldType::Text, find);
      c.Check("Partial name match", w.m_partialMatch != 0, Command(ID_CHECK, !w.m_partialMatch));
      c.Button("Search", find, !w.m_searchPending && g_session.storeSearchCount > 0);
      c.Label(to_string(g_session.storeSearchCount) + " searches left");
      if (!w.m_statusText.empty()) c.Rich(RichText(w.m_statusText.c_str()));
      const std::size_t first = static_cast<std::size_t>(w.m_page - 1) * 10;
      c.BeginList();
      for (std::size_t i = first; i < first + 10 && i < g_session.storeSearchResults.size(); ++i) {
        const auto& r = g_session.storeSearchResults[i];
        const int y = 100 + static_cast<int>(i - first) * w.m_rowHeight + w.m_rowHeight / 2;
        c.BeginRow();
        c.Item(r.item, {}, 0, -1, [y](UIWindow& w) { static_cast<UISerachStoreInfoWnd&>(w).OnRBtnDown(25, y); });
        c.Label(ToUtf8(r.item.DisplayName(0).c_str()) + " x" + to_string(r.quantity) + " / " + to_string(r.price) + " z");
        c.Button(ToUtf8(std::string(r.storeName, strnlen(r.storeName, sizeof(r.storeName))).c_str()),
                 [y](UIWindow& w) { static_cast<UISerachStoreInfoWnd&>(w).OnLBtnDblClk(105, y); });
        c.EndRow();
      }
      c.EndList();
      c.BeginRow();
      c.Button("Previous", Message(UM_TEXT_LBTN_UP, ID_PREV_PAGE), w.m_page > 1 && !w.m_searchPending);
      c.Label("Page " + to_string(w.m_page));
      c.Button("Next", Message(UM_TEXT_LBTN_UP, ID_NEXT_PAGE),
               !w.m_searchPending && (first + 10 < g_session.storeSearchResults.size() || g_session.m_storeSearchHasNext));
      c.Button("Close", Command(ID_CLOSE));
      c.EndRow();
    }
  };

  class CashShop final : public ControlsWindow {
  public:
    CashShop() : ControlsWindow(WID_CASHSHOP_WND, "cashShop", "Cash Shop", 620) {}
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UICashShopWnd&>(window);
      Hash h; h.Add(w.m_selectedTab); h.Add(w.m_page); h.Add(w.m_pageCount); h.Add(w.m_cashPoints); h.Add(w.m_secondaryPoints); h.Add(w.m_totalPrice);
      for (const auto* list : {&w.m_cart->m_cartItems}) for (const auto& i : *list) { h.Add(i.itemId); h.Add(i.quantity); h.Add(i.price); }
      for (const auto& i : w.m_items) { h.Add(i.itemId); h.Add(i.price); h.Add(i.purchaseCount); }
      return h.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UICashShopWnd&>(window);
      c.BeginRow();
      for (const auto& [tab, button] : w.m_tabButtons)
        if (button && tab >= 0 && tab < 11) c.Tab(tabs[tab], w.m_selectedTab == tab, [tab](UIWindow& window) {
          auto& shop = static_cast<UICashShopWnd&>(window);
          if (auto it = shop.m_tabButtons.find(tab); it != shop.m_tabButtons.end() && it->second) shop.SendMsg(it->second, UM_COMMAND, ID_RADIOBTN, 0, 0, 0);
        });
      c.EndRow();
      const auto search = [this](UIWindow& window) {
        auto& shop = static_cast<UICashShopWnd&>(window);
        const auto query = FromUtf8(Value("query"));
        if (query.empty() || query.size() > static_cast<unsigned>(shop.m_searchEdit->maximum)) return;
        shop.m_searchEdit->SetText(query.c_str());
        Command(ID_SEARCH)(window);
      };
      c.BeginRow();
      c.Field("query", "Search", "", w.m_searchEdit->maximum, FieldType::Text, search);
      c.Button("Search", search);
      if (w.m_selectedTab == CASHSHOP_TAB_ACCOUNT_LIMITED) c.Button("Refresh", Command(ID_REFRESH));
      c.EndRow();
      c.BeginList();
      for (const auto& item : w.m_items) {
        const bool soldOut = w.m_selectedTab == CASHSHOP_TAB_ACCOUNT_LIMITED && item.purchaseCount <= 0;
        // UM_ADDITEM is what UICashShopWnd_Item's buy button sends to the shop, which forwards to the cart's checks.
        const Action add = [id = item.itemId, price = item.price](UIWindow& window) {
          auto& shop = static_cast<UICashShopWnd&>(window);
          for (auto& live : shop.m_items) if (live.itemId == id && live.price == price) { shop.SendMsg(nullptr, UM_ADDITEM, reinterpret_cast<std::intptr_t>(&live), 0, 0, 0); return; }
        };
        c.BeginRow();
        c.Item(item, soldOut ? Action{} : add);
        std::string text = ToUtf8(item.DisplayName(0).c_str()) + " / " + to_string(item.price) + " cash";
        if (item.purchaseCount) text += " / limit " + to_string(item.purchaseCount);
        c.Label(text);
        c.Button(soldOut ? "Sold out" : "Add", add, !soldOut);
        c.EndRow();
      }
      c.EndList();
      c.BeginRow();
      c.Button("First", Command(ID_FIRST_PAGE), w.m_page > 0); c.Button("Previous", Command(ID_PREV_PAGE), w.m_page > 0);
      c.Label(to_string(w.m_pageCount ? w.m_page + 1 : 0) + " / " + to_string(w.m_pageCount));
      c.Button("Next", Command(ID_NEXT_PAGE), w.m_page + 1 < w.m_pageCount); c.Button("Last", Command(ID_LAST_PAGE), w.m_page + 1 < w.m_pageCount);
      c.EndRow();
      c.Label("Cart");
      for (const auto& item : w.m_cart->m_cartItems) {
        // UICashShopWnd_CartItem sends these through the cart window; amount changes use UM_ADDITEM with a signed delta.
        const auto change = [id = item.itemId](int delta) {
          return [id, delta](UIWindow& window) {
            auto& shop = static_cast<UICashShopWnd&>(window);
            for (const auto& live : shop.m_cart->m_cartItems) if (live.itemId == id) {
              if (delta) shop.m_cart->SendMsg(&shop, UM_ADDITEM, reinterpret_cast<std::intptr_t>(&live), delta, 0, 0);
              else shop.m_cart->SendMsg(&shop, UM_DECITEM, live.GetItemId(), 0, 0, 0);
              return;
            }
          };
        };
        c.BeginRow(); c.Item(item);
        c.Label(ToUtf8(item.DisplayName(0).c_str()) + " x" + to_string(item.quantity) + " = " + to_string(static_cast<long long>(item.price) * item.quantity));
        c.Button("-", change(-1), item.quantity > 1); c.Button("+", change(1), item.quantity < 100); c.Button("Remove", change(0));
        c.EndRow();
      }
      c.Label("Total: " + to_string(w.m_totalPrice) + "  Cash: " + to_string(w.m_cashPoints) + "  Points: " + to_string(w.m_secondaryPoints));
      if (!g_session.m_launchPassCommandLine) c.Field("points", "Use points", "0", 10, FieldType::Number);
      c.BeginRow();
      c.Button("Buy", [this](UIWindow& window) {
        auto& shop = static_cast<UICashShopWnd&>(window);
        if (!g_session.m_launchPassCommandLine) shop.m_pointsEdit->SetText(Value("points").c_str());
        Command(ID_BUY)(window);
      }, !w.m_cart->m_cartItems.empty());
      c.Button("Clear", Command(ID_RESET_CART)); c.Button("Charge", Command(ID_CHARGE)); c.Button("Close", Command(ID_CLOSE));
      c.EndRow();
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeStoreSearch() { return std::make_unique<StoreSearch>(); }
  std::unique_ptr<Window> MakeCashShop() { return std::make_unique<CashShop>(); }
}
