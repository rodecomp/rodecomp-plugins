// UiDrawCache: interface windows are painted into a CDCBitmap (a 32-bit DIB) and copied to the GPU from there.
// - CDCBitmap::UploadTexture: UIWindow::DrawPrimitive calls it on every redraw of a window inside a window drawn
//   through a texture (and UIScrollWnd for its scroll bars), whether the control changed or not. It sets every
//   pixel's alpha byte to 255 and uploads the whole surface into the control's texture. Here the alpha pass is made
//   the same way, then the surface is compared with a copy of what was last uploaded into that same texture from that
//   same surface at that size: when nothing differs the upload is skipped (the texture already holds those pixels).
//   A null texture (being created) always goes to the game and its upload is recorded.
// - CDCBitmap::UpdateCache: the window manager calls it to draw every top-level window; it uploads when the surface's
//   dirty flag is set, which any text draw sets (CDCBitmap::GetDC) even when the repaint wrote the same pixels. Here
//   a dirty surface whose pixels (after the same alpha pass, for an opaque surface) equal the last upload into the
//   same texture list is marked clean without uploading. An opaque surface is held in 256x256 tiles, one texture each
//   (the list UpdateCache creates, in its row-major order): only the tiles whose pixels changed are uploaded, with
//   the game's own call for that tile, so a hover highlight or a new chat line re-sends one tile, not the window.
// Pixels are compared in full, never hashed: the dirty flag is not trusted (CDCBitmap::Dim and the sprite draws
// write pixels without setting it). Copies live in a bounded store (UploadMemoryMB), least recently used first; a
// surface without a copy is uploaded as before. Everything is forgotten when DirectX 7 restores lost surfaces
// (DeviceOwnerDX7::RestoreLostSurfaces: their contents are gone) and when /optimize toggles. Only the thread that
// first draws is cached. Verify: a skipped upload is uploaded anyway; the log gets counters every second.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Render/DX7/DeviceOwnerDX7.h"
#include "Render/DeviceContext/DCBitmap.h"
#include "Render/Textures/Texture.h"

#include <cstdint>
#include <cstring>
#include <list>
#include <unordered_map>
#include <vector>
#include <windows.h>

namespace {
  constexpr const char* kName = "UiDrawCache";

  void (CDCBitmap::*g_uploadTexture)(CTexture*&);
  void (CDCBitmap::*g_updateCache)();
  int (DeviceOwnerDX7::*g_restoreLost)();

  const RoHostApi* g_host;
  bool g_verify;
  std::size_t g_budget;

  // What was last uploaded into one texture (UploadTexture: key = the texture) or texture list (UpdateCache: key =
  // the surface, checked against the list's first texture).
  struct Copy {
    const void* owner;  // the surface (UploadTexture) or the first texture (UpdateCache)
    std::uint32_t width, height;
    std::vector<std::uint32_t> pixels;
    std::list<const void*>::iterator use;
  };

  struct Store {
    std::unordered_map<const void*, Copy> copies;
    std::list<const void*> use;  // most recently used first
  } g_uploads, g_caches;
  std::size_t g_bytes;
  std::uint32_t g_generation;
  DWORD g_thread;

  struct Counters {
    std::uint32_t skipped, uploaded, untracked, evicted, tilesSkipped, tilesUploaded;
  } g_counters;
  DWORD g_lastReport;

  void Forget(Store& store, std::unordered_map<const void*, Copy>::iterator it) {
    g_bytes -= it->second.pixels.size() * sizeof(std::uint32_t);
    store.use.erase(it->second.use);
    store.copies.erase(it);
  }

  void Clear() {
    g_uploads.copies.clear();
    g_uploads.use.clear();
    g_caches.copies.clear();
    g_caches.use.clear();
    g_bytes = 0;
  }

  bool Active() {
    if (!OptimizeSwitch_Enabled()) return false;
    if (!g_thread) g_thread = GetCurrentThreadId();
    if (GetCurrentThreadId() != g_thread) return false;
    const auto generation = OptimizeSwitch_Generation();
    if (generation != g_generation) {
      Clear();
      g_generation = generation;
    }
    return true;
  }

  void Report() {
    if (!g_verify) return;
    const DWORD now = GetTickCount();
    if (now - g_lastReport < 1000) return;
    g_lastReport = now;
    g_host->Log("%s: verify: %u uploads skipped, %u uploaded, %u/%u tiles skipped, %u untracked, %u evicted, %u copies, %u bytes",
                kName, g_counters.skipped, g_counters.uploaded, g_counters.tilesSkipped,
                g_counters.tilesSkipped + g_counters.tilesUploaded, g_counters.untracked, g_counters.evicted,
                static_cast<unsigned>(g_uploads.copies.size() + g_caches.copies.size()), static_cast<unsigned>(g_bytes));
    g_counters = Counters{};
  }

