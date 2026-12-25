// Draws skill casting circles and teleport rings (CEffectPrim::Render3DCasting) as one indexed draw per circle, with
// the same triangles, in the same order, with the same vertices, and builds them on worker threads.
//
// The game builds each circle from up to 4 rings of 20 quads. For every quad, CEffectPrim::RenderTeiRect projects 6
// vertices (CRenderer::Project), then hands each of its 2 triangles separately to CRenderer::SubmitTriangle, which
// takes a RenderCommand, computes the depth fog of its 3 vertices (RenderCommand::ApplyDepthAlpha) and queues it.
// A hundred monsters casting at once is some 500 circles and 80,000 triangles per frame, all on the main thread.
//
// - Same geometry: the rings are computed with the expressions of Render3DCasting and the 10-argument RenderTeiRect
//   (exe globals, CRenderer::Project's arithmetic), the game's per-triangle visibility test (every rhw above zero)
//   and its 510-triangle limit. A ring point is projected once; a quad's vertex is shared with the neighbouring quad
//   when it is bit-identical (same point, colour and texture coordinates), which is what the game draws twice.
// - Same order: the circle's RenderCommand (an index list in the game's submission order) is taken and queued through
//   CRenderer::Submit when the game renders the primitive, so it sits where the triangles did in the frame's queue.
//   The GPU draws a draw's triangles in index order, so blending is unchanged.
// - Built later, in parallel: the detour copies what the circle is made of (rings, colours, position, view matrix) and
//   queues the command empty; at the end of CView::Render, before anything draws the queues, worker threads build
//   every circle into the frame's buffers and apply the depth fog with the exe's own DepthAlpha, as Submit would have.
//   A circle rendered outside CView::Render is built at once instead.
// - Only circles bound for an unsorted queue (custom blend, not the depth-sorted no-depth one) are batched; any other,
//   and a ring under 20 degrees (where the original loops forever), runs the original.
//
// Ground auras (CEffectPrim::RenderGroundFog: freezing circles, frost; CEffectPrim::RenderSizedSquare: magic zones,
// land protector, footprints, ground shake) go the same way. Both draw only through the 18-argument RenderTeiRect:
// per quad, 6 projections and 2 SubmitTriangle calls. The detour computes the quads with the original's expressions
// (RenderSizedSquare also stores its corners in the slots, as the original does), queues one empty command, and the
// workers project and fill it: per quad A B C then D C A, each kept when every rhw is above zero, the 510-triangle
// limit checked before each quad. A quad drawn twice by the original is emitted twice. The foreground squares
// (`extra` 1: fixed depth) and any primitive bound for another queue run the original.
//
// Early culling: a triangle whose three vertices are all beyond one edge of the viewport (with a 1-pixel margin)
// covers no pixel, so it is left out of the index list; it still counts toward the 510-triangle limit, as the original
// submitted it, so the limit is reached at the same triangle.
//
// Reuse: a circle or ground aura whose inputs (rings or quads, view matrix, position, viewport, depth fog) are
// bit-identical to what the same primitive was built from last time (a still camera over a still zone) copies the
// vertices and indices built then instead of building again. The output depends on nothing else, so the copy is what
// a build gives.
//
// RENDERCASTING_VERIFY=1 (environment) runs the original for every circle and ground aura as well, takes its
// triangles at SubmitTriangle instead of queueing them, and compares them bit for bit with the batched ones (and, for
// ground auras, the slots the original writes); logged once a second. Verification turns culling and reuse off; with
// ParticleRenderer's off-screen culling on, the original's off-screen triangles are not captured, so verify with it off.
// Restart-only: SimulationClock keeps its BatchedCastingCircles_FinishGeometry export without depending on it.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Client/Mode/CGameMode.h"
#include "Contents/Camera/Camera.h"
#include "Contents/Effects/Core/RagEffect.h"
#include "Contents/Effects/Core/RagEffectState.h"
#include "Contents/Effects/Primitives/EffectPrim.h"
#include "Contents/Effects/Primitives/EffectPrimitiveState.h"
#include "Render/Primitives/DepthAlpha.h"
#include "Render/Primitives/RenderPrimitive.h"
#include "Render/Primitives/RenderQueues.h"
#include "Render/Primitives/TextureQuad.h"
#include "Render/Projection/RenderProjection.h"
#include "Render/Renderer.h"
#include "Utility/Math/AffineMatrix.h"
#include "Utility/Math/Vector3d.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>
#include <windows.h>

namespace {
  constexpr const char* kName = "BatchedCastingCircles";
  constexpr int kMaxTriangles = 511;  // RenderTeiRect stops at 510 and a quad adds up to 2

  void (CEffectPrim::*g_render3DCasting)(matrix&);
  void (CRenderer::*g_submitTriangle)(RenderTriangle&, int);
  void (CView::*g_viewRender)();
  const RoHostApi* g_host;
  bool g_verify;
  bool g_cull;  // off-screen triangles left out and identical circles reused (not while verifying)

  // CRenderer::Project's expressions, in its order, on what it reads: the same result to the bit.
  struct Projector {
    float m[12];
    float numerator, offset, scaleX, scaleY, centerX, centerY;
    float width, height;  // the viewport, for culling
    vector3d position;

    RenderVertex operator()(vector3d point) const {
      point += position;
      const float* p = &point.x;
      // TransformVert: a default RagEffectFaceVertex (specular 0xFF000000, the rest zero), projected.
      RenderVertex output{0.0f, 0.0f, 0.0f, 0.0f, 0u, 0xFF000000u, 0.0f, 0.0f};
      const float inverseDepth = numerator / (((m[5] * p[1] + m[2] * p[0]) + m[8] * p[2]) + m[11]);
      output.rhw = inverseDepth;
      const float depth = ((numerator / inverseDepth - offset) * 1.0067114f) * inverseDepth;
      const float x = ((((m[3] * p[1] + p[0] * m[0]) + m[6] * p[2]) + m[9]) * inverseDepth) * scaleX;
      output.x = x + centerX;
      const float y = ((((m[4] * p[1] + m[1] * p[0]) + m[7] * p[2]) + m[10]) * inverseDepth) * scaleY;
      output.y = y + centerY;
      output.z = depth;
      return output;
    }
  };

  void Capture(Projector& p, const matrix& wtm, const vector3d& position) {
    std::memcpy(p.m, wtm.values, sizeof(p.m));
    p.numerator = g_projectionDepthNumerator;
    p.offset = g_projectionDepthOffset;
    p.scaleX = g_renderer->viewport.scaleX;
    p.scaleY = g_renderer->viewport.scaleY;
    p.centerX = static_cast<float>(g_renderer->viewport.centerX);
    p.centerY = static_cast<float>(g_renderer->viewport.centerY);
    p.width = static_cast<float>(g_renderer->viewport.width);
    p.height = static_cast<float>(g_renderer->viewport.height);
    p.position = position;
  }

