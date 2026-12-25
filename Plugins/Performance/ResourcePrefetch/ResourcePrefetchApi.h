// What ResourcePrefetch offers other plugins (a monitor, an overlay). Optional for them: look it up with GetProcAddress
// on ResourcePrefetch.dll rather than linking to it, so a client without ResourcePrefetch still runs.
#ifndef RAGEXE_PLUGIN_RESOURCEPREFETCH_RESOURCEPREFETCHAPI_H
#define RAGEXE_PLUGIN_RESOURCEPREFETCH_RESOURCEPREFETCHAPI_H

#include <cstdint>

#ifdef RESOURCEPREFETCH_EXPORTS
#define RESOURCEPREFETCH_API __declspec(dllexport)
#else
#define RESOURCEPREFETCH_API __declspec(dllimport)
#endif

// Totals since the game started. An archive read is a PakRegistry::ReadArchive call (every file the game reads from
// a GRF, from any thread).
struct ResourcePrefetchStats {
  std::uint64_t hits;          // reads answered from memory read ahead
  std::uint64_t waitedHits;    // of those, reads that waited for a background read already under way
  std::uint64_t misses;        // reads the game did itself (never read ahead, or not ready)
  std::uint64_t lateMisses;    // of those, reads whose background read was still under way after the wait limit
  std::uint64_t filesRead;     // files read ahead
  std::uint64_t bytesRead;
  std::uint64_t filesDropped;  // files read ahead and forgotten unused (too old, archives changed, optimizations off)
  std::uint64_t bytesDropped;
  std::uint64_t skippedMemory; // files not read ahead because the memory limit was reached
  std::uint32_t filesHeld;     // files in memory now, waiting for the game
  std::uint32_t bytesHeld;
  std::uint32_t queued;        // files waiting to be read ahead
};

extern "C" RESOURCEPREFETCH_API void ResourcePrefetch_Stats(ResourcePrefetchStats* stats);

// (1.1.0) Runs `change(data)`, which removes archives from g_pakRegistry, while no reader is in one, and forgets the files
// read ahead. `change` must not call PakRegistry::Add. Game thread only.
extern "C" RESOURCEPREFETCH_API void ResourcePrefetch_ChangeArchives(void (*change)(void*), void* data);

#endif
