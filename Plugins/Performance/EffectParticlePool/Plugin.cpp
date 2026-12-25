// Makes launching skill-effect particles (CEffectPrim) cheap, without changing what any particle holds.
//
// Every particle is created with `new CEffectPrim` (0xFA18 bytes) by CRagEffect::LaunchEffectPrim. Its constructor
// builds a 512-triangle array: 1536 RenderTriangleVertex constructors through the compiler's `vector constructor
// iterator` (??_H), writing about 62 KB, although a particle draws a few triangles at most. A crowd makes that the
// whole frame: 100 monsters summoning at once launch some 20,000 particles (EF_SUMMONSLAVE: 20 each), and the
// constructors alone took over 400 ms; the heap then hands the memory back to the system and faults it in again.
//
// - LaunchEffectPrim scopes a sparse allocation to PP_2DFLASH. Its render branch only uses triangles[0];
//   keep the original object offsets, but commit only the prefix through that triangle and the spriteLift tail.
//   The array iterator skips the unused triangle constructors. Other primitives keep the general pool below.
// - Memory: ucrtbase's malloc/free/realloc/_msize are hooked (HookSystem). malloc serves a request of exactly
//   sizeof(CEffectPrim) from the exe from this plugin's 4 MB chunks of 64 KB-aligned blocks; anything else passes
//   through. free/realloc/_msize recognise a pooled block by a table of 64 KB address units.
// - Vertices: a block handed out holds, in its triangle vertices, what RenderTriangleVertex's constructor writes
//   (zero, specular 0xFF000000). A chunk is filled once when created. A freed block waits on its chunk's dirty list;
//   a background thread (Sweeper) then asks, per chunk, the pages written since its last query (MEM_WRITE_WATCH,
//   reset on read) into a per-block bitmap, and fills each freed block's written pages again. The
//   ??_H detour then skips constructing RenderTriangleVertex arrays at a pooled block's triangles, since they already
//   hold exactly those values.
// - Effects: CRagEffect's constructor builds scene.vertices (512 faces, 1536 RagEffectFaceVertex constructors through
//   ??_H, the only call with that constructor in the exe), then memsets those same 0xD800 bytes to zero. The ??_H
//   detour skips those constructors: the memset leaves the same bytes. Every other ??_H call runs the original.
//   EFFECTPOOL_VERIFY=1 (environment) hooks CRagEffect's constructor and checks every new effect's scene.vertices
//   against what the original leaves (all zero), and checks every pooled particle triangle whose constructors are
//   skipped against what they write; both logged once a second.
// - The sweeper is woken once per low-stock episode and once per batch of freed blocks, not per particle: a burst
//   otherwise spent a kernel call (SetEvent) on each of its 20,000 launches and frees.
// - Address space: a burst of 20,000 particles needs about 1.25 GB, as much as the heap would for the same particles
//   at that moment (64 KB per block against 62.5 KB per heap allocation). While particles are freed, an idle chunk is
//   released once kStock ready blocks remain without it; a second without any request (1 s) releases every idle chunk
//   beyond kKeptChunks (16 MB), spares included, so the pool shrinks with the burst, as the heap would.
// - Chunks are only ever prepared (VirtualAlloc, fill, ResetWriteWatch) by the sweeper, kStock blocks ahead of
//   demand. When the game outruns it, malloc hands that particle to the heap, as without the pool.
// - Effects: every skill effect is a `new CRagEffect` (0x11CA8 bytes, 71 KB) and is freed when it ends, so a crowd
//   casting takes and returns hundreds of 71 KB heap blocks a second. malloc serves a request of exactly
//   sizeof(CRagEffect) from the exe from persistent 2 MB slabs (kEffectsPerSlab effects each, at most kEffectSlabs
//   slabs, never released): a freed effect's block goes on a free list and the next effect takes it. Their 64 KB units
//   are marked kEffectOwner in the same unit table, so free/realloc/_msize recognise them. The constructor initialises
//   everything it reads, as it does on heap memory, so the block's old contents do not matter.
// Restart-only: particles and effects the game still holds live in its pool, which only its free/realloc/_msize hooks
// recognise.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Contents/Effects/Core/RagEffect.h"
#include "Contents/Effects/Core/EffectPrimId.h"
#include "Contents/Effects/Core/RagEffectState.h"
#include "Contents/Effects/Primitives/EffectPrim.h"
#include "Render/Primitives/RenderPrimitive.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <windows.h>

namespace {
  constexpr const char* kName = "EffectParticlePool";

