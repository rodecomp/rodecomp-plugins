// Magnified sprites and scenery (Upscaling.h) on the game's own DirectX 7 renderer. It has no shaders, so enlarged textures
// are made on the processor (ScaleCpu.h), kept, and bound in place of the game's for the draws the filters apply to.
// Nothing is created and every draw is the game's while magnification is off.
// - CRendererDX7::FlushRenderList, DrawOpaqueQueues, DrawMultiTextureQueue and DrawAlphaQueues (hooked) say which stage a
//   draw belongs to; the queues inlined between them follow from the order. FlushRenderList is also once per frame.
// - CRendererDX7::DrawPrimitive, DrawLightmappedPrimitive and DrawMultiTexturePrimitive (hooked) bind the enlarged texture
//   and, after the draw, what was bound: boundTexture, the game's cache of it, stays true.
// - CTextureDX7's functions that write pixels (hooked) mark the part they wrote as old. Create and the destructor (hooked)
//   end the enlarged copies. Textures are also made on the map-loading thread.
// - DeviceOwnerDX7::Close (hooked) releases everything before the device goes; RestoreLostSurfaces and RestoreAllSurfaces
//   (hooked) note which copies lost their pixels.
//
// The shaders fade into the game's own sampling near 1:1 for every pixel; here a draw as a whole is magnified or not.
// d3d.h (DirectX 7) and d3d9.h cannot share a file.
#include "RoPlugin.h"
#include "ScaleCpu.h"
#include "Upscaling.h"

#include "Render/DX7/DeviceOwnerDX7.h"
#include "Render/DX7/RendererDX7.h"
#include "Render/DX7/TextureDX7.h"

