#pragma once
// Ordered batching of queued commands (Queues.cpp): a run of adjacent commands with the same state becomes one indexed
// triangle list. Lists, strips and fans, indexed or not, keep their triangles, order and winding (odd strip triangles
// reversed as the rasterizer would), so blending and culling give the picture separate draws give. Degenerate strip
// triangles (stitching) are dropped: they cover no pixel.
#include "RenderDevice.h"

#include <emmintrin.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

namespace QueueBatch {
  constexpr UINT kMaxVertices = 65535;      // one 16-bit index range
  constexpr UINT kMaxIndices = 65535 * 3;

  inline bool Triangulated(std::uint32_t type) {
    return type == PRIM_TRIANGLELIST || type == PRIM_TRIANGLESTRIP || type == PRIM_TRIANGLEFAN;
  }

  // The indices a command adds at most (exactly, but for dropped degenerate triangles).
  template <class Command>
  UINT IndexBound(const Command& command) {
    const UINT count = command.indices ? command.indexCount : UINT(command.vertexCount);
    if (command.primitiveType == PRIM_TRIANGLELIST) return count - count % 3;
    return count > 2 ? (count - 2) * 3 : 0;
  }

  template <class Command>
  bool Batchable(const Command& command) {
    return command.vertexCount > 0 && UINT(command.vertexCount) <= kMaxVertices && Triangulated(command.primitiveType) &&
           (!command.indices || (command.indexCount > 0 && command.indexCount <= kMaxIndices)) &&
           IndexBound(command) <= kMaxIndices;
  }

