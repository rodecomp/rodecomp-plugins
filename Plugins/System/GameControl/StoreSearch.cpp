#include "ActionArgs.h"
#include "Contents/Actors/ActorEnums.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Buttons/UIRadioBtn.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Shop/UISerachStoreInfoWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace gamecontrol {
namespace {
  constexpr int pageSize = 10;

  UISerachStoreInfoWnd* SearchWindow() {
    auto* window = static_cast<UISerachStoreInfoWnd*>(g_windowMgr.LookupWindow(WID_SEARCH_STORE_INFO));
    return window && window->geometry.visible != WINDOW_HIDDEN ? window : nullptr;
  }

  std::size_t FirstRow(const UISerachStoreInfoWnd& window) {
    return (window.m_page - 1) * pageSize;
  }

  // Next advances the page before requesting more rows, without setting m_searchPending.
  bool Pending(const UISerachStoreInfoWnd& window) {
    return window.m_searchPending || (window.m_page > 1 && g_session.m_storeSearchHasNext &&
      FirstRow(window) >= g_session.storeSearchResults.size());
  }

  bool HasNext(const UISerachStoreInfoWnd& window) {
    return FirstRow(window) + pageSize < g_session.storeSearchResults.size() || g_session.m_storeSearchHasNext;
  }

  UISerachStoreInfoWnd& Search(bool requireReady = true) {
    auto* window = SearchWindow();
    if (!window) throw runtime_error("Open store search in game first.");
    if (requireReady && Pending(*window)) throw runtime_error("Waiting for store search results.");
    return *window;
  }

  Json Result(const SearchStoreResult& entry, int row) {
    Json item = ItemJson(entry.item);
    // The server supplies quantity separately from the item description.
    item.insert_or_assign("amount", entry.quantity);
    item.insert_or_assign("grade", entry.item.grade);
    Json options(jsoncons::json_array_arg);
    for (int i = 0; i < entry.item.optionCount; ++i) {
      const auto& option = entry.item.options[i];
      options.push_back(Json(jsoncons::json_object_arg, {{"id", option.id}, {"value", option.value}, {"parameter", option.parameter}}));
    }
    item.insert_or_assign("options", std::move(options));
    const std::string name(entry.storeName, strnlen(entry.storeName, sizeof(entry.storeName)));
    Json result(jsoncons::json_object_arg, {{"row", row}, {"store_id", entry.storeId},
      {"account_id", static_cast<std::uint32_t>(entry.accountId)}, {"store", Utf8(name)}, {"price", entry.price}});
    result.insert_or_assign("item", std::move(item));
    return result;
  }

  Json Submit(UISerachStoreInfoWnd& window) {
    if (g_session.storeSearchCount <= 0) throw runtime_error("No store searches remaining.");
    if (!*window.m_edits[1]->Text()) throw invalid_argument("Enter an item name first.");
    window.SendMsg(nullptr, UM_COMMAND, ID_FIND, 0, 0, 0);
    if (!window.m_searchPending) throw runtime_error(Utf8(window.m_statusText));
    return Json(jsoncons::json_object_arg, {{"requested", true}});
  }

  int ResultY(const UISerachStoreInfoWnd& window, const Json& arguments) {
    const int row = Int(arguments, "row", 0, pageSize - 1);
    const auto index = FirstRow(window) + row;
    if (index >= g_session.storeSearchResults.size() || g_session.storeSearchResults[index].item.itemId.empty())
      throw invalid_argument("No item at that row on the current page; check game_store_search.");
    return 100 + row * window.m_rowHeight + window.m_rowHeight / 2;
  }
}