#include <array>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace {
  using scalecpu::Box;
  using scalecpu::Filter;
  using scalecpu::Texel;

  constexpr const char* kName = "RendererCore";
  constexpr std::size_t kBudget = 128u << 20;  // DirectDraw keeps as much again in system memory
  constexpr std::size_t kMaxPages = 256;
  constexpr unsigned kKeepFrames = 120, kSweepFrames = 60, kRetryFrames = 120;
  constexpr int kTile = 32;                    // cells a side; the smallest cell of a sprite atlas page
  constexpr int kRun = 4;                      // tiles made before the clock is read again
  constexpr long long kFrameMicroseconds = 3000;
  // A texture written as a whole this often (a movie) is drawn as the game does until it rests.
  constexpr unsigned kBusyChanges = 4, kBusyFrames = 30;
  // Squared texels per pixel where the shaders are half way between the game's sampling and the filter.
  constexpr float kMagnified = 0.722f;
  constexpr std::uint16_t kColorKey565 = 0xF81F;  // CTextureDX7::Create

  // An enlarged copy of a texture.
  struct Page {
    IDirectDrawSurface7* surface = nullptr;
    Box cells{};  // the whole original
    Filter filter{};
    int scale = 0, levels = 1, columns = 0;
    unsigned retryFrame = 0;  // does not fit the device or the budget: drawn as the game does until then
    bool wrap = false, packed = false, keyed = false, levelsOld = false;
    std::vector<std::uint8_t> old;  // by tile: has to be made again
    std::size_t bytes = 0;
    unsigned lastFrame = 0, checkedFrame = 0;
  };

  // Of one texture: sprites and scenery, each for clamped and repeated coordinates.
  struct Copies {
    std::array<Page, 4> pages;
    unsigned changedFrame = 0, changes = 0;
  };
  constexpr unsigned PageIndex(bool smooth, bool wrap) { return (smooth ? 2 : 0) + (wrap ? 1 : 0); }

  std::mutex g_lock;  // everything to g_late
  std::unordered_map<const CTextureDX7*, Copies> g_copies;
  std::atomic<bool> g_tracking{false};  // g_copies is not empty
  scalecpu::Workspace g_work;
  std::vector<Texel> g_enlarged;
  std::size_t g_bytes, g_pages;
  Magnification g_settings;
  unsigned g_frame;
  long long g_spent, g_allowed;  // on enlarging in this frame, in performance counter ticks
  bool g_logged;

  // Drawing thread. Other outside FlushRenderList and while magnification is off.
  RendererStage g_stage = RendererStageOther;

  long long Now() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
  }

  void Drop(Page& page) {
    if (page.surface) {
      page.surface->Release();
      g_bytes -= page.bytes;
      --g_pages;
    }
    page = {};
  }

  void DropAll() {
    for (auto& copies : g_copies)
      for (Page& page : copies.second.pages) Drop(page);
    g_copies.clear();
    g_tracking.store(false, std::memory_order_relaxed);
    g_work = {};
    g_enlarged = {};
  }

  void Forget(const CTextureDX7* texture) {
    if (!g_tracking.load(std::memory_order_relaxed)) return;
    const std::lock_guard lock(g_lock);
    const auto it = g_copies.find(texture);
    if (it == g_copies.end()) return;
    for (Page& page : it->second.pages) Drop(page);
    g_copies.erase(it);
    g_tracking.store(!g_copies.empty(), std::memory_order_relaxed);
  }

  void MarkAll(Page& page) { std::fill(page.old.begin(), page.old.end(), std::uint8_t(1)); }

  Box Tiles(const Box& cells) {
    return {cells.left / kTile, cells.top / kTile, (cells.right + kTile - 1) / kTile, (cells.bottom + kTile - 1) / kTile};
  }

  // `changed` in texels of the original, null for all of it.
  void Mark(Page& page, const RECT* changed) {
    if (!page.surface) return;
    page.levelsOld = true;
    if (!changed) return MarkAll(page);
    const Box reached = scalecpu::Grow({changed->left, changed->top, changed->right, changed->bottom}, scalecpu::Reach(page.filter));
    const Box inside = scalecpu::Intersect(reached, page.cells);
    if (inside.Empty()) return;
    // Repeated coordinates: the other side reads it too.
    if (page.wrap && (inside.Width() != reached.Width() || inside.Height() != reached.Height())) return MarkAll(page);
    const Box tiles = Tiles(inside);
    for (int y = tiles.top; y < tiles.bottom; ++y)
      std::fill_n(page.old.begin() + y * page.columns + tiles.left, tiles.Width(), std::uint8_t(1));
  }

  void Changed(const CTextureDX7* texture, const RECT* rectangle = nullptr) {
    if (!g_tracking.load(std::memory_order_relaxed)) return;
    const std::lock_guard lock(g_lock);
    const auto it = g_copies.find(texture);
    if (it == g_copies.end()) return;
    Copies& copies = it->second;
    if (!rectangle && copies.changedFrame != g_frame) {
      copies.changes = g_frame - copies.changedFrame <= kBusyFrames ? copies.changes + 1 : 0;
      copies.changedFrame = g_frame;
    }
    for (Page& page : copies.pages) Mark(page, rectangle);
  }

  // Before the game restores its surfaces, which would hide that these lost their pixels.
  void NoteLost() {
    if (!g_tracking.load(std::memory_order_relaxed)) return;
    const std::lock_guard lock(g_lock);
    for (auto& copies : g_copies)
      for (Page& page : copies.second.pages)
        if (page.surface && page.surface->IsLost() != DD_OK) Mark(page, nullptr);
  }

  // False when the game draws alone.
  bool BeginFrame() {
    const Magnification next = CurrentMagnification();
    if (!next.sprites && !next.world && !g_tracking.load(std::memory_order_relaxed)) return false;
    const std::lock_guard lock(g_lock);
    if (!next.sprites && !next.world) {
      DropAll();
      return false;
    }
    ++g_frame;
    g_spent = 0;
    if (!g_allowed) {
      LARGE_INTEGER frequency;
      QueryPerformanceFrequency(&frequency);
      g_allowed = frequency.QuadPart * kFrameMicroseconds / 1000000;
    }
    const bool dropSprites = next.sprites != g_settings.sprites || next.scaler != g_settings.scaler;
    const bool dropWorld = next.world != g_settings.world;
    g_settings = next;
    const bool sweep = g_frame % kSweepFrames == 0;
    if (!dropSprites && !dropWorld && !sweep) return true;
    for (auto it = g_copies.begin(); it != g_copies.end();) {
      bool used = it->second.changes && g_frame - it->second.changedFrame <= kBusyFrames;
      for (unsigned i = 0; i < 4; ++i) {
        Page& page = it->second.pages[i];
        if ((i < PageIndex(true, false) ? dropSprites : dropWorld) || g_frame - page.lastFrame > kKeepFrames) Drop(page);
        used |= page.surface || page.retryFrame > g_frame;
      }
      it = used ? std::next(it) : g_copies.erase(it);
    }
    g_tracking.store(!g_copies.empty(), std::memory_order_relaxed);
    return true;
  }

  // ---- The game's formats

  constexpr DDPIXELFORMAT kArgb = {sizeof(DDPIXELFORMAT), DDPF_RGB | DDPF_ALPHAPIXELS, 0, {32}, {0xFF0000}, {0xFF00}, {0xFF}, {0xFF000000}};

  bool KnownFormat(const DDPIXELFORMAT& format, int requested) {
    switch (requested) {
      case TextureFormat::A1R5G5B5: return format.dwRGBBitCount == 16 && format.dwRBitMask == 0x7C00 && format.dwRGBAlphaBitMask == 0x8000;
      case TextureFormat::A4R4G4B4: return format.dwRGBBitCount == 16 && format.dwRBitMask == 0x0F00 && format.dwRGBAlphaBitMask == 0xF000;
      case TextureFormat::R5G6B5: return format.dwRGBBitCount == 16 && format.dwRBitMask == 0xF800;
      case TextureFormat::A8R8G8B8: return format.dwRGBBitCount == 32 && format.dwRBitMask == 0xFF0000;
      default: return false;
    }
  }

  // The bits of a channel repeated to 8, as the device reads them.
  Texel Expand5(Texel v) { return v << 3 | v >> 2; }
  Texel FromA1R5G5B5(std::uint16_t p) {
    return (p & 0x8000 ? 0xFF000000u : 0) | Expand5(p >> 10 & 31) << 16 | Expand5(p >> 5 & 31) << 8 | Expand5(p & 31);
  }
  Texel FromA4R4G4B4(std::uint16_t p) {
    return ((p & 0xF000u) << 12 | (p & 0xF00u) << 8 | (p & 0xF0u) << 4 | (p & 0xFu)) * 0x11;
  }
  Texel FromR5G6B5(std::uint16_t p) {
    const Texel green = p >> 5 & 63;
    return 0xFF000000u | Expand5(p >> 11) << 16 | (green << 2 | green >> 4) << 8 | Expand5(p & 31);
  }
  struct ToA1R5G5B5 {
    std::uint16_t operator()(Texel t) const {
      return std::uint16_t((t >> 16 & 0x8000) | (t >> 9 & 0x7C00) | (t >> 6 & 0x3E0) | (t >> 3 & 0x1F));
    }
    __m128i operator()(__m128i t) const {
      return _mm_or_si128(_mm_or_si128(_mm_and_si128(_mm_srli_epi32(t, 16), _mm_set1_epi32(0x8000)), _mm_and_si128(_mm_srli_epi32(t, 9), _mm_set1_epi32(0x7C00))),
                          _mm_or_si128(_mm_and_si128(_mm_srli_epi32(t, 6), _mm_set1_epi32(0x3E0)), _mm_and_si128(_mm_srli_epi32(t, 3), _mm_set1_epi32(0x1F))));
    }
  };
  struct ToA4R4G4B4 {
    std::uint16_t operator()(Texel t) const {
      return std::uint16_t((t >> 16 & 0xF000) | (t >> 12 & 0xF00) | (t >> 8 & 0xF0) | (t >> 4 & 0xF));
    }
    __m128i operator()(__m128i t) const {
      return _mm_or_si128(_mm_or_si128(_mm_and_si128(_mm_srli_epi32(t, 16), _mm_set1_epi32(0xF000)), _mm_and_si128(_mm_srli_epi32(t, 12), _mm_set1_epi32(0xF00))),
                          _mm_or_si128(_mm_and_si128(_mm_srli_epi32(t, 8), _mm_set1_epi32(0xF0)), _mm_and_si128(_mm_srli_epi32(t, 4), _mm_set1_epi32(0xF))));
    }
  };
  template <class Convert>
  void Pack16(const Texel* from, void* line, int count, Convert convert) {
    auto* const to = static_cast<std::uint16_t*>(line);
    int i = 0;
    for (; i + 8 <= count; i += 8) {
      const auto half = [&](int at) {  // sign-extended, so that the signed pack keeps all 16 bits
        const __m128i texels = convert(_mm_loadu_si128(reinterpret_cast<const __m128i*>(from + i + at)));
        return _mm_srai_epi32(_mm_slli_epi32(texels, 16), 16);
      };
      _mm_storeu_si128(reinterpret_cast<__m128i*>(to + i), _mm_packs_epi32(half(0), half(4)));
    }
    for (; i < count; ++i) to[i] = convert(from[i]);
  }

  // Fills g_work.source from the game's surface.
  template <class Pixel, class Convert>
  void ReadCells(const Page& page, const DDSURFACEDESC2& from, Convert convert) {
    auto& source = g_work.source;
    const auto row = [&](int y) {
      return reinterpret_cast<const Pixel*>(static_cast<const std::uint8_t*>(from.lpSurface) + std::ptrdiff_t(y) * from.lPitch);
    };
    const Box inside = scalecpu::Intersect(source.box, page.cells);
    for (int y = inside.top; y < inside.bottom; ++y) {
      const Pixel* const pixels = row(y);
      Texel* const out = source.At(0, y);
      for (int x = inside.left; x < inside.right; ++x) out[x] = convert(pixels[x]);
    }
    if (inside.Width() == source.box.Width() && inside.Height() == source.box.Height()) return;
    if (!page.wrap) return source.RepeatEdges(page.cells);
    const int width = page.cells.right, height = page.cells.bottom;
    for (int y = source.box.top; y < source.box.bottom; ++y) {
      const Pixel* const pixels = row(((y % height) + height) % height);
      const bool outside = y < inside.top || y >= inside.bottom;
      for (int x = source.box.left; x < source.box.right; ++x)
        if (outside || x < inside.left || x >= inside.right) *source.At(x, y) = convert(pixels[((x % width) + width) % width]);
    }
  }

  void ReadCells(const Page& page, const DDSURFACEDESC2& from, int format) {
    switch (format) {
      case TextureFormat::A1R5G5B5: return ReadCells<std::uint16_t>(page, from, FromA1R5G5B5);
      case TextureFormat::A4R4G4B4: return ReadCells<std::uint16_t>(page, from, FromA4R4G4B4);
      case TextureFormat::R5G6B5:
        // The key becomes opacity: the alpha test that is on with it then rejects the same texels.
        if (page.keyed) return ReadCells<std::uint16_t>(page, from, [](std::uint16_t p) { return p == kColorKey565 ? 0 : FromR5G6B5(p); });
        return ReadCells<std::uint16_t>(page, from, FromR5G6B5);
      default: return ReadCells<Texel>(page, from, [](Texel p) { return p; });
    }
  }

  // ---- Enlarging

  // 3x where the device takes it. Otherwise 4x or 2x, which keep every size a power of two, so repeated coordinates and
  // mipmaps stay right; the proportions are always the original's, which the device already takes.
  bool ScaleFits(const DeviceOwnerDX7& owner, int width, int height, int scale, bool smooth, bool wrap) {
    if (DWORD(width * scale) > owner.maxTextureWidth || DWORD(height * scale) > owner.maxTextureHeight) return false;
    if (smooth) return scale == 2 || (scale == 4 && std::max(width, height) <= 128);
    const DWORD caps = owner.caps.dpcTriCaps.dwTextureCaps;
    return scale != 3 || !(caps & D3DPTEXTURECAPS_POW2) || (!wrap && (caps & D3DPTEXTURECAPS_NONPOW2CONDITIONAL));
  }

  void Make(Page& page, const CTextureDX7& texture, bool smooth, bool wrap, bool keyed) {
    const DeviceOwnerDX7& owner = *texture.m_owner;
    DDSURFACEDESC2 original = {sizeof(original)};
    page = {};
    page.lastFrame = g_frame;
    page.retryFrame = g_frame + kRetryFrames;
    if (FAILED(texture.m_surface->GetSurfaceDesc(&original)) || !KnownFormat(original.ddpfPixelFormat, texture.m_format)) return;
    page.cells = {0, 0, int(original.dwWidth), int(original.dwHeight)};
    page.filter = smooth ? Filter::CatmullRom
      : g_settings.scaler == SpriteScaler::Xbrz ? Filter::Xbrz
      : g_settings.scaler == SpriteScaler::ScaleFX ? Filter::ScaleFX : Filter::Nearest;
    page.wrap = smooth && wrap;  // the sprite filters end at the page's edge, as the shaders' do
    page.keyed = keyed;
    const bool levels = smooth && (owner.caps.dpcTriCaps.dwTextureFilterCaps & D3DPTFILTERCAPS_LINEARMIPLINEAR);
    const bool mipmaps = (original.ddsCaps.dwCaps & DDSCAPS_MIPMAP) && (original.dwFlags & DDSD_MIPMAPCOUNT);
    for (const int scale : {3, 4, 2}) {
      if (!ScaleFits(owner, page.cells.right, page.cells.bottom, scale, smooth, wrap)) continue;
      page.scale = scale;
      // These only use colours of the original, so its 16 bits are enough.
      page.packed = (page.filter == Filter::Nearest || (page.filter == Filter::ScaleFX && scale == 3)) &&
                    (texture.m_format == TextureFormat::A1R5G5B5 || texture.m_format == TextureFormat::A4R4G4B4);
      // Scenery also gets levels down to the original's size, so that its distant parts look as the game's.
      if (levels) page.levels = (mipmaps ? int(original.dwMipMapCount) : 1) + (scale == 4 ? 2 : 1);

      DDSURFACEDESC2 description = {sizeof(description)};
      description.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT | DDSD_TEXTURESTAGE;
      description.dwWidth = page.cells.right * scale;
      description.dwHeight = page.cells.bottom * scale;
      description.ddpfPixelFormat = page.packed ? original.ddpfPixelFormat : kArgb;
      description.ddsCaps.dwCaps = DDSCAPS_TEXTURE;
      description.ddsCaps.dwCaps2 = DDSCAPS2_TEXTUREMANAGE;
      if (page.levels > 1) {
        description.dwFlags |= DDSD_MIPMAPCOUNT;
        description.dwMipMapCount = page.levels;
        description.ddsCaps.dwCaps |= DDSCAPS_COMPLEX | DDSCAPS_MIPMAP;
      }
      page.bytes = std::size_t(description.dwWidth) * description.dwHeight * (page.packed ? 2 : 4);
      if (page.levels > 1) page.bytes += page.bytes / 3;
      if (g_bytes + page.bytes > kBudget) continue;
      const HRESULT result = owner.draw->CreateSurface(&description, &page.surface, nullptr);
      if (SUCCEEDED(result)) break;
      page.surface = nullptr;
      if (!g_logged) LogRenderer("RendererCore: DirectX 7 could not make a %ux%u texture (0x%08X)",
                                 unsigned(description.dwWidth), unsigned(description.dwHeight), unsigned(result));
      g_logged = true;
    }
    if (!page.surface) return;
    page.levelsOld = page.levels > 1;
    g_bytes += page.bytes;
    ++g_pages;
    const Box tiles = Tiles(page.cells);
    page.columns = tiles.right;
    page.old.assign(std::size_t(tiles.right) * tiles.bottom, 1);
  }

  void EnlargeCells(const Page& page, const Box& cells, int format, const DDSURFACEDESC2& from, const DDSURFACEDESC2& to, const Box& locked) {
    g_work.source.Reset(scalecpu::Grow(cells, scalecpu::Reach(page.filter)));
    ReadCells(page, from, format);
    const int width = cells.Width() * page.scale, height = cells.Height() * page.scale;
    if (g_enlarged.size() < std::size_t(width) * height) g_enlarged.resize(std::size_t(width) * height);
    scalecpu::Enlarge(page.filter, cells, page.cells, g_work, {g_enlarged.data(), width, page.scale});
    auto* line = static_cast<std::uint8_t*>(to.lpSurface) + std::ptrdiff_t(cells.top - locked.top) * page.scale * to.lPitch +
                 std::ptrdiff_t(cells.left - locked.left) * page.scale * (page.packed ? 2 : 4);
    const Texel* texels = g_enlarged.data();
    for (int y = 0; y < height; ++y, line += to.lPitch, texels += width) {
      if (!page.packed) std::memcpy(line, texels, std::size_t(width) * 4);
      else if (format == TextureFormat::A1R5G5B5) Pack16(texels, line, width, ToA1R5G5B5());
      else Pack16(texels, line, width, ToA4R4G4B4());
    }
  }

  bool MakeLevels(Page& page) {
    IDirectDrawSurface7* level = page.surface;
    level->AddRef();
    int width = page.cells.right * page.scale, height = page.cells.bottom * page.scale;
    bool made = true;
    for (int i = 1; made && i < page.levels; ++i) {
      DDSCAPS2 caps = {DDSCAPS_TEXTURE | DDSCAPS_MIPMAP};
      IDirectDrawSurface7* next = nullptr;
      made = SUCCEEDED(level->GetAttachedSurface(&caps, &next));
      if (!made) break;
      DDSURFACEDESC2 from = {sizeof(from)}, to = {sizeof(to)};
      made = SUCCEEDED(level->Lock(nullptr, &from, DDLOCK_WAIT | DDLOCK_READONLY, nullptr));
      if (made) {
        made = SUCCEEDED(next->Lock(nullptr, &to, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr));
        if (made) {
          width /= 2;
          height /= 2;
          scalecpu::Halve(static_cast<const Texel*>(from.lpSurface), from.lPitch / 4, static_cast<Texel*>(to.lpSurface), to.lPitch / 4, width, height);
          next->Unlock(nullptr);
        }
        level->Unlock(nullptr);
      }
      level->Release();
      level = next;
    }
    level->Release();
    page.levelsOld = !made;
    return made;
  }

  // Whether the cells can be drawn from the page, after making the old ones of them while there is time in this frame.
  bool Ready(Page& page, const CTextureDX7& texture, const Box& cells) {
    if (page.checkedFrame != g_frame) {
      if (page.surface->IsLost() != DD_OK) {
        Mark(page, nullptr);
        if (FAILED(page.surface->Restore())) return false;
      }
      page.checkedFrame = g_frame;
    }
    const Box tiles = Tiles(cells);
    const auto old = [&](int x, int y) -> std::uint8_t& { return page.old[std::size_t(y) * page.columns + x]; };
    bool ready = true;
    for (int y = tiles.top; ready && y < tiles.bottom; ++y)
      for (int x = tiles.left; ready && x < tiles.right; ++x) ready = !old(x, y);
    if (ready && !page.levelsOld) return true;
    if (ready && page.levels == 1) {
      page.levelsOld = false;
      return true;
    }
    if (g_spent >= g_allowed) return false;

    const long long start = Now();
    if (!ready) {
      const Box area = scalecpu::Intersect({tiles.left * kTile, tiles.top * kTile, tiles.right * kTile, tiles.bottom * kTile}, page.cells);
      RECT target = {area.left * page.scale, area.top * page.scale, area.right * page.scale, area.bottom * page.scale};
      DDSURFACEDESC2 from = {sizeof(from)}, to = {sizeof(to)};
      if (FAILED(texture.m_surface->Lock(nullptr, &from, DDLOCK_WAIT | DDLOCK_READONLY, nullptr))) return false;
      if (SUCCEEDED(page.surface->Lock(&target, &to, DDLOCK_WAIT, nullptr))) {
        ready = true;
        for (int y = tiles.top; ready && y < tiles.bottom; ++y)
          for (int x = tiles.left; ready && x < tiles.right;) {
            if (!old(x, y)) {
              ++x;
              continue;
            }
            int end = x;
            for (; end < std::min(x + kRun, tiles.right) && old(end, y); ++end) old(end, y) = 0;
            EnlargeCells(page, scalecpu::Intersect({x * kTile, y * kTile, end * kTile, (y + 1) * kTile}, page.cells), texture.m_format, from, to, area);
            x = end;
            if (g_spent + Now() - start >= g_allowed) {
              for (int row = y; ready && row < tiles.bottom; ++row)
                for (int column = row == y ? x : tiles.left; ready && column < tiles.right; ++column) ready = !old(column, row);
              if (ready) break;
            }
          }
        page.surface->Unlock(&target);
      }
      texture.m_surface->Unlock(nullptr);
    }
    if (ready && page.levels > 1) ready = MakeLevels(page);
    g_spent += Now() - start;
    return ready;
  }

  // ---- Drawing

  // Whether some triangle is drawn larger than the texture.
  template <class Command>
  bool Magnified(const Command& command, const Box& cells) {
    const bool indexed = command.indexCount > 0;
    const int count = indexed ? int(command.indexCount) : command.vertexCount;
    const auto vertex = [&](int i) -> const auto& { return command.vertices[indexed ? command.indices[i] : i]; };
    const int step = command.primitiveType == D3DPT_TRIANGLELIST ? 3 : 1;
    const bool fan = command.primitiveType == D3DPT_TRIANGLEFAN;
    if (step == 1 && !fan && command.primitiveType != D3DPT_TRIANGLESTRIP) return false;
    for (int i = 0; i + 2 < count; i += step) {
      const auto& a = vertex(fan ? 0 : i);
      const auto& b = vertex(i + 1);
      const auto& c = vertex(i + 2);
      const float x1 = b.x - a.x, y1 = b.y - a.y, x2 = c.x - a.x, y2 = c.y - a.y;
      const float area = x1 * y2 - x2 * y1;
      if (std::fabs(area) < 0.01f) continue;
      const float u1 = (b.u - a.u) * cells.right, u2 = (c.u - a.u) * cells.right;
      const float v1 = (b.v - a.v) * cells.bottom, v2 = (c.v - a.v) * cells.bottom;
      const float ux = u1 * y2 - u2 * y1, vx = v1 * y2 - v2 * y1, uy = u2 * x1 - u1 * x2, vy = v2 * x1 - v1 * x2;
      if (std::max(ux * ux + vx * vx, uy * uy + vy * vy) < kMagnified * area * area) return true;
    }
    return false;
  }

  // The cells the draw reads, and one around them for linear sampling.
  template <class Command>
  Box CellsOf(const Command& command, const Box& page) {
    float left = 1, top = 1, right = 0, bottom = 0;
    for (int i = 0; i < command.vertexCount; ++i) {
      const auto& vertex = command.vertices[i];
      left = std::min(left, vertex.u);
      top = std::min(top, vertex.v);
      right = std::max(right, vertex.u);
      bottom = std::max(bottom, vertex.v);
    }
    if (left < 0 || top < 0 || right > 1 || bottom > 1) return page;
    const Box cells = {int(left * page.right) - 1, int(top * page.bottom) - 1, int(right * page.right) + 2, int(bottom * page.bottom) + 2};
    return scalecpu::Intersect(cells, page);
  }

  // Binds the enlarged texture for this draw. Returns what was bound, for the caller to bind again and release, or null when
  // the game draws alone.
  template <class Command>
  IDirectDrawSurface7* Bind(CRendererDX7& renderer, const Command& command) {
    const CTextureDX7* const texture = renderer.boundTexture;
    if (!texture || !texture->m_surface || command.vertexCount < 3) return nullptr;
    IDirect3DDevice7* const device = renderer.device;
    const MagnifyFilter filter = MagnifyStage(g_settings, g_stage, true);
    if (filter == MagnifyNone) return nullptr;
    if (g_stage == RendererStageAlpha) {
      DWORD depthTest = FALSE;
      device->GetRenderState(D3DRENDERSTATE_ZENABLE, &depthTest);
      if (MagnifyStage(g_settings, g_stage, depthTest != 0) == MagnifyNone) return nullptr;
    }
    const Box size = {0, 0, int(texture->m_textureWidth), int(texture->m_textureHeight)};
    if (!Magnified(command, size)) return nullptr;
    DWORD address = D3DTADDRESS_CLAMP, colorKey = FALSE;
    device->GetTextureStageState(0, D3DTSS_ADDRESS, &address);  // the one the game sets; ADDRESSU does not follow it
    if (texture->m_format == TextureFormat::R5G6B5) device->GetRenderState(D3DRENDERSTATE_COLORKEYENABLE, &colorKey);
    const bool smooth = filter == MagnifySmooth;
    // A sprite page is the same for both, unless the device repeats only powers of two.
    const bool wrap = address == D3DTADDRESS_WRAP &&
                      (smooth || (texture->m_owner->caps.dpcTriCaps.dwTextureCaps & D3DPTEXTURECAPS_NONPOW2CONDITIONAL));

    const std::lock_guard lock(g_lock);
    Copies& copies = g_copies[texture];
    g_tracking.store(true, std::memory_order_relaxed);
    Page& page = copies.pages[PageIndex(smooth, wrap)];
    page.lastFrame = g_frame;
    if (copies.changes >= kBusyChanges) {
      if (g_frame - copies.changedFrame <= kBusyFrames) return nullptr;
      copies.changes = 0;
    }
    if (!page.surface) {
      if (page.retryFrame > g_frame || g_spent >= g_allowed || g_pages >= kMaxPages) return nullptr;
      const long long start = Now();
      Make(page, *texture, smooth, wrap, colorKey != FALSE);
      g_spent += Now() - start;
      if (!page.surface) return nullptr;
    }
    if (page.keyed != (colorKey != FALSE)) return nullptr;
    if (!Ready(page, *texture, smooth ? page.cells : CellsOf(command, page.cells))) return nullptr;
    // The game's cache can name a texture whose surface was replaced; its draw then still shows the old one.
    IDirectDrawSurface7* bound = nullptr;
    if (FAILED(device->GetTexture(0, &bound)) || !bound) return nullptr;
    if (bound == texture->m_surface && SUCCEEDED(device->SetTexture(0, page.surface))) return bound;
    bound->Release();
    return nullptr;
  }

  void (CRendererDX7::*g_flush)();
  void (CRendererDX7::*g_drawOpaque)();
  void (CRendererDX7::*g_drawAuxiliary)();
  void (CRendererDX7::*g_drawAlpha)();
  void (CRendererDX7::*g_draw)(RenderCommand*);
  void (CRendererDX7::*g_drawLightmapped)(LightmappedPrimitive*);
  void (CRendererDX7::*g_drawMultiTexture)(LightmappedCommand*);

  void Enter(RendererStage stage) {
    if (g_stage != RendererStageOther) g_stage = stage;
  }

  struct RendererHook : CRendererDX7 {
    void FlushDetour() {
      if (BeginFrame()) g_stage = RendererStageOpaque;
      (this->*g_flush)();
      g_stage = RendererStageOther;
    }
    // The ground queues follow this one.
    void OpaqueDetour() {
      (this->*g_drawOpaque)();
      Enter(RendererStageGround);
    }
    // The topmost and sorted queues follow this one.
    void AuxiliaryDetour() {
      Enter(RendererStageAuxiliary);
      (this->*g_drawAuxiliary)();
      Enter(RendererStageSorted);
    }
    // All that is left follows this one, the interface last.
    void AlphaDetour() {
      Enter(RendererStageAlpha);
      (this->*g_drawAlpha)();
    }

    template <class Command>
    void Filtered(void (CRendererDX7::*draw)(Command*), Command* command) {
      IDirectDrawSurface7* const bound = g_stage == RendererStageOther ? nullptr : Bind(*this, *command);
      (this->*draw)(command);
      if (!bound) return;
      this->device->SetTexture(0, bound);
      bound->Release();
    }
    void DrawDetour(RenderCommand* command) { this->Filtered(g_draw, command); }
    void LightmappedDetour(LightmappedPrimitive* command) { this->Filtered(g_drawLightmapped, command); }
    void MultiTextureDetour(LightmappedCommand* command) { this->Filtered(g_drawMultiTexture, command); }
  };

  HRESULT (DeviceOwnerDX7::*g_close)();
  int (DeviceOwnerDX7::*g_restoreLost)();
  HRESULT (DeviceOwnerDX7::*g_restoreAll)();

  struct OwnerHook : DeviceOwnerDX7 {
    HRESULT CloseDetour() {
      {
        const std::lock_guard lock(g_lock);
        DropAll();
      }
      return (this->*g_close)();
    }
    int RestoreLostDetour() {
      if (this->surfacesLost) NoteLost();
      return (this->*g_restoreLost)();
    }
    HRESULT RestoreAllDetour() {
      NoteLost();
      return (this->*g_restoreAll)();
    }
  };

  void (CTextureDX7::*g_destroy)();
  bool (CTextureDX7::*g_create)(int, int, int);
  void (CTextureDX7::*g_upload)(int, int, int, int, const std::uint32_t*, int, int);
  void (CTextureDX7::*g_uploadSprite)(int, int, int, int, const SpriteRleImage*, const std::uint32_t*);
  void (CTextureDX7::*g_unlock)();
  void (CTextureDX7::*g_releaseDC)(HDC);
  void (CTextureDX7::*g_fill)(const RECT*, std::uint32_t);
  bool (CTextureDX7::*g_copyTexture)(CTexture*, int, int, int, int, int, int, int, int);
  bool (CTextureDX7::*g_copySurface)(IDirectDrawSurface7*, const RECT*);

  struct TextureHook : CTextureDX7 {
    void DestroyDetour() {
      Forget(this);
      (this->*g_destroy)();
    }
    bool CreateDetour(int width, int height, int format) {
      Forget(this);
      return (this->*g_create)(width, height, format);
    }
    // It shrinks an image larger than the texture, and its rectangle with it.
    void UploadDetour(int x, int y, int width, int height, const std::uint32_t* pixels, int option, int sourceWidth) {
      (this->*g_upload)(x, y, width, height, pixels, option, sourceWidth);
      Changed(this);
    }
    void UploadSpriteDetour(int x, int y, int width, int height, const SpriteRleImage* image, const std::uint32_t* palette) {
      (this->*g_uploadSprite)(x, y, width, height, image, palette);
      const RECT written = {x, y, x + width, y + height};
      Changed(this, &written);
    }
    void UnlockDetour() {
      (this->*g_unlock)();
      Changed(this);
    }
    void ReleaseDCDetour(HDC dc) {
      (this->*g_releaseDC)(dc);
      Changed(this);
    }
    void FillDetour(const RECT* rectangle, std::uint32_t color) {
      (this->*g_fill)(rectangle, color);
      Changed(this, rectangle);
    }
    bool CopyTextureDetour(CTexture* source, int sourceX, int sourceY, int sourceWidth, int sourceHeight, int x, int y, int width, int height) {
      const bool copied = (this->*g_copyTexture)(source, sourceX, sourceY, sourceWidth, sourceHeight, x, y, width, height);
      const RECT written = {x, y, x + width, y + height};
      Changed(this, &written);
      return copied;
    }
    bool CopySurfaceDetour(IDirectDrawSurface7* source, const RECT* rectangle) {
      const bool copied = (this->*g_copySurface)(source, rectangle);
      Changed(this, rectangle);
      return copied;
    }
  };
}

