#define NOMINMAX
#include "../Search.h"
#include "../Input.h"
#include <cassert>
#include <iterator>
#include <direct.h>

using namespace shop;

static void fixture(const char* file, const char* body) {
  std::string path = std::string("build/FilterFixtures/") + file;
  FILE* f = nullptr;
  assert(!fopen_s(&f, path.c_str(), "wb"));
  std::fputs("Header:\n  Type: ITEM_DB\n  Version: 3\n", f);
  std::fputs(body, f);
  assert(!std::fclose(f));
}

static void searchTests() {
  _mkdir("build/FilterFixtures");
  fixture("item_db.yml", R"(Footer:
  Imports:
  - Path: db/ignored.yml
    Mode: Prerenewal
  - Path: db/base.yml
    Mode: Renewal
  - Path: db/override.yml
)");
  fixture("base.yml", R"(Body:
  - Id: 1
    AegisName: One
    Name: One
    Jobs:
      Mage: true
    Classes:
      All: true
      Baby: false
    EquipLevelMin: 10
    EquipLevelMax: 70
    Script: |
      Jobs:
        Knight: true
  - Id: 2
    AegisName: Two
    Name: Two
)");
  ItemDatabase db;
  assert(!db.load(L"build/FilterFixtures") && db.size() == 0);
  fixture("override.yml", R"(Body:
  - Id: 1
    Jobs:
      Swordman: true
    Classes:
      Upper: false
    EquipLevelMax: 30
)");
  assert(db.load(L"build/FilterFixtures") && db.size() == 2);
  assert(db.find(2)->maximum == 275 && db.find(2)->minimum == 0);
  assert(db.find(1)->tiers == (All & ~(Baby | Upper)));
  assert(db.find(1)->matches(&choices[1], 30) && !db.find(1)->matches(&choices[2], 30));
  struct Item {
    std::string itemId, displayName;
    int bindOnEquip, price, purchaseCount = 0, itemIndex = 1;
  };
  std::vector<Item> catalog[11], results;
  catalog[0] = {{"1", "Red Hat", 0, 77}};
  catalog[6] = {{"1", "Red Hat", 6, 88}, {"2", "Tea", 6, 10}};
  catalog[8] = {{"2", "Sale", 65535, 1}};
  catalog[9] = {{"2", "Limited", 8, 7, 3}};
  catalog[10] = {{"3", "Stale", 10, 1}};
  std::string error;
  Query q{"", nullptr, -1, false, -1};
  auto run = [&]() { assert(q.collect(catalog, db, results, error)); return results.size(); };
  assert(run() == 2 && results[0].price == 77);
  std::vector<Page<std::vector<Item>>> pages;
  std::vector<Item> regular;
  auto all = [&]() { return globalSearch(q, catalog, db, pages, regular, error); };
  assert(all() && pages.size() == 2 && regular.size() == 2);
  assert(pages[0].context == 10 && pages[1].context == 9 && pages[1].items[0].purchaseCount == 3);
  catalog[8].push_back({"2", "Active", 8, 4});
  catalog[9].resize(7, catalog[9].front());
  q.level = 10;
  q.choice = &choices[1];
  assert(all() && pages.size() == 4 && regular.size() == 2);
  assert(pages[1].context == 8 && pages[1].items.size() == 1 && pages[1].items[0].price == 4);
  assert(pages[2].context == 9 && pages[2].items.size() == 6 && pages[3].items.size() == 1);
  q.name = "Limited";
  assert(all() && regular.empty() && pages.size() == 2 && pages.front().context == 9);
  catalog[9].push_back({"3", "Limited", 8, 7});
  assert(!all() && regular.empty() && pages.size() == 2);
  catalog[9].resize(1);
  catalog[8].pop_back();
  q.name = "Missing";
  assert(all() && regular.empty() && pages.empty());
  q.level = -1;
  q.choice = nullptr;
  q.name = "red";
  assert(run() == 0);
  q.ignoreCase = true;
  assert(run() == 1);
  q.tab = 6;
  assert(run() == 1 && results[0].bindOnEquip == 6 && results[0].price == 88);
  q.level = 9;
  assert(!run());
  q.level = 10;
  q.choice = &choices[1];
  assert(run() == 1);
  q.level = 31;
  assert(!run());
  q.level = -1;
  q.choice = &choices[2];
  assert(!run());
  q.name.clear();
  assert(run() == 1 && results[0].itemId == "2");
  q.tab = 8;
  assert(!run());
  q.tab = 9;
  assert(run() == 1 && results[0].purchaseCount == 3);
  q.tab = 10;
  assert(!q.collect(catalog, db, results, error));
  catalog[6].push_back({"3", "Unknown", 6, 30});
  q.tab = -1;
  assert(!q.collect(catalog, db, results, error) && results[0].purchaseCount == 3);
  fixture("override.yml", "Footer:\n  Imports:\n  - Path: db/item_db.yml\n");
  assert(!db.load(L"build/FilterFixtures") && db.size() == 0);
  fixture("override.yml", "Body:\n  - Id: 1\n    EquipLevelMin: bad\n");
  assert(!db.load(L"build/FilterFixtures"));
}

int wmain(int argc, wchar_t** argv) {
  assert(argc == 3);
  searchTests();
  assert(encode("Po\xc3\xa7\xc3\xa3o", 1252) == "Po\xe7\xe3o");
  assert(encode("Po\xc3\xa7\xc3\xa3o", CP_UTF8) == "Po\xc3\xa7\xc3\xa3o");
  assert(encode("\xed\x95\x9c", 949) == "\xc7\xd1");
  assert(encode("\xed\x95\x9c", 1252).empty() && encode("\xff", CP_UTF8).empty());
  std::vector<unsigned char> bytes;
  assert(readBmp(argv[2], bytes));
  assert(!readBmp(L"build/FilterFixtures/base.yml", bytes));
  ItemDatabase db;
  if (!db.load(argv[1])) {
    std::printf("Database error: %s\n", db.error.c_str());
    return 1;
  }
  std::printf("%zu items, %zu classes\n", db.size(), std::size(choices));
  std::set<std::string> labels;
  for (const auto& c : choices) {
    assert(labels.insert(c.name).second);
    Requirements any;
    assert(any.matches(&c, 1));
    Requirements only{1ull << static_cast<int>(c.job), c.tier, 10, 20};
    assert(only.matches(&c, -1) && only.matches(&c, 10) && only.matches(&c, 20));
    assert(!only.matches(&c, 9) && !only.matches(&c, 21));
    for (const auto& other : choices) {
      assert(only.matches(&other, 15) == (other.job == c.job && other.tier == c.tier));
    }
  }
  assert(!validOrder({}) && !validOrder({-1}) && !validOrder({10}) && !validOrder({1, 1}));
  assert(!validOrder({4294967296LL}) && validOrder({9, 0, 8, 3}));
  for (int count = 1; count <= 10; ++count) {
    int last = 0;
    for (int i = 0; i < count; ++i) {
      assert(tabX(i, count) > last);
      last = tabX(i, count) + tabWidth(count);
      assert(last <= 536);
    }
  }
  unsigned n;
  assert(number("000", 65535, n) && n == 0 && number("65535", 65535, n));
  assert(!number("65536", 65535, n) && !number("1a", 65535, n) && !number("-1", 65535, n));
  assert(!db.find(0));
  std::puts("All checks passed.");
  return 0;
}