  // False when the triangle lies wholly beyond one edge of the viewport: it covers no pixel.
  bool OnScreen(const Projector& p, const RenderVertex& a, const RenderVertex& b, const RenderVertex& c) {
    if (!g_cull) return true;
    const float right = p.width + 1.0f, bottom = p.height + 1.0f;
    if (a.x < -1.0f && b.x < -1.0f && c.x < -1.0f) return false;
    if (a.y < -1.0f && b.y < -1.0f && c.y < -1.0f) return false;
    if (a.x > right && b.x > right && c.x > right) return false;
    if (a.y > bottom && b.y > bottom && c.y > bottom) return false;
    return true;
  }

  // What a primitive was last built into, with the inputs it was built from.
  struct Reuse {
    std::vector<unsigned char> key;
    std::vector<RenderVertex> vertices;
    std::vector<std::uint16_t> indices;
    unsigned lastFrame = 0;
    unsigned generation = 0;  // bumped per new key: a build stores its result only under its own key
    bool valid = false;
  };

  // The depth fog applied after building: part of the inputs.
  struct Fog {
    float depthStart, depthEnd;
    int supported;
  };
  Fog CurrentFog() { return {g_depthStart, g_depthEnd, g_renderer->fog.supported ? 1 : 0}; }

  // What a circle is made of, copied when the game renders it.
  struct Circle {
    Projector project;
    Fog fog;
    struct Ring {
      std::uint32_t color;
      std::int16_t fullDisplayAngle, rotStart, riseAngle;
      float maxHeight, distance;
      float height[21];
    };
    int ringCount;
    float textureV;
    int maxVertices;
    Ring rings[4];
    // Snapshot packs live rings first. Unused slots never affect the build or the cache key.
    std::size_t KeySize() const { return offsetof(Circle, rings) + ringCount * sizeof(Ring); }
    RenderVertex* vertices;
    std::uint16_t* indices;
    RenderCommand* command;  // queued empty, filled by Build
    Reuse* reuse;
    unsigned generation;
  };

  bool SameBits(const RenderVertex& a, const RenderVertex& b) { return std::memcmp(&a, &b, sizeof(RenderVertex)) == 0; }
  bool Visible(const RenderVertex& a, const RenderVertex& b, const RenderVertex& c) {
    return a.rhw > 0.0f && b.rhw > 0.0f && c.rhw > 0.0f;  // RenderTriangle::Visible
  }

  int Points(int fullDisplayAngle) { return fullDisplayAngle / (fullDisplayAngle / 20) + 1; }

  // Builds the circle into its buffers; returns the triangle count and sets `vertexCount`.
  int Build(const Circle& circle, int& vertexCount) {
    RenderVertex* const out = circle.vertices;
    std::uint16_t* const indices = circle.indices;
    int rpCnt = 0, indexCount = 0;
    vertexCount = 0;
    for (int r = 0; r < circle.ringCount; ++r) {
      const Circle::Ring& ring = circle.rings[r];
      const int basicAngle = ring.fullDisplayAngle / 20;
      int order = 0;
      RenderVertex previousBottom{}, previousTop{};
      int sharedBottom = -1, sharedTop = -1;  // the previous quad's right-edge vertices, if emitted
      for (int count = 0; count <= ring.fullDisplayAngle; count += basicAngle) {
        int angle = count + ring.rotStart;
        angle %= 360;
        if (ring.fullDisplayAngle == 360 && order == 20) angle = ring.rotStart;
        const float cs1 = g_cosTable[angle];
        const float sn1 = g_sinTable[angle];

        vector3d vec2;
        vec2.x = cs1 * ring.distance;
        vec2.z = sn1 * ring.distance;
        if (ring.maxHeight == 6.001f) {
          vec2.y = -2.0f;
        } else if (ring.maxHeight == 24.001f) {
          vec2.y = -1.0f;
        } else {
          vec2.y = 0.0f;
        }
        float rx = g_cosTable[ring.riseAngle] * ring.height[order];
        const float ry = g_sinTable[ring.riseAngle] * ring.height[order];
        const float rz = sn1 * rx;
        rx = cs1 * rx;
        vector3d vec4;
        vec4.x = vec2.x + rx;
        vec4.z = vec2.z + rz;
        if (ring.maxHeight == 6.001f) {
          vec4.y = -(2.0f + ry);
        } else if (ring.maxHeight == 24.001f) {
          vec4.y = -(1.0f + ry);
        } else {
          vec4.y = -ry;
        }
        const RenderVertex bottom = circle.project(vec2);
        const RenderVertex top = circle.project(vec4);

        int nextBottom = -1, nextTop = -1;
        if (order > 0 && rpCnt < 510) {
          // RenderTeiRect(&rpCnt, order - 1, ..., vec1, vec2, vec4, vec3, wtm, 0)
          const int texPart = order - 1;
          float left = static_cast<float>(texPart) / 21.0f;
          if (texPart == 0) left = 0.0f;
          const float right = static_cast<float>(texPart + 1) / 21.0f;

          RenderVertex a = previousBottom;  // vec1
          a.diffuse = ring.color;
          a.u = left;
          a.v = circle.textureV;
          RenderVertex b = bottom;  // vec2
          b.diffuse = ring.color;
          b.u = right;
          b.v = circle.textureV;
          RenderVertex c = top;  // vec4 (the third parameter)
          c.diffuse = ring.color;
          c.u = right;
          c.v = 0.0f;
          RenderVertex d = previousTop;  // vec3 (the fourth parameter)
          d.diffuse = ring.color;
          d.u = left;
          d.v = 0.0f;

          // The original submits (and counts) every visible triangle; only those on screen are emitted.
          const bool first = Visible(a, b, c);
          const bool second = Visible(d, c, a);
          const bool drawFirst = first && OnScreen(circle.project, a, b, c);
          const bool drawSecond = second && OnScreen(circle.project, d, c, a);
          rpCnt += static_cast<int>(first) + static_cast<int>(second);
          if (drawFirst || drawSecond) {
            int ia = sharedBottom, id = sharedTop;
            if (ia < 0 || !SameBits(out[ia], a)) {
              ia = vertexCount;
              out[vertexCount++] = a;
            }
            if (id < 0 || !SameBits(out[id], d)) {
              id = vertexCount;
              out[vertexCount++] = d;
            }
            const int ib = vertexCount;
            out[vertexCount++] = b;
            const int ic = vertexCount;
            out[vertexCount++] = c;
            if (drawFirst) {
              indices[indexCount++] = static_cast<std::uint16_t>(ia);
              indices[indexCount++] = static_cast<std::uint16_t>(ib);
              indices[indexCount++] = static_cast<std::uint16_t>(ic);
            }
            if (drawSecond) {
              indices[indexCount++] = static_cast<std::uint16_t>(id);
              indices[indexCount++] = static_cast<std::uint16_t>(ic);
              indices[indexCount++] = static_cast<std::uint16_t>(ia);
            }
            nextBottom = ib;
            nextTop = ic;
          }
        }

        order++;
        if (order >= 21) order = 20;
        previousBottom = bottom;
        previousTop = top;
        sharedBottom = nextBottom;
        sharedTop = nextTop;
      }
    }
    return indexCount / 3;
  }

