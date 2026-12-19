#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace shop {
// JobId.h and Renewal pc_jobid2mapid. Each Job represents a unique
// (base bit, branch) pair in pc_job_can_use_item. Mounts share the rider's pair.
enum class Job {
  Novice, Swordman, Mage, Archer, Acolyte, Merchant,
  Thief, Knight, Wizard, Hunter, Priest, Blacksmith,
  Assassin, Crusader, Sage, BardDancer, Monk, Alchemist,
  Rogue, SuperNovice, Taekwon, StarGladiator, SoulLinker, Gunslinger,
  Rebellion, Ninja, KagerouOboro, Summoner, SpiritHandler, Druid,
  Karnos, Gangsi, DeathKnight, DarkCollector, Wedding, Xmas,
  Summer, Summer2, Hanbok, Oktoberfest
};

enum Tier : unsigned {
  Normal = 1, Upper = 2, Baby = 4, Third = 8, ThirdUpper = 16, ThirdBaby = 32, Fourth = 64,
  All = 127
};

struct Choice {
  const char* name;
  Job job;
  Tier tier;
};

inline constexpr Choice choices[] = {
  {"Novice", Job::Novice, Normal},
  {"Swordsman", Job::Swordman, Normal},
  {"Mage", Job::Mage, Normal},
  {"Archer", Job::Archer, Normal},
  {"Acolyte", Job::Acolyte, Normal},
  {"Merchant", Job::Merchant, Normal},
  {"Thief", Job::Thief, Normal},
  {"Knight", Job::Knight, Normal},
  {"Wizard", Job::Wizard, Normal},
  {"Hunter", Job::Hunter, Normal},
  {"Priest", Job::Priest, Normal},
  {"Blacksmith", Job::Blacksmith, Normal},
  {"Assassin", Job::Assassin, Normal},
  {"Crusader", Job::Crusader, Normal},
  {"Sage", Job::Sage, Normal},
  {"Bard", Job::BardDancer, Normal},
  {"Dancer", Job::BardDancer, Normal},
  {"Monk", Job::Monk, Normal},
  {"Alchemist", Job::Alchemist, Normal},
  {"Rogue", Job::Rogue, Normal},
  {"Super Novice", Job::SuperNovice, Normal},
  {"Taekwon", Job::Taekwon, Normal},
  {"Star Gladiator", Job::StarGladiator, Normal},
  {"Soul Linker", Job::SoulLinker, Normal},
  {"Gunslinger", Job::Gunslinger, Normal},
  {"Rebellion", Job::Rebellion, Normal},
  {"Ninja", Job::Ninja, Normal},
  {"Kagerou", Job::KagerouOboro, Normal},
  {"Oboro", Job::KagerouOboro, Normal},
  {"Summoner", Job::Summoner, Normal},
  {"Spirit Handler", Job::SpiritHandler, Normal},
  {"Druid", Job::Druid, Normal},
  {"Karnos", Job::Karnos, Normal},
  {"Gangsi", Job::Gangsi, Normal},
  {"Death Knight", Job::DeathKnight, Normal},
  {"Dark Collector", Job::DarkCollector, Normal},
  {"Wedding", Job::Wedding, Normal},
  {"Santa", Job::Xmas, Normal},
  {"Summer", Job::Summer, Normal},
  {"Summer 2", Job::Summer2, Normal},
  {"Hanbok", Job::Hanbok, Normal},
  {"Oktoberfest", Job::Oktoberfest, Normal},
  {"High Novice", Job::Novice, Upper},
  {"High Swordsman", Job::Swordman, Upper},
  {"High Mage", Job::Mage, Upper},
  {"High Archer", Job::Archer, Upper},
  {"High Acolyte", Job::Acolyte, Upper},
  {"High Merchant", Job::Merchant, Upper},
  {"High Thief", Job::Thief, Upper},
  {"Lord Knight", Job::Knight, Upper},
  {"High Wizard", Job::Wizard, Upper},
  {"Sniper", Job::Hunter, Upper},
  {"High Priest", Job::Priest, Upper},
  {"Whitesmith", Job::Blacksmith, Upper},
  {"Assassin Cross", Job::Assassin, Upper},
  {"Paladin", Job::Crusader, Upper},
  {"Professor", Job::Sage, Upper},
  {"Clown", Job::BardDancer, Upper},
  {"Gypsy", Job::BardDancer, Upper},
  {"Champion", Job::Monk, Upper},
  {"Creator", Job::Alchemist, Upper},
  {"Stalker", Job::Rogue, Upper},
  {"Baby Novice", Job::Novice, Baby},
  {"Baby Swordsman", Job::Swordman, Baby},
  {"Baby Mage", Job::Mage, Baby},
  {"Baby Archer", Job::Archer, Baby},
  {"Baby Acolyte", Job::Acolyte, Baby},
  {"Baby Merchant", Job::Merchant, Baby},
  {"Baby Thief", Job::Thief, Baby},
  {"Baby Knight", Job::Knight, Baby},
  {"Baby Wizard", Job::Wizard, Baby},
  {"Baby Hunter", Job::Hunter, Baby},
  {"Baby Priest", Job::Priest, Baby},
  {"Baby Blacksmith", Job::Blacksmith, Baby},
  {"Baby Assassin", Job::Assassin, Baby},
  {"Baby Crusader", Job::Crusader, Baby},
  {"Baby Sage", Job::Sage, Baby},
  {"Baby Bard", Job::BardDancer, Baby},
  {"Baby Dancer", Job::BardDancer, Baby},
  {"Baby Monk", Job::Monk, Baby},
  {"Baby Alchemist", Job::Alchemist, Baby},
  {"Baby Rogue", Job::Rogue, Baby},
  {"Baby Super Novice", Job::SuperNovice, Baby},
  {"Baby Taekwon", Job::Taekwon, Baby},
  {"Baby Star Gladiator", Job::StarGladiator, Baby},
  {"Baby Soul Linker", Job::SoulLinker, Baby},
  {"Baby Gunslinger", Job::Gunslinger, Baby},
  {"Baby Rebellion", Job::Rebellion, Baby},
  {"Baby Ninja", Job::Ninja, Baby},
  {"Baby Kagerou", Job::KagerouOboro, Baby},
  {"Baby Oboro", Job::KagerouOboro, Baby},
  {"Baby Summoner", Job::Summoner, Baby},
  {"Baby Druid", Job::Druid, Baby},
  {"Baby Karnos", Job::Karnos, Baby},
  {"Rune Knight", Job::Knight, Third},
  {"Warlock", Job::Wizard, Third},
  {"Ranger", Job::Hunter, Third},
  {"Arch Bishop", Job::Priest, Third},
  {"Mechanic", Job::Blacksmith, Third},
  {"Guillotine Cross", Job::Assassin, Third},
  {"Royal Guard", Job::Crusader, Third},
  {"Sorcerer", Job::Sage, Third},
  {"Minstrel", Job::BardDancer, Third},
  {"Wanderer", Job::BardDancer, Third},
  {"Sura", Job::Monk, Third},
  {"Genetic", Job::Alchemist, Third},
  {"Shadow Chaser", Job::Rogue, Third},
  {"Expanded Super Novice", Job::SuperNovice, Third},
  {"Star Emperor", Job::StarGladiator, Third},
  {"Soul Reaper", Job::SoulLinker, Third},
  {"Night Watch", Job::Rebellion, Third},
  {"Shinkiro", Job::KagerouOboro, Third},
  {"Shiranui", Job::KagerouOboro, Third},
  {"Alitea", Job::Karnos, Third},
  {"Rune Knight (T)", Job::Knight, ThirdUpper},
  {"Warlock (T)", Job::Wizard, ThirdUpper},
  {"Ranger (T)", Job::Hunter, ThirdUpper},
  {"Arch Bishop (T)", Job::Priest, ThirdUpper},
  {"Mechanic (T)", Job::Blacksmith, ThirdUpper},
  {"Guillotine Cross (T)", Job::Assassin, ThirdUpper},
  {"Royal Guard (T)", Job::Crusader, ThirdUpper},
  {"Sorcerer (T)", Job::Sage, ThirdUpper},
  {"Minstrel (T)", Job::BardDancer, ThirdUpper},
  {"Wanderer (T)", Job::BardDancer, ThirdUpper},
  {"Sura (T)", Job::Monk, ThirdUpper},
  {"Genetic (T)", Job::Alchemist, ThirdUpper},
  {"Shadow Chaser (T)", Job::Rogue, ThirdUpper},
  {"Baby Rune Knight", Job::Knight, ThirdBaby},
  {"Baby Warlock", Job::Wizard, ThirdBaby},
  {"Baby Ranger", Job::Hunter, ThirdBaby},
  {"Baby Arch Bishop", Job::Priest, ThirdBaby},
  {"Baby Mechanic", Job::Blacksmith, ThirdBaby},
  {"Baby Guillotine Cross", Job::Assassin, ThirdBaby},
  {"Baby Royal Guard", Job::Crusader, ThirdBaby},
  {"Baby Sorcerer", Job::Sage, ThirdBaby},
  {"Baby Minstrel", Job::BardDancer, ThirdBaby},
  {"Baby Wanderer", Job::BardDancer, ThirdBaby},
  {"Baby Sura", Job::Monk, ThirdBaby},
  {"Baby Genetic", Job::Alchemist, ThirdBaby},
  {"Baby Shadow Chaser", Job::Rogue, ThirdBaby},
  {"Baby Expanded Super Novice", Job::SuperNovice, ThirdBaby},
  {"Baby Star Emperor", Job::StarGladiator, ThirdBaby},
  {"Baby Soul Reaper", Job::SoulLinker, ThirdBaby},
  {"Dragon Knight", Job::Knight, Fourth},
  {"Arch Mage", Job::Wizard, Fourth},
  {"Windhawk", Job::Hunter, Fourth},
  {"Cardinal", Job::Priest, Fourth},
  {"Meister", Job::Blacksmith, Fourth},
  {"Shadow Cross", Job::Assassin, Fourth},
  {"Imperial Guard", Job::Crusader, Fourth},
  {"Elemental Master", Job::Sage, Fourth},
  {"Troubadour", Job::BardDancer, Fourth},
  {"Trouvere", Job::BardDancer, Fourth},
  {"Inquisitor", Job::Monk, Fourth},
  {"Biolo", Job::Alchemist, Fourth},
  {"Abyss Chaser", Job::Rogue, Fourth},
  {"Hyper Novice", Job::SuperNovice, Fourth},
  {"Sky Emperor", Job::StarGladiator, Fourth},
  {"Soul Ascetic", Job::SoulLinker, Fourth},
};

