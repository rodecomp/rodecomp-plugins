// ResourcePrefetch: every file the game reads from its archives goes through PakRegistry::ReadArchive (from CFile::Open
// through PakRegistry::Read), which finds the entry (CGPak::Find), allocates the result with VirtualAlloc, decrypts and
// inflates it (CGPak::Extract, under the archive's own lock), checks it against RagHash (CGGHashMgr::VerifyBuffer) and
// returns it; the caller frees it with PakRegistry::Free (VirtualFree). The game does that on the thread that needs the
// file, so a map change and every new monster, character or skill effect waits on the disk and on zlib.
// - CModeMgr::Switch (mode 1, a new map): queues the map's .rsw. Background readers read it, parse it (without the
//   game's code) for its .gnd, .gat and models, read those, parse the .gnd and the models for their textures, and read
//   those too. Then the files the game read on this map last time (the journal, below): sprites, palettes, effects,
//   sounds. Mode 0 (back to login) only cancels what is still queued.
// - PakRegistry::ReadArchive: a file read ahead is handed over instead of read again: the same bytes, allocated the
//   same way (VirtualAlloc of size + 8, so PakRegistry::Free releases it), with the same RagHash check, which runs here
//   on the caller's thread as in the original. Only wait briefly for a read already in progress; a file
//   still queued is taken off the queue. Anything else calls the original. Every call on a map is remembered (by name,
//   per map) for the journal.
// - PakRegistry::Add, PakRegistry::ApplyAuxiliary: the only code that changes the archive list and the keys of sealed
//   entries. Each waits for the readers to finish the file they are reading, forgets every file read ahead (an added
//   archive may override it) and runs the original alone.
// - CModeMgr::Run: starts the readers when the game starts (after the CRT) and stops them, waiting for the file being
//   read, before WinMain tears the archives down (g_pakRegistry's destructor).
// The readers only call CGPak::Find (a lookup in the entry table, fixed once the archive is open) and CGPak::Extract
// (locked per archive; the game itself calls it from its model-loading thread, CWorld::LoadDeferredModels), and walk
// g_pakRegistry's archive list under a lock that Add takes exclusively. They never touch ResourceMgr, the texture
// cache, RagHash or any other game state. Names are built the way ResourceMgr::Load builds them (lowercase, type
// prefix, "data\"); a name the game resolves differently (ResNameTable aliases) is just never asked for, and expires.
// Memory: files held count against MemoryMB, rounded to the 64 KB VirtualAlloc granularity; files not used within
// KeepSeconds are freed, and journal files are evicted first when a map file needs room. Optimizations off
// (OptimizeSwitch) passes every call to the original and frees what is held.
// Restart-only: its CModeMgr::Run detour, which starts and stops the readers, stays on the main thread's stack for the
// whole game.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"
#include "ResourcePrefetchApi.h"