  // Keeps what a build produced for reuse, unless the primitive was queued again with other inputs since.
  void Store(Reuse* reuse, unsigned generation, const RenderVertex* vertices, const std::uint16_t* indices,
             const RenderCommand& command) {
    if (!reuse || reuse->generation != generation) return;
    reuse->vertices.assign(vertices, vertices + command.vertexCount);
    reuse->indices.assign(indices, indices + command.indexCount);
    reuse->valid = true;
  }

  // Copies a reused build into the frame's buffers and the queued command.
  void Replay(const Reuse& reuse, RenderVertex* vertices, std::uint16_t* indices, RenderCommand* command) {
    std::memcpy(vertices, reuse.vertices.data(), reuse.vertices.size() * sizeof(RenderVertex));
    std::memcpy(indices, reuse.indices.data(), reuse.indices.size() * sizeof(std::uint16_t));
    command->indexCount = static_cast<std::uint32_t>(reuse.indices.size());
    command->vertexCount = static_cast<std::int32_t>(reuse.vertices.size());
  }

  // Fills a queued command, as Submit would have seen it (depth fog included).
  void Fill(Circle& circle) {
    int vertexCount = 0;
    const int triangles = Build(circle, vertexCount);
    if (circle.fog.supported) {
      for (int i = 0; i < vertexCount; ++i) circle.vertices[i].specular = DepthAlpha(circle.vertices[i].rhw);
    }
    RenderCommand* command = circle.command;
    command->indexCount = static_cast<std::uint32_t>(triangles) * 3;
    command->vertexCount = triangles ? vertexCount : 0;
    Store(circle.reuse, circle.generation, circle.vertices, circle.indices, *command);
  }

  // A ground aura: its quads (corners before the primitive's position, as RenderTeiRect receives them).
  struct Quads {
    Projector project;
    Fog fog;
    int count;
    struct Quad {
      vector3d corners[4];
      std::uint32_t color;
    } quads[32];
    // The reuse key is everything up to the `count` used quads.
    std::size_t KeySize() const { return offsetof(Quads, quads) + static_cast<std::size_t>(count) * sizeof(Quad); }
    RenderVertex* vertices;
    std::uint16_t* indices;
    RenderCommand* command;
    Reuse* reuse;
    unsigned generation;
  };

  // RenderTeiRect (18 arguments, f1 0, extra 0, tx 0, tx2 1, ty1 0, ty2 1) for each quad, in order.
  int BuildQuads(const Quads& job, int& vertexCount) {
    int rpCnt = 0, indexCount = 0;
    vertexCount = 0;
    for (int q = 0; q < job.count && rpCnt < 510; ++q) {
      const Quads::Quad& quad = job.quads[q];
      RenderVertex a = job.project(quad.corners[0]);
      a.diffuse = quad.color;
      a.u = 0.0f;
      a.v = 1.0f;
      RenderVertex b = job.project(quad.corners[1]);
      b.diffuse = quad.color;
      b.u = 1.0f;
      b.v = 1.0f;
      RenderVertex c = job.project(quad.corners[2]);
      c.diffuse = quad.color;
      c.u = 1.0f;
      c.v = 0.0f;
      RenderVertex d = job.project(quad.corners[3]);
      d.diffuse = quad.color;
      d.u = 0.0f;
      d.v = 0.0f;
      const bool first = Visible(a, b, c);
      const bool second = Visible(d, c, a);
      const bool drawFirst = first && OnScreen(job.project, a, b, c);
      const bool drawSecond = second && OnScreen(job.project, d, c, a);
      rpCnt += static_cast<int>(first) + static_cast<int>(second);  // the original's count, culled or not
      if (!drawFirst && !drawSecond) continue;
      const int base = vertexCount;
      job.vertices[vertexCount++] = a;
      job.vertices[vertexCount++] = b;
      job.vertices[vertexCount++] = c;
      job.vertices[vertexCount++] = d;
      if (drawFirst) {
        job.indices[indexCount++] = static_cast<std::uint16_t>(base);
        job.indices[indexCount++] = static_cast<std::uint16_t>(base + 1);
        job.indices[indexCount++] = static_cast<std::uint16_t>(base + 2);
      }
      if (drawSecond) {
        job.indices[indexCount++] = static_cast<std::uint16_t>(base + 3);
        job.indices[indexCount++] = static_cast<std::uint16_t>(base + 2);
        job.indices[indexCount++] = static_cast<std::uint16_t>(base);
      }
    }
    return indexCount / 3;
  }

  void FillQuads(Quads& job) {
    int vertexCount = 0;
    const int triangles = BuildQuads(job, vertexCount);
    if (job.fog.supported) {
      for (int i = 0; i < vertexCount; ++i) job.vertices[i].specular = DepthAlpha(job.vertices[i].rhw);
    }
    job.command->indexCount = static_cast<std::uint32_t>(triangles) * 3;
    job.command->vertexCount = triangles ? vertexCount : 0;
    Store(job.reuse, job.generation, job.vertices, job.indices, *job.command);
  }

  // The frame's vertices and indices: the queued commands point here until the frame is drawn.
  struct Arena {
    std::vector<std::vector<RenderVertex>> vertexBlocks;
    std::vector<std::vector<std::uint16_t>> indexBlocks;
    std::size_t vertexBlock = 0, vertexUsed = 0, indexBlock = 0, indexUsed = 0;
    unsigned frame = ~0u;
    static constexpr std::size_t kVertices = 1 << 16, kIndices = 1 << 17;

    void Begin(unsigned rendererFrame) {
      if (frame != rendererFrame) {
        frame = rendererFrame;
        vertexBlock = vertexUsed = indexBlock = indexUsed = 0;
      }
    }
    template <class T>
    static T* Take(std::vector<std::vector<T>>& blocks, std::size_t& block, std::size_t& used, std::size_t size, std::size_t count) {
      if (blocks.empty() || used + count > size) {
        if (!blocks.empty()) ++block;
        if (block == blocks.size()) blocks.emplace_back(size);
        used = 0;
      }
      T* out = blocks[block].data() + used;
      used += count;
      return out;
    }
    RenderVertex* Vertices(std::size_t count) {
      // The native renderer hands these blocks to the render thread with the command pool.
      // DX7/9 consume this arena synchronously instead.
      static const auto allocate = [] {
        const auto core = GetModuleHandleA("RendererCore.dll");
        return core ? reinterpret_cast<RenderVertex* (*)(unsigned)>(GetProcAddress(core, "RendererCore_EffectVertices")) : nullptr;
      }();
      if (allocate) {
        if (auto* vertices = allocate(static_cast<unsigned>(count))) return vertices;
      }
      return Take(vertexBlocks, vertexBlock, vertexUsed, kVertices, count);
    }
    std::uint16_t* Indices(std::size_t count) { return Take(indexBlocks, indexBlock, indexUsed, kIndices, count); }
  } g_arena;