  // The pass UploadTexture and an opaque UpdateCache make on the surface before uploading.
  void OpaqueAlpha(std::uint32_t* pixels, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) pixels[i] |= 0xFF000000u;
  }

  bool Same(const Store& store, const void* key, const void* owner, const BitmapPixels& bitmap) {
    const auto it = store.copies.find(key);
    if (it == store.copies.end()) return false;
    const Copy& copy = it->second;
    return copy.owner == owner && copy.width == bitmap.width && copy.height == bitmap.height &&
           std::memcmp(copy.pixels.data(), bitmap.pixels, copy.pixels.size() * sizeof(std::uint32_t)) == 0;
  }

  void Touch(Store& store, const void* key) {
    const auto it = store.copies.find(key);
    store.use.splice(store.use.begin(), store.use, it->second.use);
  }

  void Remember(Store& store, const void* key, const void* owner, const BitmapPixels& bitmap) {
    const auto existing = store.copies.find(key);
    const std::size_t count = static_cast<std::size_t>(bitmap.width) * bitmap.height;
    const std::size_t bytes = count * sizeof(std::uint32_t);
    if (existing != store.copies.end()) {
      Copy& old = existing->second;
      if (bitmap.pixels && old.width == bitmap.width && old.height == bitmap.height) {
        std::memcpy(old.pixels.data(), bitmap.pixels, bytes);
        old.owner = owner;
        store.use.splice(store.use.begin(), store.use, old.use);
        return;
      }
      Forget(store, existing);
    }
    if (!bitmap.pixels || !count || bytes > g_budget / 4) {
      ++g_counters.untracked;
      return;
    }
    while (g_bytes + bytes > g_budget) {
      Store& victim = g_uploads.use.empty() ? g_caches
                      : g_caches.use.empty() ? g_uploads
                      : (g_uploads.copies.size() >= g_caches.copies.size() ? g_uploads : g_caches);
      if (victim.use.empty()) break;
      Forget(victim, victim.copies.find(victim.use.back()));
      ++g_counters.evicted;
    }
    store.use.push_front(key);
    Copy& copy = store.copies[key];
    copy.owner = owner;
    copy.width = bitmap.width;
    copy.height = bitmap.height;
    copy.pixels.assign(bitmap.pixels, bitmap.pixels + count);
    copy.use = store.use.begin();
    g_bytes += bytes;
  }

  struct BitmapHook : CDCBitmap {
    void UploadTextureDetour(CTexture*& texture) {
      BitmapPixels& bitmap = this->m_bitmap;
      if (!bitmap.pixels || !Active()) {
        (this->*g_uploadTexture)(texture);
        return;
      }
      if (texture) {
        OpaqueAlpha(bitmap.pixels, static_cast<std::size_t>(bitmap.width) * bitmap.height);
        if (Same(g_uploads, texture, this, bitmap)) {
          Touch(g_uploads, texture);
          ++g_counters.skipped;
          if (g_verify) (this->*g_uploadTexture)(texture);
          Report();
          return;
        }
      }
      (this->*g_uploadTexture)(texture);
      ++g_counters.uploaded;
      if (texture) Remember(g_uploads, texture, this, bitmap);
      Report();
    }

    void UpdateCacheDetour() {
      BitmapPixels& bitmap = this->m_bitmap;
      if (!bitmap.dirty || !bitmap.pixels || !Active()) return (this->*g_updateCache)();
      if (this->m_textures.empty()) {
        (this->*g_updateCache)();
        if (!this->m_textures.empty()) Remember(g_caches, this, this->m_textures.front(), bitmap);
        return;
      }
      if (!this->m_alpha) OpaqueAlpha(bitmap.pixels, static_cast<std::size_t>(bitmap.width) * bitmap.height);
      const void* first = this->m_textures.front();
      const auto known = g_caches.copies.find(this);
      if (known == g_caches.copies.end() || known->second.owner != first || known->second.width != bitmap.width ||
          known->second.height != bitmap.height) {
        UploadAll(bitmap);
        return;
      }
      auto& copy = known->second;  // (CDCBitmap::Copy hides the store's Copy here)
      Touch(g_caches, this);
      if (this->m_alpha) {
        if (std::memcmp(copy.pixels.data(), bitmap.pixels, copy.pixels.size() * sizeof(std::uint32_t)) != 0) {
          UploadAll(bitmap);
          return;
        }
        MarkClean(bitmap, true);
        return;
      }

      // Opaque: the tiles, in UpdateCache's order. A list that is not one texture per tile goes to the game.
      const std::uint32_t width = bitmap.width, height = bitmap.height;
      if (this->m_textures.size() != static_cast<std::size_t>((width + 255) / 256) * ((height + 255) / 256)) {
        UploadAll(bitmap);
        return;
      }
      std::uint32_t changed = 0, total = 0;
      auto texture = this->m_textures.begin();
      for (std::uint32_t y = 0; y < height; y += 256) {
        const std::uint32_t rows = height - y > 256 ? 256 : height - y;
        for (std::uint32_t x = 0; x < width; x += 256, ++texture, ++total) {
          const std::uint32_t columns = width - x > 256 ? 256 : width - x;
          const std::size_t origin = static_cast<std::size_t>(width) * y + x;
          std::uint32_t row = 0;
          while (row < rows && std::memcmp(copy.pixels.data() + origin + static_cast<std::size_t>(width) * row,
                                           bitmap.pixels + origin + static_cast<std::size_t>(width) * row,
                                           columns * sizeof(std::uint32_t)) == 0) {
            ++row;
          }
          if (row == rows) continue;
          ++changed;
          if (!g_verify) (*texture)->Upload(0, 0, columns, rows, bitmap.pixels + origin, 0, width);
          for (; row < rows; ++row) {
            const std::size_t offset = origin + static_cast<std::size_t>(width) * row;
            std::memcpy(copy.pixels.data() + offset, bitmap.pixels + offset, columns * sizeof(std::uint32_t));
          }
        }
      }
      g_counters.tilesSkipped += total - changed;
      g_counters.tilesUploaded += changed;
      MarkClean(bitmap, changed == 0);
    }

    // Everything changed or unknown: the game uploads it all, and that is what the texture list now holds.
    void UploadAll(BitmapPixels& bitmap) {
      (this->*g_updateCache)();
      ++g_counters.uploaded;
      if (!this->m_textures.empty()) Remember(g_caches, this, this->m_textures.front(), bitmap);
      Report();
    }

    // The textures hold the surface: clean, as UpdateCache leaves it (verify: the game uploads everything anyway).
    void MarkClean(BitmapPixels& bitmap, bool unchanged) {
      if (unchanged) {
        ++g_counters.skipped;
      } else {
        ++g_counters.uploaded;
      }
      if (g_verify) {
        (this->*g_updateCache)();
      } else {
        bitmap.dirty = false;
      }
      Report();
    }
  };

  // A new surface (and its window's new texture) may reuse the addresses of a destroyed one: its copies go first.
  // Not at destruction, which the exe inlines.
  CDCBitmap* (CDCBitmap::*g_construct)(int, int);
  struct ConstructHook : CDCBitmap {
    CDCBitmap* ConstructDetour(int width, int height) {
      if (GetCurrentThreadId() != g_thread) return (this->*g_construct)(width, height);
      const auto cached = g_caches.copies.find(this);
      if (cached != g_caches.copies.end()) Forget(g_caches, cached);
      for (auto it = g_uploads.copies.begin(); it != g_uploads.copies.end();) {
        if (it->second.owner == this) {
          const auto next = std::next(it);
          Forget(g_uploads, it);
          it = next;
        } else {
          ++it;
        }
      }
      return (this->*g_construct)(width, height);
    }
  };

  struct DeviceHook : DeviceOwnerDX7 {
    int RestoreLostSurfacesDetour() {
      if (this->surfacesLost) ::Clear();
      return (this->*g_restoreLost)();
    }
  };
}

