#pragma once

#include "Filters.h"

#include <cstdio>
#include <map>
#include <set>
#include <unordered_map>

namespace shop {
// Read the block mappings and sequences used by the original rAthena item files.
// Project only requirement fields. Never interpret scripts, tags or references.
class ItemDatabase {
  using Fields = std::vector<std::pair<std::string, std::string>>;
  struct Record {
    Fields fields, jobs, classes;
    bool hasJobs = false, hasClasses = false;
  };
  std::unordered_map<unsigned, Requirements> items;
  std::unordered_map<std::string, unsigned> names;
  std::set<unsigned> aliases;
  std::wstring root;
  std::set<std::string> stack;
  int files = 0;

  static std::string lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return s;
  }

  static std::string trim(const std::string& s) {
    auto i = s.find_first_not_of(" \r\t");
    if (i == std::string::npos) return {};
    return s.substr(i, s.find_last_not_of(" \r\t") - i + 1);
  }

  static bool boolean(const std::string& value, bool& flag) {
    auto s = lower(value);
    if (s == "true" || s == "yes" || s == "1") flag = true;
    else if (s == "false" || s == "no" || s == "0") flag = false;
    else return false;
    return true;
  }

  static bool jobBit(std::string key, std::uint64_t& bit) {
    // EAJ aliases which resolve to the same branch and base bit.
    static const std::map<std::string, Job> jobs = {
      {"novice", Job::Novice},
      {"swordman", Job::Swordman},
      {"mage", Job::Mage},
      {"archer", Job::Archer},
      {"acolyte", Job::Acolyte},
      {"merchant", Job::Merchant},
      {"thief", Job::Thief},
      {"knight", Job::Knight},
      {"wizard", Job::Wizard},
      {"hunter", Job::Hunter},
      {"priest", Job::Priest},
      {"blacksmith", Job::Blacksmith},
      {"assassin", Job::Assassin},
      {"crusader", Job::Crusader},
      {"sage", Job::Sage},
      {"barddancer", Job::BardDancer},
      {"monk", Job::Monk},
      {"alchemist", Job::Alchemist},
      {"rogue", Job::Rogue},
      {"supernovice", Job::SuperNovice},
      {"taekwon", Job::Taekwon},
      {"stargladiator", Job::StarGladiator},
      {"soullinker", Job::SoulLinker},
      {"gunslinger", Job::Gunslinger},
      {"rebellion", Job::Rebellion},
      {"ninja", Job::Ninja},
      {"kagerouoboro", Job::KagerouOboro},
      {"summoner", Job::Summoner},
      {"spirithandler", Job::SpiritHandler},
      {"druid", Job::Druid},
      {"karnos", Job::Karnos},
      {"gangsi", Job::Gangsi},
      {"deathknight", Job::DeathKnight},
      {"darkcollector", Job::DarkCollector},
      {"wedding", Job::Wedding},
      {"xmas", Job::Xmas},
      {"summer", Job::Summer},
      {"summer2", Job::Summer2},
      {"hanbok", Job::Hanbok},
      {"oktoberfest", Job::Oktoberfest},
      {"staremperor", Job::StarGladiator}, {"skyemperor", Job::StarGladiator},
      {"soulreaper", Job::SoulLinker}, {"soulascetic", Job::SoulLinker},
      {"nightwatch", Job::Rebellion}, {"shinkiroshiranui", Job::KagerouOboro},
      {"alitea", Job::Karnos}, {"hypernovice", Job::SuperNovice},
      {"baby", Job::Novice}, {"superbaby", Job::SuperNovice},
      {"supernovicee", Job::SuperNovice}, {"superbabye", Job::SuperNovice},
      {"lordknight", Job::Knight}, {"highwizard", Job::Wizard}, {"sniper", Job::Hunter},
      {"highpriest", Job::Priest}, {"whitesmith", Job::Blacksmith}, {"assassincross", Job::Assassin},
      {"paladin", Job::Crusader}, {"professor", Job::Sage}, {"clowngypsy", Job::BardDancer},
      {"champion", Job::Monk}, {"creator", Job::Alchemist}, {"stalker", Job::Rogue},
      {"runeknight", Job::Knight}, {"warlock", Job::Wizard}, {"ranger", Job::Hunter},
      {"archbishop", Job::Priest}, {"mechanic", Job::Blacksmith}, {"guillotinecross", Job::Assassin},
      {"royalguard", Job::Crusader}, {"sorcerer", Job::Sage}, {"minstrelwanderer", Job::BardDancer},
      {"sura", Job::Monk}, {"genetic", Job::Alchemist}, {"shadowchaser", Job::Rogue},
      {"dragonknight", Job::Knight}, {"archmage", Job::Wizard}, {"windhawk", Job::Hunter},
      {"cardinal", Job::Priest}, {"meister", Job::Blacksmith}, {"shadowcross", Job::Assassin},
      {"imperialguard", Job::Crusader}, {"elementalmaster", Job::Sage},
      {"troubadourtrouvere", Job::BardDancer}, {"inquisitor", Job::Monk},
      {"biolo", Job::Alchemist}, {"abysschaser", Job::Rogue},
    };
    if (key.compare(0, 5, "baby_") == 0) key.erase(0, 5);
    if (key.size() > 5 && key.compare(key.size() - 5, 5, "_high") == 0) key.resize(key.size() - 5);
    if (key.size() > 2 && key.compare(key.size() - 2, 2, "_t") == 0) key.resize(key.size() - 2);
    key.erase(std::remove(key.begin(), key.end(), '_'), key.end());
    auto it = jobs.find(key);
    if (it == jobs.end()) return false;
    bit = std::uint64_t{1} << static_cast<int>(it->second);
    return true;
  }