  // Worker threads filling the frame's circles; the calling thread works too.
  class Workers {
   public:
    // Starts filling `circles` on the worker threads and returns: Join waits for them, helping with what is left.
    void Begin(std::vector<Circle>& circles, std::vector<Quads>& quads) {
      {
        const std::lock_guard<std::mutex> lock(m_mutex);
        m_circles = &circles;
        m_quads = &quads;
        m_next.store(0);
        m_busy = m_threads.size();
        ++m_generation;
      }
      m_start.notify_all();
    }
    void Join() {
      Work();
      std::unique_lock<std::mutex> lock(m_mutex);
      m_done.wait(lock, [this] { return m_busy == 0; });
    }
    bool Ready() const { return !m_threads.empty(); }

    void Start() {
      const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
      const unsigned count = std::min(7u, cores > 2 ? cores - 2 : 0u);
      for (unsigned i = 0; i < count; ++i) m_threads.emplace_back([this] { Loop(); });
    }

   private:
    void Work() {
      std::vector<Circle>& circles = *m_circles;
      std::vector<Quads>& quads = *m_quads;
      const std::size_t total = circles.size() + quads.size();
      for (std::size_t i = m_next.fetch_add(4); i < total; i = m_next.fetch_add(4)) {
        const std::size_t end = std::min(i + 4, total);
        for (std::size_t k = i; k < end; ++k) {
          if (k < circles.size()) {
            Fill(circles[k]);
          } else {
            FillQuads(quads[k - circles.size()]);
          }
        }
      }
    }
    void Loop() {
      unsigned seen = 0;
      for (;;) {
        {
          std::unique_lock<std::mutex> lock(m_mutex);
          m_start.wait(lock, [&] { return m_generation != seen; });
          seen = m_generation;
        }
        Work();
        {
          const std::lock_guard<std::mutex> lock(m_mutex);
          if (--m_busy == 0) m_done.notify_one();
        }
      }
    }

    std::vector<std::thread> m_threads;
    std::mutex m_mutex;
    std::condition_variable m_start, m_done;
    std::vector<Circle>* m_circles = nullptr;
    std::vector<Quads>* m_quads = nullptr;
    std::atomic<std::size_t> m_next{0};
    std::size_t m_busy = 0;
    unsigned m_generation = 0;
  };
  Workers* g_workers;  // never destroyed: its threads end with the process

  std::vector<Circle> g_pending;  // the frame's circles, queued empty
  std::vector<Circle> g_building;  // the frame's circles being filled by the workers, until the renderer draws
  std::vector<Quads> g_pendingQuads, g_buildingQuads;  // the same, for ground auras
  bool g_inFlight;
  int g_viewDepth;
  void (CGameMode::*g_drawMiniMapNumber)();

  // The circles' commands must be filled before the renderer reads the queues.
  void FinishCircles() {
    if (g_inFlight) {
      g_workers->Join();
      g_inFlight = false;
      g_building.clear();
      g_buildingQuads.clear();
    }
  }

  // Reuse, keyed by primitive: entries are only created, compared and pruned on the game's thread while no build is in
  // flight (a build in flight may still store into its entry), so a worker never races the game's thread.
  std::unordered_map<const CEffectPrim*, Reuse> g_reuse;
  unsigned g_lastPrune;

  // The primitive's entry; `hit` when it holds a build of exactly `key`. Null when reuse is off.
  Reuse* Lookup(const CEffectPrim* prim, const void* key, std::size_t size, bool& hit, unsigned& generation) {
    hit = false;
    if (!g_cull || g_inFlight) return nullptr;
    Reuse& reuse = g_reuse[prim];
    reuse.lastFrame = g_renderer->frame;
    if (reuse.valid && reuse.key.size() == size && std::memcmp(reuse.key.data(), key, size) == 0) {
      hit = true;
      return &reuse;
    }
    const auto* bytes = static_cast<const unsigned char*>(key);
    reuse.key.assign(bytes, bytes + size);
    reuse.valid = false;
    generation = ++reuse.generation;
    return &reuse;
  }

  // Drops entries of primitives not drawn for a second or so (their memory may hold another primitive by then).
  void PruneReuse() {
    const unsigned frame = g_renderer->frame;
    if (g_inFlight || frame - g_lastPrune < 64) return;
    g_lastPrune = frame;
    for (auto it = g_reuse.begin(); it != g_reuse.end();) {
      it = frame - it->second.lastFrame > 64 ? g_reuse.erase(it) : std::next(it);
    }
  }

  // Verification: the original's triangles, taken at SubmitTriangle.
  struct Captured {
    RenderVertex vertices[3];
    CTexture* texture;
    std::uint32_t sourceBlend, destinationBlend;
    int flags;
  };
  std::vector<Captured> g_captured;
  bool g_capturing;
  std::uint32_t g_checkedCircles, g_checkedTriangles, g_mismatches, g_fallbacks;
  std::uint32_t g_checkedAuras, g_auraTriangles, g_auraMismatches, g_auraFallbacks;
  DWORD g_lastReport;

  void Report() {
    const DWORD now = GetTickCount();
    if (now - g_lastReport < 1000) return;
    g_lastReport = now;
    if (g_checkedCircles || g_fallbacks) {
      g_host->Log("%s: verify: %u circles, %u triangles compared, %u mismatches; %u circles ran the original", kName,
                  g_checkedCircles, g_checkedTriangles, g_mismatches, g_fallbacks);
    }
    if (g_checkedAuras || g_auraFallbacks) {
      g_host->Log("%s: verify: %u ground auras, %u triangles compared, %u mismatches; %u auras ran the original", kName,
                  g_checkedAuras, g_auraTriangles, g_auraMismatches, g_auraFallbacks);
    }
    g_checkedCircles = g_checkedTriangles = g_mismatches = g_fallbacks = 0;
    g_checkedAuras = g_auraTriangles = g_auraMismatches = g_auraFallbacks = 0;
  }

  struct RendererHook : CRenderer {
    void SubmitTriangleDetour(RenderTriangle& triangle, int flags) {
      if (g_capturing) {
        Captured c;
        std::memcpy(c.vertices, triangle.vertices, sizeof(c.vertices));
        c.texture = triangle.texture;
        c.sourceBlend = triangle.sourceBlend;
        c.destinationBlend = triangle.destinationBlend;
        c.flags = flags;
        g_captured.push_back(c);
        return;
      }
      (this->*g_submitTriangle)(triangle, flags);
    }
  };

  struct ViewHook : CView {
    void RenderDetour() {
      if (!OptimizeSwitch_Enabled()) return (this->*g_viewRender)();
      PruneReuse();
      ++g_viewDepth;
      (this->*g_viewRender)();
      if (--g_viewDepth == 0 && (!g_pending.empty() || !g_pendingQuads.empty())) {
        FinishCircles();  // a scene rendered twice before a draw: the earlier circles first
        if (!g_workers) {
          g_workers = new Workers;
          g_workers->Start();
        }
        if (g_pending.size() + g_pendingQuads.size() < 32 || !g_workers->Ready()) {
          for (Circle& circle : g_pending) Fill(circle);
          for (Quads& job : g_pendingQuads) FillQuads(job);
          g_pending.clear();
          g_pendingQuads.clear();
          return;
        }
        // The workers build while the game draws the minimap and the interface; CRenderer::Draw waits for them.
        g_building.swap(g_pending);
        g_pending.clear();
        g_buildingQuads.swap(g_pendingQuads);
        g_pendingQuads.clear();
        g_workers->Begin(g_building, g_buildingQuads);
        g_inFlight = true;
      }
    }
  };