namespace {
  void ResetCache() {
    Clear();
    g_generation = 0;
    g_thread = 0;
    g_counters = Counters{};
    g_lastReport = 0;
  }
}

// Only the hooks remain: the textures hold what the game uploaded or the same pixels. The pixel copies are freed.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) { ResetCache(); }

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  ResetCache();
  g_host = host;
  g_verify = false;
  long long megabytes = 32;
  if (host->version >= 6) {
    g_verify = host->SettingBool(kName, "Verify");
    megabytes = host->SettingInt(kName, "UploadMemoryMB");
  }
  if (megabytes < 1) megabytes = 1;
  g_budget = static_cast<std::size_t>(megabytes) * 1024 * 1024;
  host->Log("%s: skipping unchanged interface uploads, up to %lld MB of copies%s", kName, megabytes,
            g_verify ? " (verify: uploads anyway, counters each second)" : "");
  return ro::Hook(host, &CDCBitmap::UploadTexture, &BitmapHook::UploadTextureDetour, g_uploadTexture, kName) &&
         ro::Hook(host, &CDCBitmap::UpdateCache, &BitmapHook::UpdateCacheDetour, g_updateCache, kName) &&
         ro::HookNamed(host, "??0CDCBitmap@@QAE@HH@Z", &ConstructHook::ConstructDetour, g_construct, kName) &&
         ro::Hook(host, &DeviceOwnerDX7::RestoreLostSurfaces, &DeviceHook::RestoreLostSurfacesDetour, g_restoreLost, kName);
}
