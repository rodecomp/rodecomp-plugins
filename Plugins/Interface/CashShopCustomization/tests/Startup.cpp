// Standalone x86 SDK test. Exports in the fixture resolve to an assertion:
// initialization may request hooks but must not run game code.
#include "RoPlugin.h"
#include <windows.h>
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <vector>

void GameCall() { assert(false); }

static unsigned flags;
static int other;
static bool invalidOrder;
static int otherReads;
static const char* plugin = "CashShopCustomization";
static const char* keys[] = {"ManageTabs", "UseNames", "UseTooltips", "UseImages", "GlobalClass",
                             "GlobalLevel", "TabSearch", "TabClass", "TabLevel"};
static std::vector<unsigned> targets;
static unsigned expected[5];

static bool setting(const char* name, const char* key) {
  if (!std::strcmp(name, "CaseInsensitiveSearch")) {
    assert(other && !std::strcmp(key, "CashShop"));
    ++otherReads;
    return other == 2;
  }
  assert(!std::strcmp(name, plugin));
  for (int i = 0; i < 9; ++i) if (!std::strcmp(key, keys[i])) return (flags & (1u << i)) != 0;
  assert(false);
  return false;
}

static void logLine(const char*, ...) {}
static bool hook(void* target, const void* detour, void** original, const char* name) {
  assert(target && detour && original && !std::strcmp(name, plugin));
  targets.push_back(reinterpret_cast<unsigned>(target));
  *original = target;
  return true;
}

static void check() {
  RoHostApi host{};
  host.version = 7;
  host.Hook = hook;
  host.Log = logLine;
  host.PluginVersion = [](const char* name) -> const char* {
    assert(!std::strcmp(name, "CaseInsensitiveSearch"));
    return other ? "1.0.2" : nullptr;
  };
  host.SettingBool = setting;
  host.SettingCount = [](const char*, const char*) { return 2; };
  host.SettingItemInt = [](const char*, const char*, int i) -> long long { return invalidOrder ? 0 : i; };
  host.SettingItem = [](const char*, const char*, int) { return "Name"; };
  host.SettingPathItem = [](const char*, const char*, int) { return L"Test.bmp"; };
  host.SettingPath = [](const char*, const char*) { return L"db"; };
  targets.clear();
  otherReads = 0;
  wchar_t path[MAX_PATH];
  assert(GetFullPathNameW(L"build\\plugins\\CashShopCustomization.dll", MAX_PATH, path, nullptr));
  HMODULE module = LoadLibraryW(path);
  if (!module) std::fprintf(stderr, "LoadLibrary error %lu\n", GetLastError());
  assert(module);
  auto init = reinterpret_cast<bool (*)(const RoHostApi*)>(GetProcAddress(module, "RoPlugin_Init"));
  assert(init && init(&host));
  const bool search = (flags & 112) != 0;
  const bool manage = (flags & 1) && !invalidOrder;
  const bool needed[] = {manage || search || (flags & 14), manage || search, search,
                         (flags & 8) != 0, (flags & 32) || ((flags & 320) == 320)};
  for (int i = 0; i < 5; ++i) {
    assert(std::count(targets.begin(), targets.end(), expected[i]) == int(needed[i]));
  }
  assert(targets.size() == static_cast<unsigned>(std::count(needed, needed + 5, true)));
  assert(otherReads == (search && other ? 1 : 0));
  assert(FreeLibrary(module));
}

int main(int argc, char** argv) {
  assert(argc == 6);
  for (int i = 0; i < 5; ++i) expected[i] = std::strtoul(argv[i + 1], nullptr, 16);
  for (other = 0; other < 3; ++other)
    for (flags = 0; flags < 512; ++flags) check();
  flags = 1;
  invalidOrder = true;
  check();
  std::puts("512 switch combinations x 3 optional plugin states and duplicate IDs passed");
}