  // CGameMode::Update calls DrawMiniMapNumber, then DrawFadeIn (2D only), then CRenderer::Draw, which reads the queues;
  // the interface is drawn in between, while the workers build.
  struct GameModeHook : CGameMode {
    void DrawMiniMapNumberDetour() {
      (this->*g_drawMiniMapNumber)();
      FinishCircles();  // Finish already queued circles even if the switch changed since submission.
    }
  };

  void (CEffectPrim::*g_renderGroundFog)(matrix&);
  void (CEffectPrim::*g_renderSizedSquare)(matrix&);

  // RenderTeiRect's colour: alpha (a short, as passed) and the master's colour override, else r g b.
  std::uint32_t TeiColor(const RagEffectScene& master, short alpha, unsigned char r, unsigned char g, unsigned char b) {
    const int red = master.colorChannels[0] != -1 ? static_cast<unsigned char>(master.colorChannels[0]) : r;
    const int green = master.colorChannels[1] != -1 ? static_cast<unsigned char>(master.colorChannels[1]) : g;
    const int blue = master.colorChannels[2] != -1 ? static_cast<unsigned char>(master.colorChannels[2]) : b;
    return static_cast<std::uint32_t>(((((alpha << 8) + static_cast<unsigned char>(red)) << 8) + static_cast<unsigned char>(green)) << 8) +
           static_cast<unsigned char>(blue);
  }

  struct AuraHook : CEffectPrim {
    Quads::Quad* AddQuad(Quads& job, std::uint32_t color, const vector3d& v1, const vector3d& v2, const vector3d& v3,
                         const vector3d& v4) {
      Quads::Quad& quad = job.quads[job.count++];
      quad.corners[0] = v1;
      quad.corners[1] = v2;
      quad.corners[2] = v3;
      quad.corners[3] = v4;
      quad.color = color;
      return &quad;
    }

    // RenderGroundFog's alpha for one of a slot's four positions (block 0: vecBPre, 1: vecBNow, 2: vecTPre, 3: vecTNow).
    static int FogAlpha(const EffectPrimitiveSlot& slot, int block, float y) {
      const char kind = slot.flag1[0];
      int alpha;
      const bool white250 = block == 0 ? kind <= GROUND_FOG_DOUBLE_BLUE
                                       : (kind <= GROUND_FOG_DOUBLE_BLUE || kind == GROUND_FOG_GRAY_WANDERING_GHOST);
      if (white250) {
        alpha = 250;
        if (y < -20.0f) alpha = static_cast<int>((y + 20.0f) * 25.0f + 250.0f);
      } else if (kind == GROUND_FOG_RISING_WHITE || kind == GROUND_FOG_RISING_SCATTERED) {
        alpha = 100;
        if (y > -10.0f) {
          alpha = static_cast<int>(150.0f - (y + 10.0f) * 15.0f);
        } else if (y < -40.0f) {
          alpha = 0;
        }
      } else if (block == 0 && kind == GROUND_FOG_GRAY_WANDERING_GHOST) {
        alpha = 250;
        if (y < -40.0f) alpha = static_cast<int>((y + 40.0f) * 25.0f + 250.0f);
      } else if (kind == GROUND_FOG_HORIZONTAL_DRIFT) {
        alpha = 255 - 2 * slot.flag1[1 + block];
      } else {
        alpha = 50;
        if (y < g_effectHoverLowerY) {
          alpha = static_cast<int>((y + g_effectIconRadius) * g_jupitelThunderStormHeightOffset + g_effectHoverBaseAlpha);
        }
        if (g_effectHoverUpperY < y) alpha = static_cast<int>(y * g_effectHoverAlphaScale);
      }
      return alpha < 0 ? 0 : alpha;
    }

    // RenderGroundFog's RenderTeiRect calls for one position, as quads.
    void FogQuads(Quads& job, const EffectPrimitiveSlot& slot, int block, const vector3d& v1, const vector3d& v2,
                  const vector3d& v3, const vector3d& v4) {
      const RagEffectScene& master = this->state.master->scene;
      const short alpha = static_cast<short>(FogAlpha(slot, block, v1.y));
      const char kind = slot.flag1[0];
      const auto add = [&](unsigned char r, unsigned char g, unsigned char b, int times) {
        for (int i = 0; i < times; ++i) this->AddQuad(job, TeiColor(master, alpha, r, g, b), v1, v2, v3, v4);
      };
      if (kind == GROUND_FOG_HORIZONTAL_DRIFT) {
        if (slot.flag1[5] == FACING_QUAD_PINK_RED) {
          add(250, 70, 100, 1);
        } else if (slot.flag1[5] == FACING_QUAD_YELLOW) {
          add(250, 250, 10, 1);
        } else {
          add(70, 120, 100, 1);
        }
      } else if (v1.y <= 0.0f) {
        if (kind == GROUND_FOG_DOUBLE_WHITE) {
          add(255, 255, 255, 2);
        } else if (kind == GROUND_FOG_DOUBLE_BLUE) {
          add(80, 80, 255, 2);
        } else if (kind == GROUND_FOG_YELLOW_GHOST) {
          add(255, 255, 55, 1);
        } else if (kind == GROUND_FOG_WHITE || kind == GROUND_FOG_RISING_WHITE) {
          add(255, 255, 255, 1);
        } else if (kind == GROUND_FOG_GRAY_WANDERING_GHOST) {
          if (block == 0) add(155, 155, 155, 1);  // the later positions draw nothing for this kind
        } else {
          add(70, 120, 100, 1);
        }
      }
    }

    void GroundFogQuads(Quads& job) {
      for (int ec = 0; ec < 4; ++ec) {
        const EffectPrimitiveSlot& slot = this->state.slots[ec];
        if (slot.life != 1) continue;
        ZeroVector3d vec1, vec2, vec3, vec4;
        vec1.x = slot.distance * g_cosTable[45];
        vec1.y = 0.0f;
        vec1.z = slot.distance * g_sinTable[45];
        vec2.x = slot.distance * g_cosTable[135];
        vec2.y = 0.0f;
        vec2.z = slot.distance * g_sinTable[135];
        vec3.x = slot.distance * g_cosTable[225];
        vec3.y = 0.0f;
        vec3.z = slot.distance * g_sinTable[225];
        vec4.x = slot.distance * g_cosTable[315];
        vec4.y = 0.0f;
        vec4.z = slot.distance * g_sinTable[315];
        this->Tei_TowardScreen(vec1, vec2, vec3, vec4, this->state.slots[0].alphaT, this->state.slots[1].alphaT);
        const vector3d* const positions[4] = {&slot.vecBPre, &slot.vecBNow, &slot.vecTPre, &slot.vecTNow};
        for (int block = 0; block < 4; ++block) {
          const vector3d& at = *positions[block];
          const vector3d v1{at.x + vec1.x, at.y + vec1.y, at.z + vec1.z};
          const vector3d v2{at.x + vec2.x, at.y + vec2.y, at.z + vec2.z};
          const vector3d v3{at.x + vec3.x, at.y + vec3.y, at.z + vec3.z};
          const vector3d v4{at.x + vec4.x, at.y + vec4.y, at.z + vec4.z};
          this->FogQuads(job, slot, block, v1, v2, v3, v4);
        }
      }
    }