  static bool apply(const Fields& fields, Requirements& item, bool jobs) {
    static const std::map<std::string, unsigned> tiers = {
      {"normal", Normal}, {"upper", Upper}, {"baby", Baby}, {"third", Third},
      {"third_upper", ThirdUpper}, {"third_baby", ThirdBaby}, {"fourth", Fourth},
      {"all_upper", Upper | ThirdUpper | Fourth}, {"all_baby", Baby | ThirdBaby},
      {"all_third", Third | ThirdUpper | ThirdBaby},
    };
    // An explicit empty Jobs node (e.g. 410447) still resets the mask.
    // Jobs replaces the old mask. Classes changes only the specified flags.
    if (jobs) item.jobs = 0;
    for (const auto& entry : fields) {
      if (entry.first != "All") continue;
      bool active;
      if (!boolean(entry.second, active)) return false;
      if (jobs) item.jobs = active ? ~std::uint64_t{0} : 0;
      else item.tiers = active ? All : 0u;
    }
    for (const auto& entry : fields) {
      if (entry.first == "All") continue;
      bool active;
      if (!boolean(entry.second, active)) return false;
      if (jobs) {
        std::uint64_t bit;
        if (!jobBit(lower(entry.first), bit)) return false;
        if (active) item.jobs |= bit;
        else item.jobs &= ~bit;
      } else {
        auto it = tiers.find(lower(entry.first));
        if (it == tiers.end()) return false;
        if (active) item.tiers |= it->second;
        else item.tiers &= ~it->second;
      }
    }
    return true;
  }

  static const std::string* field(const Fields& fields, const char* key) {
    for (const auto& entry : fields) if (entry.first == key) return &entry.second;
    return nullptr;
  }

  bool insert(const Record& record) {
    const auto& f = record.fields;
    auto idText = field(f, "Id");
    unsigned id;
    if (!idText || !number(*idText, 0xffffffffu, id) || !id) return false;
    auto name = field(f, "AegisName");
    bool exists = items.count(id) != 0;
    if (!exists && (!name || name->empty() || !field(f, "Name"))) return false;
    if (name) names[lower(*name)] = id;
    if (auto alias = field(f, "AliasName")) {
      auto it = names.find(lower(*alias));
      if (it == names.end()) return false;
      aliases.insert(it->second);
    }
    auto& item = items[id];
    if (record.hasJobs && !apply(record.jobs, item, true)) return false;
    if (record.hasClasses) {
      if (!exists) item.tiers = 0;
      if (!apply(record.classes, item, false)) return false;
    }
    unsigned n;
    if (auto value = field(f, "EquipLevelMin")) {
      if (!number(*value, 65535, n)) return false;
      item.minimum = std::min(n, 275u);
    }
    if (auto value = field(f, "EquipLevelMax")) {
      if (!number(*value, 65535, n)) return false;
      item.maximum = std::clamp(n, item.minimum, 275u);
    }
    return true;
  }

  bool importFile(const Fields& fields) {
    if (auto mode = field(fields, "Mode")) {
      if (*mode == "Prerenewal") return true;
      if (*mode != "Renewal") return false;
    }
    if (field(fields, "Generator")) return true;
    auto path = field(fields, "Path");
    if (!path || path->compare(0, 3, "db/") || path->find("..") != std::string::npos ||
        path->find_first_of(":\\") != std::string::npos) return false;
    return loadFile(*path);
  }

  bool loadFile(const std::string& path) {
    if (++files > 256 || stack.size() >= 24 || !stack.insert(lower(path)).second) {
      error = path + " (recursive or excessive imports)";
      return false;
    }
    auto relative = path.substr(3);
    if (relative.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./- ") != std::string::npos) {
      error = path + " (unsupported import path)";
      return false;
    }
    auto filename = root + L"/" + std::wstring(relative.begin(), relative.end());
    FILE* input = nullptr;
    if (_wfopen_s(&input, filename.c_str(), L"rb") || !input) {
      error = path + " (cannot open)";
      return false;
    }
    int line = 0;
    bool ok = parse(input, line) && !std::ferror(input);
    std::fclose(input);
    stack.erase(lower(path));
    if (!ok && error.empty()) error = path + " near line " + std::to_string(line);
    return ok;
  }