  constexpr std::size_t kSize = sizeof(CEffectPrim);
  constexpr std::size_t kBlock = 0x10000;  // one 64 KB unit per particle: page-aligned, so write watch is per block
  static_assert(kSize <= kBlock);
  constexpr std::size_t kChunkBytes = 4u << 20;
  constexpr std::uint32_t kPerChunk = static_cast<std::uint32_t>(kChunkBytes / kBlock);
  constexpr std::uint32_t kMaxChunks = 320;   // 1.25 GB of particles at most; beyond that the heap serves them
  constexpr std::uint32_t kKeptChunks = 4;    // idle chunks kept for the next burst (16 MB); more are released at once
  constexpr std::uint32_t kUnitShift = 16;
  constexpr std::size_t kPage = 0x1000;

  constexpr std::size_t kEffectSize = sizeof(CRagEffect);
  constexpr std::size_t kEffectStride = (kEffectSize + kPage - 1) & ~(kPage - 1);
  constexpr std::size_t kEffectSlabBytes = 2u << 20;
  constexpr std::uint32_t kEffectsPerSlab = static_cast<std::uint32_t>(kEffectSlabBytes / kEffectStride);
  constexpr std::uint32_t kEffectSlabs = 8;  // 16 MB: the effects of a large crowd at once; beyond that, the heap
  constexpr std::uint16_t kEffectOwner = 0xFFFF;  // unit table mark of an effect slab (chunks use 1..kMaxChunks)
  static_assert(kEffectSize != sizeof(CEffectPrim) && kEffectsPerSlab >= 16);

  constexpr std::size_t kTriangles = offsetof(CEffectPrim, state) + offsetof(EffectPrimitiveState, triangles);
  constexpr std::size_t kTriangleCount = 512;
  constexpr std::size_t kTriangleStride = sizeof(RenderTriangle);
  constexpr std::size_t kVertexBytes = sizeof(RenderVertex) * 3;
  static_assert(sizeof(RenderVertex) == 0x20 && kTriangleStride == 0x6C);
  static_assert(kTriangles + kTriangleCount * kTriangleStride <= kSize);

  decltype(&malloc) g_malloc;
  decltype(&free) g_free;
  decltype(&realloc) g_realloc;
  decltype(&_msize) g_msize;
  void(__stdcall* g_vectorConstruct)(void*, unsigned, unsigned, void*);
  void* g_vertexConstructor;  // the exe's RenderTriangleVertex::RenderTriangleVertex

  std::uintptr_t g_exeStart, g_exeEnd;
  const RoHostApi* g_host;

  // What RenderTriangleVertex's constructor writes, three times.
  struct VertexTemplate {
    std::uint32_t words[kVertexBytes / 4];
    VertexTemplate() : words{} {
      for (std::size_t v = 0; v < 3; ++v) words[v * 8 + 5] = 0xFF000000u;  // RenderVertex::specular
    }
  } const g_template;

  struct Chunk {
    std::uint8_t* base;
    void* free;             // restored blocks, ready to hand out
    void* dirty;            // freed since the last Sweep, not yet restored
    std::uint32_t freeCount;  // restored blocks
    std::uint32_t dirtyCount;
    std::uint16_t writtenPages[kChunkBytes / kBlock];  // per block, the pages written since that block was restored
  };
  static_assert(kBlock / 0x1000 == 16, "one bit per page of a block");

  SRWLOCK g_lock = SRWLOCK_INIT;
  Chunk g_chunks[kMaxChunks];
  std::uint16_t g_owner[1u << (32 - kUnitShift)];  // chunk index + 1 per 64 KB unit, 0 = not pooled
  std::uint16_t g_available[kMaxChunks];
  std::uint32_t g_availableCount, g_totalFree, g_chunkCount, g_peakChunks;
  std::uint16_t g_dirtyChunks[kMaxChunks];  // chunks with dirty blocks
  std::uint32_t g_dirtyChunkCount;
  bool g_shrinkLogged = true;  // logs once when the pool is back to its kept chunks after a burst

  std::uint32_t OwnerOf(const void* p) { return g_owner[reinterpret_cast<std::uintptr_t>(p) >> kUnitShift]; }

  constexpr std::uint16_t kFlashOwner = 0xFFFE;
  constexpr std::size_t kPrefix = (kTriangles + kTriangleStride + kPage - 1) & ~(kPage - 1);
  constexpr std::size_t kTail = (kTriangles + kTriangleCount * kTriangleStride) & ~(kPage - 1);
  static_assert(kPrefix < kTail && kTail + kPage == kBlock && kMaxChunks < kFlashOwner);
  thread_local bool g_flashLaunch;
  CEffectPrim* (CRagEffect::*g_launch)(int, vector3d);
  struct LaunchHook : CRagEffect {
    CEffectPrim* LaunchDetour(int type, vector3d delta) {
      const bool previous = g_flashLaunch;
      g_flashLaunch = type == PP_2DFLASH;
      auto* result = (this->*g_launch)(type, delta);
      g_flashLaunch = previous;
      return result;
    }
  };