    // RenderSizedSquare: stores each live slot's corners (as the original does) and returns false for the foreground
    // squares (extra 1), which run the original.
    bool SizedSquareQuads(Quads& job, std::uint32_t& destBlend) {
      if (this->state.size == SIZED_SQUARE_FOREGROUND_BLUE || this->state.size == SIZED_SQUARE_FOREGROUND_RED) return false;
      const RagEffectScene& master = this->state.master->scene;
      const bool alphaBlend =
          this->state.size == SIZED_SQUARE_WHITE_ALPHA_BLEND || this->state.size == SIZED_SQUARE_ROTATING_WHITE_ALPHA_BLEND;
      destBlend = static_cast<std::uint32_t>(master.colorChannels[3] != -1 ? master.colorChannels[3] : (alphaBlend ? 6 : 2));
      for (int ec = 0; ec < 4; ++ec) {
        EffectPrimitiveSlot& slot = this->state.slots[ec];
        if (slot.life != 1) continue;
        int Angle;
        if (this->state.size == SIZED_SQUARE_DOUBLE_WHITE || this->state.size >= SIZED_SQUARE_WHITE_ALPHA_BLEND)
          Angle = slot.rotStart;
        else if (this->state.size == SIZED_SQUARE_CONDITIONAL_ROTATION && slot.height[4] == LAND_PROTECTOR_FAST_SPIN)
          Angle = slot.rotStart;
        else if (this->state.size == SIZED_SQUARE_ROTATING_WHITE)
          Angle = slot.rotStart;
        else if (this->state.size != SIZED_SQUARE_ROTATING_WHITE_ALPHA_BLEND)
          Angle = ec * 23;
        else
          Angle = slot.rotStart;
        const float Rx = slot.distance * 0.1f * (g_sinTable[slot.riseAngle] + 1);
        vector3d* const corners[4] = {&slot.vecBPre, &slot.vecBNow, &slot.vecTNow, &slot.vecTPre};
        for (int i = 0; i < 4; ++i) {
          if (i > 0) {
            Angle += 90;
            if (Angle >= 360) Angle -= 360;
          }
          const float cs1 = g_cosTable[Angle];
          const float sn1 = g_sinTable[Angle];
          corners[i]->x = cs1 * (slot.distance * 0.8 + Rx);
          corners[i]->z = sn1 * (slot.distance * 0.8 + Rx);
          corners[i]->y = slot.height[0];
        }
        unsigned char r = 255, g = 255, b = 255;
        int times = 1;
        if (this->state.size == SIZED_SQUARE_DOUBLE_RED) {
          r = 255; g = 0; b = 0; times = 2;
        } else if (this->state.size == SIZED_SQUARE_CYAN) {
          r = 255; g = 255; b = 0;
        } else if (this->state.size == SIZED_SQUARE_ROTATING_BLUE) {
          r = 55; g = 55; b = 255;
        } else if (this->state.size == SIZED_SQUARE_ROTATING_SOFT_GREEN) {
          r = 105; g = 225; b = 105;
        } else if (this->state.size == SIZED_SQUARE_DOUBLE_WHITE) {
          times = 2;
        } else if (this->state.size == SIZED_SQUARE_GREEN) {
          r = 35; g = 255; b = 35;
        } else if (this->state.size == SIZED_SQUARE_PALE_BLUE) {
          r = 105; g = 105; b = 255;
        } else if (this->state.size == SIZED_SQUARE_BLUE) {
          r = 35; g = 35; b = 255;
        }
        for (int i = 0; i < times; ++i) {
          this->AddQuad(job, TeiColor(master, slot.alphaB, r, g, b), slot.vecBPre, slot.vecBNow, slot.vecTNow, slot.vecTPre);
        }
      }
      return true;
    }

    void VerifyAura(const Quads& job, int triangles, std::uint32_t destBlend, CTexture* texture, bool slotsSame) {
      ++g_checkedAuras;
      g_auraTriangles += static_cast<std::uint32_t>(g_captured.size());
      bool same = slotsSame && static_cast<int>(g_captured.size()) == triangles;
      for (int t = 0; same && t < triangles; ++t) {
        const Captured& c = g_captured[t];
        same = c.texture == texture && c.sourceBlend == 5 && c.destinationBlend == destBlend &&
               c.flags == static_cast<int>(this->state.renderFlag);
        for (int v = 0; same && v < 3; ++v) same = SameBits(c.vertices[v], job.vertices[job.indices[t * 3 + v]]);
      }
      if (!same && g_auraMismatches++ < 5) {
        g_host->Log("%s: verify: ground aura mismatch, prim type %d size %g: original %u triangles, batched %d, slots %s",
                    kName, this->state.count, this->state.size, static_cast<unsigned>(g_captured.size()), triangles,
                    slotsSame ? "same" : "differ");
      }
    }