#include "Archive/PakRegistry.h"
#include "Client/Mode/ModeMgr.h"
#include "Utility/Hash/GGHashMgr.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <deque>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace {
  constexpr const char* kName = "ResourcePrefetch";
  constexpr DWORD kWaitMs = 2;
  constexpr std::size_t kMaxPathLength = 251; // PakName holds 252 bytes with the terminator
  constexpr std::size_t kJournalPerMap = 3000;
  constexpr std::uint32_t kGranularity = 64 * 1024;

  const RoHostApi* g_host;
  void* (PakRegistry::*g_readArchive)(const char*, std::uint32_t*);
  bool (PakRegistry::*g_add)(const char*);
  void (PakRegistry::*g_applyAuxiliary)(std::span<const std::uint8_t>);
  void (CModeMgr::*g_run)(int, const char*);
  void (CModeMgr::*g_switch)(int, const char*);

  // Settings.
  std::uint32_t g_budget;
  DWORD g_keepMs;
  int g_threadCount;
  bool g_mapFiles;
  bool g_remember;

  enum class State { Queued, Reading, Ready, Cancelled };
  enum class Tier { Map, Journal };

  struct Entry {
    std::string key;    // lowercased archive path, as ReadArchive receives it lowercased
    std::string map;    // the map it was queued for (journal entries: whose journal named it)
    Tier tier;
    State state = State::Queued;
    void* data = nullptr;
    std::uint32_t size = 0;
    std::uint32_t reserved = 0;  // bytes counted against the budget
    DWORD readyTick = 0;
    bool absent = false;         // not read ahead: the original decides
    bool overBudget = false;     // of those, not read because the memory limit was reached
  };

  // g_lock guards everything below it. g_archiveLock: shared while a reader walks the archives, exclusive in Add and
  // ApplyAuxiliary. Order: g_archiveLock, then g_lock.
  SRWLOCK g_archiveLock = SRWLOCK_INIT;
  SRWLOCK g_lock = SRWLOCK_INIT;
  CONDITION_VARIABLE g_work = CONDITION_VARIABLE_INIT;       // queue not empty, or stopping
  CONDITION_VARIABLE g_published = CONDITION_VARIABLE_INIT;  // an entry left Reading
  std::unordered_map<std::string, Entry*> g_entries;
  std::deque<Entry*> g_mapQueue;
  std::deque<Entry*> g_journalQueue;
  std::unordered_set<std::string> g_served;  // names the game asked for on this map: never queued again
  std::uint32_t g_bytesHeld;
  bool g_stop;
  std::uint32_t g_seenGeneration;
  bool g_seenEnabled = true;
  std::string g_currentMap;
  ResourcePrefetchStats g_stats;
  ResourcePrefetchStats g_mapStart;  // g_stats when the current map started, for the per-map log line

  struct JournalMap {
    std::vector<std::string> names;
    std::unordered_set<std::string> known;
  };
  std::unordered_map<std::string, JournalMap> g_journal;
  std::vector<std::string> g_journalPending;  // lines to append
  bool g_journalLoaded;
  bool g_journalRewrite;
  std::wstring g_journalPath;

  std::vector<HANDLE> g_threads;

  struct Exclusive {
    SRWLOCK* lock;
    explicit Exclusive(SRWLOCK* l) : lock(l) { AcquireSRWLockExclusive(lock); }
    ~Exclusive() { ReleaseSRWLockExclusive(lock); }
  };

  void Lower(std::string& text) {
    for (char& c : text) {
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
  }

  const char* Extension(const std::string& key) {
    const std::size_t dot = key.rfind('.');
    const std::size_t slash = key.find_last_of("\\/");
    return dot == std::string::npos || (slash != std::string::npos && slash > dot) ? "" : key.c_str() + dot + 1;
  }

  std::uint32_t Reserve(std::uint32_t bytes) {
    return (bytes + kGranularity - 1) / kGranularity * kGranularity;
  }

  // ---- entries (g_lock held) ----

  void FreeReady(Entry* entry) {
    if (entry->data) {
      VirtualFree(entry->data, 0, MEM_RELEASE);
      g_bytesHeld -= entry->reserved;
    }
    delete entry;
  }

  void JournalForget(const std::string& map, const std::string& key) {
    const auto found = g_journal.find(map);
    if (found == g_journal.end() || !found->second.known.erase(key)) return;
    auto& names = found->second.names;
    for (auto it = names.begin(); it != names.end(); ++it) {
      if (*it == key) {
        names.erase(it);
        break;
      }
    }
    g_journalPending.push_back("-\t" + map + "\t" + key);
  }

  // Drops a Ready entry the game never asked for. A remembered file stays in the journal: the monster or effect may
  // just not have shown up this time.
  void DropUnused(Entry* entry) {
    if (!entry->absent) {
      ++g_stats.filesDropped;
      g_stats.bytesDropped += entry->size;
    }
    FreeReady(entry);
  }

  void CancelQueue(std::deque<Entry*>& queue) {
    for (Entry* entry : queue) {
      if (entry->state == State::Queued) g_entries.erase(entry->key);
      delete entry;  // Queued or Cancelled: only the queue refers to it
    }
    queue.clear();
  }

  // Forgets everything: queued, being read (the reader frees it when done) and held.
  void FlushAll() {
    CancelQueue(g_mapQueue);
    CancelQueue(g_journalQueue);
    for (auto& [key, entry] : g_entries) {
      if (entry->state == State::Reading) {
        entry->state = State::Cancelled;
      } else if (entry->state == State::Ready) {
        if (!entry->absent) {
          ++g_stats.filesDropped;
          g_stats.bytesDropped += entry->size;
        }
        FreeReady(entry);
      }
    }
    g_entries.clear();
    WakeAllConditionVariable(&g_published);
  }

  void Expire(DWORD now) {
    for (auto it = g_entries.begin(); it != g_entries.end();) {
      Entry* entry = it->second;
      if (entry->state == State::Ready && now - entry->readyTick >= g_keepMs) {
        it = g_entries.erase(it);
        DropUnused(entry);
      } else {
        ++it;
      }
    }
  }

  // Frees held journal files, oldest first, until `bytes` more fit in the budget.
  bool MakeRoom(std::uint32_t bytes) {
    while (g_bytesHeld + bytes > g_budget) {
      Entry* oldest = nullptr;
      for (auto& [key, entry] : g_entries) {
        if (entry->state == State::Ready && entry->tier == Tier::Journal &&
            (!oldest || static_cast<std::int32_t>(entry->readyTick - oldest->readyTick) < 0)) {
          oldest = entry;
        }
      }
      if (!oldest) return false;
      g_entries.erase(oldest->key);
      DropUnused(oldest);
    }
    return true;
  }

  void Enqueue(std::string key, Tier tier, const std::string& map) {
    if (key.size() > kMaxPathLength || key.find(':') != std::string::npos || key.find("//") != std::string::npos) return;
    if (g_entries.count(key) || g_served.count(key)) return;
    Entry* entry = new Entry{key, map, tier};
    g_entries.emplace(std::move(key), entry);
    (tier == Tier::Map ? g_mapQueue : g_journalQueue).push_back(entry);
    WakeConditionVariable(&g_work);
  }

  // ResourceMgr::Load's name for a resource of `prefix`'s type: lowercase, prefix unless already there, "data\".
  void EnqueueResource(std::string name, const char* prefix, Tier tier, const std::string& map) {
    Lower(name);
    if (name.empty()) return;
    const std::size_t length = std::strlen(prefix);
    std::string key = "data\\";
    if (name.compare(0, length, prefix) != 0) key += prefix;
    key += name;
    Enqueue(std::move(key), tier, map);
  }

  bool IsTexture(const char* extension) {
    return !std::strcmp(extension, "bmp") || !std::strcmp(extension, "tga") || !std::strcmp(extension, "jpg") ||
           !std::strcmp(extension, "png");
  }

  // ---- file parsing (the reader's own buffer; mirrors the game's loaders, stops at anything unexpected) ----

  struct Cursor {
    const std::uint8_t* at;
    const std::uint8_t* end;
    bool Skip(std::size_t bytes) {
      if (static_cast<std::size_t>(end - at) < bytes) return false;
      at += bytes;
      return true;
    }
    template <class T>
    bool Get(T& value) {
      if (static_cast<std::size_t>(end - at) < sizeof(T)) return false;
      std::memcpy(&value, at, sizeof(T));
      at += sizeof(T);
      return true;
    }
    bool Text(std::size_t bytes, std::string& text) {
      if (static_cast<std::size_t>(end - at) < bytes) return false;
      text.assign(reinterpret_cast<const char*>(at), strnlen(reinterpret_cast<const char*>(at), bytes));
      at += bytes;
      return true;
    }
  };

  void AddTexture(std::vector<std::string>& out, std::string name) {
    if (name.empty()) return;
    std::string lowered = name;
    Lower(lowered);
    if (IsTexture(Extension(lowered))) out.push_back(std::move(name));
  }

  // C3dWorldRes::Load.
  void ParseWorld(Cursor in, std::vector<std::pair<std::string, const char*>>& out) {
    char magic[4];
    std::uint8_t major, minor;
    if (!in.Get(magic) || std::memcmp(magic, "GRSW", 4) || !in.Get(major) || !in.Get(minor)) return;
    if (major > 2 || (major == 2 && minor > 7)) return;
    const auto atLeast = [&](int a, int b) { return major > a || (major == a && minor >= b); };
    std::uint32_t build = 0;
    if (major == 2 && minor >= 5 && !in.Get(build)) return;
    if (major == 2 && minor >= 2 && !in.Skip(1)) return;
    std::string ground, terrain;
    if (!in.Skip(40) || !in.Text(40, ground)) return;
    if (atLeast(1, 4) && !in.Text(40, terrain)) return;
    out.emplace_back(ground, "");
    if (!terrain.empty()) out.emplace_back(terrain, "");
    if (!in.Skip(40)) return;
    if ((major == 2 && minor < 6) || major < 2) {
      if (atLeast(1, 3) && !in.Skip(4)) return;
      if (atLeast(1, 8) && !in.Skip(16)) return;
      if (atLeast(1, 9) && !in.Skip(4)) return;
    }
    if (atLeast(1, 5) && !in.Skip(32)) return;
    if (atLeast(1, 7) && !in.Skip(4)) return;
    if (atLeast(1, 6) && !in.Skip(16)) return;
    if (atLeast(2, 7) && build >= 221) {
      std::int32_t skip;
      if (!in.Get(skip) || skip < 0 || !in.Skip(4u * static_cast<std::uint32_t>(skip))) return;
    }
    std::int32_t count;
    if (!in.Get(count)) return;
    std::unordered_set<std::string> models;
    for (std::int32_t index = 0; index < count; ++index) {
      std::int32_t type;
      if (!in.Get(type)) return;
      switch (type) {
      case 1: {
        if (atLeast(1, 3)) {
          if (!in.Skip(40 + 12)) return;
          if ((major > 2 || (major == 2 && minor >= 6 && build >= 186)) && !in.Skip(1)) return;
          if (atLeast(2, 7) && !in.Skip(4)) return;
        }
        std::string model;
        if (!in.Text(80, model) || !in.Skip(0xC4 - 80)) return;
        Lower(model);
        if (!model.empty() && models.insert(model).second) {
          const char* extension = Extension(model);
          if (!std::strcmp(extension, "rsm") || !std::strcmp(extension, "rsm2")) out.emplace_back(model, "model\\");
          else if (!std::strcmp(extension, "gr2")) out.emplace_back(model, "model\\3dmob\\");
        }
        break;
      }
      case 2:
        if (!in.Skip(0x6C)) return;
        break;
      case 3:
        if (!in.Skip(major >= 2 ? 192 : 0xBC)) return;
        break;
      case 4:
        if (!in.Skip(116)) return;
        break;
      default:
        break;  // the game reads nothing more for an unknown type either
      }
    }
  }

  // CGndRes::Parse, up to the texture names.
  void ParseGround(Cursor in, std::vector<std::string>& out) {
    char magic[4];
    std::uint8_t major, minor;
    if (!in.Get(magic) || std::memcmp(magic, "GRGN", 4) || !in.Get(major) || !in.Get(minor)) return;
    if (major != 1 || minor <= 6) return;
    std::int32_t count;
    std::uint32_t nameBytes;
    if (!in.Skip(12) || !in.Get(count) || !in.Get(nameBytes) || nameBytes == 0 || nameBytes > 1024) return;
    for (std::int32_t index = 0; index < count; ++index) {
      std::string name;
      if (!in.Text(nameBytes, name)) return;
      AddTexture(out, std::move(name));
    }
  }

  // C3dModelResV1::Load and C3dModelResV2::ReadVersion1/2 (version 3 names textures per node: left to the journal).
  void ParseModel(Cursor in, std::vector<std::string>& out) {
    char magic[4];
    std::uint8_t major, minor;
    if (!in.Get(magic) || std::memcmp(magic, "GRSM", 4) || !in.Get(major) || !in.Get(minor)) return;
    std::int32_t count;
    if (major == 1) {
      if (minor > 5 || !in.Skip(8) || (minor >= 4 && !in.Skip(1)) || !in.Skip(16) || !in.Get(count)) return;
      for (std::int32_t index = 0; index < count; ++index) {
        std::string name;
        if (!in.Text(40, name)) return;
        if (name.find(".bik") == std::string::npos) AddTexture(out, std::move(name));
      }
    } else if (major == 2 && (minor == 1 || minor == 2)) {
      if (!in.Skip(13) || !in.Get(count)) return;
      for (std::int32_t index = 0; index < count; ++index) {
        std::uint32_t bytes;
        std::string name;
        if (!in.Get(bytes) || bytes > 40 || !in.Text(bytes, name)) return;
        AddTexture(out, std::move(name));
      }
    }
  }

  // Queues the files `entry` names (g_lock held). Only for map files, and only while it is still the current map.
  void EnqueueChildren(const Entry& entry) {
    if (entry.tier != Tier::Map || entry.map != g_currentMap || !entry.data) return;
    const char* extension = Extension(entry.key);
    Cursor in{static_cast<const std::uint8_t*>(entry.data), static_cast<const std::uint8_t*>(entry.data) + entry.size};
    if (!std::strcmp(extension, "rsw")) {
      std::vector<std::pair<std::string, const char*>> files;
      ParseWorld(in, files);
      for (auto& [name, prefix] : files) EnqueueResource(std::move(name), prefix, Tier::Map, entry.map);
    } else {
      std::vector<std::string> textures;
      if (!std::strcmp(extension, "gnd")) ParseGround(in, textures);
      else if (!std::strcmp(extension, "rsm") || !std::strcmp(extension, "rsm2")) ParseModel(in, textures);
      for (auto& name : textures) EnqueueResource(std::move(name), "texture\\", Tier::Map, entry.map);
    }
  }

  // ---- journal: "+\t<map>\t<key>" adds, "-\t<map>\t<key>" removes; the file stays next to the DLL ----

  void JournalRecord(const std::string& key) {
    if (!g_remember || !g_journalLoaded || g_currentMap.empty()) return;
    const char* extension = Extension(key);
    static const char* const kKinds[] = {"spr", "act", "pal", "imf", "str", "wav", "bmp", "tga", "jpg", "png", "rsm", "rsm2", "gr2"};
    bool kept = false;
    for (const char* kind : kKinds) kept = kept || !std::strcmp(extension, kind);
    // Interface pictures (data\texture\유저인터페이스\) are loaded once and stay loaded.
    if (!kept || key.find("\xc0\xaf\xc0\xfa\xc0\xce\xc5\xcd\xc6\xe4\xc0\xcc\xbd\xba") != std::string::npos) return;
    JournalMap& journal = g_journal[g_currentMap];
    if (journal.names.size() >= kJournalPerMap || !journal.known.insert(key).second) return;
    journal.names.push_back(key);
    g_journalPending.push_back("+\t" + g_currentMap + "\t" + key);
  }

  void JournalLoad() {
    std::string text;
    const HANDLE file = CreateFileW(g_journalPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
      LARGE_INTEGER size;
      if (GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart < 64 * 1024 * 1024) {
        text.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD read = 0;
        ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &read, nullptr);
        text.resize(read);
      }
      CloseHandle(file);
    }
    std::unordered_map<std::string, JournalMap> journal;
    std::size_t lines = 0, live = 0;
    for (std::size_t start = 0; start < text.size();) {
      std::size_t end = text.find('\n', start);
      if (end == std::string::npos) end = text.size();
      const std::string_view line(text.data() + start, end - start);
      start = end + 1;
      const std::size_t tab = line.find('\t', 2);
      if (line.size() < 5 || (line[0] != '+' && line[0] != '-') || line[1] != '\t' || tab == std::string_view::npos) continue;
      ++lines;
      JournalMap& map = journal[std::string(line.substr(2, tab - 2))];
      std::string key(line.substr(tab + 1));
      if (line[0] == '+') {
        if (map.names.size() < kJournalPerMap && map.known.insert(key).second) map.names.push_back(std::move(key));
      } else if (map.known.erase(key)) {
        for (auto it = map.names.begin(); it != map.names.end(); ++it) {
          if (*it == key) {
            map.names.erase(it);
            break;
          }
        }
      }
    }
    for (auto& [map, entries] : journal) live += entries.names.size();
    Exclusive lock(&g_lock);
    g_journal = std::move(journal);
    g_journalLoaded = true;
    g_journalRewrite = lines > live + 1024;
    g_host->Log("%s: journal: %u maps, %u files", kName, static_cast<unsigned>(g_journal.size()), static_cast<unsigned>(live));
  }

  // Appends the pending lines, or rewrites the file compacted after a load found it mostly superseded.
  void JournalFlush() {
    std::string text;
    bool rewrite;
    {
      Exclusive lock(&g_lock);
      rewrite = g_journalRewrite;
      g_journalRewrite = false;
      if (rewrite) {
        for (auto& [map, entries] : g_journal) {
          for (auto& key : entries.names) text += "+\t" + map + "\t" + key + "\n";
        }
      } else {
        for (auto& line : g_journalPending) text += line + "\n";
      }
      g_journalPending.clear();
    }
    if (text.empty() && !rewrite) return;
    const HANDLE file = CreateFileW(g_journalPath.c_str(), rewrite ? GENERIC_WRITE : FILE_APPEND_DATA, FILE_SHARE_READ,
                                    nullptr, rewrite ? CREATE_ALWAYS : OPEN_ALWAYS, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(file);
  }

  // ---- background readers ----

  // Reads `key` from the archives as PakRegistry::ReadArchive does, without the RagHash check (left to the caller's
  // thread). False with `buffer` null when no archive has it; false with g_stats.skippedMemory raised when it does not
  // fit.
  bool ReadFromArchives(Entry& entry) {
    for (const auto& archive : g_pakRegistry.m_archives) {
      CGPak* pak = archive.second;
      myGPack::PakEntry found;
      myGPack::PakName name(entry.key.c_str());
      if (!pak->Find(name, &found)) continue;
      if (found.originalSize > g_budget - 8) return false;
      const std::uint32_t reserved = Reserve(found.originalSize + 8);
      {
        Exclusive lock(&g_lock);
        if (entry.state == State::Cancelled) return false;
        if (g_bytesHeld + reserved > g_budget && (entry.tier == Tier::Journal || !MakeRoom(reserved))) {
          ++g_stats.skippedMemory;
          entry.overBudget = true;
          return false;
        }
        g_bytesHeld += reserved;
      }
      void* buffer = VirtualAlloc(nullptr, found.originalSize + 8, MEM_COMMIT, PAGE_READWRITE);
      if (buffer && pak->Extract(&found, buffer)) {
        entry.data = buffer;
        entry.size = found.originalSize;
        entry.reserved = reserved;
        return true;
      }
      if (buffer) VirtualFree(buffer, 0, MEM_RELEASE);
      Exclusive lock(&g_lock);
      g_bytesHeld -= reserved;
    }
    return false;
  }

  DWORD WINAPI Reader(void* parameter) {
    if (parameter) {
      JournalLoad();
      JournalFlush();
    }
    for (;;) {
      Entry* entry = nullptr;
      {
        Exclusive lock(&g_lock);
        while (!g_stop) {
          auto& queue = !g_mapQueue.empty() ? g_mapQueue : g_journalQueue;
          if (!queue.empty()) {
            entry = queue.front();
            queue.pop_front();
            if (entry->state == State::Cancelled) {
              delete entry;
              entry = nullptr;
              continue;
            }
            entry->state = State::Reading;
            break;
          }
          if (!SleepConditionVariableSRW(&g_work, &g_lock, 1000, 0)) {
            Expire(GetTickCount());
            if (parameter && !g_journalPending.empty()) break;
          }
        }
        if (g_stop) break;
      }
      if (!entry) {
        JournalFlush();
        continue;
      }

      AcquireSRWLockShared(&g_archiveLock);
      const bool read = ReadFromArchives(*entry);
      ReleaseSRWLockShared(&g_archiveLock);

      bool idle;
      {
        Exclusive lock(&g_lock);
        if (entry->state == State::Cancelled) {
          if (entry->data) {
            VirtualFree(entry->data, 0, MEM_RELEASE);
            g_bytesHeld -= entry->reserved;
          }
          delete entry;
        } else {
          entry->state = State::Ready;
          entry->readyTick = GetTickCount();
          entry->absent = !read;
          if (read) {
            ++g_stats.filesRead;
            g_stats.bytesRead += entry->size;
            EnqueueChildren(*entry);
          } else if (entry->tier == Tier::Journal && !entry->overBudget) {
            JournalForget(entry->map, entry->key);  // a loose file, or gone from the archives
          }
        }
        WakeAllConditionVariable(&g_published);
        Expire(GetTickCount());
        idle = g_mapQueue.empty() && g_journalQueue.empty();
      }
      if (parameter && idle) JournalFlush();
    }
    return 0;
  }

  void Start() {
    for (int index = 0; index < g_threadCount; ++index) {
      // The first reader loads the journal and writes it.
      void* journal = reinterpret_cast<void*>(static_cast<std::uintptr_t>(index == 0 && g_remember));
      const HANDLE thread = CreateThread(nullptr, 0, &Reader, journal, 0, nullptr);
      if (!thread) {
        g_host->Log("%s: could not start a background reader (error %lu)", kName, GetLastError());
        if (index == 0) {
          Exclusive lock(&g_lock);
          g_stop = true;  // nothing would read the queue
        }
        break;
      }
      SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL);
      g_threads.push_back(thread);
    }
  }

  void Stop() {
    {
      Exclusive lock(&g_lock);
      g_stop = true;
      WakeAllConditionVariable(&g_work);
    }
    if (g_threads.empty()) return;
    for (HANDLE thread : g_threads) {
      WaitForSingleObject(thread, INFINITE);
      CloseHandle(thread);
    }
    g_threads.clear();
    {
      Exclusive lock(&g_lock);
      FlushAll();
    }
    if (g_journalLoaded) JournalFlush();
  }

  // OptimizeSwitch off, or its generation moved: forget everything (g_lock held). True when optimizations are on.
  bool CheckSwitch() {
    const bool enabled = OptimizeSwitch_Enabled();
    const std::uint32_t generation = OptimizeSwitch_Generation();
    if (enabled != g_seenEnabled || generation != g_seenGeneration) {
      g_seenEnabled = enabled;
      g_seenGeneration = generation;
      FlushAll();
    }
    return enabled && !g_stop;
  }

  void LogMap() {
    if (g_currentMap.empty()) return;
    const auto& now = g_stats;
    const auto& was = g_mapStart;
    g_host->Log("%s: %s: %llu read from memory (%llu waited), %llu by the game (%llu not ready), %llu files read ahead "
                "(%llu KB), %llu unused, %llu over the memory limit, %u entries (%u KB) left",
                kName, g_currentMap.c_str(), now.hits - was.hits, now.waitedHits - was.waitedHits, now.misses - was.misses,
                now.lateMisses - was.lateMisses, now.filesRead - was.filesRead, (now.bytesRead - was.bytesRead) / 1024,
                now.filesDropped - was.filesDropped, now.skippedMemory - was.skippedMemory,
                static_cast<unsigned>(g_entries.size()), g_bytesHeld / 1024);
  }

  struct RegistryHook : PakRegistry {
    void* ReadArchiveDetour(const char* filename, std::uint32_t* size) {
      std::string key(filename);
      Lower(key);
      void* data = nullptr;
      std::uint32_t bytes = 0;
      do {
        Exclusive lock(&g_lock);
        if (!CheckSwitch()) break;
        JournalRecord(key);
        if (!g_currentMap.empty()) g_served.insert(key);
        bool waited = false, late = false;
        const DWORD start = GetTickCount();
        for (;;) {
          const auto found = g_entries.find(key);
          if (found == g_entries.end()) break;
          Entry* entry = found->second;
          if (entry->state == State::Queued) {
            // Read it here rather than wait behind the queue; the reader skips it.
            entry->state = State::Cancelled;
            g_entries.erase(found);
            break;
          }
          if (entry->state == State::Reading) {
            waited = true;
            const DWORD elapsed = GetTickCount() - start;
            if (elapsed < kWaitMs) {
              SleepConditionVariableSRW(&g_published, &g_lock, kWaitMs - elapsed, 0);
              continue;
            }
            // Read it here; the reader frees its copy.
            entry->state = State::Cancelled;
            g_entries.erase(found);
            late = true;
            break;
          }
          g_entries.erase(found);
          if (entry->absent) {
            delete entry;
            break;
          }
          data = entry->data;
          bytes = entry->size;
          g_bytesHeld -= entry->reserved;
          delete entry;
          break;
        }
        if (data) {
          ++g_stats.hits;
          if (waited) ++g_stats.waitedHits;
        } else {
          ++g_stats.misses;
          if (late) ++g_stats.lateMisses;
        }
      } while (false);
      if (!data) return (this->*g_readArchive)(filename, size);
      *size = bytes;
      g_ggHashMgr->VerifyBuffer(filename, static_cast<const unsigned char*>(data), bytes);
      return data;
    }

    bool AddDetour(const char* filename) {
      Exclusive archives(&g_archiveLock);
      {
        Exclusive lock(&g_lock);
        FlushAll();
      }
      return (this->*g_add)(filename);
    }

    void ApplyAuxiliaryDetour(std::span<const std::uint8_t> data) {
      Exclusive archives(&g_archiveLock);
      {
        Exclusive lock(&g_lock);
        FlushAll();
      }
      (this->*g_applyAuxiliary)(data);
    }
  };

  void ChangeArchives(void (*change)(void*), void* data) {
    Exclusive archives(&g_archiveLock);
    {
      Exclusive lock(&g_lock);
      FlushAll();
    }
    change(data);
  }

  // exit() from the exe (LoginMode's exit flag, a missing font) runs the exe's atexit functions, g_pakRegistry's
  // destructor among them, while a reader may be extracting: the readers stop first.
  decltype(&::exit) g_exit;
  std::uintptr_t g_exeBegin, g_exeEnd;

  [[noreturn]] void __cdecl ExitDetour(int code) {
    const auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    if (caller >= g_exeBegin && caller < g_exeEnd) Stop();
    g_exit(code);
  }

  struct ModeMgrHook : CModeMgr {
    void RunDetour(int mode, const char* name) {
      Start();
      (this->*g_run)(mode, name);
      Stop();
    }

    void SwitchDetour(int mode, const char* name) {
      (this->*g_switch)(mode, name);
      Exclusive lock(&g_lock);
      const bool enabled = CheckSwitch();
      LogMap();
      g_mapStart = g_stats;
      CancelQueue(g_mapQueue);
      CancelQueue(g_journalQueue);
      g_served.clear();
      g_currentMap.clear();
      if (mode != 1 || !name || !enabled) return;
      g_currentMap = name;
      Lower(g_currentMap);
      if (g_mapFiles) EnqueueResource(g_currentMap, "", Tier::Map, g_currentMap);
      if (g_remember && g_journalLoaded) {
        const auto found = g_journal.find(g_currentMap);
        if (found != g_journal.end()) {
          for (const auto& key : found->second.names) Enqueue(key, Tier::Journal, g_currentMap);
        }
      }
    }
  };
}