  bool parse(FILE* input, int& line) {
    std::string section, parent;
    bool type = false, version = false, imports = false, pending = false;
    int sequence = -1, skipBelow = -1;
    Record record;
    auto finish = [&]() {
      if (!pending) return true;
      pending = false;
      bool ok = section == "Body" ? insert(record) : importFile(record.fields);
      record = {};
      parent.clear();
      return ok;
    };
    char buf[8192];
    while (std::fgets(buf, sizeof(buf), input)) {
      ++line;
      std::string raw(buf);
      if (raw.empty() || (raw.back() != '\n' && !std::feof(input))) return false;
      if (line == 1 && raw.compare(0, 3, "\xef\xbb\xbf") == 0) raw.erase(0, 3);
      if (!raw.empty() && raw.back() == '\n') raw.pop_back();
      auto start = raw.find_first_not_of(' ');
      if (start == std::string::npos || raw[start] == '#' || trim(raw).empty()) continue;
      int indent = static_cast<int>(start);
      if (skipBelow >= 0 && indent > skipBelow) continue;
      skipBelow = -1;
      if (raw[start] == '\t') return false;
      auto text = trim(raw.substr(start));
      if (text == "---" && section.empty()) continue;
      bool first = text.compare(0, 2, "- ") == 0;
      if (first) text.erase(0, 2);
      auto colon = text.find(':');
      if (colon == std::string::npos) return false;
      auto key = trim(text.substr(0, colon));
      auto value = trim(text.substr(colon + 1));
      auto comment = value.find(" #");
      if (comment != std::string::npos) value = trim(value.substr(0, comment));
      if (!value.empty() && value.front() == '#') value.clear();
      if (value.size() >= 2 && (value.front() == '"' || value.front() == '\'') && value.front() == value.back())
        value = value.substr(1, value.size() - 2);

      if (!indent && !first) {
        if (!finish() || !value.empty()) return false;
        if (key == "Header" ? !section.empty() :
            (!type || !version || (key != "Body" && key != "Footer"))) return false;
        section = key;
        sequence = -1;
        continue;
      }
      if (section == "Header") {
        if (key == "Type") type = value == "ITEM_DB";
        else if (key == "Version") version = value == "3" || value == "2" || value == "1";
        else if (key == "Clear") {
          bool clear;
          if (!boolean(value, clear)) return false;
          if (clear) { items.clear(); names.clear(); aliases.clear(); }
        } else return false;
        continue;
      }
      if (section == "Footer" && key == "Imports" && !first) {
        if (imports || !value.empty()) return false;
        imports = true;
        continue;
      }
      if (section != "Body" && !imports) return false;
      if (first) {
        if (!finish() || (sequence >= 0 && sequence != indent)) return false;
        sequence = indent;
        pending = true;
      }
      if (!pending) return false;
      if (first || indent == sequence + 2) {
        parent = key;
        if (key == "Jobs" || key == "Classes") {
          if (!value.empty()) return false;
          auto& present = key == "Jobs" ? record.hasJobs : record.hasClasses;
          if (present) return false;
          present = true;
        } else if (value.empty() || value[0] == '|' || value[0] == '>') {
          if (key == "EquipLevelMin" || key == "EquipLevelMax" || key == "Id" || imports) return false;
          skipBelow = sequence + 2;
        } else if (imports || key == "Id" || key == "Name" || key == "AegisName" ||
                   key == "EquipLevelMin" || key == "EquipLevelMax" || key == "AliasName") {
          if (field(record.fields, key.c_str())) return false;
          record.fields.emplace_back(key, value);
        }
      } else if (indent > sequence + 2 && (parent == "Jobs" || parent == "Classes")) {
        auto& fields = parent == "Jobs" ? record.jobs : record.classes;
        if (field(fields, key.c_str())) return false;
        fields.emplace_back(key, value);
      } else return false;
    }
    return type && version && finish();
  }

public:
  std::string error;

  bool load(const std::wstring& db) {
    *this = {};
    root = db;
    if (!loadFile("db/item_db.yml") || items.empty()) {
      items.clear();
      if (error.empty()) error = "empty item database";
      return false;
    }
    names.clear();
    return true;
  }

  const Requirements* find(unsigned id) const {
    auto it = items.find(id);
    return it == items.end() || aliases.count(id) ? nullptr : &it->second;
  }

  std::size_t size() const { return items.size(); }
};
} // namespace shop
