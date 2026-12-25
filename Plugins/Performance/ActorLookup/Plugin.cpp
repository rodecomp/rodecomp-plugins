// Hooks CWorld::GetGameActorByAID, the game's lookup of an actor by account id. The original walks CWorld::actors,
// a linked list, from the front: called for every actor each frame (CNpc::UpdateMinimapMarker through
// CSession::IsAllyActor, name balloons, health bars and some 260 other callers), it makes the frame quadratic in the
// number of actors around the player. The detour answers from a hash index of the same list.
//
// The index is only trusted while the list is unchanged: the game adds and removes actors through std::list
// push_back/erase in many places (packet handlers, CWorld::RemoveActor, Clear), so instead of hooking each one the
// index records the list's size, first and last node and its owning world, and is rebuilt from the list whenever any
// of them differ. An actor's account id can also change in place (CGameActor::render.accountId); a found entry is
// checked against the id asked for, and a miss is confirmed by the original walk, so the answer is always the one the
// original would give: the first actor in list order with that id. A spawn burst changes the list before nearly every
// lookup, so the index is an open-addressing table rebuilt in place: a rebuild allocates nothing once the table is
// big enough.
//
// Also hooks CWorld::OnProcess, the per-frame update of every object in the world, and runs the same steps in the
// same order without calling the original. For each object whose OnProcess says it is done, the original searches
// CWorld::actors for it (RemoveActor, inlined) before deleting it: a hundred monsters casting at once end some 20,000
// effect particles within a few frames, each one a walk of the whole actor list. Only that list's members can be
// found there, so the detour first asks a sorted copy of the list's pointers (rebuilt when the list changed) and
// walks the list only for an actor, exactly as the original does. While each object updates, the object four nodes
// ahead (list node and the fields a particle's OnProcess reads first) is prefetched: in a spawn burst the list holds
// tens of thousands of 64 KB particles, and each update otherwise starts on cache misses. The order is unchanged.
//
// Also hooks ServiceOptions::Get, the game's lookup of a /option switch (TT_MIN_EFFECT_ON_OFF, TT_LIGHTMAP_ON_OFF...)
// in std::unordered_map<int, bool> g_serviceOptions.values: asked many times per actor and effect each frame. The
// map's entries are only ever added or assigned (ReadOptionTable, Set, SetOption; nothing erases them) and a node
// of std::unordered_map never moves, so the address of an option's bool, once found, holds its current value for
// the life of the game: the detour remembers that address per id and reads it. An id not in the map is asked of the
// map every time, so an option added later is found then.
//
// CWorld::GetItemByAID is called for every new drop and by each drop effect checking its lifetime. Index large
// piles once, then follow packet appends. CWorld::RemoveGroundItem unlinks both list nodes, and Clear forgets them.
//
// Also hooks CWorld::RemoveItem (vanish packets), which walks the list reading every actor's id to find the one to
// erase: the index answers which actor, and the index and members drop it in place.
//
// Also hooks EffectLists::Update and CView::Render, which ask FindRenderObject for every effect's actor each frame:
// in a spawn burst most of those ids (skill units, actors already gone) are in no actor, and each miss is a walk of
// the whole list. Inside those two calls only, a miss is remembered by id in a small table tagged with an epoch; the
// epoch moves (forgetting every remembered miss) on entering or leaving either call, and whenever the list changed,
// the index was rebuilt or refreshed, an actor was found under an id it was not indexed under (an id set in place),
// or a detour erased an actor. Neither call writes an actor's id (only constructors and packet init messages do),
// so a remembered miss is the original's answer. With Verify, every remembered miss is also asked of the original.
//
// Verify (setting, off by default): every answer of the three lookups is also computed by the original and compared;
// RoPluginHost.log gets a "verify:" line each second with the calls compared and the mismatches, and the first few
// mismatches in full, plus a count of full rebuilds of the index per reason.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Contents/Actors/ActorEnums.h"
#include "Contents/Configuration/ServiceOptions.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/Item.h"
#include "Contents/Jobs/JobId.h"
#include "Contents/World/World.h"
#include "Contents/World/WorldSpatialTree.h"
#include "Contents/Actors/Skill.h"
#include "Contents/Movies/BinkMovies.h"
#include "Contents/Camera/Camera.h"
#include "Contents/Effects/Core/EffectLists.h"
#include "Contents/Effects/Primitives/EffectPrim.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <atomic>
#include <intrin.h>
#include <windows.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace {
  constexpr const char* kName = "ActorLookup";

  const RoHostApi* g_host;
  bool g_verify;
  std::uint32_t g_verified, g_mismatches, g_logged;
  DWORD g_lastReport;

  // Verify mode: counts one compared answer; logs the first mismatches and a summary each second.
  void Check(const char* what, std::uint32_t argument, std::uint32_t original, std::uint32_t ours) {
    ++g_verified;
    if (original != ours) {
      ++g_mismatches;
      if (g_logged < 20) {
        ++g_logged;
        g_host->Log("%s: verify: %s(%u) mismatch: original %u, new %u", kName, what, argument, original, ours);
      }
    }
    const DWORD now = GetTickCount();
    if (now - g_lastReport >= 1000) {
      g_lastReport = now;
      g_host->Log("%s: verify: %u answers compared, %u mismatches", kName, g_verified, g_mismatches);
      g_verified = g_mismatches = 0;
    }
  }

  // ServiceOptions::Get: the address of each found option's value, by id.
  constexpr int kOptionSlots = 1024;
  bool (*g_serviceOptionGet)(int);
  std::atomic<const bool*> g_optionValues[kOptionSlots];

  bool ServiceOptionGetDetour(int id) {
    if (static_cast<unsigned>(id) >= kOptionSlots || !OptimizeSwitch_Enabled()) return g_serviceOptionGet(id);
    const bool* value = g_optionValues[id].load(std::memory_order_acquire);
    if (!value) {
      const auto entry = g_serviceOptions.values.find(id);
      if (entry == g_serviceOptions.values.end()) return false;
      value = &entry->second;
      g_optionValues[id].store(value, std::memory_order_release);
    }
    const bool result = *value;
    if (g_verify) Check("ServiceOptions::Get", id, g_serviceOptionGet(id), result);
    return result;
  }

  // Diagnostics (with Verify): why the index or the sorted members were rebuilt in full, per second.
  enum Reason { kGeneration, kNotAppend, kFull, kMembers, kReasons };
  constexpr const char* kReasonNames[kReasons] = {"optimize switch", "list changed other than by append", "table full",
                                                  "members"};
  std::uint32_t g_rebuilds[kReasons];
  DWORD g_lastRebuildReport;

  void CountRebuild(Reason reason) {
    if (!g_verify) return;
    ++g_rebuilds[reason];
    const DWORD now = GetTickCount();
    if (now - g_lastRebuildReport >= 1000) {
      g_lastRebuildReport = now;
      g_host->Log("%s: verify: full rebuilds this second: %u %s, %u %s, %u %s, %u %s", kName, g_rebuilds[0],
                  kReasonNames[0], g_rebuilds[1], kReasonNames[1], g_rebuilds[2], kReasonNames[2], g_rebuilds[3],
                  kReasonNames[3]);
      for (auto& count : g_rebuilds) count = 0;
    }
  }

  CGameActor* (CWorld::*g_original)(std::uint32_t) const;
  int (CGameActor::*g_effectiveJob)(int);

  // Remembered misses (see the header): one entry per hash slot, valid while its epoch is the current one.
  struct Miss {
    std::uint32_t aid;
    std::uint32_t epoch;  // 0: never valid (g_missEpoch starts at 1)
  };
  constexpr std::uint32_t kMissSlots = 1024;
  Miss g_misses[kMissSlots];
  std::uint32_t g_missEpoch = 1;
  int g_missScope;  // depth of EffectLists::Update / CView::Render

  void ForgetMisses() { ++g_missEpoch; }

  constexpr bool Bit(std::uint32_t flags, int bit) { return (flags >> bit) & 1; }

  struct Slot {
    std::uint32_t aid;
    CGameActor* actor;  // nullptr: empty
  };

  struct Index {
    std::uint32_t generation = 0;
    const CWorld* world = nullptr;
    std::size_t size = 0;
    const void* first = nullptr;
    const void* last = nullptr;
    std::vector<Slot> slots;  // power of two, at least twice the entry count
    std::uint32_t mask = 0;
    std::size_t entries = 0;  // filled slots; each actor has at most one, under its id when it was indexed

    static std::uint32_t Hash(std::uint32_t aid) { return aid * 0x9E3779B1u; }

    CGameActor* Find(std::uint32_t aid) const {
      if (slots.empty()) return nullptr;
      for (std::uint32_t i = Hash(aid) & mask;; i = (i + 1) & mask) {
        const Slot& slot = slots[i];
        if (!slot.actor) return nullptr;
        if (slot.aid == aid) return slot.actor;
      }
    }
  } g_index;

  bool Fresh(const CWorld& world) {
    const auto& actors = world.actors;
    const void* first = actors.empty() ? nullptr : static_cast<const void*>(&actors.front());
    const void* last = actors.empty() ? nullptr : static_cast<const void*>(&actors.back());
    return g_index.world == &world && g_index.size == actors.size() && g_index.first == first && g_index.last == last;
  }

  void Insert(std::uint32_t aid, CGameActor* actor) {
    for (std::uint32_t i = Index::Hash(aid) & g_index.mask;; i = (i + 1) & g_index.mask) {
      Slot& slot = g_index.slots[i];
      if (!slot.actor) {
        slot = {aid, actor};
        ++g_index.entries;
        return;
      }
      if (slot.aid == aid) return;  // keeps the first in list order
    }
  }

  void ErasePointer(const CGameObject* actor);

  // The original's answer for an id the index missed: the first actor in list order with that id. Its slot under an
  // earlier id (a new actor is indexed under INVALID_AID until its init message sets the id) is dropped first.
  void Assign(std::uint32_t aid, CGameActor* actor) {
    ForgetMisses();  // an id set in place: a miss remembered before may no longer be one
    ErasePointer(actor);
    for (std::uint32_t i = Index::Hash(aid) & g_index.mask;; i = (i + 1) & g_index.mask) {
      Slot& slot = g_index.slots[i];
      if (!slot.actor) {
        slot = {aid, actor};
        ++g_index.entries;
        return;
      }
      if (slot.aid == aid) {
        slot.actor = actor;
        return;
      }
    }
  }

  // Linear probing deletion (backward shift): the slots after `hole` that hashed at or before it move back.
  void EraseSlot(std::uint32_t hole) {
    auto& slots = g_index.slots;
    const std::uint32_t mask = g_index.mask;
    for (std::uint32_t j = (hole + 1) & mask; slots[j].actor; j = (j + 1) & mask) {
      const std::uint32_t home = Index::Hash(slots[j].aid) & mask;
      const bool movable = hole <= j ? (home <= hole || home > j) : (home <= hole && home > j);
      if (movable) {
        slots[hole] = slots[j];
        hole = j;
      }
    }
    slots[hole] = Slot{};
    --g_index.entries;
  }

  // Drops the slot that points to `actor`, whatever id it was indexed under: none may point to a deleted actor.
  void ErasePointer(const CGameObject* actor) {
    auto& slots = g_index.slots;
    for (std::uint32_t i = 0; i < slots.size(); ++i) {
      if (slots[i].actor == actor) {
        EraseSlot(i);
        return;
      }
    }
  }

  // The same for an actor whose id is `aid` now: its slot is normally under that id.
  void EraseActor(std::uint32_t aid, const CGameObject* actor) {
    if (g_index.slots.empty()) return;
    for (std::uint32_t i = Index::Hash(aid) & g_index.mask;; i = (i + 1) & g_index.mask) {
      const Slot& slot = g_index.slots[i];
      if (!slot.actor) break;
      if (slot.aid == aid) {
        if (slot.actor == actor) {
          EraseSlot(i);
          return;
        }
        break;
      }
    }
    ErasePointer(actor);
  }

  void Rebuild(const CWorld& world, Reason reason);

  // A spawn appends to the list: when the front is unchanged and the old back is still followed only by new nodes,
  // index just those. Anything else (an erase, an insert elsewhere) rebuilds.
  void Refresh(const CWorld& world) {
    const auto& actors = world.actors;
    if (g_index.world == &world && g_index.size != 0 && actors.size() > g_index.size && !actors.empty() &&
        static_cast<const void*>(&actors.front()) == g_index.first &&
        (g_index.entries + actors.size() - g_index.size) * 2 <= g_index.slots.size()) {
      std::size_t added = actors.size() - g_index.size;
      auto it = actors.end();
      for (std::size_t n = 0; n < added; ++n) --it;
      auto before = it;
      --before;
      if (static_cast<const void*>(&*before) == g_index.last) {
        ForgetMisses();
        for (; it != actors.end(); ++it) Insert((*it)->render.accountId, *it);
        g_index.size = actors.size();
        g_index.last = static_cast<const void*>(&actors.back());
        return;
      }
      Rebuild(world, kNotAppend);
      return;
    }
    const bool full = g_index.world == &world && g_index.size != 0 && actors.size() > g_index.size &&
                      (g_index.entries + actors.size() - g_index.size) * 2 > g_index.slots.size();
    Rebuild(world, full ? kFull : kNotAppend);
  }

  // The table gets four slots per actor, so a crowd that keeps growing refills it rarely.
  void Rebuild(const CWorld& world, Reason reason) {
    CountRebuild(reason);
    ForgetMisses();
    const auto& actors = world.actors;
    g_index.world = &world;
    g_index.size = actors.size();
    g_index.first = actors.empty() ? nullptr : static_cast<const void*>(&actors.front());
    g_index.last = actors.empty() ? nullptr : static_cast<const void*>(&actors.back());
    std::size_t capacity = 64;
    while (capacity < actors.size() * 4) capacity *= 2;
    if (g_index.slots.size() < capacity) g_index.slots.resize(capacity);
    std::fill(g_index.slots.begin(), g_index.slots.end(), Slot{});
    g_index.entries = 0;
    g_index.mask = static_cast<std::uint32_t>(g_index.slots.size() - 1);
    for (CGameActor* actor : actors) Insert(actor->render.accountId, actor);
  }

  // CGameActor::GetEffectiveJob, called many times per actor each frame (SetRenderInfo alone calls it 18 times), asks
  // the virtual GetStateFlags up to 14 times and GetMadogearType once. Same tests in the same order.
  struct ActorHook : CGameActor {
    int GetEffectiveJobDetour(int job) {
      if (!OptimizeSwitch_Enabled()) return (this->*g_effectiveJob)(job);
      const int result = this->EffectiveJob(job);
      if (g_verify) Check("CGameActor::GetEffectiveJob", job, (this->*g_effectiveJob)(job), result);
      return result;
    }

    // CGameActor::GetStateFlags returns stateFlags and no class below CGameActor overrides it, so the field is read
    // directly. GetMadogearType (CPc: madogearType, else none) is asked only for the four jobs it can change, where
    // the original asks it every time: it has no side effect.
    int EffectiveJob(int job) {
      if (job == -1) job = this->job;
      const std::uint32_t flags = this->stateFlags;
      // Ordinary monsters have neither a costume nor a mount. Only mechanics and
      // meisters can change appearance without any state flags (Madogear).
      if (!flags && this->mountedState != 1 && job < JT_MECHANIC) return job;
      if (Bit(flags, 12)) return JT_MARRIED;
      if (!Bit(flags, 15)) {
        if (Bit(flags, 16)) return JT_SANTA;
        if (Bit(flags, 18)) return JT_SUMMER;
        if (Bit(flags, 27)) return JT_HANBOK;
        if (Bit(flags, 28)) return JT_OKTOBERFEST;
        if (this->mountedState == 1) return JT_SUMMER2;
      }
      if (Bit(flags, 5)) {
        switch (job) {
          case JT_KNIGHT: return JT_CHICKEN;
          case JT_CRUSADER: return JT_CHICKEN2;
          case JT_KNIGHT_H: return JT_CHICKEN_H;
          case JT_CRUSADER_H: return JT_CHICKEN2_H;
          case JT_KNIGHT_B: return JT_CHICKEN_B;
          case JT_CRUSADER_B: return JT_CHICKEN2_B;
          case JT_ROYAL_GUARD: return JT_ROYAL_CHICKEN;
          case JT_ROYAL_GUARD_H: return JT_ROYAL_CHICKEN_H;
          case JT_ROYAL_GUARD_B: return JT_ROYAL_CHICKEN_B;
          case JT_IMPERIAL_GUARD: return JT_IMPERIAL_GUARD_CHICKEN;
        }
      }
      if (Bit(flags, 19)) {
        switch (job) {
          case JT_RUNE_KNIGHT: return JT_RUNE_CHICKEN;
          case JT_RUNE_KNIGHT_H: return JT_RUNE_CHICKEN_H;
          case JT_RUNE_KNIGHT_B: return JT_RUNE_CHICKEN_B;
          case JT_DRAGON_KNIGHT: return JT_DRAGON_KNIGHT_CHICKEN;
        }
      } else if (Bit(flags, 23)) {
        switch (job) {
          case JT_RUNE_KNIGHT: return JT_RUNE_CHICKEN2;
          case JT_RUNE_KNIGHT_H: return JT_RUNE_CHICKEN2_H;
        }
      } else if (Bit(flags, 24)) {
        switch (job) {
          case JT_RUNE_KNIGHT: return JT_RUNE_CHICKEN3;
          case JT_RUNE_KNIGHT_H: return JT_RUNE_CHICKEN3_H;
        }
      } else if (Bit(flags, 25)) {
        switch (job) {
          case JT_RUNE_KNIGHT: return JT_RUNE_CHICKEN4;
          case JT_RUNE_KNIGHT_H: return JT_RUNE_CHICKEN4_H;
        }
      } else if (Bit(flags, 26)) {
        switch (job) {
          case JT_RUNE_KNIGHT: return JT_RUNE_CHICKEN5;
          case JT_RUNE_KNIGHT_H: return JT_RUNE_CHICKEN5_H;
        }
      }
      if (Bit(flags, 21)) {
        switch (job) {
          case JT_RANGER: return JT_WOLF_RANGER;
          case JT_RANGER_H: return JT_WOLF_RANGER_H;
          case JT_RANGER_B: return JT_WOLF_RANGER_B;
          case JT_WINDHAWK: return JT_WOLF_WINDHAWK;
        }
      }
      switch (job) {
        case JT_MECHANIC:
        case JT_MECHANIC_H:
        case JT_MECHANIC_B:
        case JT_MEISTER:
          if (this->GetMadogearType() != MADOGEAR_TYPE_NONE) {
            switch (job) {
              case JT_MECHANIC: return JT_MADOGEAR;
              case JT_MECHANIC_H: return JT_MADOGEAR_H;
              case JT_MECHANIC_B: return JT_MADOGEAR_B;
              default: return JT_MEISTER_MADOGEAR;
            }
          }
          break;
      }
      if (Bit(flags, 15)) {
        switch (job) {
          case JT_STAR: return JT_STAR2;
          case JT_STAR_B: return JT_STAR2_B;
          case JT_STAR_EMPEROR: return JT_STAR2_EMPEROR;
          case JT_STAR_EMPEROR_B: return JT_STAR2_EMPEROR_B;
          case JT_SKY_EMPEROR: return JT_SKY_EMPEROR2;
        }
      }
      return job;
    }
  };

  void (CWorld::*g_onProcess)();

  // The pointers in CWorld::actors, sorted, for "is this object an actor": rebuilt when the list changed.
  struct Members {
    std::uint32_t generation = 0;
    const CWorld* world = nullptr;
    std::size_t size = 0;
    const void* first = nullptr;
    const void* last = nullptr;
    std::vector<const CGameObject*> sorted;
  } g_members;

  bool IsListedActor(const CWorld& world, const CGameObject* object, std::uint32_t generation) {
    const auto& actors = world.actors;
    const void* first = actors.empty() ? nullptr : static_cast<const void*>(&actors.front());
    const void* last = actors.empty() ? nullptr : static_cast<const void*>(&actors.back());
    if (g_members.generation == generation && g_members.world == &world && g_members.size != 0 &&
        actors.size() > g_members.size && first == g_members.first) {
      // Appended since (a spawn): merge just the new pointers in, when the old back is followed only by them.
      std::size_t added = actors.size() - g_members.size;
      auto it = actors.end();
      for (std::size_t n = 0; n < added; ++n) --it;
      auto before = it;
      --before;
      if (static_cast<const void*>(&*before) == g_members.last) {
        for (; it != actors.end(); ++it) {
          g_members.sorted.insert(std::upper_bound(g_members.sorted.begin(), g_members.sorted.end(), *it), *it);
        }
        g_members.size = actors.size();
        g_members.last = last;
      }
    }
    if (g_members.generation != generation || g_members.world != &world || g_members.size != actors.size() ||
        g_members.first != first || g_members.last != last) {
      g_members.generation = generation;
      g_members.world = &world;
      g_members.size = actors.size();
      g_members.first = first;
      g_members.last = last;
      CountRebuild(kMembers);
      g_members.sorted.assign(actors.begin(), actors.end());
      std::sort(g_members.sorted.begin(), g_members.sorted.end());
    }
    const bool listed = std::binary_search(g_members.sorted.begin(), g_members.sorted.end(), object);
    if (g_verify) {
      Check("IsListedActor", 0, std::find(actors.begin(), actors.end(), object) != actors.end(), listed);
    }
    return listed;
  }

  // A detour erased `actor` from the list: drop it from the index and the sorted members in place, when they matched
  // the list before the erase; otherwise the next use rebuilds them from the list as before.
  // `membersFresh`/`indexFresh`: each matched the list before the erase. `aid`: the actor's id (not read after delete).
  void ForgetActor(const CWorld& world, std::uint32_t aid, const CGameObject* actor, bool membersFresh, bool indexFresh) {
    ForgetMisses();
    const auto& actors = world.actors;
    const void* first = actors.empty() ? nullptr : static_cast<const void*>(&actors.front());
    const void* last = actors.empty() ? nullptr : static_cast<const void*>(&actors.back());
    if (membersFresh) {
      const auto position = std::lower_bound(g_members.sorted.begin(), g_members.sorted.end(), actor);
      if (position != g_members.sorted.end() && *position == actor) g_members.sorted.erase(position);
      g_members.size = actors.size();
      g_members.first = first;
      g_members.last = last;
    }
    if (indexFresh) {
      EraseActor(aid, actor);
      g_index.size = actors.size();
      g_index.first = first;
      g_index.last = last;
    }
  }

  // A spawn burst puts some 35,000 particles in CWorld::objects. Each CEffectPrim is 64 KB, so every update starts
  // with cache and TLB misses on its list node and on the few state fields OnProcess reads first. The update order
  // must stay the list's order (a particle reads its effect's position, updated by the effect's own OnProcess), so
  // the batch is a lookahead: while one object updates, the ones a few nodes ahead are already being fetched.
  constexpr int kObjectLookahead = 4;
  constexpr std::size_t kPrimState = offsetof(CEffectPrim, state);
  constexpr std::size_t kHotOffsets[] = {
      0,                                                         // vptr, placement
      kPrimState + offsetof(EffectPrimitiveState, master),
      kPrimState + offsetof(EffectPrimitiveState, argb),         // argb .. fadeOutCnt: count, pattern, stateCnt, duration
      kPrimState + offsetof(EffectPrimitiveState, maxAlpha),
      kPrimState + offsetof(EffectPrimitiveState, alpha),        // alpha, alphaSpeed, longSpeed ...
      kPrimState + offsetof(EffectPrimitiveState, slots),        // slots[0].life
  };

  // Prefetches never fault, so the offsets past a smaller object's end are harmless.
  __forceinline void PrefetchObject(const CGameObject* object) {
    const auto* base = reinterpret_cast<const char*>(object);
    for (const std::size_t offset : kHotOffsets) _mm_prefetch(base + offset, _MM_HINT_T0);
  }

  struct WorldProcessHook : CWorld {
    // CWorld::OnProcess, step for step; RemoveActor's walk is skipped for an object that is not in the list.
    void OnProcessDetour() {
      if (!OptimizeSwitch_Enabled()) return (this->*g_onProcess)();
      if (this->movies != nullptr) {
        this->movies->Update();
      }

      const int ready = this->pending;
      if (ready != 0) {
        const int end = this->published + ready;
        WorldSpatialTree& root = this->spatial;
        while (this->published < end) {
          root.InsertModel(this->models[this->published], 0);
          _InterlockedDecrement(&this->pending);
          ++this->published;
        }
      }

      const auto generation = OptimizeSwitch_Generation();
      auto objectEntry = this->objects.begin();
      while (objectEntry != this->objects.end()) {
        // Walked from the current node before its OnProcess runs, so every node read is still in the list (an
        // OnProcess may erase or delete other objects). Those nodes were prefetched on earlier steps.
        auto ahead = objectEntry;
        int steps = 0;
        while (steps < kObjectLookahead && ++ahead != this->objects.end()) ++steps;
        if (steps == kObjectLookahead) {
          PrefetchObject(*ahead);
          if (std::next(ahead) != this->objects.end()) _mm_prefetch(reinterpret_cast<const char*>(&*std::next(ahead)), _MM_HINT_T0);
        }
        if (!(*objectEntry)->OnProcess()) {
          CGameObject* object = *objectEntry;
          if (IsListedActor(*this, object, generation)) {
            auto it = std::find(this->actors.begin(), this->actors.end(), object);
            if (it != this->actors.end()) {
              this->RemovePcPos((*it)->render.accountId, true);
              this->RemovePcPosForMove((*it)->render.accountId, true);
              // RemovePcPos* don't touch the list; the members were fresh in IsListedActor just above.
              const bool indexFresh = g_index.generation == generation && Fresh(*this);
              const std::uint32_t aid = (*it)->render.accountId;
              this->actors.erase(it);
              ForgetActor(*this, aid, object, true, indexFresh);
            }
          }
          delete object;
          objectEntry = this->objects.erase(objectEntry);
        } else {
          ++objectEntry;
        }
      }

      for (auto idEntry = this->pendingActorIds.begin(); idEntry != this->pendingActorIds.end(); ++idEntry) {
        std::uint32_t aid = *idEntry;
        auto skillEntry = std::find_if(this->skills.begin(), this->skills.end(), [aid](CSkill* entry) {
          return entry->skillAid == aid;
        });
        if (skillEntry == this->skills.end()) {
          continue;
        }
        CSkill* skill = *skillEntry;
        if (skill == nullptr) {
          continue;
        }
        skill->SendMsg(nullptr, AM_DISAPPEAR, 0, 0, 0, 0, 0, 0);
        if (skill->HasPendingDamage() == true) {
          if (std::find(this->pendingActorIds.begin(), this->pendingActorIds.end(), aid) == this->pendingActorIds.end()) {
            this->pendingActorIds.push_back(aid);
          }
        } else {
          for (auto entry = this->objects.begin(); entry != this->objects.end(); ++entry) {
            if (*entry == skill) {
              delete skill;
              this->objects.erase(entry);
              break;
            }
          }
          this->skills.erase(skillEntry);
        }
      }
    }
  };

  bool MembersFresh(const CWorld& world, std::uint32_t generation) {
    const auto& actors = world.actors;
    const void* first = actors.empty() ? nullptr : static_cast<const void*>(&actors.front());
    const void* last = actors.empty() ? nullptr : static_cast<const void*>(&actors.back());
    return g_members.generation == generation && g_members.world == &world && g_members.size == actors.size() &&
           g_members.first == first && g_members.last == last;
  }

  // CWorld::GetGameActorByAID's answer from the index (optimizations on).
  CGameActor* Lookup(const CWorld& world, std::uint32_t aid) {
    const auto generation = OptimizeSwitch_Generation();
    if (g_index.generation != generation) {
      g_index.generation = generation;
      Rebuild(world, kGeneration);  // Changes while off may leave the list size and endpoints unchanged.
    } else if (!Fresh(world)) {
      Refresh(world);
    }
    // INVALID_AID is shared by every actor not yet initialised: the index can't tell which comes first in the list.
    if (aid == INVALID_AID) return (world.*g_original)(aid);
    if (CGameActor* found = g_index.Find(aid); found && found->render.accountId == aid) {
      if (g_verify) {
        Check("CWorld::GetGameActorByAID", aid, reinterpret_cast<std::uintptr_t>((world.*g_original)(aid)),
              reinterpret_cast<std::uintptr_t>(found));
      }
      return found;
    }
    Miss& miss = g_misses[Index::Hash(aid) >> 22];
    if (g_missScope > 0 && miss.epoch == g_missEpoch && miss.aid == aid) {
      if (g_verify) {
        static std::uint32_t checked, differing;
        static DWORD lastReport;
        ++checked;
        if ((world.*g_original)(aid)) ++differing;
        if (GetTickCount() - lastReport >= 1000) {
          lastReport = GetTickCount();
          g_host->Log("%s: verify: %u remembered misses compared, %u mismatches", kName, checked, differing);
          checked = differing = 0;
        }
      }
      return nullptr;
    }
    // Not indexed under this id (absent, or an id set in place after the actor was indexed, as a new actor's is by
    // its init message): the original's answer, recorded under that id in place of the actor's old slot.
    CGameActor* actor = (world.*g_original)(aid);
    if (!actor && g_missScope > 0) miss = {aid, g_missEpoch};
    if (actor) {
      if ((g_index.entries + 1) * 2 > g_index.slots.size()) {
        Rebuild(world, kFull);
      } else {
        Assign(aid, actor);
      }
    }
    return actor;
  }

  bool (CWorld::*g_removeItem)(std::uint32_t);
  decltype(&CWorld::GetItemByAID) g_getDrop;
  decltype(&CWorld::RemoveGroundItem) g_removeDrop;
  decltype(&CWorld::Clear) g_clear;

  // All drop packets append to objects and items in the same order, then initialize itemAid before
  // launching the effect. Other object erasures cannot invalidate these two std::list iterators.
  struct DropNodes {
    decltype(CWorld::items)::const_iterator item;
    decltype(CWorld::objects)::const_iterator object;
  };
  struct DropIndex {
    const CWorld* owner = nullptr;
    unsigned generation = 0;
    std::unordered_map<std::uint32_t, DropNodes> nodes;

    void Reset() {
      owner = nullptr;
      nodes.clear();
    }

    bool Sync(const CWorld& world) {
      const auto count = world.items.size();
      if (count < 32 || !OptimizeSwitch_Enabled()) return false;
      const auto current = OptimizeSwitch_Generation();
      if (owner != &world || generation != current || count < nodes.size()) {
        Reset();
        owner = &world;
        generation = current;
      }
      if (count == nodes.size()) return true;
      auto item = world.items.end();
      auto object = world.objects.end();
      while (nodes.size() < count) {
        --item;
        do {
          if (object == world.objects.begin()) {
            Reset();
            return false;
          }
        } while (*--object != *item);
        if (!nodes.emplace((*item)->itemAid, DropNodes{item, object}).second) {
          // Never substitute a later duplicate for the original first-in-list answer.
          Reset();
          return false;
        }
      }
      return true;
    }
  } g_drops;

  void (EffectLists::*g_effectListsUpdate)();
  void (CView::*g_viewRender)();

  struct MissScope {
    const bool on = OptimizeSwitch_Enabled();
    MissScope() {
      if (on) {
        ForgetMisses();
        ++g_missScope;
      }
    }
    ~MissScope() {
      if (on) {
        --g_missScope;
        ForgetMisses();
      }
    }
  };

  struct EffectListsHook : EffectLists {
    void UpdateDetour() {
      MissScope scope;
      (this->*g_effectListsUpdate)();
    }
  };

  struct ViewHook : CView {
    void RenderDetour() {
      MissScope scope;
      (this->*g_viewRender)();
    }
  };

  struct WorldHook : CWorld {
    CItem* GetItemByAIDDetour(std::uint32_t aid) const {
      if (!g_drops.Sync(*this)) return (this->*g_getDrop)(aid);
      const auto it = g_drops.nodes.find(aid);
      CItem* item = it == g_drops.nodes.end() ? nullptr : *it->second.item;
      if (g_verify) Check("GetItemByAID", aid, reinterpret_cast<std::uintptr_t>((this->*g_getDrop)(aid)),
                          reinterpret_cast<std::uintptr_t>(item));
      return item;
    }

    bool RemoveGroundItemDetour(std::uint32_t aid) {
      if (!g_drops.Sync(*this)) {
        if (g_drops.owner == this) g_drops.Reset();
        return (this->*g_removeDrop)(aid);
      }
      const auto it = g_drops.nodes.find(aid);
      if (it == g_drops.nodes.end()) return false;
      const auto drop = it->second;
      delete *drop.object;
      objects.erase(drop.object);
      items.erase(drop.item);
      g_drops.nodes.erase(aid);
      return true;
    }

    void ClearDetour() {
      g_drops.Reset();
      (this->*g_clear)();
    }

    CGameActor* GetGameActorByAIDDetour(std::uint32_t aid) const {
      if (!OptimizeSwitch_Enabled()) return (this->*g_original)(aid);
      return Lookup(*this, aid);
    }

    // CWorld::RemoveItem (vanish packets: ZC_NOTIFY_VANISH and others) finds the first actor with the id by walking
    // the list and reading each actor's id, then erases it. The index gives that actor; the list is then searched for
    // its pointer only (no actor is read), and the index and members are updated in place instead of rebuilt.
    bool RemoveItemDetour(std::uint32_t aid) {
      if (!OptimizeSwitch_Enabled()) return (this->*g_removeItem)(aid);
      CGameActor* actor = Lookup(*this, aid);
      if (!actor) return false;
      auto actorEntry = std::find(this->actors.begin(), this->actors.end(), actor);
      const auto generation = OptimizeSwitch_Generation();
      const bool membersFresh = MembersFresh(*this, generation);

      this->RemovePcPos(aid, true);
      this->RemovePcPosForMove((*actorEntry)->render.accountId, true);
      for (auto objectEntry = this->objects.begin(); objectEntry != this->objects.end(); ++objectEntry) {
        if (*objectEntry == actor) {
          delete actor;
          this->objects.erase(objectEntry);
          break;
        }
      }
      // The index was fresh in Lookup; RemovePcPos* and the delete don't touch the list.
      const bool indexFresh = Fresh(*this);
      this->actors.erase(actorEntry);
      ForgetActor(*this, aid, actor, membersFresh, indexFresh);
      return true;
    }
  };
}