void ResourcePrefetch_ChangeArchives(void (*change)(void*), void* data) { ChangeArchives(change, data); }

void ResourcePrefetch_Stats(ResourcePrefetchStats* stats) {
  Exclusive lock(&g_lock);
  *stats = g_stats;
  stats->filesHeld = 0;
  for (auto& [key, entry] : g_entries) stats->filesHeld += entry->state == State::Ready && !entry->absent;
  stats->bytesHeld = g_bytesHeld;
  stats->queued = static_cast<std::uint32_t>(g_mapQueue.size() + g_journalQueue.size());
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_host = host;
  g_mapFiles = host->SettingBool(kName, "MapFiles");
  g_remember = host->SettingBool(kName, "Remember");
  if (!g_mapFiles && !g_remember) {
    host->Log("%s: map files and remembered files both off, nothing to do", kName);
    return true;
  }
  g_budget = static_cast<std::uint32_t>(host->SettingInt(kName, "MemoryMB")) * 1024u * 1024u;
  g_threadCount = static_cast<int>(host->SettingInt(kName, "Threads"));
  g_keepMs = static_cast<DWORD>(host->SettingInt(kName, "KeepSeconds")) * 1000u;

  wchar_t path[MAX_PATH];
  const DWORD length = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), path, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    g_remember = false;
    host->Log("%s: plugin path unavailable, remembered files off", kName);
  } else {
    g_journalPath.assign(path, length);
    const std::size_t dot = g_journalPath.rfind(L'.');
    g_journalPath = g_journalPath.substr(0, dot) + L".journal";
  }

  host->Log("%s: map files %s, remembered files %s, %u MB, %d readers, unused files kept %u s", kName,
            g_mapFiles ? "on" : "off", g_remember ? "on" : "off", g_budget / (1024u * 1024u), g_threadCount,
            g_keepMs / 1000u);
  const auto* exe = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(exe + reinterpret_cast<const IMAGE_DOS_HEADER*>(exe)->e_lfanew);
  g_exeBegin = reinterpret_cast<std::uintptr_t>(exe);
  g_exeEnd = g_exeBegin + nt->OptionalHeader.SizeOfImage;
  return ro::HookSystem(host, "ucrtbase.dll", "exit", &ExitDetour, g_exit, kName) &&
         ro::Hook(host, &PakRegistry::ReadArchive, &RegistryHook::ReadArchiveDetour, g_readArchive, kName) &&
         ro::Hook(host, &PakRegistry::Add, &RegistryHook::AddDetour, g_add, kName) &&
         ro::Hook(host, &PakRegistry::ApplyAuxiliary, &RegistryHook::ApplyAuxiliaryDetour, g_applyAuxiliary, kName) &&
         ro::Hook(host, &CModeMgr::Run, &ModeMgrHook::RunDetour, g_run, kName) &&
         ro::Hook(host, &CModeMgr::Switch, &ModeMgrHook::SwitchDetour, g_switch, kName);
}
