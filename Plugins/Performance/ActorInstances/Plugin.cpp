// Every player with a robe re-derives the robe's appearance each frame in SpriteLayerRenderer::DrawRobe, twice (behind
// and on top of the body): CSession::GetRobeSprName and GetRobeActName build the file names through
// EquipmentResourceMgr::GetRobeResourceName (string formatting, a Lua table lookup for the robe's name and an archive
// lookup with ResourceMgr::Exists), and CSession::IsTopLayerRobe asks Lua's IsTopLayer. The answers depend only on
// their arguments: the robe tables are loaded once at start and the game's archives do not change while it runs.
//
// - CSession::GetRobeSprName / GetRobeActName (hooked): the name is kept per (job, sex, robe, riding, costume job,
//   unused) and returned again for the same arguments; the first call for a key runs the original.
// - CSession::IsTopLayerRobe (hooked): the answer is kept per robe (-1 resolves to the session's robe first, as the
//   original does).
// The sprite and action are still loaded through ResourceMgr::Load and every quad goes through the original queue
// (QueueQuad, DrawQueuedLayers), so layer order and picking are unchanged.
//
// Character layer quads: SpriteLayerRenderer::Render (hooked) marks the player it draws; CRenderObject::DrawQuad
// (hooked) then builds that player's upright atlas quads itself from a per (actor, layer depth) cache of the vertex
// block. Each call still asks SpriteAtlas::Find (else Insert) for the texture and UVs, so the atlas keeps the page
// alive and may move the image; only what changed since the last frame is rebuilt: UVs, colour, and depth (the two
// RhwToDepth divisions); positions are four SSE lanes added to the quad's corners, exactly the original's
// `corner + 0.5f`. The primitive is submitted through CRenderer::Submit with the original's blends and flags, from
// inside DrawQuad, so the transparent queues, depth sorting, fog alpha and the shadow plugins' DrawQuad/Submit hooks
// (plugins initialise in name order, so RealTimeShadows hooks DrawQuad after this one and wraps it; no plugin named
// before ActorInstances hooks DrawQuad, so not calling the original skips none) see the same draw. Rotated or
// flipped quads (angle != 0: screen shake, rotated cells), images with their own texture, quads drawn outside
// SpriteLayerRenderer::Render and every other actor go to the original. The cache is only a memo: every input
// (image, palette, UVs, colour, rhw; the layer depth is in the key) is compared before reuse, so a stale or shared
// entry costs a rebuild, never a wrong draw. It keeps
// no game pointer it reads later: image and palette are only compared with the current call's, the texture comes
// from the atlas each time. Entries unused for a few seconds of frames are dropped.
// OptimizeSwitch off: every call goes to the original; a new OptimizeSwitch generation drops what was kept.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Client/Session/Session.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Sprites/SpriteLayerDrawing.h"
#include "Render/Primitives/RenderPrimitive.h"
#include "Render/Primitives/SpriteQuad.h"
#include "Render/Primitives/TextureQuad.h"
#include "Render/Renderer.h"
#include "Render/Textures/SpriteAtlas.h"

#include <emmintrin.h>

#include <bit>
#include <cstdint>
#include <iterator>
#include <string>
#include <unordered_map>

namespace {
  constexpr const char* kName = "ActorInstances";

  std::string (CSession::*g_robeSprName)(int, int, int, int, unsigned char, int);
  std::string (CSession::*g_robeActName)(int, int, int, int, unsigned char, int);
  bool (CSession::*g_isTopLayerRobe)(int);

  struct RobeKey {
    int job, unused, sex, robe, costumeJob;
    unsigned char riding;
    bool operator==(const RobeKey& o) const {
      return job == o.job && unused == o.unused && sex == o.sex && robe == o.robe && costumeJob == o.costumeJob && riding == o.riding;
    }
  };
  struct RobeKeyHash {
    std::size_t operator()(const RobeKey& k) const {
      std::size_t h = static_cast<std::size_t>(k.job) * 0x9E3779B1u;
      h ^= static_cast<std::size_t>(k.robe) * 0x85EBCA77u + (h << 6) + (h >> 2);
      h ^= static_cast<std::size_t>(k.costumeJob) * 0xC2B2AE3Du + (h << 6) + (h >> 2);
      h ^= static_cast<std::size_t>(k.sex) << 1 ^ k.riding ^ static_cast<std::size_t>(k.unused) * 31u;
      return h;
    }
  };

  std::unordered_map<RobeKey, std::string, RobeKeyHash> g_sprNames, g_actNames;
  std::unordered_map<int, bool> g_topLayer;
  std::uint32_t g_generation;

  void (SpriteLayerRenderer::*g_renderLayers)(const float*, int, char);
  void (CRenderObject::*g_drawQuad)(const SpriteQuad&, const std::uint32_t*, int, float, float, int);

