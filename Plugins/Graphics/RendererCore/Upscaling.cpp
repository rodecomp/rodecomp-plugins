#include "Upscaling.h"
#include <algorithm>
#include <atomic>
#include <intrin.h>

namespace {
  constexpr unsigned long long kBudget = 128ull << 20;
  constexpr std::size_t kMaxPages = 256;
  constexpr UINT kMaxSource = 2048;
  constexpr unsigned kKeepFrames = 120, kSweepFrames = 60;

  std::atomic<SpriteScaler> g_scaler{SpriteScaler::Sharp};
  std::atomic<unsigned> g_magnify{0};  // bit 0 sprites, bit 1 scenery
  HMODULE g_owner;                     // RendererCore_RemoveAll puts the defaults back for it

  // As a video memory allocation: whole 64 KB pages.
  unsigned long long Bytes(const GpuResource& image) {
    return (4ull * image.width * image.height + 65535) & ~65535ull;
  }
}

void RendererCore_SetMagnification(bool sprites, bool world, SpriteScaler scaler) {
  g_scaler.store(scaler, std::memory_order_relaxed);
  g_magnify.store((sprites ? 1u : 0u) | (world ? 2u : 0u), std::memory_order_relaxed);
  g_owner = CallerCore(_ReturnAddress());
}

Magnification CurrentMagnification() {
  const unsigned magnify = g_magnify.load(std::memory_order_relaxed);
  return {(magnify & 1) != 0, (magnify & 2) != 0, g_scaler.load(std::memory_order_relaxed)};
}

MagnifyFilter MagnifyStage(const Magnification& settings, RendererStage stage, bool depthTest) {
  switch (stage) {
    case RendererStageOpaque:
    case RendererStageGround:
    case RendererStageAuxiliary: return settings.world ? MagnifySmooth : MagnifyNone;
    case RendererStageSorted: return settings.sprites ? MagnifySharp : MagnifyNone;
    // The interface is drawn in this stage too, without a depth test.
    case RendererStageAlpha: return settings.sprites && depthTest ? MagnifySharp : MagnifyNone;
    default: return MagnifyNone;
  }
}

void ForgetMagnificationOf(HMODULE owner) {
  if (g_owner != owner) return;
  g_scaler.store(SpriteScaler::Sharp, std::memory_order_relaxed);
  g_magnify.store(0, std::memory_order_relaxed);
  g_owner = nullptr;
}

void SpriteScaling::Drop(Entry& entry) {
  m_bytes -= Bytes(*entry.image);
  m_passes.ReleaseScaleTarget(entry.image);
}

void SpriteScaling::Release() {
  for (auto& page : m_pages) Drop(page.second);
  m_pages.clear();
  for (auto*& work : m_work) {
    if (work) m_passes.ReleaseScaleTarget(work);
    work = nullptr;
  }
}

void SpriteScaling::Redraw() {
  m_failed = false;
  for (auto& page : m_pages) page.second.dirty = true;
}

void SpriteScaling::BeginFrame() {
  ++m_frame;
  const Magnification settings = CurrentMagnification();
  m_sprites = settings.sprites;
  m_world = settings.world;
  const auto next = m_sprites ? settings.scaler : SpriteScaler::Sharp;
  if (next != m_scaler) {
    m_scaler = next;
    if (next == SpriteScaler::Sharp) Release();
    Redraw();
  }
  if (m_pages.empty() || m_frame % kSweepFrames) return;
  for (auto it = m_pages.begin(); it != m_pages.end();) {
    if (m_frame - it->second.lastFrame <= kKeepFrames) { ++it; continue; }
    Drop(it->second);
    it = m_pages.erase(it);
  }
}

MagnifyFilter SpriteScaling::Filter(RendererStage stage, std::uint32_t key) const {
  if (key & keyTextureTarget) return MagnifyNone;
  return MagnifyStage({m_sprites, m_world, m_scaler}, stage, (key & keyZEnable) != 0);
}

void SpriteScaling::Changed(const GpuResource& source) {
  if (m_pages.empty()) return;
  const auto it = m_pages.find(&source);
  if (it != m_pages.end()) it->second.dirty = true;
}

void SpriteScaling::Retired(const GpuResource& source) {
  if (m_pages.empty()) return;
  const auto it = m_pages.find(&source);
  if (it == m_pages.end()) return;
  Drop(it->second);
  m_pages.erase(it);
}

GpuResource* SpriteScaling::Page(GpuResource& source) {
  if (!Enlarging() || m_failed || source.renderTarget) return nullptr;
  const UINT w = source.width, h = source.height;
  auto it = m_pages.find(&source);
  if (it != m_pages.end()) {
    it->second.lastFrame = m_frame;
    if (!it->second.dirty) return it->second.image;
  }
  const bool xbr = m_scaler == SpriteScaler::Xbrz;
  if (!w || !h || w > kMaxSource || h > kMaxSource || !m_passes.RoomForPasses(xbr ? 2 : 5)) return nullptr;
  if (!m_passes.PrepareScaler(m_scaler)) {
    LogRenderer("RendererCore: sprite scaling is unavailable, using sharp bilinear");
    m_failed = true;
    return nullptr;
  }
  for (unsigned i = 0; i < (xbr ? 1u : 3u); ++i) {
    auto*& work = m_work[i];
    if (work && work->width >= w && work->height >= h) continue;
    const UINT width = std::max(w, work ? work->width : 0), height = std::max(h, work ? work->height : 0);
    if (work) m_passes.ReleaseScaleTarget(work);
    work = m_passes.CreateScaleTarget(width, height);
    if (!work) return nullptr;
  }
  if (it == m_pages.end()) {
    if (m_pages.size() >= kMaxPages || m_bytes + 36ull * w * h > kBudget) return nullptr;
    GpuResource* image = m_passes.CreateScaleTarget(3 * w, 3 * h);
    if (!image) return nullptr;
    m_bytes += Bytes(*image);
    it = m_pages.emplace(&source, Entry{image, m_frame, true}).first;
  }
  GpuResource& page = *it->second.image;
  GpuResource& a = *m_work[0];
  const auto run = [&](ScalePass pass, GpuResource& input, GpuResource& second, GpuResource& output, UINT scale) {
    m_passes.RunScalePass(pass, input, second, output, scale * w, scale * h, w, h);
  };
  if (xbr) {
    run(ScalePass::XbrCorners, source, source, a, 1);
    run(ScalePass::XbrOutput, source, a, page, 3);
  } else {
    GpuResource& b = *m_work[1];
    GpuResource& c = *m_work[2];
    run(ScalePass::Metric, source, source, a, 1);
    run(ScalePass::Strength, a, a, b, 1);
    run(ScalePass::Junctions, b, a, c, 1);
    run(ScalePass::Tags, c, c, a, 1);
    run(ScalePass::ScaleOutput, a, source, page, 3);
  }
  it->second.dirty = false;
  return &page;
}