struct Requirements {
  std::uint64_t jobs = ~std::uint64_t{0};
  unsigned tiers = All;
  unsigned minimum = 0, maximum = 275; // ItemDatabase::parseBodyNode defaults to MAX_LEVEL.

  bool matches(const Choice* choice, int level) const {
    if (choice && (!(jobs & (std::uint64_t{1} << static_cast<int>(choice->job))) || !(tiers & choice->tier))) {
      return false;
    }
    return level < 0 || (static_cast<unsigned>(level) >= minimum &&
                         (!maximum || static_cast<unsigned>(level) <= maximum));
  }
};

inline bool number(const std::string& text, unsigned limit, unsigned& out) {
  out = 0;
  if (text.empty()) return false;
  for (char c : text) {
    if (c < '0' || c > '9' || out > limit / 10 ||
        (out == limit / 10 && unsigned(c - '0') > limit % 10)) return false;
    out = out * 10 + (c - '0');
  }
  return true;
}

inline bool validOrder(const std::vector<long long>& order) {
  if (order.empty() || order.size() > 10) return false;
  unsigned used = 0;
  for (auto id : order) {
    if (id < 0 || id >= 10 || (used & (1u << id))) return false;
    used |= 1u << id;
  }
  return true;
}

inline int tabWidth(int count) { return count == 10 ? 50 : 56; }
inline int tabX(int index, int count) {
  return count == 1 ? 240 : 8 + (520 - tabWidth(count)) * index / (count - 1);
}
} // namespace shop