    // Shared by both detours: `sized` picks RenderSizedSquare, else RenderGroundFog.
    void RenderAura(matrix& wtm, bool sized) {
      void (CEffectPrim::*const original)(matrix&) = sized ? g_renderSizedSquare : g_renderGroundFog;
      if (!OptimizeSwitch_Enabled()) return (this->*original)(wtm);
      if (g_verify) Report();
      const std::uint32_t flags = this->state.renderFlag;
      const bool unsortedQueue =
          (flags & RSF_ALPHA) && (flags & RSF_CUSTOM_BLEND) && ((flags & RSF_TOPMOST) || !(flags & RSF_NO_DEPTH));
      Quads job;
      std::memset(&job, 0, sizeof(job));
      std::uint32_t destBlend = 0;
      if (unsortedQueue) {
        if (sized) {
          if (!this->SizedSquareQuads(job, destBlend)) {
            ++g_auraFallbacks;
            return (this->*original)(wtm);
          }
        } else {
          const std::int32_t override = this->state.master->scene.colorChannels[3];
          destBlend = static_cast<std::uint32_t>(override != -1 ? override : 2);
          this->GroundFogQuads(job);
        }
      } else {
        ++g_auraFallbacks;
        return (this->*original)(wtm);
      }
      if (job.count == 0) return;

      Capture(job.project, wtm, this->placement.position);
      job.fog = CurrentFog();

      g_arena.Begin(g_renderer->frame);
      job.vertices = g_arena.Vertices(static_cast<std::size_t>(job.count) * 4);
      job.indices = g_arena.Indices(static_cast<std::size_t>(job.count) * 6);
      CTexture* const texture = this->state.textures[0];

      RenderCommand* command = g_renderer->AcquireCommand();
      command->vertices = job.vertices;
      command->vertexCount = 0;  // filled after the scene is rendered (FillQuads)
      command->indices = job.indices;
      command->indexCount = 0;
      command->texture = texture;
      command->textureMode = TEXTURE_MODE_MODULATE_COLOR_AND_ALPHA;
      command->sourceBlend = 5;
      command->destinationBlend = destBlend;
      job.command = command;

      if (g_verify) {
        unsigned char slots[sizeof(this->state.slots)];
        std::memcpy(slots, this->state.slots, sizeof(slots));
        g_captured.clear();
        g_capturing = true;
        (this->*original)(wtm);
        g_capturing = false;
        const bool slotsSame = std::memcmp(slots, this->state.slots, sizeof(slots)) == 0;
        int vertexCount = 0;
        const int triangles = BuildQuads(job, vertexCount);
        this->VerifyAura(job, triangles, destBlend, texture, slotsSame);
      }

      bool hit;
      job.reuse = Lookup(this, &job, job.KeySize(), hit, job.generation);
      g_renderer->Submit(command, static_cast<int>(flags));  // empty: Submit's depth fog runs in FillQuads
      if (hit) {
        Replay(*job.reuse, job.vertices, job.indices, command);
      } else if (g_viewDepth > 0) {
        g_pendingQuads.push_back(job);
      } else {
        FillQuads(job);
      }
    }
    void RenderGroundFogDetour(matrix& wtm) { this->RenderAura(wtm, false); }
    void RenderSizedSquareDetour(matrix& wtm) { this->RenderAura(wtm, true); }
  };

  struct PrimHook : CEffectPrim {
    // The colour, blend and texture V of the 10-argument RenderTeiRect, for this primitive (pw 0).
    void Palette(int& blend, unsigned char& red, unsigned char& green, unsigned char& blue, bool& faintAlpha, float& textureV) {
      blend = 2;
      red = 255;
      green = 255;
      blue = 255;
      faintAlpha = false;
      textureV = g_projectionDepthNumerator;
      switch (static_cast<int>(this->state.size)) {
        case TEI_RECT_WHITE_ALPHA_BLEND: blend = 6; break;
        case TEI_RECT_PALE_RED: red = 255; green = 175; blue = 175; break;
        case TEI_RECT_PALE_BLUE_ALPHA_BLEND: red = 195; green = 195; blue = 255; blend = 6; break;
        case TEI_RECT_FAINT_WHITE_ALPHA_BLEND: faintAlpha = true; blend = 6; break;
        case TEI_RECT_SOFT_BLUE: red = 100; green = 100; blue = 255; break;
        case TEI_RECT_SOFT_RED: red = 255; green = 100; blue = 100; break;
        case TEI_RECT_SOFT_GREEN: red = 100; green = 255; blue = 100; break;
        case TEI_RECT_PALE_YELLOW: red = 255; green = 255; blue = 170; break;
        case TEI_RECT_MUTED_GREEN: red = 140; green = 210; blue = 140; break;
        case TEI_RECT_ROSE_PINK: red = 255; green = 89; blue = 182; break;
        case TEI_RECT_LAVENDER_BLUE: red = 170; green = 170; blue = 255; break;
        case TEI_RECT_DARK_GRAY_ALPHA_BLEND: red = 50; green = 50; blue = 50; blend = 6; break;
        case TEI_RECT_MAGENTA_ALPHA_BLEND: red = 255; green = 50; blue = 255; blend = 6; break;
        case TEI_RECT_BLUE_ALPHA_BLEND: red = 120; green = 120; blue = 255; blend = 6; break;
        case TEI_RECT_BRIGHT_GREEN: red = 10; green = 255; blue = 10; break;
        case TEI_RECT_LIME_GREEN: red = 20; green = 255; blue = 20; break;
        case TEI_RECT_BLUE: red = 0; green = 0; blue = 255; break;
        case TEI_RECT_RED: red = 255; green = 0; blue = 0; break;
        case TEI_RECT_GREEN: red = 0; green = 255; blue = 0; break;
        case TEI_RECT_YELLOW: red = 255; green = 255; blue = 0; break;
        case TEI_RECT_MAGENTA: red = 255; green = 0; blue = 255; break;
        case TEI_RECT_CYAN: red = 0; green = 255; blue = 255; break;
        case TEI_RECT_STEEL_BLUE_ALPHA_BLEND: red = 41; green = 94; blue = 188; blend = 6; break;
        case TEI_RECT_DARK_BLUE: red = 10; green = 66; blue = 114; break;
        case TEI_RECT_CERULEAN: red = 35; green = 146; blue = 185; break;
        case TEI_RECT_LIGHT_BLUE: red = 164; green = 205; blue = 254; break;
        case TEI_RECT_SKY_BLUE: red = 84; green = 169; blue = 205; break;
        case TEI_RECT_BLUE_VIOLET: red = 108; green = 26; blue = 255; break;
        case TEI_RECT_YELLOW_GREEN: red = 177; green = 255; blue = 58; break;
        case TEI_RECT_DEEP_VIOLET: red = 85; green = 30; blue = 185; break;
        case TEI_RECT_PEACH: red = 244; green = 187; blue = 124; break;
        case TEI_RECT_BLACK_ALPHA_BLEND: red = green = blue = 0; blend = 6; break;
        case TEI_RECT_VIVID_BLUE: red = 70; green = 70; blue = 255; break;
        case TEI_RECT_DEEP_BLUE: red = 30; green = 30; blue = 255; break;
        case TEI_RECT_CHARCOAL_ALPHA_BLEND: red = 43; green = 40; blue = 46; blend = 6; break;
        case TEI_RECT_SEA_GREEN_ALPHA_BLEND: red = 125; green = 182; blue = 160; blend = 6; break;
        case TEI_RECT_BRICK_RED_ALPHA_BLEND: red = 180; green = 55; blue = 30; blend = 6; break;
        case TEI_RECT_AZURE: red = 65; green = 141; blue = 231; break;
        case TEI_RECT_RUST_RED: red = 164; green = 47; blue = 29; break;
        case TEI_RECT_DARK_GOLD: red = 172; green = 154; blue = 56; break;
        case TEI_RECT_MAROON: red = 80; green = 20; blue = 20; break;
        case TEI_RECT_COPPER: red = 200; green = 130; blue = 84; break;
        case TEI_RECT_AMBER: red = 255; green = 198; blue = 91; break;
        case TEI_RECT_ICE_WHITE_CROPPED: red = 250; green = 250; blue = 255; textureV = 0.9f; blend = 6; break;
        default: break;
      }
    }