  // The vertex block of one layer quad as last submitted, and what it was built from.
  struct alignas(16) QuadEntry {
    __m128 high[4];  // per vertex: diffuse, specular, u, v
    __m128 depthTop, depthBottom;  // z, rhw, z, rhw
    const SpriteRleImage* image;  // compared only, never read
    const std::uint32_t* palette;
    float u0, v0, u1, v1;  // final UVs, including the 0xD77B palette adjustment
    float topRhw, bottomRhw;
    std::uint32_t color;
    unsigned lastFrame;
  };

  constexpr int kMaxDepth = 32;             // DrawQueuedLayers' index: one per queued layer
  constexpr unsigned kStaleFrames = 600;    // entries of actors not drawn for this many frames are dropped
  constexpr std::size_t kMaxEntries = 1 << 16;
  std::unordered_map<std::uint64_t, QuadEntry> g_quads;
  const CRenderObject* g_layerOwner;  // the player SpriteLayerRenderer::Render is drawing, main thread only
  unsigned g_pruneFrame;

  bool Active() {
    if (!OptimizeSwitch_Enabled()) return false;
    const std::uint32_t generation = OptimizeSwitch_Generation();
    if (generation != g_generation) {
      g_generation = generation;
      g_sprNames.clear();
      g_actNames.clear();
      g_topLayer.clear();
      g_quads.clear();
    }
    return true;
  }

  void Prune(unsigned frame) {
    if (frame - g_pruneFrame < kStaleFrames && g_quads.size() < kMaxEntries) return;
    g_pruneFrame = frame;
    if (g_quads.size() >= kMaxEntries) {
      g_quads.clear();
      return;
    }
    for (auto it = g_quads.begin(); it != g_quads.end();) {
      it = frame - it->second.lastFrame >= kStaleFrames ? g_quads.erase(it) : std::next(it);
    }
  }

  struct LayerHook : SpriteLayerRenderer {
    void RenderDetour(const float* matrix, int blendMode, char blendVariant) {
      const CRenderObject* previous = g_layerOwner;
      g_layerOwner = Active() ? this->pc : nullptr;
      if (g_layerOwner) Prune(g_renderer->frame);
      (this->*g_renderLayers)(matrix, blendMode, blendVariant);
      g_layerOwner = previous;
    }
  };

  struct RenderObjectHook : CRenderObject {
    void DrawQuadDetour(const SpriteQuad& quad, const std::uint32_t* palette, int blend, float offsetX, float offsetY, int depthOffset) {
      const SpriteRleImage* image = quad.image;
      if (this != g_layerOwner || quad.angle != 0.0f || !image || image->surface || !palette ||
          static_cast<unsigned>(depthOffset) >= static_cast<unsigned>(kMaxDepth) || !Active()) {
        (this->*g_drawQuad)(quad, palette, blend, offsetX, offsetY, depthOffset);
        return;
      }

      // The atlas lookup every frame, as the original: it stamps the record and page as used and may move the image.
      SpriteAtlasRecord record{};
      CTexture* texture = g_renderer->atlas.Find(image, palette, record);
      if (!texture) texture = g_renderer->atlas.Insert(image, palette, record);

      const std::uint64_t key = (this->identity << 5) | static_cast<std::uint64_t>(depthOffset);
      auto [it, created] = g_quads.try_emplace(key);
      QuadEntry& e = it->second;
      const bool rebuild = created || e.image != image || e.palette != palette;
      const float u1 = *palette == 0xD77B ? record.u1 - 0.002f : record.u1;
      if (rebuild || e.u0 != record.u0 || e.v0 != record.v0 || e.u1 != u1 || e.v1 != record.v1 || e.color != quad.color) {
        e.image = image;
        e.palette = palette;
        e.u0 = record.u0;
        e.v0 = record.v0;
        e.u1 = u1;
        e.v1 = record.v1;
        e.color = quad.color;
        const float colorBits = std::bit_cast<float>(quad.color);
        const float specularBits = std::bit_cast<float>(0xFF000000u);
        e.high[0] = _mm_setr_ps(colorBits, specularBits, record.u0, record.v0);
        e.high[1] = _mm_setr_ps(colorBits, specularBits, u1, record.v0);
        e.high[2] = _mm_setr_ps(colorBits, specularBits, record.u0, record.v1);
        e.high[3] = _mm_setr_ps(colorBits, specularBits, u1, record.v1);
      }
      // depthOffset is part of the key, so only the quad's own rhw can change the depth.
      if (rebuild || e.topRhw != quad.topRhw || e.bottomRhw != quad.bottomRhw) {
        e.topRhw = quad.topRhw;
        e.bottomRhw = quad.bottomRhw;
        const double rhwBias = depthOffset * 0.0002;
        const double depthBias = depthOffset * 0.000001;
        const float bottomRhw = static_cast<float>(rhwBias + quad.bottomRhw);
        const float topRhw = static_cast<float>(quad.topRhw + rhwBias);
        const float bottomZ = RhwToDepth(static_cast<float>(depthBias + quad.bottomRhw));
        const float topZ = RhwToDepth(static_cast<float>(quad.topRhw + depthBias));
        e.depthTop = _mm_setr_ps(topZ, topRhw, topZ, topRhw);
        e.depthBottom = _mm_setr_ps(bottomZ, bottomRhw, bottomZ, bottomRhw);
      }
      e.lastFrame = g_renderer->frame;

      RenderPrimitive* primitive = g_renderer->AcquirePrimitive();
      primitive->texture = texture;
      // SpriteQuad starts top, left, bottom, right: one add gives every corner's `+ 0.5f`.
      const __m128 corners = _mm_add_ps(_mm_loadu_ps(&quad.top), _mm_set1_ps(0.5f));
      float* out = &primitive->quad[0].x;
      _mm_storeu_ps(out + 0, _mm_movelh_ps(_mm_shuffle_ps(corners, corners, _MM_SHUFFLE(0, 0, 0, 1)), e.depthTop));
      _mm_storeu_ps(out + 4, e.high[0]);
      _mm_storeu_ps(out + 8, _mm_movelh_ps(_mm_shuffle_ps(corners, corners, _MM_SHUFFLE(0, 0, 0, 3)), e.depthTop));
      _mm_storeu_ps(out + 12, e.high[1]);
      _mm_storeu_ps(out + 16, _mm_movelh_ps(_mm_shuffle_ps(corners, corners, _MM_SHUFFLE(0, 0, 2, 1)), e.depthBottom));
      _mm_storeu_ps(out + 20, e.high[2]);
      _mm_storeu_ps(out + 24, _mm_movelh_ps(_mm_shuffle_ps(corners, corners, _MM_SHUFFLE(0, 0, 2, 3)), e.depthBottom));
      _mm_storeu_ps(out + 28, e.high[3]);

      primitive->sourceBlend = 5;
      primitive->destinationBlend = blend != 5 ? 6 : 2;
      blend |= this->blendFlags;
      primitive->depthTest = g_renderer->twoPass != 1;
      g_renderer->Submit(primitive, blend);
    }
  };

