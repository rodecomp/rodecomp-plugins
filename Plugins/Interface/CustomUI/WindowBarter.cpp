#include "Controls.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeDragState.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Session/Session.h"
#include "Contents/Items/BarterMarketItemMgr.h"
#include "Contents/Items/ItemDescription.h"
#include "UI/Shop/UIBartermarketWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace {
  using namespace cui;
  using std::to_string;

  std::string Name(int id) { return ToUtf8(FindItemDescription(id).identifiedName); }

  // Starts the game's barter drag and releases it on the paired window, whose DragAndDrop asks the amount and runs the
  // game's stock, equipment, zeny, currency and weight checks.
  template<class Row, class Begin>
  Action Move(int source, int target, Row row, int quantity, Begin begin, bool drop) {
    return [=](UIWindow&) {
      auto* game = g_modeMgr.GetGameMode();
      auto* window = Lookup(target);
      if (!game || !window || game->drag.source != DRAG_NONE || Lookup(WID_EXCHANGEUI)) return;
      (game->*begin)(source, row, quantity, -1);
      if (!drop || game->drag.source != source) return;
      game->drag.sourceWindow = window;
      window->DragAndDrop(0, 0, reinterpret_cast<std::intptr_t>(&game->drag));
      cui::FinishDrop();
    };
  }

  class Barter final : public ControlsWindow {
  public:
    Barter(int id, const char* key, const char* title, bool expanded, bool basket)
      : ControlsWindow(id, key, title, 330), expanded_(expanded), basket_(basket) {}
    std::uint64_t Stamp(UIWindow&) const override {
      Hash h; h.Add(g_session.m_zeny); h.Add(g_session.m_weight); h.Add(g_session.m_maxWeight);
      if (expanded_ && g_expandedBarterMarketItemMgr) {
        auto& m = *g_expandedBarterMarketItemMgr;
        for (const auto* rows : {&m.items, &m.entries}) for (const auto& r : *rows) { h.Add(r.id); h.Add(r.value); h.Add(r.price); }
        h.Add(m.total);
      } else if (!expanded_ && g_barterMarketItemMgr) {
        auto& m = *g_barterMarketItemMgr;
        for (const auto* rows : {&m.items, &m.allItems}) for (const auto& r : *rows) { h.Add(r.id); h.Add(r.value); }
      }
      return h.value;
    }
    void Build(Controls& c, UIWindow&) override {
      c.Label(to_string(g_session.m_zeny) + " z / weight " + to_string(g_session.m_weight) + " / " + to_string(g_session.m_maxWeight));
      const int target = expanded_ ? (basket_ ? WID_EXPANDEDBARTERMARKETWND : WID_EXPANDEDBARTERITEMPURCHASEWND)
                                   : (basket_ ? WID_BARTERMARKETWND : WID_BARTERITEMPURCHASEWND);
      c.BeginList();
      if (expanded_ && g_expandedBarterMarketItemMgr) {
        auto& m = *g_expandedBarterMarketItemMgr;
        for (const auto& row : basket_ ? m.entries : m.items) {
          const int source = basket_ ? DRAG_EXPANDED_BARTER : DRAG_BARTER_MARKET;
          const int amount = basket_ ? row.value : 1;
          const bool enabled = basket_ || row.value != 0;
          auto drop = Move(source, target, row, amount, &CGameMode::BeginDragBarterEntry, true);
          c.BeginRow();
          c.Item(row.ToItemInfo(), enabled ? drop : Action{}, 0, -1, {}, enabled ? Move(source, target, row, amount, &CGameMode::BeginDragBarterEntry, false) : Action{});
          std::string text = ToUtf8(row.name.c_str()) + (basket_ ? " x" + to_string(row.value) : row.value < 0 ? "" : " (stock " + to_string(row.value) + ")");
          if (row.price) text += " / " + to_string(row.price) + " z";
          for (const auto& cost : row.chunks) text += " / " + Name(cost.itemId) + (cost.refine ? " +" + to_string(cost.refine) : "") + " x" + to_string(cost.amount);
          c.Label(text);
          c.Button(basket_ ? "Remove" : "Add", drop, enabled);
          c.EndRow();
        }
        if (basket_) c.Label("Total: " + to_string(m.total) + " z");
      } else if (!expanded_ && g_barterMarketItemMgr) {
        auto& m = *g_barterMarketItemMgr;
        for (const auto& row : basket_ ? m.allItems : m.items) {
          const int source = basket_ ? DRAG_ITEM_PURCHASE_CART : DRAG_BARTER_MARKET;
          const int amount = basket_ ? row.value : 1;
          auto drop = Move(source, target, row, amount, &CGameMode::BeginDragBarterItem, true);
          c.BeginRow();
          c.Item(row.ToItemInfo(), drop, 0, -1, {}, Move(source, target, row, amount, &CGameMode::BeginDragBarterItem, false));
          c.Label(ToUtf8(row.name.c_str()) + (basket_ ? " x" + to_string(row.value) : row.value < 0 ? "" : " (stock " + to_string(row.value) + ")") +
                  " / " + Name(row.currencyItemId) + " x" + to_string(row.currencyAmount * (basket_ ? row.value : 1)));
          c.Button(basket_ ? "Remove" : "Add", drop);
          c.EndRow();
        }
        if (basket_) for (const auto& [item, amount] : m.totals) c.Label("Cost: " + Name(item) + " x" + to_string(amount));
      }
      c.EndList();
      if (!basket_) return;
      c.BeginRow();
      // ID_OK: UIBarterItemPurchaseWnd::SendMsg / UIExpandedBarterItemPurchaseWnd::SendMsg call Purchase(), send the
      // purchase message and MM_RELEASE_QUEST, then clear the manager.
      c.Button("Exchange", Command(ID_OK)); c.Button("Cancel", Command(ID_CANCEL));
      c.EndRow();
    }
  private:
    bool expanded_, basket_;
  };
}

namespace cui {
  std::unique_ptr<Window> MakeBarterOffers() { return std::make_unique<Barter>(WID_BARTERMARKETWND, "barterOffers", "Barter", false, false); }
  std::unique_ptr<Window> MakeBarterBasket() { return std::make_unique<Barter>(WID_BARTERITEMPURCHASEWND, "barterBasket", "Exchange basket", false, true); }
  std::unique_ptr<Window> MakeExpandedBarterOffers() { return std::make_unique<Barter>(WID_EXPANDEDBARTERMARKETWND, "xbarterOffers", "Barter", true, false); }
  std::unique_ptr<Window> MakeExpandedBarterBasket() { return std::make_unique<Barter>(WID_EXPANDEDBARTERITEMPURCHASEWND, "xbarterBasket", "Exchange basket", true, true); }
}