bool InstallUpscalingDX7(const RoHostApi* host) {
  return ro::Hook(host, &CRendererDX7::FlushRenderList, &RendererHook::FlushDetour, g_flush, kName) &&
         ro::Hook(host, &CRendererDX7::DrawOpaqueQueues, &RendererHook::OpaqueDetour, g_drawOpaque, kName) &&
         ro::Hook(host, &CRendererDX7::DrawMultiTextureQueue, &RendererHook::AuxiliaryDetour, g_drawAuxiliary, kName) &&
         ro::Hook(host, &CRendererDX7::DrawAlphaQueues, &RendererHook::AlphaDetour, g_drawAlpha, kName) &&
         ro::HookVirtual<&CRendererDX7::DrawPrimitive>(host, &RendererHook::DrawDetour, g_draw, kName) &&
         ro::HookVirtual<&CRendererDX7::DrawLightmappedPrimitive>(host, &RendererHook::LightmappedDetour, g_drawLightmapped, kName) &&
         ro::HookVirtual<&CRendererDX7::DrawMultiTexturePrimitive>(host, &RendererHook::MultiTextureDetour, g_drawMultiTexture, kName) &&
         ro::Hook(host, &DeviceOwnerDX7::Close, &OwnerHook::CloseDetour, g_close, kName) &&
         ro::Hook(host, &DeviceOwnerDX7::RestoreLostSurfaces, &OwnerHook::RestoreLostDetour, g_restoreLost, kName) &&
         ro::Hook(host, &DeviceOwnerDX7::RestoreAllSurfaces, &OwnerHook::RestoreAllDetour, g_restoreAll, kName) &&
         ro::HookNamed(host, "??1CTextureDX7@@UAE@XZ", &TextureHook::DestroyDetour, g_destroy, kName) &&
         ro::HookVirtual<&CTextureDX7::Create>(host, &TextureHook::CreateDetour, g_create, kName) &&
         ro::HookVirtual<&CTextureDX7::Upload>(host, &TextureHook::UploadDetour, g_upload, kName) &&
         ro::HookVirtual<&CTextureDX7::UploadSprite>(host, &TextureHook::UploadSpriteDetour, g_uploadSprite, kName) &&
         ro::HookVirtual<&CTextureDX7::Unlock>(host, &TextureHook::UnlockDetour, g_unlock, kName) &&
         ro::HookVirtual<&CTextureDX7::ReleaseDC>(host, &TextureHook::ReleaseDCDetour, g_releaseDC, kName) &&
         ro::HookVirtual<&CTextureDX7::Fill>(host, &TextureHook::FillDetour, g_fill, kName) &&
         ro::HookVirtual<&CTextureDX7::CopyTexture>(host, &TextureHook::CopyTextureDetour, g_copyTexture, kName) &&
         ro::Hook(host, &CTextureDX7::CopySurface, &TextureHook::CopySurfaceDetour, g_copySurface, kName);
}