  struct SessionHook : CSession {
    std::string Named(std::unordered_map<RobeKey, std::string, RobeKeyHash>& cache, std::string (CSession::*original)(int, int, int, int, unsigned char, int),
                      int job, int unused, int sex, int robe, unsigned char riding, int costumeJob) {
      if (!Active()) return (this->*original)(job, unused, sex, robe, riding, costumeJob);
      const RobeKey key{job, unused, sex, robe, costumeJob, riding};
      const auto found = cache.find(key);
      if (found != cache.end()) return found->second;
      return cache.emplace(key, (this->*original)(job, unused, sex, robe, riding, costumeJob)).first->second;
    }

    std::string GetRobeSprNameDetour(int job, int unused, int sex, int robe, unsigned char riding, int costumeJob) {
      return Named(g_sprNames, g_robeSprName, job, unused, sex, robe, riding, costumeJob);
    }

    std::string GetRobeActNameDetour(int job, int unused, int sex, int robe, unsigned char riding, int costumeJob) {
      return Named(g_actNames, g_robeActName, job, unused, sex, robe, riding, costumeJob);
    }

    bool IsTopLayerRobeDetour(int robe) {
      if (!Active() || !this->m_hotkeyScript) return (this->*g_isTopLayerRobe)(robe);
      const int resolved = robe == -1 ? this->m_robe : robe;
      const auto found = g_topLayer.find(resolved);
      if (found != g_topLayer.end()) return found->second;
      const bool top = (this->*g_isTopLayerRobe)(resolved);
      g_topLayer.emplace(resolved, top);
      return top;
    }
  };
}

namespace {
  void ResetCaches() {
    g_sprNames.clear();
    g_actNames.clear();
    g_topLayer.clear();
    g_quads.clear();
    g_generation = 0;
    g_layerOwner = nullptr;
    g_pruneFrame = 0;
  }
}

// Only the hooks remain; the robe names and quad memos (exe pointers only compared, never read) are freed.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) { ResetCaches(); }

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  ResetCaches();
  host->Log("%s: robe appearance kept per robe and character look; character layer quads kept per actor and layer", kName);
  return ro::Hook(host, &CSession::GetRobeSprName, &SessionHook::GetRobeSprNameDetour, g_robeSprName, kName) &&
         ro::Hook(host, &CSession::GetRobeActName, &SessionHook::GetRobeActNameDetour, g_robeActName, kName) &&
         ro::Hook(host, &CSession::IsTopLayerRobe, &SessionHook::IsTopLayerRobeDetour, g_isTopLayerRobe, kName) &&
         ro::Hook(host, &SpriteLayerRenderer::Render, &LayerHook::RenderDetour, g_renderLayers, kName) &&
         ro::Hook(host, &CRenderObject::DrawQuad, &RenderObjectHook::DrawQuadDetour, g_drawQuad, kName);
}