    // Copies what the circle is made of; false when the original must run.
    bool Snapshot(const matrix& wtm, Circle& circle, std::uint32_t& destBlendOut) {
      for (int ec = 0; ec < 4; ++ec) {
        if (this->state.slots[ec].life == 1 && this->state.slots[ec].fullDisplayAngle / 20 <= 0) return false;
      }
      int blend;
      unsigned char red, green, blue;
      bool faintAlpha;
      this->Palette(blend, red, green, blue, faintAlpha, circle.textureV);
      circle.fog = CurrentFog();
      const RagEffectScene& master = this->state.master->scene;
      const int finalRed = master.colorChannels[0] != -1 ? static_cast<unsigned char>(master.colorChannels[0]) : red;
      const int finalGreen = master.colorChannels[1] != -1 ? static_cast<unsigned char>(master.colorChannels[1]) : green;
      const int finalBlue = master.colorChannels[2] != -1 ? static_cast<unsigned char>(master.colorChannels[2]) : blue;
      destBlendOut = static_cast<std::uint32_t>(master.colorChannels[3] != -1 ? master.colorChannels[3] : blend);

      Capture(circle.project, wtm, this->placement.position);

      circle.ringCount = 0;
      circle.maxVertices = 0;
      for (int ec = 0; ec < 4; ++ec) {
        const EffectPrimitiveSlot& slot = this->state.slots[ec];
        if (slot.life != 1) continue;
        Circle::Ring& ring = circle.rings[circle.ringCount++];
        const int alpha = faintAlpha ? 80 : slot.alphaB;
        ring.color = (((((static_cast<std::uint32_t>(alpha) << 8) + static_cast<unsigned char>(finalRed)) << 8) +
                       static_cast<unsigned char>(finalGreen))
                      << 8) +
                     static_cast<unsigned char>(finalBlue);
        ring.fullDisplayAngle = slot.fullDisplayAngle;
        ring.rotStart = slot.rotStart;
        ring.riseAngle = slot.riseAngle;
        ring.maxHeight = slot.maxHeight;
        ring.distance = slot.distance;
        std::memcpy(ring.height, slot.height, sizeof(ring.height));
        circle.maxVertices += (Points(slot.fullDisplayAngle) - 1) * 4;
      }
      circle.maxVertices = std::min(circle.maxVertices, kMaxTriangles * 4);  // at most 4 new vertices per triangle
      return true;
    }

    void Verify(const Circle& circle, int triangles, std::uint32_t destBlend, CTexture* texture) {
      ++g_checkedCircles;
      g_checkedTriangles += static_cast<std::uint32_t>(g_captured.size());
      bool same = static_cast<int>(g_captured.size()) == triangles;
      for (int t = 0; same && t < triangles; ++t) {
        const Captured& c = g_captured[t];
        same = c.texture == texture && c.sourceBlend == 5 && c.destinationBlend == destBlend &&
               c.flags == static_cast<int>(this->state.renderFlag);
        for (int v = 0; same && v < 3; ++v) same = SameBits(c.vertices[v], circle.vertices[circle.indices[t * 3 + v]]);
      }
      if (!same && g_mismatches++ == 0) {
        g_host->Log("%s: verify: mismatch, prim type %d: original %u triangles, batched %d", kName, this->state.count,
                    static_cast<unsigned>(g_captured.size()), triangles);
      }
    }

    void Render3DCastingDetour(matrix& wtm) {
      if (!OptimizeSwitch_Enabled()) return (this->*g_render3DCasting)(wtm);
      if (g_verify) Report();
      const std::uint32_t flags = this->state.renderFlag;
      const bool unsortedQueue =
          (flags & RSF_ALPHA) && (flags & RSF_CUSTOM_BLEND) && ((flags & RSF_TOPMOST) || !(flags & RSF_NO_DEPTH));
      Circle circle;
      std::memset(&circle, 0, sizeof(circle));  // the reuse key compares its bytes, padding included
      std::uint32_t destBlend = 0;
      if (!unsortedQueue || !this->Snapshot(wtm, circle, destBlend)) {
        ++g_fallbacks;
        (this->*g_render3DCasting)(wtm);
        return;
      }
      if (circle.ringCount == 0) return;

      g_arena.Begin(g_renderer->frame);
      circle.vertices = g_arena.Vertices(static_cast<std::size_t>(circle.maxVertices));
      // Each four-vertex segment emits at most two triangles.
      circle.indices = g_arena.Indices(static_cast<std::size_t>(std::min(kMaxTriangles, circle.maxVertices / 2)) * 3);
      CTexture* const texture = this->state.textures[0];

      RenderCommand* command = g_renderer->AcquireCommand();
      command->vertices = circle.vertices;
      command->vertexCount = 0;  // filled after the scene is rendered (Fill)
      command->indices = circle.indices;
      command->indexCount = 0;
      command->texture = texture;
      command->textureMode = TEXTURE_MODE_MODULATE_COLOR_AND_ALPHA;
      command->sourceBlend = 5;
      command->destinationBlend = destBlend;
      circle.command = command;

      if (g_verify) {
        g_captured.clear();
        g_capturing = true;
        (this->*g_render3DCasting)(wtm);
        g_capturing = false;
        int vertexCount = 0;
        const int triangles = Build(circle, vertexCount);
        this->Verify(circle, triangles, destBlend, texture);
      }

      bool hit;
      circle.reuse = Lookup(this, &circle, circle.KeySize(), hit, circle.generation);
      g_renderer->Submit(command, static_cast<int>(flags));  // empty: Submit's depth fog runs in Fill
      if (hit) {
        Replay(*circle.reuse, circle.vertices, circle.indices, command);
      } else if (g_viewDepth > 0) {
        g_pending.push_back(circle);
      } else {
        Fill(circle);
      }
    }
  };
}

// A world snapshot reads command sizes and vertices before DrawMiniMapNumber.
// Join only when a consumer actually needs the finished geometry this early.
RO_PLUGIN_EXPORT void BatchedCastingCircles_FinishGeometry() {
  FinishCircles();
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  char flag[4] = {};
  g_verify = GetEnvironmentVariableA("RENDERCASTING_VERIFY", flag, sizeof(flag)) && flag[0] == '1';
  g_cull = !g_verify;
  if (!ro::Hook(host, &CEffectPrim::Render3DCasting, &PrimHook::Render3DCastingDetour, g_render3DCasting, kName) ||
      !ro::HookVirtual<&CView::Render>(host, &ViewHook::RenderDetour, g_viewRender, kName) ||
      !ro::Hook(host, &CGameMode::DrawMiniMapNumber, &GameModeHook::DrawMiniMapNumberDetour, g_drawMiniMapNumber, kName) ||
      !ro::Hook(host, &CEffectPrim::RenderGroundFog, &AuraHook::RenderGroundFogDetour, g_renderGroundFog, kName) ||
      !ro::Hook(host, &CEffectPrim::RenderSizedSquare, &AuraHook::RenderSizedSquareDetour, g_renderSizedSquare, kName)) {
    return false;
  }
  if (g_verify &&
      !ro::Hook(host, &CRenderer::SubmitTriangle, &RendererHook::SubmitTriangleDetour, g_submitTriangle, kName)) {
    return false;
  }
  if (g_verify) host->Log("%s: verifying against the original", kName);
  return true;
}