// Only the hooks, which the host removes: the indexes, remembered misses and option addresses are this DLL's own and
// the detours change no game state the originals would not.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  if (host->version >= 6) g_verify = host->SettingBool(kName, "Verify");
  if (g_verify) host->Log("%s: verifying every answer against the original", kName);
  return ro::Hook(host, &ServiceOptions::Get, &ServiceOptionGetDetour, g_serviceOptionGet, kName) &&
         ro::Hook(host, &CWorld::GetGameActorByAID, &WorldHook::GetGameActorByAIDDetour, g_original, kName) &&
         ro::Hook(host, &CWorld::GetItemByAID, &WorldHook::GetItemByAIDDetour, g_getDrop, kName) &&
         ro::Hook(host, &CWorld::RemoveGroundItem, &WorldHook::RemoveGroundItemDetour, g_removeDrop, kName) &&
         ro::Hook(host, &CWorld::Clear, &WorldHook::ClearDetour, g_clear, kName) &&
         ro::Hook(host, &CWorld::RemoveItem, &WorldHook::RemoveItemDetour, g_removeItem, kName) &&
         ro::Hook(host, &CWorld::OnProcess, &WorldProcessHook::OnProcessDetour, g_onProcess, kName) &&
         ro::Hook(host, &CGameActor::GetEffectiveJob, &ActorHook::GetEffectiveJobDetour, g_effectiveJob, kName) &&
         ro::Hook(host, &EffectLists::Update, &EffectListsHook::UpdateDetour, g_effectListsUpdate, kName) &&
         ro::HookVirtual<&CView::Render>(host, &ViewHook::RenderDetour, g_viewRender, kName);
}