Json StoreSearchState(CGameMode&, const Json&) {
  auto* window = SearchWindow();
  if (!window) return Json(jsoncons::json_object_arg, {{"open", false}});
  const bool pending = Pending(*window);
  Json state(jsoncons::json_object_arg, {{"open", true}, {"pending", pending}, {"status", Utf8(window->m_statusText)},
    {"remaining", g_session.storeSearchCount}, {"requires_confirmation", g_session.m_storeSearchPage != 0},
    {"type", window->m_searchType}, {"partial", window->m_partialMatch != 0}, {"name", Utf8(window->m_edits[1]->Text())},
    {"card", Utf8(window->m_edits[0]->Text())}, {"min_price", Utf8(window->m_edits[2]->Text())},
    {"max_price", Utf8(window->m_edits[3]->Text())}, {"page", window->m_page},
    {"has_previous", !pending && window->m_page > 1}, {"has_next", !pending && HasNext(*window)}});
  if (g_session.storeSearchOwnerAid != INVALID_AID) {
    state.insert_or_assign("owner_aid", g_session.storeSearchOwnerAid);
    state.insert_or_assign("x", g_session.storeSearchX);
    state.insert_or_assign("y", g_session.storeSearchY);
  }
  Json results(jsoncons::json_array_arg);
  if (!pending) {
    const auto first = FirstRow(*window);
    for (int row = 0; row < pageSize && first + row < g_session.storeSearchResults.size(); ++row)
      results.push_back(Result(g_session.storeSearchResults[first + row], row));
  }
  state.insert_or_assign("results", std::move(results));
  return state;
}

Json StoreSearchQuery(CGameMode&, const Json& arguments) {
  auto& window = Search();
  const auto name = Text(arguments, "name", window.m_edits[1]->maximum);
  const auto card = Has(arguments, "card") ? Text(arguments, "card", window.m_edits[0]->maximum) : std::string();
  const int type = Has(arguments, "type") ? Int(arguments, "type", 0, 1) : 0;
  const bool partial = Bool(arguments, "partial", true);
  const int minPrice = Has(arguments, "min_price") ? Int(arguments, "min_price") : 0;
  const int maxPrice = Has(arguments, "max_price") ? Int(arguments, "max_price", minPrice) : 0;
  const bool submit = Bool(arguments, "submit", true);
  if (submit && g_session.storeSearchCount <= 0) throw runtime_error("No store searches remaining.");

  if (partial != (window.m_partialMatch != 0)) {
    for (auto* child : window.m_children) {
      if (child->geometry.id == ID_CHECK) {
        static_cast<UICheckBox*>(child)->SetChecked(partial);
        break;
      }
    }
    if (partial != (window.m_partialMatch != 0)) throw runtime_error("The partial match checkbox is unavailable.");
  }
  window.SendMsg(window.m_radios[type], UM_COMMAND, ID_RADIOBTN, 0, 0, 0);
  window.m_edits[1]->SetText(name.c_str());
  window.m_edits[0]->SetText(card.c_str());
  window.m_edits[2]->SetText(Has(arguments, "min_price") ? std::to_string(minPrice).c_str() : "");
  window.m_edits[3]->SetText(Has(arguments, "max_price") ? std::to_string(maxPrice).c_str() : "");
  return submit ? Submit(window) : Ok();
}

Json StoreSearchSubmit(CGameMode&, const Json&) {
  return Submit(Search());
}

Json StoreSearchNext(CGameMode&, const Json&) {
  auto& window = Search();
  if (!HasNext(window)) throw runtime_error("There is no next store search page.");
  window.SendMsg(nullptr, UM_TEXT_LBTN_UP, ID_NEXT_PAGE, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"page", window.m_page}, {"pending", Pending(window)}});
}

Json StoreSearchPrevious(CGameMode&, const Json&) {
  auto& window = Search();
  if (window.m_page <= 1) throw runtime_error("Already on the first store search page.");
  window.SendMsg(nullptr, UM_TEXT_LBTN_UP, ID_PREV_PAGE, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"page", window.m_page}});
}

Json StoreSearchInspect(CGameMode&, const Json& arguments) {
  auto& window = Search();
  window.OnRBtnDown(25, ResultY(window, arguments)); // Item icon column.
  return Ok();
}

Json StoreSearchOpenResult(CGameMode&, const Json& arguments) {
  auto& window = Search();
  // The native store-name handler owns the remote-shop confirmation and request.
  window.OnLBtnDblClk(105, ResultY(window, arguments));
  return Ok();
}

Json StoreSearchClose(CGameMode&, const Json&) {
  Search(false).SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0);
  return Ok();
}
}
