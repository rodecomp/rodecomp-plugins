#pragma once

#include "ItemDatabase.h"
#include <windows.h>
#include <shlwapi.h>

namespace shop {
struct Query {
  std::string name;
  const Choice* choice;
  int level;
  bool ignoreCase;
  int tab; // -1 combines the regular lists, 0..9 selects an individual list.

  // Keep whole records so the native cart always receives the original tab,
  // price, quantity, expiration and purchaseCount.
  template<class Catalog, class List>
  bool collect(const Catalog& catalog, const ItemDatabase& db, List& results, std::string& error) const {
    std::set<unsigned> seen;
    List matches;
    if (tab < -1 || tab > 9) {
      error = "No tab selected";
      return false;
    }
    for (int id = tab < 0 ? 0 : tab; id <= (tab < 0 ? 7 : tab); ++id) {
      for (const auto& item : catalog[id]) {
        if (!item.itemIndex || (id == 8 && item.bindOnEquip == 0xffff)) continue;
        if (!name.empty() && !(ignoreCase ? StrStrIA(item.displayName.c_str(), name.c_str()) != nullptr
                                         : item.displayName.find(name) != std::string::npos)) continue;
        unsigned itemId;
        if (!number(item.itemId, 0xffffffffu, itemId) || !itemId) {
          error = "Invalid item ID in tab " + std::to_string(id);
          return false;
        }
        if (choice || level >= 0) {
          auto* info = db.find(itemId);
          if (!info) {
            error = "Missing or ambiguous requirements for item " + item.itemId;
            return false;
          }
          if (!info->matches(choice, level)) continue;
        }
        if (tab >= 0 || seen.insert(itemId).second) matches.push_back(item);
      }
    }
    results.swap(matches);
    return true;
  }
};

// LayoutPage and cart checks use the active tab, so each page must belong
// to exactly one purchase context. Never merge an account offer with a
// regular item of the same ID, or put account offers in the Search list.
template<class List>
struct Page {
  int context;
  List items;
};

template<class Catalog, class List>
bool globalSearch(Query query, const Catalog& catalog, const ItemDatabase& db,
                  std::vector<Page<List>>& pages, List& regular, std::string& error) {
  std::vector<Page<List>> next;
  List ordinary;
  for (int context : {10, 8, 9}) {
    query.tab = context == 10 ? -1 : context;
    List matches;
    if (!query.collect(catalog, db, matches, error)) return false;
    const unsigned capacity = context == 9 ? 6 : 9;
    for (const auto& item : matches) {
      if (next.empty() || next.back().context != context || next.back().items.size() == capacity)
        next.push_back({context, {}});
      next.back().items.push_back(item);
    }
    if (context == 10) ordinary.swap(matches);
  }
  pages.swap(next);
  regular.swap(ordinary);
  return true;
}
} // namespace shop