  // The tail of one block and the prefix of the next form a single committed range.
  // A launch touches all four pages. Fault them in ahead of the game thread during
  // bursts, and keep an emptied slab as a spare (or release it on a worker) so the
  // game thread never waits on VirtualAlloc or VirtualFree mid-burst.
  struct FlashSlab {
    std::uint8_t* base;
    void* free;
    unsigned available;
    FlashSlab* next;
    FlashSlab* prev;
  };
  SRWLOCK g_flashLock = SRWLOCK_INIT;
  FlashSlab g_flash[kMaxChunks];
  FlashSlab* g_flashUnits[1u << (32 - kUnitShift)];
  unsigned g_flashCount, g_flashPeak;

  FlashSlab* g_ready;
  constexpr unsigned kSpareLimit = 4;  // 4 MB committed, 16 MB reserved
  std::uint8_t* g_spares[kSpareLimit];
  unsigned g_spareCount;
  bool g_filling;

  std::uint8_t* PrepareFlash() {
    auto* base = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, kChunkBytes, MEM_RESERVE, PAGE_READWRITE));
    if (!base) return nullptr;
    for (unsigned i = 0; i <= kPerChunk; ++i) {
      auto* boundary = base + i * kBlock;
      const auto tail = i ? kPage : 0;
      if (!VirtualAlloc(boundary - tail, tail + (i < kPerChunk ? kPrefix : 0), MEM_COMMIT, PAGE_READWRITE)) {
        VirtualFree(base, 0, MEM_RELEASE);
        return nullptr;
      }
    }
    for (unsigned i = 0; i < kPerChunk; ++i) {
      auto* block = base + i * kBlock;
      *reinterpret_cast<void**>(block) = i + 1 < kPerChunk ? block + kBlock : nullptr;
    }
    return base;
  }

  // Only private, unpublished reservations are touched here. Owner entries and
  // the list of partially occupied slabs belong to the allocating thread.
  DWORD WINAPI FillFlash(void*) {
    for (;;) {
      auto* base = PrepareFlash();
      if (base) {
        for (unsigned i = 0; i < kPerChunk; ++i) {
          volatile auto* block = base + i * kBlock;
          for (unsigned p = kPage; p < kPrefix; p += kPage) block[p] = 0;
          block[kTail] = 0;
        }
      }
      AcquireSRWLockExclusive(&g_flashLock);
      // GiveFlash may have refilled the spares from emptied slabs meanwhile.
      std::uint8_t* surplus = nullptr;
      if (base && g_spareCount < kSpareLimit) g_spares[g_spareCount++] = base;
      else std::swap(surplus, base);
      g_filling = base && g_spareCount < kSpareLimit && g_flashCount + g_spareCount < kMaxChunks;
      const bool done = !g_filling;
      ReleaseSRWLockExclusive(&g_flashLock);
      if (surplus) VirtualFree(surplus, 0, MEM_RELEASE);
      if (done) return 0;
    }
  }

  DWORD WINAPI ReleaseFlash(void* base) {
    VirtualFree(base, 0, MEM_RELEASE);
    return 0;
  }

  void LinkFlash(FlashSlab& slab) {
    slab.next = g_ready;
    slab.prev = nullptr;
    if (g_ready) g_ready->prev = &slab;
    g_ready = &slab;
  }

  void UnlinkFlash(FlashSlab& slab) {
    if (slab.prev) slab.prev->next = slab.next;
    else g_ready = slab.next;
    if (slab.next) slab.next->prev = slab.prev;
  }

  void PublishFlash(FlashSlab& slab, std::uint8_t* base) {
    slab = {base, base, kPerChunk};
    LinkFlash(slab);
    for (unsigned i = 0; i < kPerChunk; ++i) {
      auto* block = base + i * kBlock;
      const auto unit = reinterpret_cast<std::uintptr_t>(block) >> kUnitShift;
      g_flashUnits[unit] = &slab;
      g_owner[unit] = kFlashOwner;
    }
    ++g_flashCount;
    if (g_flashCount > g_flashPeak) {
      g_flashPeak = g_flashCount;
      if (g_flashPeak % 32 == 0)
        g_host->Log("%s: flash capacity %u, %u MB committed", kName, g_flashCount * kPerChunk,
                    unsigned((g_flashCount * kPerChunk * (kPrefix + kPage)) >> 20));
    }
  }

  void* TakeFlash() {
    AcquireSRWLockExclusive(&g_flashLock);
    if (!g_ready && g_flashCount < kMaxChunks) {
      auto* base = g_spareCount ? g_spares[--g_spareCount] : PrepareFlash();
      if (base) {
        for (auto& slab : g_flash) {
          if (!slab.base) { PublishFlash(slab, base); break; }
        }
        // A single slab covers ordinary effects. Only prefetch for a crowd.
        if (g_flashCount > 1 && g_spareCount <= kSpareLimit / 2 && !g_filling &&
            g_flashCount + g_spareCount < kMaxChunks)
          g_filling = QueueUserWorkItem(FillFlash, nullptr, WT_EXECUTEDEFAULT) != FALSE;
      }
    }
    void* block = nullptr;
    if (g_ready) {
      block = g_ready->free;
      g_ready->free = *static_cast<void**>(block);
      if (--g_ready->available == 0) UnlinkFlash(*g_ready);
    }
    ReleaseSRWLockExclusive(&g_flashLock);
    return block;
  }

  void GiveFlash(void* block) {
    AcquireSRWLockExclusive(&g_flashLock);
    auto& slab = *g_flashUnits[reinterpret_cast<std::uintptr_t>(block) >> kUnitShift];
    *static_cast<void**>(block) = slab.free;
    slab.free = block;
    if (slab.available++ == 0) LinkFlash(slab);
    if (slab.available == kPerChunk && g_flashCount > 1) {
      UnlinkFlash(slab);
      const auto first = reinterpret_cast<std::uintptr_t>(slab.base) >> kUnitShift;
      for (unsigned i = 0; i < kPerChunk; ++i) {
        g_owner[first + i] = 0;
        g_flashUnits[first + i] = nullptr;
      }
      if (g_spareCount < kSpareLimit) {
        for (unsigned i = 0; i < kPerChunk; ++i) {
          auto* each = slab.base + i * kBlock;
          *reinterpret_cast<void**>(each) = i + 1 < kPerChunk ? each + kBlock : nullptr;
        }
        g_spares[g_spareCount++] = slab.base;
      } else if (!QueueUserWorkItem(ReleaseFlash, slab.base, WT_EXECUTEDEFAULT)) {
        VirtualFree(slab.base, 0, MEM_RELEASE);
      }
      slab = {};
      --g_flashCount;
    }
    ReleaseSRWLockExclusive(&g_flashLock);
  }

  // Effect slabs: a free list of effect blocks, under its own lock (the game's thread takes and frees effects).
  SRWLOCK g_effectLock = SRWLOCK_INIT;
  void* g_effectFree;
  std::uint32_t g_effectSlabs;

  void* TakeEffect() {
    AcquireSRWLockExclusive(&g_effectLock);
    if (!g_effectFree && g_effectSlabs < kEffectSlabs) {
      auto* base = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, kEffectSlabBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
      if (base) {
        for (std::uint32_t i = kEffectsPerSlab; i-- > 0;) {
          std::uint8_t* block = base + i * kEffectStride;
          *reinterpret_cast<void**>(block) = g_effectFree;
          g_effectFree = block;
        }
        const auto first = reinterpret_cast<std::uintptr_t>(base) >> kUnitShift;
        for (std::uintptr_t unit = 0; unit < (kEffectSlabBytes >> kUnitShift); ++unit) g_owner[first + unit] = kEffectOwner;
        if (++g_effectSlabs == kEffectSlabs) {
          g_host->Log("%s: %u effects in use at once, effect memory at its %u MB limit", kName,
                      kEffectSlabs * kEffectsPerSlab, static_cast<unsigned>(kEffectSlabs * (kEffectSlabBytes >> 20)));
        }
      }
    }
    void* block = g_effectFree;
    if (block) g_effectFree = *static_cast<void**>(block);
    ReleaseSRWLockExclusive(&g_effectLock);
    return block;
  }

  void GiveEffect(void* p) {
    // `p` is the block's start: only TakeEffect's blocks are handed out (an interior pointer is never freed).
    AcquireSRWLockExclusive(&g_effectLock);
    *static_cast<void**>(p) = g_effectFree;
    g_effectFree = p;
    ReleaseSRWLockExclusive(&g_effectLock);
  }

  // Restores the vertices of every triangle overlapping [from, to) within `block`.
  void FillVertices(std::uint8_t* block, std::size_t from, std::size_t to) {
    if (to <= kTriangles) return;
    std::size_t first = from <= kTriangles ? 0 : (from - kTriangles) / kTriangleStride;
    std::size_t last = (to - kTriangles + kTriangleStride - 1) / kTriangleStride;
    if (last > kTriangleCount) last = kTriangleCount;
    for (std::size_t t = first; t < last; ++t) {
      std::memcpy(block + kTriangles + t * kTriangleStride, g_template.words, kVertexBytes);
    }
  }

  // A new chunk's memory with every block's vertices filled: done without the lock (by the sweeper ahead of need).
  std::uint8_t* PrepareChunk() {
    auto* base = static_cast<std::uint8_t*>(
        VirtualAlloc(nullptr, kChunkBytes, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE));
    if (!base) return nullptr;
    for (std::uint32_t i = 0; i < kPerChunk; ++i) FillVertices(base + i * kBlock, 0, kBlock);
    ResetWriteWatch(base, kChunkBytes);
    return base;
  }

  // Makes a prepared chunk's blocks available (under the lock).
  bool PublishChunk(std::uint8_t* base) {
    std::uint32_t index = 0;
    while (index < kMaxChunks && g_chunks[index].base) ++index;
    if (index == kMaxChunks) {
      VirtualFree(base, 0, MEM_RELEASE);
      return false;
    }
    Chunk& chunk = g_chunks[index];
    chunk.base = base;
    chunk.free = nullptr;
    for (std::uint32_t i = kPerChunk; i-- > 0;) {
      std::uint8_t* block = base + i * kBlock;
      *reinterpret_cast<void**>(block) = chunk.free;  // the link lives in the header, outside the triangles
      chunk.free = block;
    }
    chunk.freeCount = kPerChunk;
    const auto first = reinterpret_cast<std::uintptr_t>(base) >> kUnitShift;
    for (std::uintptr_t unit = 0; unit < (kChunkBytes >> kUnitShift); ++unit) {
      g_owner[first + unit] = static_cast<std::uint16_t>(index + 1);
    }
    g_available[g_availableCount++] = static_cast<std::uint16_t>(index);
    g_totalFree += kPerChunk;
    if (++g_chunkCount > g_peakChunks) {
      g_peakChunks = g_chunkCount;
      if (g_peakChunks % 32 == 0) {
        g_host->Log("%s: %u particles in use at once, %u MB reserved", kName, g_peakChunks * kPerChunk,
                    static_cast<unsigned>(g_chunkCount * (kChunkBytes >> 20)));
      }
    }
    if (g_chunkCount > kKeptChunks) g_shrinkLogged = false;
    return true;
  }

  void ReleaseChunk(std::uint32_t index) {
    Chunk& chunk = g_chunks[index];
    for (std::uint32_t i = 0; i < g_availableCount; ++i) {
      if (g_available[i] == index) {
        g_available[i] = g_available[--g_availableCount];
        break;
      }
    }
    const auto first = reinterpret_cast<std::uintptr_t>(chunk.base) >> kUnitShift;
    for (std::uintptr_t unit = 0; unit < (kChunkBytes >> kUnitShift); ++unit) g_owner[first + unit] = 0;
    VirtualFree(chunk.base, 0, MEM_RELEASE);
    g_totalFree -= kPerChunk;
    --g_chunkCount;
    chunk = {};
    if (g_chunkCount <= kKeptChunks && !g_shrinkLogged) {
      g_shrinkLogged = true;
      g_host->Log("%s: burst over, %u MB reserved (peak %u MB)", kName,
                  static_cast<unsigned>(g_chunkCount * (kChunkBytes >> 20)),
                  static_cast<unsigned>(g_peakChunks * (kChunkBytes >> 20)));
    }
  }

  HANDLE g_sweepWake;  // set when blocks are freed or the stock runs low: the sweeper works off the game's thread
  constexpr std::uint32_t kStock = 8 * kPerChunk;  // ready blocks the sweeper keeps ahead of a growing burst
  bool g_demand;  // Take found the stock low: the sweeper prepares chunks until kStock blocks are ready

  void* Take() {
    AcquireSRWLockExclusive(&g_lock);
    void* block = nullptr;
    if (g_availableCount != 0) {
      Chunk& chunk = g_chunks[g_available[g_availableCount - 1]];
      block = chunk.free;
      chunk.free = *static_cast<void**>(block);
      --g_totalFree;
      if (--chunk.freeCount == 0) --g_availableCount;
    }
    // The sweeper is woken once per demand: it clears g_demand only when the stock is back, so a later Take that
    // finds the stock low again wakes it again.
    const bool wake = g_totalFree < kStock && !g_demand;
    if (wake) g_demand = true;
    ReleaseSRWLockExclusive(&g_lock);
    if (wake) SetEvent(g_sweepWake);
    return block;
  }

  // A freed block waits on its chunk's dirty list; Sweep restores them together.
  void Give(void* p, std::uint32_t owner) {
    auto* block = reinterpret_cast<std::uint8_t*>(reinterpret_cast<std::uintptr_t>(p) & ~(kBlock - 1));
    AcquireSRWLockExclusive(&g_lock);
    const std::uint32_t index = owner - 1;
    Chunk& chunk = g_chunks[index];
    *reinterpret_cast<void**>(block) = chunk.dirty;
    chunk.dirty = block;
    // The sweeper takes every dirty chunk at once: wake it only when the first one since its last take appears.
    const bool wake = g_dirtyChunkCount == 0;
    if (chunk.dirtyCount++ == 0) g_dirtyChunks[g_dirtyChunkCount++] = static_cast<std::uint16_t>(index);
    ReleaseSRWLockExclusive(&g_lock);
    if (wake) SetEvent(g_sweepWake);
  }

  // The sweeper thread: takes the freed blocks of each dirty chunk, then, without the lock, asks the chunk's written
  // pages since the last query (a reset-on-read write-watch query: the freed blocks' last writes are in it, as they
  // are dead before being taken) into a per-block bitmap that also keeps live particles' writes for when they are
  // freed, refills each freed block's written pages, and makes the blocks available. Only this thread reads the
  // bitmaps and releases chunks, so a chunk being swept is never released under it.
  DWORD WINAPI Sweeper(void*) {
    struct Taken {
      std::uint32_t index;
      void* blocks;
    };
    static Taken taken[kMaxChunks];
    for (;;) {
      if (WaitForSingleObject(g_sweepWake, 1000) == WAIT_TIMEOUT) {
        // A second without a request or a free: release every idle chunk beyond the kept ones, spares included.
        AcquireSRWLockExclusive(&g_lock);
        for (std::uint32_t i = 0; i < kMaxChunks && g_chunkCount > kKeptChunks; ++i) {
          const Chunk& chunk = g_chunks[i];
          if (chunk.base && chunk.freeCount == kPerChunk && chunk.dirtyCount == 0) ReleaseChunk(i);
        }
        g_demand = false;
        ReleaseSRWLockExclusive(&g_lock);
        continue;
      }
      // Replenish stock only on demand and while enabled; restore blocks already owned by the pool either way.
      while (OptimizeSwitch_Enabled()) {
        AcquireSRWLockExclusive(&g_lock);
        const bool low = g_demand && g_totalFree < kStock && g_chunkCount < kMaxChunks;
        if (!low) g_demand = false;
        ReleaseSRWLockExclusive(&g_lock);
        if (!low) break;
        std::uint8_t* base = PrepareChunk();
        if (!base) break;
        AcquireSRWLockExclusive(&g_lock);
        if (!OptimizeSwitch_Enabled()) {
          ReleaseSRWLockExclusive(&g_lock);
          VirtualFree(base, 0, MEM_RELEASE);
          break;
        }
        const bool published = PublishChunk(base);
        ReleaseSRWLockExclusive(&g_lock);
        if (!published) break;
      }
      AcquireSRWLockExclusive(&g_lock);
      const std::uint32_t count = g_dirtyChunkCount;
      for (std::uint32_t d = 0; d < count; ++d) {
        Chunk& chunk = g_chunks[g_dirtyChunks[d]];
        taken[d] = {g_dirtyChunks[d], chunk.dirty};
        chunk.dirty = nullptr;
        chunk.dirtyCount = 0;
      }
      g_dirtyChunkCount = 0;
      ReleaseSRWLockExclusive(&g_lock);

      for (std::uint32_t d = 0; d < count; ++d) {
        Chunk& chunk = g_chunks[taken[d].index];
        void* pages[kChunkBytes / kPage];
        ULONG_PTR written = kChunkBytes / kPage;
        ULONG granularity = 0;
        if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, chunk.base, kChunkBytes, pages, &written, &granularity) == 0) {
          for (ULONG_PTR i = 0; i < written; ++i) {
            const std::size_t offset = static_cast<std::uint8_t*>(pages[i]) - chunk.base;
            chunk.writtenPages[offset / kBlock] |= static_cast<std::uint16_t>(1u << ((offset % kBlock) / kPage));
          }
        } else {
          for (void* b = taken[d].blocks; b; b = *static_cast<void**>(b)) {
            chunk.writtenPages[(static_cast<std::uint8_t*>(b) - chunk.base) / kBlock] = 0xFFFF;  // unknown: all
          }
        }
        void* head = nullptr;
        void* tail = nullptr;
        std::uint32_t restored = 0;
        for (void* b = taken[d].blocks; b;) {
          void* next = *static_cast<void**>(b);
          auto* block = static_cast<std::uint8_t*>(b);
          std::uint16_t& bits = chunk.writtenPages[(block - chunk.base) / kBlock];
          for (std::uint32_t page = 0; bits; ++page, bits >>= 1) {
            if (bits & 1) FillVertices(block, page * kPage, (page + 1) * kPage);
          }
          *static_cast<void**>(b) = head;
          if (!head) tail = b;
          head = b;
          ++restored;
          b = next;
        }

        AcquireSRWLockExclusive(&g_lock);
        *static_cast<void**>(tail) = chunk.free;
        chunk.free = head;
        g_totalFree += restored;
        if (chunk.freeCount == 0) g_available[g_availableCount++] = static_cast<std::uint16_t>(taken[d].index);
        chunk.freeCount += restored;
        // Every block restored and none freed since (dirtyCount): the chunk is idle; keep kStock ready without it.
        if (chunk.freeCount == kPerChunk && chunk.dirtyCount == 0 && g_chunkCount > kKeptChunks &&
            g_totalFree >= kStock + kPerChunk) {
          ReleaseChunk(taken[d].index);
        }
        ReleaseSRWLockExclusive(&g_lock);
      }
    }
  }

  void* __cdecl MallocDetour(std::size_t size) {
    if (size == kSize || size == kEffectSize) {
      const auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
      if (caller >= g_exeStart && caller < g_exeEnd && OptimizeSwitch_Enabled()) {
        if (size == kSize && g_flashLaunch) {
          g_flashLaunch = false;
          if (void* block = TakeFlash()) return block;
        }
        if (void* block = size == kSize ? Take() : TakeEffect()) return block;
      }
    }
    return g_malloc(size);
  }

  // Returns a pooled block (particle or effect) to its pool.
  void Return(void* p, std::uint32_t owner) {
    if (owner == kFlashOwner) {
      GiveFlash(p);
    } else if (owner == kEffectOwner) {
      GiveEffect(p);
    } else {
      Give(p, owner);
    }
  }

  void __cdecl FreeDetour(void* p) {
    if (const std::uint32_t owner = OwnerOf(p)) {
      Return(p, owner);
      return;
    }
    g_free(p);
  }

  void* __cdecl ReallocDetour(void* p, std::size_t size) {
    const std::uint32_t owner = OwnerOf(p);
    if (!owner) return g_realloc(p, size);
    if (size == 0) {
      Return(p, owner);
      return nullptr;
    }
    void* moved = g_malloc(size);
    if (!moved) return nullptr;  // like realloc: the old block stays valid
    const std::size_t held = owner == kEffectOwner ? kEffectSize : kSize;
    const auto bytes = size < held ? size : held;
    if (owner == kFlashOwner) {
      std::memcpy(moved, p, bytes < kPrefix ? bytes : kPrefix);
      if (bytes > kTail) std::memcpy(static_cast<char*>(moved) + kTail, static_cast<char*>(p) + kTail, bytes - kTail);
    } else {
      std::memcpy(moved, p, bytes);
    }
    Return(p, owner);
    return moved;
  }

  std::size_t __cdecl MsizeDetour(void* p) {
    const std::uint32_t owner = OwnerOf(p);
    return owner == kEffectOwner ? kEffectSize : owner ? kSize : g_msize(p);
  }

  void* g_faceVertexConstructor;  // the exe's RagEffectFaceVertex::RagEffectFaceVertex
  bool g_verify;                   // EFFECTPOOL_VERIFY=1: check every new CRagEffect's scene.vertices
  CRagEffect* (CRagEffect::*g_ragEffectCtor)();
  std::uint32_t g_checkedEffects, g_effectMismatches;
  DWORD g_lastReport;
  std::uint32_t g_checkedTriangles, g_triangleMismatches;  // verify: skipped particle triangles
  DWORD g_lastTriangleReport;

  // Verification: with the constructors skipped, the memset alone must leave scene.vertices all zero, which is what
  // the original leaves (constructors, then the same memset).
  struct RagEffectHook : CRagEffect {
    CRagEffect* CtorDetour() {
      CRagEffect* self = (this->*g_ragEffectCtor)();
      static const RagEffectFace zero = [] {
        RagEffectFace face;
        std::memset(&face, 0, sizeof(face));
        return face;
      }();
      bool same = true;
      for (const RagEffectFace& face : self->scene.vertices) {
        if (std::memcmp(&face, &zero, sizeof(face)) != 0) {
          same = false;
          break;
        }
      }
      ++g_checkedEffects;
      if (!same) ++g_effectMismatches;
      const DWORD now = GetTickCount();
      if (now - g_lastReport >= 1000) {
        g_lastReport = now;
        g_host->Log("%s: verify: %u effects checked, %u with scene vertices differing from the original", kName,
                    g_checkedEffects, g_effectMismatches);
        g_checkedEffects = g_effectMismatches = 0;
      }
      return self;
    }
  };

  // `vector constructor iterator`: constructs `count` elements of `size` bytes at `p` with `constructor`.
  void __stdcall VectorConstructDetour(void* p, unsigned size, unsigned count, void* constructor) {
    if (constructor == g_faceVertexConstructor && OptimizeSwitch_Enabled()) {
      // CRagEffect's constructor is the only caller with this constructor (scene.vertices, 512 x 3), and it memsets
      // those 0xD800 bytes to zero right after: what the constructors write never survives.
      return;
    }
    // Match both compiler forms: one outer iterator or a loop of inner iterators.
    // Ownership, not the current OptimizeSwitch value, determines which pages exist.
    if ((count == kTriangleCount && size == kTriangleStride) ||
        (constructor == g_vertexConstructor && count == 3 && size == sizeof(RenderVertex))) {
      if (OwnerOf(p) == kFlashOwner) {
        const auto offset = reinterpret_cast<std::uintptr_t>(p) & (kBlock - 1);
        if (offset == kTriangles) std::memcpy(p, g_template.words, kVertexBytes);
        return;
      }
    }
    const std::uint32_t owner = constructor == g_vertexConstructor ? OwnerOf(p) : 0;
    if (owner && owner != kEffectOwner && count == 3 && size == sizeof(RenderVertex) && OptimizeSwitch_Enabled()) {
      const std::size_t offset = reinterpret_cast<std::uintptr_t>(p) & (kBlock - 1);
      if (offset >= kTriangles && (offset - kTriangles) % kTriangleStride == 0 &&
          (offset - kTriangles) / kTriangleStride < kTriangleCount) {
        // A pooled particle's triangle: its vertices already hold what the constructor writes.
        if (g_verify) {
          ++g_checkedTriangles;
          if (std::memcmp(p, g_template.words, kVertexBytes) != 0) ++g_triangleMismatches;
          const DWORD now = GetTickCount();
          if (now - g_lastTriangleReport >= 1000) {
            g_lastTriangleReport = now;
            g_host->Log("%s: verify: %u particle triangles checked, %u differing from the constructor's", kName,
                        g_checkedTriangles, g_triangleMismatches);
            g_checkedTriangles = g_triangleMismatches = 0;
          }
        }
        return;
      }
    }
    g_vectorConstruct(p, size, count, constructor);
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  const auto base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleA(nullptr));
  const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
  g_exeStart = reinterpret_cast<std::uintptr_t>(base);
  g_exeEnd = g_exeStart + nt->OptionalHeader.SizeOfImage;
  g_sweepWake = CreateEventA(nullptr, FALSE, FALSE, nullptr);
  HANDLE sweeper = g_sweepWake ? CreateThread(nullptr, 0, &Sweeper, nullptr, 0, nullptr) : nullptr;
  if (!sweeper) {
    host->Log("%s: could not start the sweeper thread", kName);
    return false;
  }
  CloseHandle(sweeper);
  g_vertexConstructor = host->Resolve("??0RenderTriangleVertex@@QAE@XZ");
  if (!g_vertexConstructor) {
    host->Log("%s: no RenderTriangleVertex constructor in the exe", kName);
    return false;
  }
  g_faceVertexConstructor = host->Resolve("??0RagEffectFaceVertex@@QAE@XZ");
  if (!g_faceVertexConstructor) host->Log("%s: no RagEffectFaceVertex constructor in the exe", kName);
  char flag[4] = {};
  g_verify = GetEnvironmentVariableA("EFFECTPOOL_VERIFY", flag, sizeof(flag)) && flag[0] == '1';
  if (g_verify) {
    if (!ro::HookNamed(host, "??0CRagEffect@@QAE@XZ", &RagEffectHook::CtorDetour, g_ragEffectCtor, kName)) return false;
    host->Log("%s: verifying effect scene vertices against the original", kName);
  }
  if (!(ro::Hook(host, &CRagEffect::LaunchEffectPrim, &LaunchHook::LaunchDetour, g_launch, kName) &&
        ro::HookSystem(host, "ucrtbase.dll", "malloc", &MallocDetour, g_malloc, kName) &&
        ro::HookSystem(host, "ucrtbase.dll", "free", &FreeDetour, g_free, kName) &&
        ro::HookSystem(host, "ucrtbase.dll", "realloc", &ReallocDetour, g_realloc, kName) &&
        ro::HookSystem(host, "ucrtbase.dll", "_msize", &MsizeDetour, g_msize, kName) &&
        ro::HookNamed(host, "??_H@YGXPAXIIP6EPAX0@Z@Z", &VectorConstructDetour, g_vectorConstruct, kName))) {
    return false;
  }
  host->Log("%s: effect particles kept in chunks of %u, constructed once; effects kept in slabs of %u", kName, kPerChunk,
            kEffectsPerSlab);
  return true;
}