  // out[i] = in[i] + base, eight at a time.
  inline void Rebase(std::uint16_t* out, const std::uint16_t* in, UINT count, std::uint16_t base) {
    UINT i = 0;
    const __m128i add = _mm_set1_epi16(static_cast<short>(base));
    for (; i + 8 <= count; i += 8) {
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i),
                       _mm_add_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i)), add));
    }
    for (; i < count; ++i) out[i] = std::uint16_t(in[i] + base);
  }

  // out[i] = base + i, eight at a time.
  inline void Sequence(std::uint16_t* out, UINT count, std::uint16_t base) {
    UINT i = 0;
    __m128i value = _mm_add_epi16(_mm_set1_epi16(static_cast<short>(base)), _mm_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7));
    const __m128i step = _mm_set1_epi16(8);
    for (; i + 8 <= count; i += 8) {
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), value);
      value = _mm_add_epi16(value, step);
    }
    for (; i < count; ++i) out[i] = std::uint16_t(base + i);
  }

  // Vertices and indices of one batch, allocated once per thread at their limits and reused for every batch after.
  template <class Vertex>
  class Batch {
  public:
    Batch(const Batch&) = delete;
    Batch& operator=(const Batch&) = delete;
    static Batch& Scratch() {
      thread_local Batch batch;
      return batch;
    }
    void Reset() { m_vertexCount = m_indexCount = 0; }
    const Vertex* Vertices() const { return m_vertices; }
    const std::uint16_t* Indices() const { return m_indices; }
    UINT VertexCount() const { return m_vertexCount; }
    UINT IndexCount() const { return m_indexCount; }

    // Fits: m_vertexCount + vertexCount <= kMaxVertices, m_indexCount + IndexBound <= kMaxIndices (DrawRun checks).
    template <class Command>
    void Add(const Command& command) {
      const auto base = static_cast<std::uint16_t>(m_vertexCount);
      const UINT vertexCount = UINT(command.vertexCount);
      // A flash emits one triangle. Keep this common ordered batch path free of
      // variable-length memcpy calls and strip winding/index conversion loops.
      if (vertexCount == 3 && !command.indices) {
        std::memcpy(m_vertices + base, command.vertices, sizeof(Vertex) * 3);
        m_indices[m_indexCount++] = base;
        m_indices[m_indexCount++] = static_cast<std::uint16_t>(base + 1);
        m_indices[m_indexCount++] = static_cast<std::uint16_t>(base + 2);
        m_vertexCount += 3;
        return;
      }
      std::memcpy(m_vertices + base, command.vertices, sizeof(Vertex) * vertexCount);
      m_vertexCount += vertexCount;
      std::uint16_t* out = m_indices + m_indexCount;
      const std::uint16_t* in = command.indices;
      const UINT count = in ? command.indexCount : vertexCount;
      const auto at = [&](UINT i) { return std::uint16_t((in ? in[i] : i) + base); };
      switch (command.primitiveType) {
        case PRIM_TRIANGLELIST: {
          const UINT n = count - count % 3;
          if (in) Rebase(out, in, n, base);
          else Sequence(out, n, base);
          out += n;
          break;
        }
        case PRIM_TRIANGLESTRIP:
          for (UINT i = 0; i + 2 < count; ++i) {
            const std::uint16_t a = at(i), b = at(i + 1), c = at(i + 2);
            if (a == b || b == c || a == c) continue;
            out[0] = a;
            out[1] = (i & 1) ? c : b;
            out[2] = (i & 1) ? b : c;
            out += 3;
          }
          break;
        default: {  // PRIM_TRIANGLEFAN
          const std::uint16_t a = at(0);
          for (UINT i = 1; i + 1 < count; ++i) {
            out[0] = a;
            out[1] = at(i);
            out[2] = at(i + 1);
            out += 3;
          }
          break;
        }
      }
      m_indexCount = UINT(out - m_indices);
    }

  private:
    Batch()
        : m_vertices(static_cast<Vertex*>(::operator new(sizeof(Vertex) * kMaxVertices))),
          m_indices(static_cast<std::uint16_t*>(::operator new(sizeof(std::uint16_t) * kMaxIndices))) {}
    ~Batch() {
      ::operator delete(m_vertices);
      ::operator delete(m_indices);
    }
    Vertex* m_vertices;
    std::uint16_t* m_indices;
    UINT m_vertexCount = 0, m_indexCount = 0;
  };

  // Draws the run starting at `first` (of `size` slots) and returns the slot after it.
  //   get(k)          the command of slot k, or null (skipped)
  //   joins(first, k) slot k may share slot first's draw: same state, and no draw callback wants it alone
  //   single(k)       draws slot k on its own (the game's path, callbacks included)
  //   merged(first, batch, commands) draws the batch with slot first's state
  // Empty commands are no-ops either way (DrawPrimitive skips them before its callbacks), so they never end a run.
  template <class Vertex, class Get, class Joins, class Single, class Merged>
  std::size_t DrawRun(std::size_t first, std::size_t size, Get&& get, Joins&& joins, Single&& single, Merged&& merged) {
    const auto* head = get(first);
    if (!head) return first + 1;
    if (!Batchable(*head) || !joins(first, first)) {
      single(first);
      return first + 1;
    }
    UINT vertices = UINT(head->vertexCount), indices = IndexBound(*head);
    unsigned commands = 1;
    std::size_t end = first + 1;
    for (; end < size; ++end) {
      const auto* command = get(end);
      if (!command || command->vertexCount <= 0) continue;
      if (!Batchable(*command) || !joins(first, end)) break;
      const UINT v = UINT(command->vertexCount), x = IndexBound(*command);
      if (vertices + v > kMaxVertices || indices + x > kMaxIndices) break;
      vertices += v;
      indices += x;
      ++commands;
    }
    if (commands == 1) {
      single(first);
      return end;
    }
    Batch<Vertex>& batch = Batch<Vertex>::Scratch();
    batch.Reset();
    for (std::size_t k = first; k < end; ++k) {
      const auto* command = get(k);
      if (command && command->vertexCount > 0) batch.Add(*command);
    }
    if (batch.IndexCount()) merged(first, batch, commands);
    return end;
  }

  template <class Vertex, class Get, class Joins, class Single, class Merged>
  void DrawRuns(std::size_t size, Get&& get, Joins&& joins, Single&& single, Merged&& merged) {
    for (std::size_t i = 0; i < size;) i = DrawRun<Vertex>(i, size, get, joins, single, merged);
  }
}
