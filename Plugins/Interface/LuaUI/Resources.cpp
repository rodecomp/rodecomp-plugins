#include "LuaUI.h"

#include "Archive/PakRegistry.h"
#include "Render/DeviceContext/DCBitmap.h"
#include "Resource/Bitmap/BitmapImage.h"
#include "Resource/Bitmap/BitmapResource.h"
#include "Resource/Bitmap/TextureNames.h"
#include "Resource/ResourceMgr.h"
#include "UI/Buttons/ButtonState.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Buttons/UIButton.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Buttons/UIStaticBitmap.h"
#include "UI/Gauges/UIBarGraph.h"
#include "UI/Items/UIItemWnd.h"
#include "UI/Lists/UIScrollBar.h"
#include "UI/Lists/UITabControl.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIResizer.h"
#include "UI/Window/UIWindow.h"
#include "UI/Window/UIWindowMgr.h"

#include <windows.h>

#pragma comment(lib, "gdi32.lib")

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace luaui {
  namespace {
    struct CachedImage {
      std::unique_ptr<CBitmapRes> owned;
      CBitmapRes* borrowed = nullptr; // non-owning pointer from ResourceMgr when loaded from GRF texture cache
    };

    struct CachedShadowMask {
      int width = 0;
      int height = 0;
      int pad = 0;
      std::vector<std::uint8_t> alpha;
    };

    std::unordered_map<std::string, CachedImage> g_imageCache;
    std::unordered_map<std::string, CachedShadowMask> g_shadowCache;

    inline void ExtractColorRGBA(std::uint32_t color, int& r, int& g, int& b, int& a) {
      r = static_cast<int>(color & 0xFFu);
      g = static_cast<int>((color >> 8) & 0xFFu);
      b = static_cast<int>((color >> 16) & 0xFFu);
      a = static_cast<int>((color >> 24) & 0xFFu);
    }

    inline std::uint32_t BlendDibPixel(std::uint32_t dst, int srcR, int srcG, int srcB, int alpha) {
      if (alpha <= 0) {
        return dst;
      }
      if (alpha >= 255) {
        std::uint32_t out = 0xFF000000u | (static_cast<std::uint32_t>(srcR) << 16) |
                            (static_cast<std::uint32_t>(srcG) << 8) | static_cast<std::uint32_t>(srcB);
        if (out == 0xFFFF00FFu) out = 0xFFFF01FFu;
        return out;
      }
      int dstR = 0;
      int dstG = 0;
      int dstB = 0;
      if ((dst & 0x00FFFFFFu) != 0x00FF00FFu) {
        dstR = static_cast<int>((dst >> 16) & 0xFFu);
        dstG = static_cast<int>((dst >> 8) & 0xFFu);
        dstB = static_cast<int>(dst & 0xFFu);
      }
      const int inv = 255 - alpha;
      const int outR = (srcR * alpha + dstR * inv + 127) / 255;
      const int outG = (srcG * alpha + dstG * inv + 127) / 255;
      const int outB = (srcB * alpha + dstB * inv + 127) / 255;
      std::uint32_t out = 0xFF000000u | (static_cast<std::uint32_t>(outR) << 16) |
                          (static_cast<std::uint32_t>(outG) << 8) | static_cast<std::uint32_t>(outB);
      if (out == 0xFFFF00FFu) out = 0xFFFF01FFu;
      return out;
    }

    inline bool IsSourcePixelTransparent(std::uint32_t px, bool hasAlphaChannel, bool colorkeyTransparent, int& outAlpha) {
      if (colorkeyTransparent && (px & 0x00FFFFFFu) == 0x00FF00FFu) {
        outAlpha = 0;
        return true;
      }
      if (hasAlphaChannel) {
        outAlpha = static_cast<int>((px >> 24) & 0xFFu);
        return outAlpha == 0;
      }
      outAlpha = 255;
      return false;
    }

    void BlitBufferAlpha(UIWindow* window, int destX, int destY, int destW, int destH, const std::uint32_t* src,
                         bool hasAlphaChannel, bool colorkeyTransparent, float opacity) {
      if (!window || !window->geometry.surface || !src || destW <= 0 || destH <= 0 || opacity <= 0.001f) {
        return;
      }
      auto* bm = static_cast<CDCBitmap*>(window->geometry.surface);
      if (!bm->m_bitmap.pixels || bm->m_bitmap.width == 0 || bm->m_bitmap.height == 0) {
        return;
      }
      const int surfW = static_cast<int>(bm->m_bitmap.width);
      const int surfH = static_cast<int>(bm->m_bitmap.height);
      const int x0 = std::max(0, destX);
      const int y0 = std::max(0, destY);
      const int x1 = std::min(surfW, destX + destW);
      const int y1 = std::min(surfH, destY + destH);
      if (x0 >= x1 || y0 >= y1) {
        return;
      }
      const int opScale = std::clamp(static_cast<int>(opacity * 255.0f + 0.5f), 0, 255);
      if (opScale <= 0) {
        return;
      }
      bm->m_bitmap.dirty = true;
      std::uint32_t* dstPixels = bm->m_bitmap.pixels;
      for (int y = y0; y < y1; ++y) {
        const std::uint32_t* srcRow = src + static_cast<std::size_t>(y - destY) * destW;
        std::uint32_t* dstRow = dstPixels + static_cast<std::size_t>(y) * surfW;
        for (int x = x0; x < x1; ++x) {
          const std::uint32_t px = srcRow[x - destX];
          int srcA = 255;
          if (IsSourcePixelTransparent(px, hasAlphaChannel, colorkeyTransparent, srcA)) {
            continue;
          }
          const int effA = (srcA * opScale + 127) / 255;
          if (effA <= 0) continue;
          const int srcR = static_cast<int>((px >> 16) & 0xFFu);
          const int srcG = static_cast<int>((px >> 8) & 0xFFu);
          const int srcB = static_cast<int>(px & 0xFFu);
          dstRow[x] = BlendDibPixel(dstRow[x], srcR, srcG, srcB, effA);
        }
      }
    }

    // High-quality bilinear sampler with magenta-colorkey exclusion, source alpha, and opacity support.
    void BlitBitmapRegionScaledAlpha(UIWindow* window, CBitmapRes* bitmap, float srcX, float srcY, float srcW,
                                     float srcH, int destX, int destY, int destW, int destH, bool transparent,
                                     float opacity, bool applyTint = false, std::uint32_t tintColor = 0) {
      if (!window || !window->geometry.surface || !bitmap || !bitmap->image.pixels || destW <= 0 || destH <= 0 ||
          srcW <= 0.0f || srcH <= 0.0f || opacity <= 0.001f) {
        return;
      }
      auto* bm = static_cast<CDCBitmap*>(window->geometry.surface);
      if (!bm->m_bitmap.pixels || bm->m_bitmap.width == 0 || bm->m_bitmap.height == 0) {
        return;
      }
      const int bw = bitmap->image.width;
      const int bh = bitmap->image.height;
      if (bw <= 0 || bh <= 0) {
        return;
      }
      const int surfW = static_cast<int>(bm->m_bitmap.width);
      const int surfH = static_cast<int>(bm->m_bitmap.height);
      const int x0 = std::max(0, destX);
      const int y0 = std::max(0, destY);
      const int x1 = std::min(surfW, destX + destW);
      const int y1 = std::min(surfH, destY + destH);
      if (x0 >= x1 || y0 >= y1) {
        return;
      }

      const bool hasAlpha = (bitmap->image.alpha != 0);
      const float op = std::clamp(opacity, 0.0f, 1.0f);
      int tintR = 0, tintG = 0, tintB = 0, tintA = 0;
      if (applyTint) {
        ExtractColorRGBA(tintColor, tintR, tintG, tintB, tintA);
        if (tintA <= 0) applyTint = false;
      }

      const std::uint32_t* srcPixels = bitmap->image.pixels;
      std::uint32_t* dstPixels = bm->m_bitmap.pixels;
      bm->m_bitmap.dirty = true;

      const float stepX = srcW / static_cast<float>(destW);
      const float stepY = srcH / static_cast<float>(destH);

      for (int y = y0; y < y1; ++y) {
        const float fy = srcY + (static_cast<float>(y - destY) + 0.5f) * stepY - 0.5f;
        const int sy0 = std::clamp(static_cast<int>(std::floor(fy)), 0, bh - 1);
        const int sy1 = std::clamp(sy0 + 1, 0, bh - 1);
        const float wy1 = std::clamp(fy - static_cast<float>(sy0), 0.0f, 1.0f);
        const float wy0 = 1.0f - wy1;

        const std::uint32_t* row0 = srcPixels + static_cast<std::size_t>(sy0) * bw;
        const std::uint32_t* row1 = srcPixels + static_cast<std::size_t>(sy1) * bw;
        std::uint32_t* dstRow = dstPixels + static_cast<std::size_t>(y) * surfW;

        for (int x = x0; x < x1; ++x) {
          const float fx = srcX + (static_cast<float>(x - destX) + 0.5f) * stepX - 0.5f;
          const int sx0 = std::clamp(static_cast<int>(std::floor(fx)), 0, bw - 1);
          const int sx1 = std::clamp(sx0 + 1, 0, bw - 1);
          const float wx1 = std::clamp(fx - static_cast<float>(sx0), 0.0f, 1.0f);
          const float wx0 = 1.0f - wx1;

          const std::uint32_t p00 = row0[sx0];
          const std::uint32_t p10 = row0[sx1];
          const std::uint32_t p01 = row1[sx0];
          const std::uint32_t p11 = row1[sx1];

          const float weights[4] = {wx0 * wy0, wx1 * wy0, wx0 * wy1, wx1 * wy1};
          const std::uint32_t samples[4] = {p00, p10, p01, p11};

          float accumR = 0.0f;
          float accumG = 0.0f;
          float accumB = 0.0f;
          float accumA = 0.0f;
          float rgbWeight = 0.0f;

          for (int k = 0; k < 4; ++k) {
            int sa = 255;
            if (IsSourcePixelTransparent(samples[k], hasAlpha, transparent, sa)) {
              continue;
            }
            const float aNorm = static_cast<float>(sa) / 255.0f;
            const float w = weights[k] * aNorm;
            accumR += static_cast<float>((samples[k] >> 16) & 0xFFu) * w;
            accumG += static_cast<float>((samples[k] >> 8) & 0xFFu) * w;
            accumB += static_cast<float>(samples[k] & 0xFFu) * w;
            rgbWeight += w;
            accumA += w;
          }

          if (rgbWeight <= 0.001f) {
            continue;
          }

          int srcR = std::clamp(static_cast<int>(accumR / rgbWeight + 0.5f), 0, 255);
          int srcG = std::clamp(static_cast<int>(accumG / rgbWeight + 0.5f), 0, 255);
          int srcB = std::clamp(static_cast<int>(accumB / rgbWeight + 0.5f), 0, 255);
          const int effA = std::clamp(static_cast<int>(accumA * op * 255.0f + 0.5f), 0, 255);
          if (effA <= 0) {
            continue;
          }

          if (applyTint) {
            const int invT = 255 - tintA;
            srcR = (tintR * tintA + srcR * invT + 127) / 255;
            srcG = (tintG * tintA + srcG * invT + 127) / 255;
            srcB = (tintB * tintA + srcB * invT + 127) / 255;
          }

          dstRow[x] = BlendDibPixel(dstRow[x], srcR, srcG, srcB, effA);
        }
      }
    }

    void BoxBlurMaskPass(const std::vector<std::uint8_t>& src, std::vector<std::uint8_t>& dst, int w, int h,
                         int radius) {
      if (radius <= 0 || w <= 0 || h <= 0) {
        dst = src;
        return;
      }
      std::vector<std::uint8_t> temp(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
      const int kernel = radius * 2 + 1;

      // Horizontal pass
      for (int y = 0; y < h; ++y) {
        const std::uint8_t* inRow = src.data() + static_cast<std::size_t>(y) * w;
        std::uint8_t* outRow = temp.data() + static_cast<std::size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
          int sum = 0;
          for (int k = -radius; k <= radius; ++k) {
            const int sx = std::clamp(x + k, 0, w - 1);
            sum += inRow[sx];
          }
          outRow[x] = static_cast<std::uint8_t>((sum + kernel / 2) / kernel);
        }
      }

      // Vertical pass
      dst.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
      for (int y = 0; y < h; ++y) {
        std::uint8_t* outRow = dst.data() + static_cast<std::size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
          int sum = 0;
          for (int k = -radius; k <= radius; ++k) {
            const int sy = std::clamp(y + k, 0, h - 1);
            sum += temp[static_cast<std::size_t>(sy) * w + x];
          }
          outRow[x] = static_cast<std::uint8_t>((sum + kernel / 2) / kernel);
        }
      }
    }

    const CachedShadowMask* GetOrBuildDropShadow(CBitmapRes* iconBmp, const std::string& cacheKey, int iconSize,
                                                 int blur) {
      if (!iconBmp || !iconBmp->image.pixels || iconBmp->image.width <= 0 || iconBmp->image.height <= 0) {
        return nullptr;
      }
      const int clampedSize = std::clamp(iconSize, 4, 128);
      const int clampedBlur = std::clamp(blur, 0, 2);
      char suffix[48];
      std::snprintf(suffix, sizeof(suffix), "|drop|%d|%d", clampedSize, clampedBlur);
      const std::string fullKey = cacheKey + suffix;
      if (auto it = g_shadowCache.find(fullKey); it != g_shadowCache.end()) {
        return &it->second;
      }

      const int pad = clampedBlur * 2;
      const int mw = clampedSize + pad * 2;
      const int mh = clampedSize + pad * 2;
      std::vector<std::uint8_t> mask(static_cast<std::size_t>(mw) * static_cast<std::size_t>(mh), 0);

      const int bw = iconBmp->image.width;
      const int bh = iconBmp->image.height;
      const bool hasAlpha = (iconBmp->image.alpha != 0);
      const std::uint32_t* pixels = iconBmp->image.pixels;

      for (int y = 0; y < clampedSize; ++y) {
        const int sy = std::clamp((y * bh) / clampedSize, 0, bh - 1);
        const std::uint32_t* srcRow = pixels + static_cast<std::size_t>(sy) * bw;
        std::uint8_t* dstRow = mask.data() + static_cast<std::size_t>(y + pad) * mw + pad;
        for (int x = 0; x < clampedSize; ++x) {
          const int sx = std::clamp((x * bw) / clampedSize, 0, bw - 1);
          int sa = 255;
          if (!IsSourcePixelTransparent(srcRow[sx], hasAlpha, true, sa)) {
            dstRow[x] = static_cast<std::uint8_t>(sa);
          }
        }
      }

      if (clampedBlur > 0) {
        std::vector<std::uint8_t> pass1;
        BoxBlurMaskPass(mask, pass1, mw, mh, clampedBlur);
        BoxBlurMaskPass(pass1, mask, mw, mh, clampedBlur);
      }

      CachedShadowMask entry;
      entry.width = mw;
      entry.height = mh;
      entry.pad = pad;
      entry.alpha = std::move(mask);
      auto [it, _] = g_shadowCache.emplace(fullKey, std::move(entry));
      return &it->second;
    }

    const CachedShadowMask* GetOrBuildEllipseShadow(int iconSize, int blur) {
      const int clampedSize = std::clamp(iconSize, 4, 128);
      const int clampedBlur = std::clamp(blur, 0, 2);
      char keyBuf[48];
      std::snprintf(keyBuf, sizeof(keyBuf), "__ellipse__|%d|%d", clampedSize, clampedBlur);
      const std::string fullKey(keyBuf);
      if (auto it = g_shadowCache.find(fullKey); it != g_shadowCache.end()) {
        return &it->second;
      }

      const int pad = clampedBlur * 2 + 2;
      const int mw = clampedSize + pad * 2;
      const int mh = clampedSize + pad * 2;
      std::vector<std::uint8_t> mask(static_cast<std::size_t>(mw) * static_cast<std::size_t>(mh), 0);

      const float cx = static_cast<float>(pad) + static_cast<float>(clampedSize) * 0.5f;
      const float cy = static_cast<float>(pad) + static_cast<float>(clampedSize) * 0.86f;
      const float rx = std::max(2.0f, static_cast<float>(clampedSize) * 0.42f);
      const float ry = std::max(1.5f, static_cast<float>(clampedSize) * 0.16f);

      for (int y = 0; y < mh; ++y) {
        const float dy = (static_cast<float>(y) + 0.5f - cy) / ry;
        const float dy2 = dy * dy;
        if (dy2 >= 1.25f) continue;
        std::uint8_t* dstRow = mask.data() + static_cast<std::size_t>(y) * mw;
        for (int x = 0; x < mw; ++x) {
          const float dx = (static_cast<float>(x) + 0.5f - cx) / rx;
          const float d2 = dx * dx + dy2;
          if (d2 < 1.0f) {
            // Smooth radial falloff (soft oval)
            const float falloff = 1.0f - d2;
            const float intensity = falloff * falloff;
            dstRow[x] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(intensity * 255.0f + 0.5f), 0, 255));
          }
        }
      }

      if (clampedBlur > 0) {
        std::vector<std::uint8_t> blurred;
        BoxBlurMaskPass(mask, blurred, mw, mh, clampedBlur);
        mask = std::move(blurred);
      }

      CachedShadowMask entry;
      entry.width = mw;
      entry.height = mh;
      entry.pad = pad;
      entry.alpha = std::move(mask);
      auto [it, _] = g_shadowCache.emplace(fullKey, std::move(entry));
      return &it->second;
    }

    std::string ToLowerAscii(const std::string& input) {
      std::string result = input;
      for (char& ch : result) {
        if (ch >= 'A' && ch <= 'Z') {
          ch = static_cast<char>(ch - 'A' + 'a');
        }
      }
      return result;
    }

    bool StartsWithInsensitive(const std::string& text, const char* prefix) {
      const std::size_t len = std::strlen(prefix);
      if (text.size() < len) {
        return false;
      }
      for (std::size_t i = 0; i < len; ++i) {
        if (std::tolower(static_cast<unsigned char>(text[i])) != std::tolower(static_cast<unsigned char>(prefix[i]))) {
          return false;
        }
      }
      return true;
    }

    bool ReadDiskFile(const std::string& path, std::vector<char>& outBytes) {
      HANDLE file = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
      if (file == INVALID_HANDLE_VALUE) {
        return false;
      }
      LARGE_INTEGER fileSize{};
      if (!GetFileSizeEx(file, &fileSize) || fileSize.QuadPart <= 0 || fileSize.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(file);
        return false;
      }
      outBytes.resize(static_cast<std::size_t>(fileSize.QuadPart));
      DWORD bytesRead = 0;
      const BOOL ok = ReadFile(file, outBytes.data(), static_cast<DWORD>(outBytes.size()), &bytesRead, nullptr);
      CloseHandle(file);
      if (!ok || bytesRead != outBytes.size()) {
        outBytes.clear();
        return false;
      }
      return true;
    }

    bool DiskFileExists(const std::string& path) {
      const DWORD attrs = GetFileAttributesA(path.c_str());
      return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
    }

    bool ReadArchiveFile(const std::string& path, std::vector<char>& outBytes) {
      std::uint32_t size = 0;
      void* data = g_pakRegistry.ReadArchive(path.c_str(), &size);
      if (!data || size == 0) {
        if (data) {
          g_pakRegistry.Free(data);
        }
        return false;
      }
      outBytes.resize(size);
      std::memcpy(outBytes.data(), data, size);
      g_pakRegistry.Free(data);
      return true;
    }

    void BlitNineSlice(UIWindow* window, CBitmapRes* bitmap, int destX, int destY, int destW, int destH,
                       bool transparent, const NineSlice& slice, float opacity = 1.0f) {
      if (!window || !window->geometry.surface || !bitmap || !bitmap->image.pixels || destW <= 0 || destH <= 0) {
        return;
      }
      const int srcW = bitmap->image.width;
      const int srcH = bitmap->image.height;
      if (srcW <= 0 || srcH <= 0) {
        return;
      }

      const int l = std::clamp(slice.left, 0, std::min(srcW / 2, destW / 2));
      const int r = std::clamp(slice.right, 0, std::min(srcW - l, destW - l));
      const int t = std::clamp(slice.top, 0, std::min(srcH / 2, destH / 2));
      const int b = std::clamp(slice.bottom, 0, std::min(srcH - t, destH - t));

      const int srcMidW = std::max(1, srcW - l - r);
      const int srcMidH = std::max(1, srcH - t - b);
      const int dstMidW = std::max(0, destW - l - r);
      const int dstMidH = std::max(0, destH - t - b);

      std::vector<std::uint32_t> buffer(static_cast<std::size_t>(destW) * static_cast<std::size_t>(destH));
      const std::uint32_t* src = bitmap->image.pixels;

      for (int y = 0; y < destH; ++y) {
        int sy = 0;
        if (y < t) {
          sy = y;
        } else if (y >= destH - b) {
          sy = srcH - b + (y - (destH - b));
        } else if (dstMidH > 0) {
          sy = t + ((y - t) * srcMidH) / dstMidH;
        }
        sy = std::clamp(sy, 0, srcH - 1);

        std::uint32_t* dstRow = buffer.data() + static_cast<std::size_t>(y) * destW;
        const std::uint32_t* srcRow = src + static_cast<std::size_t>(sy) * srcW;

        for (int x = 0; x < destW; ++x) {
          int sx = 0;
          if (x < l) {
            sx = x;
          } else if (x >= destW - r) {
            sx = srcW - r + (x - (destW - r));
          } else if (dstMidW > 0) {
            sx = l + ((x - l) * srcMidW) / dstMidW;
          }
          sx = std::clamp(sx, 0, srcW - 1);
          dstRow[x] = srcRow[sx];
        }
      }

      if (opacity < 0.999f || bitmap->image.alpha != 0) {
        BlitBufferAlpha(window, destX, destY, destW, destH, buffer.data(), bitmap->image.alpha != 0, transparent,
                        opacity);
      } else {
        static_cast<CDCBitmap*>(window->geometry.surface)->SetAlpha(false);
        window->geometry.surface->Copy(destX, destY, destW, destH, buffer.data(), transparent ? 1 : 0);
      }
    }

    std::wstring ToWideText(const std::string& text) {
      if (text.empty()) {
        return {};
      }
      int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), static_cast<int>(text.size()),
                                       nullptr, 0);
      UINT codePage = CP_UTF8;
      if (needed <= 0) {
        codePage = CP_ACP;
        needed = MultiByteToWideChar(CP_ACP, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
      }
      if (needed <= 0) {
        return {};
      }
      std::wstring out(static_cast<std::size_t>(needed), L'\0');
      MultiByteToWideChar(codePage, 0, text.c_str(), static_cast<int>(text.size()), &out[0], needed);
      return out;
    }

    HFONT CreateRotatedTabFont(int fontSize, bool bold, int angleDeg) {
      const int height = -std::max(8, fontSize + 2);
      const int escapement = angleDeg * 10;
      return CreateFontW(height, 0, escapement, escapement, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY,
                         DEFAULT_PITCH | FF_SWISS, L"Tahoma");
    }

    bool MeasureRotatedText(UIWindow* window, const std::string& label, int fontSize, bool bold, int angleDeg,
                            int& outW, int& outH) {
      outW = 0;
      outH = 0;
      if (!window || !window->geometry.surface || label.empty()) {
        return false;
      }
      const std::wstring wtext = ToWideText(label);
      if (wtext.empty()) {
        return false;
      }
      HDC hdc = nullptr;
      if (!window->geometry.surface->GetDC(&hdc) || !hdc) {
        return false;
      }
      HFONT font = CreateRotatedTabFont(fontSize, bold, angleDeg);
      HGDIOBJ prevFont = font ? SelectObject(hdc, font) : nullptr;
      SIZE sz{};
      const BOOL ok = GetTextExtentPoint32W(hdc, wtext.c_str(), static_cast<int>(wtext.size()), &sz);
      if (prevFont) SelectObject(hdc, prevFont);
      if (font) DeleteObject(font);
      window->geometry.surface->ReleaseDC(hdc);
      if (!ok) {
        return false;
      }
      // Rotated 90 or 270 deg swaps text width and height
      outW = sz.cy;
      outH = sz.cx;
      return true;
    }

    void DrawRotatedTextCentered(UIWindow* window, int boxX, int boxY, int boxW, int boxH, const std::string& label,
                                 int fontSize, bool bold, std::uint32_t color, int angleDeg, const RECT& clipRect) {
      if (!window || !window->geometry.surface || label.empty()) {
        return;
      }
      const std::wstring wtext = ToWideText(label);
      if (wtext.empty()) {
        return;
      }
      HDC hdc = nullptr;
      if (!window->geometry.surface->GetDC(&hdc) || !hdc) {
        return;
      }
      HFONT font = CreateRotatedTabFont(fontSize, bold, angleDeg);
      HGDIOBJ prevFont = font ? SelectObject(hdc, font) : nullptr;
      const int prevBk = SetBkMode(hdc, TRANSPARENT);
      const COLORREF prevColor = SetTextColor(hdc, static_cast<COLORREF>(color & 0x00FFFFFFu));
      const UINT prevAlign = SetTextAlign(hdc, TA_TOP | TA_LEFT);

      SIZE sz{};
      if (GetTextExtentPoint32W(hdc, wtext.c_str(), static_cast<int>(wtext.size()), &sz)) {
        int drawX = boxX;
        int drawY = boxY;
        if (angleDeg == 270) {
          drawX = boxX + (boxW + sz.cy) / 2;
          drawY = boxY + (boxH - sz.cx) / 2;
        } else {
          // 90 deg CCW (reading bottom-to-top)
          drawX = boxX + (boxW - sz.cy) / 2;
          drawY = boxY + (boxH + sz.cx) / 2;
        }
        ExtTextOutW(hdc, drawX, drawY, ETO_CLIPPED, &clipRect, wtext.c_str(), static_cast<UINT>(wtext.size()), nullptr);
      }

      SetTextAlign(hdc, prevAlign);
      SetTextColor(hdc, prevColor);
      SetBkMode(hdc, prevBk);
      if (prevFont) SelectObject(hdc, prevFont);
      if (font) DeleteObject(font);
      window->geometry.surface->ReleaseDC(hdc);
    }

    int MeasureStackedCharWidth(UIWindow* window, const std::string& label, int fontSize, unsigned char bold) {
      int widest = 8;
      char ch[2] = {0, 0};
      for (unsigned char c : label) {
        if (c < 0x80) {
          ch[0] = static_cast<char>(c);
          widest = std::max(widest, window->TextWidth(ch, 1, 0, fontSize, bold, 0));
        } else {
          widest = std::max(widest, fontSize);
        }
      }
      return widest;
    }
  }

  void LogInfo(const char* format, ...) {
    if (!g_host) return;
    char buffer[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    g_host->Log("%s: %s", kName, buffer);
  }

  void LogError(const char* format, ...) {
    if (!g_host) return;
    char buffer[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    g_host->Log("%s [ERROR]: %s", kName, buffer);
  }

  void LogDebug(const char* format, ...) {
    if (!g_host || !g_settings.logDebug) return;
    char buffer[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    g_host->Log("%s [DEBUG]: %s", kName, buffer);
  }

  void ChatPrint(const char* text, std::uint32_t color) {
    if (!text) return;
    g_windowMgr.SendNotice(UIM_PUSHINTOCHATHISTORY, reinterpret_cast<std::intptr_t>(text), color, 0, 0, 0);
  }

  std::string NormalizeSlashes(const std::string& path) {
    std::string out = path;
    for (char& ch : out) {
      if (ch == '/') {
        ch = '\\';
      }
    }
    while (out.size() >= 2 && out[0] == '.' && out[1] == '\\') {
      out.erase(0, 2);
    }
    while (!out.empty() && out[0] == '\\') {
      out.erase(0, 1);
    }
    return out;
  }

  std::string BuildInterfacePath(const std::string& relativePath) {
    std::string normalized = NormalizeSlashes(relativePath);
    if (StartsWithInsensitive(normalized, "data\\")) {
      return normalized;
    }
    std::string root = NormalizeSlashes(g_settings.rootFolder);
    if (!root.empty() && !StartsWithInsensitive(normalized, (root + "\\").c_str())) {
      return "data\\" + root + "\\" + normalized;
    }
    return "data\\" + normalized;
  }

  bool ReadResourceBytes(const std::string& relativeOrDataPath, std::vector<char>& outBytes, std::string* resolvedOut) {
    const std::string normalized = NormalizeSlashes(relativeOrDataPath);
    if (normalized.empty()) {
      return false;
    }

    std::vector<std::string> candidates;
    if (normalized.size() >= 2 && normalized[1] == ':') {
      candidates.push_back(normalized);
    } else if (StartsWithInsensitive(normalized, "data\\")) {
      candidates.push_back(normalized);
    } else {
      candidates.push_back("data\\" + normalized);
      if (!g_settings.rootFolder.empty()) {
        const std::string rootPrefix = NormalizeSlashes(g_settings.rootFolder) + "\\";
        if (!StartsWithInsensitive(normalized, rootPrefix.c_str())) {
          candidates.push_back("data\\" + rootPrefix + normalized);
        }
      }
      candidates.push_back("data\\texture\\" + normalized);
      candidates.push_back(normalized);
    }

    // Priority 1: Loose external files on disk (always take precedence over GRF)
    for (const std::string& candidate : candidates) {
      if (ReadDiskFile(candidate, outBytes)) {
        if (resolvedOut) *resolvedOut = candidate;
        return true;
      }
    }

    // Priority 2: GRF archives via PakRegistry
    for (const std::string& candidate : candidates) {
      if (ReadArchiveFile(candidate, outBytes)) {
        if (resolvedOut) *resolvedOut = candidate;
        return true;
      }
    }

    return false;
  }

  bool ResourceFileExists(const std::string& relativeOrDataPath) {
    const std::string normalized = NormalizeSlashes(relativeOrDataPath);
    if (normalized.empty()) {
      return false;
    }

    std::vector<std::string> candidates;
    if (normalized.size() >= 2 && normalized[1] == ':') {
      candidates.push_back(normalized);
    } else if (StartsWithInsensitive(normalized, "data\\")) {
      candidates.push_back(normalized);
    } else {
      candidates.push_back("data\\" + normalized);
      if (!g_settings.rootFolder.empty()) {
        const std::string rootPrefix = NormalizeSlashes(g_settings.rootFolder) + "\\";
        if (!StartsWithInsensitive(normalized, rootPrefix.c_str())) {
          candidates.push_back("data\\" + rootPrefix + normalized);
        }
      }
      candidates.push_back("data\\texture\\" + normalized);
      candidates.push_back(normalized);
    }

    for (const std::string& candidate : candidates) {
      if (DiskFileExists(candidate)) {
        return true;
      }
    }
    for (const std::string& candidate : candidates) {
      if (g_pakRegistry.Exists(candidate.c_str(), false)) {
        return true;
      }
    }
    return false;
  }

  CBitmapRes* LoadCustomImage(const std::string& path) {
    if (path.empty()) {
      return nullptr;
    }

    const std::string normalized = NormalizeSlashes(path);
    const std::string key = ToLowerAscii(normalized);
    if (auto it = g_imageCache.find(key); it != g_imageCache.end()) {
      return it->second.owned ? it->second.owned.get() : it->second.borrowed;
    }

    // Attempt external-first load (data/Interface/..., data/texture/..., then GRF)
    std::vector<char> bytes;
    std::string resolved;
    if (ReadResourceBytes(normalized, bytes, &resolved)) {
      auto bitmap = std::make_unique<CBitmapRes>();
      if (bitmap->Decode(resolved.c_str(), bytes.data(), static_cast<int>(bytes.size()), false)) {
        CBitmapRes* raw = bitmap.get();
        g_imageCache.emplace(key, CachedImage{std::move(bitmap), nullptr});
        LogDebug("loaded image '%s' from '%s' (%dx%d)", path.c_str(), resolved.c_str(), raw->image.width,
                 raw->image.height);
        return raw;
      }
      LogError("failed to decode image '%s' (resolved '%s')", path.c_str(), resolved.c_str());
      return nullptr;
    }

    // Fallback to native ResourceMgr + Resolve (supports Korean "유저인터페이스\\..." & active skin aliases)
    if (CBitmapRes* native = static_cast<CBitmapRes*>(ResourceMgr::Instance().Load(Resolve(normalized.c_str())))) {
      g_imageCache.emplace(key, CachedImage{nullptr, native});
      return native;
    }

    LogError("image not found: '%s'", path.c_str());
    return nullptr;
  }

  void ClearImageCache() {
    for (auto& entry : g_imageCache) {
      if (entry.second.owned) {
        entry.second.owned->Unload();
      }
    }
    g_imageCache.clear();
    g_shadowCache.clear();
  }

  void FillRectAlpha(UIWindow* window, int x, int y, int width, int height, std::uint32_t color) {
    if (!window || !window->geometry.surface || width <= 0 || height <= 0) {
      return;
    }
    int r = 0, g = 0, b = 0, a = 0;
    ExtractColorRGBA(color, r, g, b, a);
    if (a <= 0) {
      return;
    }
    if (a >= 255) {
      window->FillRegion(x, y, width, height, ColorRGB(color));
      return;
    }
    auto* bm = static_cast<CDCBitmap*>(window->geometry.surface);
    if (!bm->m_bitmap.pixels || bm->m_bitmap.width == 0 || bm->m_bitmap.height == 0) {
      return;
    }
    const int surfW = static_cast<int>(bm->m_bitmap.width);
    const int surfH = static_cast<int>(bm->m_bitmap.height);
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(surfW, x + width);
    const int y1 = std::min(surfH, y + height);
    if (x0 >= x1 || y0 >= y1) {
      return;
    }
    bm->m_bitmap.dirty = true;
    std::uint32_t* pixels = bm->m_bitmap.pixels;
    for (int py = y0; py < y1; ++py) {
      std::uint32_t* row = pixels + static_cast<std::size_t>(py) * surfW;
      for (int px = x0; px < x1; ++px) {
        row[px] = BlendDibPixel(row[px], r, g, b, a);
      }
    }
  }

  void DrawRectOutlineAlpha(UIWindow* window, int x, int y, int width, int height, std::uint32_t color, int thickness) {
    if (!window || !window->geometry.surface || width <= 0 || height <= 0 || thickness <= 0) {
      return;
    }
    const int a = ColorAlpha(color);
    if (a <= 0) {
      return;
    }
    const int t = std::min(thickness, std::min(width, height));
    if (t * 2 >= width || t * 2 >= height) {
      FillRectAlpha(window, x, y, width, height, color);
      return;
    }
    // Non-overlapping strips so translucent borders have uniform alpha at all 4 corners
    FillRectAlpha(window, x, y, width, t, color);                          // top
    FillRectAlpha(window, x, y + height - t, width, t, color);             // bottom
    FillRectAlpha(window, x, y + t, t, height - t * 2, color);             // left
    FillRectAlpha(window, x + width - t, y + t, t, height - t * 2, color); // right
  }

  void FillRoundedRectAlpha(UIWindow* window, int x, int y, int width, int height, int radius, std::uint32_t color) {
    if (!window || !window->geometry.surface || width <= 0 || height <= 0) {
      return;
    }
    if (radius <= 0) {
      FillRectAlpha(window, x, y, width, height, color);
      return;
    }
    int r = 0, g = 0, b = 0, a = 0;
    ExtractColorRGBA(color, r, g, b, a);
    if (a <= 0) {
      return;
    }
    auto* bm = static_cast<CDCBitmap*>(window->geometry.surface);
    if (!bm->m_bitmap.pixels || bm->m_bitmap.width == 0 || bm->m_bitmap.height == 0) {
      return;
    }
    const int surfW = static_cast<int>(bm->m_bitmap.width);
    const int surfH = static_cast<int>(bm->m_bitmap.height);
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(surfW, x + width);
    const int y1 = std::min(surfH, y + height);
    if (x0 >= x1 || y0 >= y1) {
      return;
    }

    const float rf = static_cast<float>(std::clamp(radius, 0, std::min(width, height) / 2));
    const float halfW = static_cast<float>(width) * 0.5f;
    const float halfH = static_cast<float>(height) * 0.5f;
    const float cx = static_cast<float>(x) + halfW;
    const float cy = static_cast<float>(y) + halfH;
    const float innerX = halfW - rf;
    const float innerY = halfH - rf;

    bm->m_bitmap.dirty = true;
    std::uint32_t* pixels = bm->m_bitmap.pixels;
    for (int py = y0; py < y1; ++py) {
      const float qy = std::fabs((static_cast<float>(py) + 0.5f) - cy) - innerY;
      std::uint32_t* row = pixels + static_cast<std::size_t>(py) * surfW;
      for (int px = x0; px < x1; ++px) {
        const float qx = std::fabs((static_cast<float>(px) + 0.5f) - cx) - innerX;
        const float ox = std::max(qx, 0.0f);
        const float oy = std::max(qy, 0.0f);
        const float dist = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - rf;
        const float cov = std::clamp(0.5f - dist, 0.0f, 1.0f);
        if (cov <= 0.001f) continue;

        const bool dstIsKey = ((row[px] & 0x00FFFFFFu) == 0x00FF00FFu);
        if (dstIsKey && cov < 0.5f) {
          continue; // Keep crisp colorkey corner silhouette without dark fringe
        }
        const int effA = dstIsKey ? a : static_cast<int>(static_cast<float>(a) * cov + 0.5f);
        if (effA <= 0) continue;
        row[px] = BlendDibPixel(row[px], r, g, b, effA);
      }
    }
  }

  void DrawRoundedRectOutlineAlpha(UIWindow* window, int x, int y, int width, int height, int radius,
                                   std::uint32_t color, int thickness) {
    if (!window || !window->geometry.surface || width <= 0 || height <= 0 || thickness <= 0) {
      return;
    }
    if (radius <= 0) {
      DrawRectOutlineAlpha(window, x, y, width, height, color, thickness);
      return;
    }
    int r = 0, g = 0, b = 0, a = 0;
    ExtractColorRGBA(color, r, g, b, a);
    if (a <= 0) {
      return;
    }
    auto* bm = static_cast<CDCBitmap*>(window->geometry.surface);
    if (!bm->m_bitmap.pixels || bm->m_bitmap.width == 0 || bm->m_bitmap.height == 0) {
      return;
    }
    const int surfW = static_cast<int>(bm->m_bitmap.width);
    const int surfH = static_cast<int>(bm->m_bitmap.height);
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(surfW, x + width);
    const int y1 = std::min(surfH, y + height);
    if (x0 >= x1 || y0 >= y1) {
      return;
    }

    const float rf = static_cast<float>(std::clamp(radius, 0, std::min(width, height) / 2));
    const float thickF = static_cast<float>(thickness);
    const float halfW = static_cast<float>(width) * 0.5f;
    const float halfH = static_cast<float>(height) * 0.5f;
    const float cx = static_cast<float>(x) + halfW;
    const float cy = static_cast<float>(y) + halfH;
    const float innerX = halfW - rf;
    const float innerY = halfH - rf;

    bm->m_bitmap.dirty = true;
    std::uint32_t* pixels = bm->m_bitmap.pixels;
    for (int py = y0; py < y1; ++py) {
      const float qy = std::fabs((static_cast<float>(py) + 0.5f) - cy) - innerY;
      std::uint32_t* row = pixels + static_cast<std::size_t>(py) * surfW;
      for (int px = x0; px < x1; ++px) {
        const float qx = std::fabs((static_cast<float>(px) + 0.5f) - cx) - innerX;
        const float ox = std::max(qx, 0.0f);
        const float oy = std::max(qy, 0.0f);
        const float dist = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - rf;
        const float covOut = std::clamp(0.5f - dist, 0.0f, 1.0f);
        const float covIn = std::clamp(0.5f - (dist + thickF), 0.0f, 1.0f);
        const float cov = std::max(0.0f, covOut - covIn);
        if (cov <= 0.001f) continue;

        const bool dstIsKey = ((row[px] & 0x00FFFFFFu) == 0x00FF00FFu);
        if (dstIsKey && covOut < 0.5f) {
          continue;
        }
        const int effA = dstIsKey ? a : static_cast<int>(static_cast<float>(a) * cov + 0.5f);
        if (effA <= 0) continue;
        row[px] = BlendDibPixel(row[px], r, g, b, effA);
      }
    }
  }

  void DrawRoundedRectAlpha(UIWindow* window, int x, int y, int width, int height, std::uint32_t color, int thickness) {
    if (!window || !window->geometry.surface || width <= 1 || height <= 1 || thickness <= 0) {
      return;
    }
    const int a = ColorAlpha(color);
    if (a <= 0) {
      return;
    }
    if (a >= 255 && thickness == 1) {
      window->DrawRoundedOutline(x, y, width, height, ColorRGB(color));
      return;
    }
    if (width <= 3 || height <= 3) {
      DrawRectOutlineAlpha(window, x, y, width, height, color, thickness);
      return;
    }
    // Outer chamfered ring (skips the 4 extreme corner pixels)
    FillRectAlpha(window, x + 1, y, width - 2, 1, color);              // top
    FillRectAlpha(window, x + 1, y + height - 1, width - 2, 1, color); // bottom
    FillRectAlpha(window, x, y + 1, 1, height - 2, color);             // left
    FillRectAlpha(window, x + width - 1, y + 1, 1, height - 2, color); // right
    if (thickness > 1) {
      DrawRectOutlineAlpha(window, x + 1, y + 1, width - 2, height - 2, color, thickness - 1);
    }
  }

  void DrawImage(UIWindow* window, CBitmapRes* bitmap, int x, int y, int width, int height, BackgroundMode mode,
                 bool transparent, const NineSlice& slice, float opacity) {
    if (!window || !window->geometry.surface || !bitmap || !bitmap->image.pixels) {
      return;
    }
    const float op = std::clamp(opacity, 0.0f, 1.0f);
    if (op <= 0.001f) {
      return;
    }
    const int bw = bitmap->image.width;
    const int bh = bitmap->image.height;
    if (bw <= 0 || bh <= 0) {
      return;
    }
    if (width <= 0) width = bw;
    if (height <= 0) height = bh;

    switch (mode) {
    case BackgroundMode::Direct:
      if (op >= 0.999f && bitmap->image.alpha == 0) {
        window->DrawBitmap(x, y, bitmap, transparent ? 1 : 0);
      } else {
        BlitBufferAlpha(window, x, y, bw, bh, bitmap->image.pixels, bitmap->image.alpha != 0, transparent, op);
      }
      break;
    case BackgroundMode::Stretch:
      if (op >= 0.999f && bitmap->image.alpha == 0) {
        if (bw == width && bh == height) {
          window->DrawBitmap(x, y, bitmap, transparent ? 1 : 0);
        } else {
          static_cast<CDCBitmap*>(window->geometry.surface)->SetAlpha(false);
          window->DrawBitmapScaled(x, y, width, height, bitmap, transparent ? 1 : 0);
        }
      } else {
        BlitBitmapRegionScaledAlpha(window, bitmap, 0.0f, 0.0f, static_cast<float>(bw), static_cast<float>(bh), x, y,
                                    width, height, transparent, op);
      }
      break;
    case BackgroundMode::Tile: {
      for (int ty = 0; ty < height; ty += bh) {
        for (int tx = 0; tx < width; tx += bw) {
          const int copyW = std::min(bw, width - tx);
          const int copyH = std::min(bh, height - ty);
          if (op >= 0.999f && bitmap->image.alpha == 0) {
            if (copyW == bw && copyH == bh) {
              window->DrawBitmap(x + tx, y + ty, bitmap, transparent ? 1 : 0);
            } else {
              window->DrawBitmapRegion(x + tx, y + ty, bitmap, transparent, false, 0, 0, copyW, copyH);
            }
          } else {
            BlitBitmapRegionScaledAlpha(window, bitmap, 0.0f, 0.0f, static_cast<float>(copyW),
                                        static_cast<float>(copyH), x + tx, y + ty, copyW, copyH, transparent, op);
          }
        }
      }
      break;
    }
    case BackgroundMode::NineSlice:
      BlitNineSlice(window, bitmap, x, y, width, height, transparent, slice, op);
      break;
    case BackgroundMode::Cover: {
      const float scaleX = static_cast<float>(width) / static_cast<float>(bw);
      const float scaleY = static_cast<float>(height) / static_cast<float>(bh);
      const float scale = std::max(scaleX, scaleY);
      const float cropW = static_cast<float>(width) / scale;
      const float cropH = static_cast<float>(height) / scale;
      const float srcX = (static_cast<float>(bw) - cropW) * 0.5f;
      const float srcY = (static_cast<float>(bh) - cropH) * 0.5f;
      BlitBitmapRegionScaledAlpha(window, bitmap, srcX, srcY, cropW, cropH, x, y, width, height, transparent, op);
      break;
    }
    case BackgroundMode::Contain: {
      const float scaleX = static_cast<float>(width) / static_cast<float>(bw);
      const float scaleY = static_cast<float>(height) / static_cast<float>(bh);
      const float scale = std::min(scaleX, scaleY);
      const int fitW = std::max(1, static_cast<int>(static_cast<float>(bw) * scale + 0.5f));
      const int fitH = std::max(1, static_cast<int>(static_cast<float>(bh) * scale + 0.5f));
      const int offX = x + (width - fitW) / 2;
      const int offY = y + (height - fitH) / 2;
      BlitBitmapRegionScaledAlpha(window, bitmap, 0.0f, 0.0f, static_cast<float>(bw), static_cast<float>(bh), offX,
                                  offY, fitW, fitH, transparent, op);
      break;
    }
    }
  }

  void DrawWindowBackground(UIWindow* window, const ControlStyle& style) {
    if (!window || !window->geometry.surface) {
      return;
    }
    const int w = window->geometry.width;
    const int h = window->geometry.height;
    const int radius = style.borderRadius > 0 ? style.borderRadius : (style.borderRounded ? 2 : 0);

    if (style.hasBackgroundColor) {
      FillRoundedRectAlpha(window, 0, 0, w, h, radius, style.backgroundColor);
    }
    if (!style.backgroundPath.empty()) {
      if (CBitmapRes* bg = LoadCustomImage(style.backgroundPath)) {
        DrawImage(window, bg, 0, 0, w, h, style.backgroundMode, style.backgroundTransparent, style.backgroundSlice,
                  style.backgroundOpacity);
      }
      // Clip rounded window corners cleanly back to colorkey when a background photo was drawn
      if (radius > 0) {
        auto* bm = static_cast<CDCBitmap*>(window->geometry.surface);
        if (bm->m_bitmap.pixels && bm->m_bitmap.width > 0 && bm->m_bitmap.height > 0) {
          const int surfW = static_cast<int>(bm->m_bitmap.width);
          const int surfH = static_cast<int>(bm->m_bitmap.height);
          const float rf = static_cast<float>(std::clamp(radius, 0, std::min(w, h) / 2));
          const float halfW = static_cast<float>(w) * 0.5f;
          const float halfH = static_cast<float>(h) * 0.5f;
          const float innerX = halfW - rf;
          const float innerY = halfH - rf;
          const int limW = std::min(w, surfW);
          const int limH = std::min(h, surfH);
          for (int py = 0; py < limH; ++py) {
            if (py >= radius && py < limH - radius) continue;
            const float qy = std::fabs((static_cast<float>(py) + 0.5f) - halfH) - innerY;
            std::uint32_t* row = bm->m_bitmap.pixels + static_cast<std::size_t>(py) * surfW;
            for (int px = 0; px < limW; ++px) {
              if (px >= radius && px < limW - radius) continue;
              const float qx = std::fabs((static_cast<float>(px) + 0.5f) - halfW) - innerX;
              const float ox = std::max(qx, 0.0f);
              const float oy = std::max(qy, 0.0f);
              const float dist = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - rf;
              if (dist > 0.0f) {
                row[px] = 0xFFFF00FFu;
              }
            }
          }
          bm->m_bitmap.dirty = true;
        }
      }
    }
    if (style.hasBackgroundTint) {
      FillRoundedRectAlpha(window, 0, 0, w, h, radius, style.backgroundTint);
    }
  }

  void DrawBorder(UIWindow* window, std::uint32_t color, int thickness, bool rounded) {
    if (!window || !window->geometry.surface || thickness <= 0) {
      return;
    }
    const int w = window->geometry.width;
    const int h = window->geometry.height;
    if (w <= 1 || h <= 1) {
      return;
    }
    if (rounded) {
      DrawRoundedRectAlpha(window, 0, 0, w, h, color, thickness);
    } else {
      DrawRectOutlineAlpha(window, 0, 0, w, h, color, thickness);
    }
  }

  void DrawWindowBorders(UIWindow* window, const ControlStyle& style) {
    if (!window || !window->geometry.surface) {
      return;
    }
    const int w = window->geometry.width;
    const int h = window->geometry.height;
    if (w <= 1 || h <= 1) {
      return;
    }
    int inset = 0;
    if (style.hasBorder && style.borderThickness > 0) {
      if (style.borderRadius > 0) {
        DrawRoundedRectOutlineAlpha(window, 0, 0, w, h, style.borderRadius, style.borderColor, style.borderThickness);
      } else {
        DrawBorder(window, style.borderColor, style.borderThickness, style.borderRounded);
      }
      inset = style.borderThickness;
    }
    if (style.hasInnerBorder && style.innerBorderThickness > 0) {
      const int iw = w - inset * 2;
      const int ih = h - inset * 2;
      if (iw > 1 && ih > 1) {
        const int innerRad = std::max(0, style.borderRadius - inset);
        if (innerRad > 0) {
          DrawRoundedRectOutlineAlpha(window, inset, inset, iw, ih, innerRad, style.innerBorderColor,
                                      style.innerBorderThickness);
        } else if (style.borderRounded) {
          DrawRoundedRectAlpha(window, inset, inset, iw, ih, style.innerBorderColor, style.innerBorderThickness);
        } else {
          DrawRectOutlineAlpha(window, inset, inset, iw, ih, style.innerBorderColor, style.innerBorderThickness);
        }
      }
    }
  }

  void DrawItemShadow(UIWindow* window, CBitmapRes* iconBmp, const std::string& cacheKey, int iconX, int iconY,
                      const ItemVisualStyle& style) {
    if (!window || !window->geometry.surface || style.shadowType == ItemShadowType::None) {
      return;
    }
    int r = 0, g = 0, b = 0, shadowA = 0;
    ExtractColorRGBA(style.shadowColor, r, g, b, shadowA);
    if (shadowA <= 0) {
      return;
    }

    const CachedShadowMask* mask = nullptr;
    if (style.shadowType == ItemShadowType::Drop) {
      mask = GetOrBuildDropShadow(iconBmp, cacheKey, style.iconSize, style.shadowBlur);
    } else if (style.shadowType == ItemShadowType::Ellipse) {
      mask = GetOrBuildEllipseShadow(style.iconSize, style.shadowBlur);
    }
    if (!mask || mask->alpha.empty()) {
      return;
    }

    auto* bm = static_cast<CDCBitmap*>(window->geometry.surface);
    if (!bm->m_bitmap.pixels || bm->m_bitmap.width == 0 || bm->m_bitmap.height == 0) {
      return;
    }
    const int surfW = static_cast<int>(bm->m_bitmap.width);
    const int surfH = static_cast<int>(bm->m_bitmap.height);
    const int dstX = iconX + style.shadowOffsetX - mask->pad;
    const int dstY = iconY + style.shadowOffsetY - mask->pad;
    const int x0 = std::max(0, dstX);
    const int y0 = std::max(0, dstY);
    const int x1 = std::min(surfW, dstX + mask->width);
    const int y1 = std::min(surfH, dstY + mask->height);
    if (x0 >= x1 || y0 >= y1) {
      return;
    }

    bm->m_bitmap.dirty = true;
    std::uint32_t* dstPixels = bm->m_bitmap.pixels;
    for (int y = y0; y < y1; ++y) {
      const std::uint8_t* mRow = mask->alpha.data() + static_cast<std::size_t>(y - dstY) * mask->width;
      std::uint32_t* dRow = dstPixels + static_cast<std::size_t>(y) * surfW;
      for (int x = x0; x < x1; ++x) {
        const int ma = mRow[x - dstX];
        if (ma <= 0) continue;
        const int effA = (ma * shadowA + 127) / 255;
        if (effA <= 0) continue;
        dRow[x] = BlendDibPixel(dRow[x], r, g, b, effA);
      }
    }
  }

  void DrawItemIconStyled(UIWindow* window, CBitmapRes* iconBmp, int iconX, int iconY, int iconSize, bool applyTint,
                          std::uint32_t tintColor) {
    if (!window || !window->geometry.surface || !iconBmp || !iconBmp->image.pixels) {
      return;
    }
    const int clampedSize = std::clamp(iconSize, 4, 128);
    const int bw = iconBmp->image.width;
    const int bh = iconBmp->image.height;
    if (bw <= 0 || bh <= 0) {
      return;
    }
    if (clampedSize == bw && clampedSize == bh && !applyTint && iconBmp->image.alpha == 0) {
      window->DrawBitmap(iconX, iconY, iconBmp, true);
      return;
    }
    BlitBitmapRegionScaledAlpha(window, iconBmp, 0.0f, 0.0f, static_cast<float>(bw), static_cast<float>(bh), iconX,
                                iconY, clampedSize, clampedSize, true, 1.0f, applyTint, tintColor);
  }

  void DrawDecorations(UIWindow* window, const std::vector<DecorElement>& decorations) {
    if (!window || !window->geometry.surface || decorations.empty()) {
      return;
    }
    for (const DecorElement& decor : decorations) {
      switch (decor.kind) {
      case DecorKind::Image: {
        if (CBitmapRes* bmp = LoadCustomImage(decor.imagePath)) {
          const int w = decor.width > 0 ? decor.width : bmp->image.width;
          const int h = decor.height > 0 ? decor.height : bmp->image.height;
          DrawImage(window, bmp, decor.x, decor.y, w, h,
                    (decor.width > 0 || decor.height > 0) ? BackgroundMode::Stretch : BackgroundMode::Direct,
                    decor.transparent, NineSlice{});
        }
        break;
      }
      case DecorKind::Rect: {
        if (decor.width > 0 && decor.height > 0) {
          FillRoundedRectAlpha(window, decor.x, decor.y, decor.width, decor.height, decor.radius, decor.color);
          if (decor.hasBorder) {
            DrawRoundedRectOutlineAlpha(window, decor.x, decor.y, decor.width, decor.height, decor.radius,
                                        decor.borderColor, std::max(1, decor.borderThickness));
          }
        }
        break;
      }
      case DecorKind::Text: {
        if (decor.text.empty()) break;
        const unsigned char bold = decor.bold ? 1 : 0;
        const unsigned char italic = decor.italic ? 1 : 0;
        const std::uint32_t textRgb = ColorRGB(decor.color);
        const std::uint32_t outRgb = ColorRGB(decor.outlineColor);
        if (decor.hasOutline) {
          window->DrawOutlinedText(decor.x, decor.y, decor.text.c_str(), 0, textRgb, outRgb, decor.fontFamily,
                                   decor.fontSize, bold, italic);
        } else if (decor.align == 1 && decor.width > 0) {
          window->DrawCenteredText(decor.x, decor.y, decor.text.c_str(), decor.width, decor.fontFamily, decor.fontSize,
                                   textRgb, bold);
        } else if (decor.align == 2) {
          window->DrawRightAlignedText(decor.x + decor.width, decor.y, decor.text.c_str(), 0, decor.fontFamily,
                                       decor.fontSize, textRgb, bold);
        } else {
          window->DrawTextAt(decor.x, decor.y, decor.text.c_str(), 0, decor.fontFamily, decor.fontSize, textRgb, bold,
                             italic);
        }
        break;
      }
      }
    }
  }

  bool PaintCustomControl(UIWindow* window, const ControlStyle& style) {
    if (!window || !window->geometry.surface || !style.active) {
      return false;
    }
    if (dynamic_cast<UIItemWnd*>(window)) {
      return false;
    }

    // 1. UIBitmapButton / UIButton custom bitmap, scaled native bitmap, or styled paint
    if (auto* btn = dynamic_cast<UIButton*>(window)) {
      auto* bmpBtn = dynamic_cast<UIBitmapButton*>(window);
      if (style.hasCustomBitmaps || style.hasBackgroundColor || (style.scaleBitmap && bmpBtn != nullptr)) {
        window->ClearSurface(0xFFFF00FFu);

        const std::string* chosen = nullptr;
        if (style.hasCustomBitmaps) {
          chosen = &style.normalBitmap;
          if (btn->m_disabled != 0 && !style.disabledBitmap.empty()) {
            chosen = &style.disabledBitmap;
          } else if (window->geometry.state == BUTTON_STATE_PRESSED && !style.pressedBitmap.empty()) {
            chosen = &style.pressedBitmap;
          } else if (window->geometry.state == BUTTON_STATE_HOVER && !style.hoverBitmap.empty()) {
            chosen = &style.hoverBitmap;
          }
        } else if (bmpBtn) {
          chosen = &bmpBtn->m_normalName;
          if (btn->m_disabled != 0 && !bmpBtn->m_disabledName.empty()) {
            chosen = &bmpBtn->m_disabledName;
          } else if (window->geometry.state == BUTTON_STATE_PRESSED && !bmpBtn->m_pressedName.empty()) {
            chosen = &bmpBtn->m_pressedName;
          } else if (window->geometry.state == BUTTON_STATE_HOVER && !bmpBtn->m_hoverName.empty()) {
            chosen = &bmpBtn->m_hoverName;
          }
        }

        if (style.hasBackgroundColor) {
          FillRectAlpha(window, 0, 0, window->geometry.width, window->geometry.height, style.backgroundColor);
        }
        if (chosen && !chosen->empty()) {
          if (CBitmapRes* bmp = LoadCustomImage(*chosen)) {
            DrawImage(window, bmp, 0, 0, window->geometry.width, window->geometry.height,
                      style.scaleBitmap ? BackgroundMode::Stretch : BackgroundMode::Direct, style.bitmapTransparent,
                      NineSlice{});
          }
        }
        if (!btn->label.empty() && btn->m_drawLabel != 0) {
          const int family = style.hasFont ? style.fontFamily : 0;
          const int size = style.hasFont ? style.fontSize : 12;
          const unsigned char bold = style.hasFont && style.fontBold ? 1 : 0;
          const std::uint32_t color = style.hasTextColor ? ColorRGB(style.textColor) : 0x000000;
          const int textY = std::max(0, (window->geometry.height - size) / 2);
          window->DrawCenteredText(0, textY, btn->label.c_str(), window->geometry.width, family, size, color, bold);
        }
        DrawWindowBorders(window, style);
        DrawDecorations(window, style.decorations);
        if (bmpBtn && bmpBtn->m_invalidateParent != 0 && window->parent) {
          window->parent->Invalidate();
        }
        return true;
      }
      return false;
    }

    // 2. UICheckBox custom or scaled bitmap paint
    if (auto* chk = dynamic_cast<UICheckBox*>(window)) {
      if (style.hasCustomBitmaps || style.scaleBitmap) {
        if (chk->m_disabled != 0 || chk->m_hidden != 0) {
          window->ClearSurface(0xFFFF00FFu);
          return true;
        }
        window->ClearSurface(0xFFFF00FFu);
        const std::string& path = style.hasCustomBitmaps
                                    ? (window->geometry.state == CHECKBOX_CHECKED ? style.checkedBitmap
                                                                                  : style.uncheckedBitmap)
                                    : (window->geometry.state == CHECKBOX_CHECKED ? chk->m_checked : chk->m_unchecked);
        int imgW = 0;
        if (!path.empty()) {
          if (CBitmapRes* bmp = LoadCustomImage(path)) {
            const int drawW = style.scaleBitmap ? window->geometry.width : bmp->image.width;
            const int drawH = style.scaleBitmap ? window->geometry.height : bmp->image.height;
            const int drawY = style.scaleBitmap ? 0 : (window->geometry.height - drawH) / 2;
            DrawImage(window, bmp, 0, drawY, drawW, drawH,
                      style.scaleBitmap ? BackgroundMode::Stretch : BackgroundMode::Direct, style.bitmapTransparent,
                      NineSlice{});
            imgW = drawW;
          }
        }
        if (!chk->m_text.empty()) {
          const int family = style.hasFont ? style.fontFamily : 0;
          const int size = style.hasFont ? style.fontSize : chk->m_fontHeight;
          const std::uint32_t color = style.hasTextColor ? ColorRGB(style.textColor) : ColorRGB(chk->m_color);
          window->DrawTextAt(imgW + 3, 0, chk->m_text.c_str(), 0, family, size, color,
                             style.hasFont && style.fontBold ? 1 : 0, style.hasFont && style.fontItalic ? 1 : 0);
        }
        DrawWindowBorders(window, style);
        return true;
      }
      return false;
    }

    // 2b. UITabControl custom paint (horizontal/vertical, text/icon/both, custom icon & tab sizes)
    if (auto* tab = dynamic_cast<UITabControl*>(window)) {
      if (style.tabStyle.configured) {
        window->ClearSurface(0xFFFF00FFu);
        if (window->parent) {
          window->parent->SendMsg(window, UM_CHILD_CHANGED, 0, 0, 0, 0);
        }

        const TabStyle& ts = style.tabStyle;
        const bool vertical = (tab->layout == 0 || tab->layout == 2);
        const int count = static_cast<int>(tab->labels.size());
        const int spacing = std::max(0, ts.spacing);
        const int fontSize = tab->fontSize > 0 ? tab->fontSize : 11;
        const unsigned char bold = ts.bold ? 1 : 0;

        int offset = 0;
        for (int i = 0; i < count; ++i) {
          const int stride = i < static_cast<int>(tab->widths.size()) ? tab->widths[i] : 32;
          const int tabLen = std::max(8, stride - spacing);
          const int tx = vertical ? 0 : offset;
          const int ty = vertical ? offset : 0;
          const int tw = vertical ? window->geometry.width : tabLen;
          const int th = vertical ? tabLen : window->geometry.height;

          const bool active = (tab->activeTabIndex == i);
          const std::uint32_t fill = ColorRGB(active ? tab->activeFillColor : tab->inactiveFillColor);
          const std::uint32_t border = ColorRGB(active ? tab->activeBorderColor : tab->inactiveBorderColor);
          const std::uint32_t textColor = ColorRGB(active ? tab->activeTextColor : tab->inactiveTextColor);

          if (tab->skipTabFill == 0) {
            window->FillRegion(tx, ty, tw, th, fill);
          }
          window->DrawRectOutline(tx, ty, tw, th, border);

          // Resolve icon for this tab if configured
          CBitmapRes* iconBmp = nullptr;
          if (ts.mode != TabDisplayMode::Text && i < static_cast<int>(ts.icons.size())) {
            const TabIconEntry& ie = ts.icons[static_cast<std::size_t>(i)];
            const std::string& path = (active && !ie.activePath.empty()) ? ie.activePath : ie.normalPath;
            if (!path.empty()) {
              iconBmp = LoadCustomImage(path);
            }
          }

          const std::string& label = tab->labels[static_cast<std::size_t>(i)];
          const int iw = std::max(4, ts.iconWidth);
          const int ih = std::max(4, ts.iconHeight);
          const RECT tabClip{tx + 1, ty + 1, tx + tw - 1, ty + th - 1};

          TabTextDirection effDir = ts.textDirection;
          if (effDir == TabTextDirection::Auto) {
            effDir = (!vertical || ts.horizontalTextInVertical) ? TabTextDirection::Horizontal
                                                                : TabTextDirection::Vertical;
          }

          if (ts.mode == TabDisplayMode::Icon && iconBmp) {
            const int ix = tx + (tw - iw) / 2;
            const int iy = ty + (th - ih) / 2;
            DrawImage(window, iconBmp, ix, iy, iw, ih, BackgroundMode::Stretch, true, NineSlice{});
          } else if (ts.mode == TabDisplayMode::Both && iconBmp) {
            if (effDir == TabTextDirection::Horizontal) {
              const int textW = label.empty() ? 0 : window->TextWidth(label.c_str(), 0, 0, fontSize, bold, 0);
              const int totalW = iw + (textW > 0 ? ts.iconGap + textW : 0);
              const int startX = tx + std::max(2, (tw - totalW) / 2);
              const int iy = ty + (th - ih) / 2;
              DrawImage(window, iconBmp, startX, iy, iw, ih, BackgroundMode::Stretch, true, NineSlice{});
              if (!label.empty()) {
                const int textY = ty + std::max(0, (th - fontSize) / 2);
                window->DrawTextAt(startX + iw + ts.iconGap, textY, label.c_str(), 0, 0, fontSize, textColor, bold, 0);
              }
            } else if (effDir == TabTextDirection::Vertical) {
              const int textH = label.empty() ? 0 : window->VerticalTextHeight(label.c_str(), 0, 0, fontSize, bold);
              const int totalH = ih + (textH > 0 ? ts.iconGap + textH : 0);
              const int startY = ty + std::max(2, (th - totalH) / 2);
              const int ix = tx + (tw - iw) / 2;
              DrawImage(window, iconBmp, ix, startY, iw, ih, BackgroundMode::Stretch, true, NineSlice{});
              if (!label.empty()) {
                const int widest = MeasureStackedCharWidth(window, label, fontSize, bold);
                const int textX = tx + std::max(0, (tw - widest) / 2);
                window->DrawVerticalText(textX, startY + ih + ts.iconGap, label.c_str(), 0, 0, fontSize, textColor,
                                         bold);
              }
            } else {
              const int angleDeg = (effDir == TabTextDirection::Rotate270) ? 270 : 90;
              int rotW = 0;
              int rotH = 0;
              MeasureRotatedText(window, label, fontSize, ts.bold, angleDeg, rotW, rotH);
              if (vertical) {
                const int totalH = ih + (rotH > 0 ? ts.iconGap + rotH : 0);
                const int startY = ty + std::max(2, (th - totalH) / 2);
                const int ix = tx + (tw - iw) / 2;
                DrawImage(window, iconBmp, ix, startY, iw, ih, BackgroundMode::Stretch, true, NineSlice{});
                if (!label.empty()) {
                  DrawRotatedTextCentered(window, tx, startY + ih + ts.iconGap, tw, rotH, label, fontSize, ts.bold,
                                          textColor, angleDeg, tabClip);
                }
              } else {
                const int totalW = iw + (rotW > 0 ? ts.iconGap + rotW : 0);
                const int startX = tx + std::max(2, (tw - totalW) / 2);
                const int iy = ty + (th - ih) / 2;
                DrawImage(window, iconBmp, startX, iy, iw, ih, BackgroundMode::Stretch, true, NineSlice{});
                if (!label.empty()) {
                  DrawRotatedTextCentered(window, startX + iw + ts.iconGap, ty, rotW, th, label, fontSize, ts.bold,
                                          textColor, angleDeg, tabClip);
                }
              }
            }
          } else if (!label.empty()) {
            // Text-only (or icon fallback when icon file missing)
            if (effDir == TabTextDirection::Horizontal) {
              const int textW = window->TextWidth(label.c_str(), 0, 0, fontSize, bold, 0);
              const int textX = tx + std::max(2, (tw - textW) / 2);
              const int textY = ty + std::max(0, (th - fontSize) / 2);
              window->DrawTextAt(textX, textY, label.c_str(), 0, 0, fontSize, textColor, bold, 0);
            } else if (effDir == TabTextDirection::Vertical) {
              const int textH = window->VerticalTextHeight(label.c_str(), 0, 0, fontSize, bold);
              const int widest = MeasureStackedCharWidth(window, label, fontSize, bold);
              const int textX = tx + std::max(0, (tw - widest) / 2);
              const int textY = ty + std::max(2, (th - textH) / 2);
              window->DrawVerticalText(textX, textY, label.c_str(), 0, 0, fontSize, textColor, bold);
            } else {
              const int angleDeg = (effDir == TabTextDirection::Rotate270) ? 270 : 90;
              DrawRotatedTextCentered(window, tx, ty, tw, th, label, fontSize, ts.bold, textColor, angleDeg, tabClip);
            }
          }

          // Preserve "new item in tab" badge
          if (i < static_cast<int>(tab->flags.size()) && tab->flags[static_cast<std::size_t>(i)]) {
            if (auto* newBmp = static_cast<CBitmapRes*>(
                  ResourceMgr::Instance().Load(Resolve("유저인터페이스\\basic_interface\\icon_new.bmp")))) {
              window->DrawBitmap(tx + 2, ty + 2, newBmp, false);
            }
          }

          offset += stride;
        }
        return true;
      }
      return false;
    }

    // 3. UIStaticBitmap custom paint
    if (dynamic_cast<UIStaticBitmap*>(window)) {
      if (style.hasCustomBitmaps && !style.normalBitmap.empty()) {
        window->ClearSurface(0xFFFF00FFu);
        if (CBitmapRes* bmp = LoadCustomImage(style.normalBitmap)) {
          DrawImage(window, bmp, 0, 0, window->geometry.width, window->geometry.height,
                    style.scaleBitmap ? BackgroundMode::Stretch : BackgroundMode::Direct, style.bitmapTransparent,
                    NineSlice{});
        }
        DrawWindowBorders(window, style);
        return true;
      }
      return false;
    }

    // 4. UIResizer custom paint
    if (dynamic_cast<UIResizer*>(window)) {
      if (style.hasCustomBitmaps && !style.normalBitmap.empty()) {
        window->ClearSurface(0xFFFF00FFu);
        if (CBitmapRes* bmp = LoadCustomImage(style.normalBitmap)) {
          DrawImage(window, bmp, 0, 0, window->geometry.width, window->geometry.height,
                    style.scaleBitmap ? BackgroundMode::Stretch : BackgroundMode::Direct, style.bitmapTransparent,
                    NineSlice{});
        }
        return true;
      }
      return false;
    }

    // 5. UIScrollBar custom paint
    if (auto* sb = dynamic_cast<UIScrollBar*>(window)) {
      if (style.scrollBar.configured) {
        const int w = window->geometry.width;
        const int h = window->geometry.height;
        const int arrow = sb->arrowLength;
        window->ClearSurface(0xFFFF00FFu);

        // Track
        if (!style.scrollBar.trackBitmap.empty()) {
          if (CBitmapRes* bmp = LoadCustomImage(style.scrollBar.trackBitmap)) {
            DrawImage(window, bmp, 0, 0, w, h, BackgroundMode::Stretch, false, NineSlice{});
          }
        } else if (style.scrollBar.hasTrackColor) {
          FillRectAlpha(window, 0, 0, w, h, style.scrollBar.trackColor);
        }

        // Up / Down arrows
        if (sb->vertical) {
          if (arrow > 0) {
            if (!style.scrollBar.upBitmap.empty()) {
              if (CBitmapRes* bmp = LoadCustomImage(style.scrollBar.upBitmap)) {
                DrawImage(window, bmp, 0, 0, w, arrow, BackgroundMode::Stretch, true, NineSlice{});
              }
            } else if (style.scrollBar.hasArrowColor) {
              FillRectAlpha(window, 1, 1, std::max(1, w - 2), std::max(1, arrow - 2), style.scrollBar.arrowColor);
            }

            if (!style.scrollBar.downBitmap.empty()) {
              if (CBitmapRes* bmp = LoadCustomImage(style.scrollBar.downBitmap)) {
                DrawImage(window, bmp, 0, h - arrow, w, arrow, BackgroundMode::Stretch, true, NineSlice{});
              }
            } else if (style.scrollBar.hasArrowColor) {
              FillRectAlpha(window, 1, h - arrow + 1, std::max(1, w - 2), std::max(1, arrow - 2),
                            style.scrollBar.arrowColor);
            }
          }

          // Thumb
          if (sb->maximum > 0) {
            const int thumbLen = std::max(8, sb->ThumbLength());
            const int thumbOff = sb->ThumbOffset();
            if (!style.scrollBar.thumbBitmap.empty()) {
              if (CBitmapRes* bmp = LoadCustomImage(style.scrollBar.thumbBitmap)) {
                DrawImage(window, bmp, 0, arrow + thumbOff, w, thumbLen, BackgroundMode::Stretch, true, NineSlice{});
              }
            } else if (style.scrollBar.hasThumbColor) {
              FillRectAlpha(window, 1, arrow + thumbOff, std::max(1, w - 2), thumbLen, style.scrollBar.thumbColor);
            }
          }
        } else {
          if (arrow > 0 && style.scrollBar.hasArrowColor) {
            FillRectAlpha(window, 1, 1, std::max(1, arrow - 2), std::max(1, h - 2), style.scrollBar.arrowColor);
            FillRectAlpha(window, w - arrow + 1, 1, std::max(1, arrow - 2), std::max(1, h - 2),
                          style.scrollBar.arrowColor);
          }
          if (sb->maximum > 0) {
            const int thumbLen = std::max(8, sb->ThumbLength());
            const int thumbOff = sb->ThumbOffset();
            if (!style.scrollBar.thumbBitmap.empty()) {
              if (CBitmapRes* bmp = LoadCustomImage(style.scrollBar.thumbBitmap)) {
                DrawImage(window, bmp, arrow + thumbOff, 0, thumbLen, h, BackgroundMode::Stretch, true, NineSlice{});
              }
            } else if (style.scrollBar.hasThumbColor) {
              FillRectAlpha(window, arrow + thumbOff, 1, thumbLen, std::max(1, h - 2), style.scrollBar.thumbColor);
            }
          }
        }

        if (style.scrollBar.hasBorderColor) {
          DrawRectOutlineAlpha(window, 0, 0, w, h, style.scrollBar.borderColor, 1);
        } else {
          DrawWindowBorders(window, style);
        }
        return true;
      }
      return false;
    }

    // 6. UIBarGraph custom paint
    if (auto* bar = dynamic_cast<UIBarGraph*>(window)) {
      if (style.barGraph.configured) {
        const int w = window->geometry.width;
        const int h = window->geometry.height;
        window->ClearSurface(0xFFFF00FFu);
        if (!style.barGraph.bgBitmap.empty()) {
          if (CBitmapRes* bmp = LoadCustomImage(style.barGraph.bgBitmap)) {
            DrawImage(window, bmp, 0, 0, w, h, BackgroundMode::Stretch, false, NineSlice{});
          }
        } else if (style.barGraph.hasBgColor) {
          FillRectAlpha(window, 0, 0, w, h, style.barGraph.bgColor);
        }
        const float ratio = std::clamp(bar->m_value, 0.0f, 1.0f);
        const int fillW = static_cast<int>(w * ratio);
        if (fillW > 0) {
          if (!style.barGraph.fillBitmap.empty()) {
            if (CBitmapRes* bmp = LoadCustomImage(style.barGraph.fillBitmap)) {
              DrawImage(window, bmp, 0, 0, fillW, h, BackgroundMode::Stretch, false, NineSlice{});
            }
          } else if (style.barGraph.hasFillColor) {
            FillRectAlpha(window, 0, 0, fillW, h, style.barGraph.fillColor);
          }
        }
        DrawWindowBorders(window, style);
        return true;
      }
      return false;
    }

    // 7. Generic window replacement paint (when Lua explicitly opts into replaceBasePaint)
    if (style.replaceBasePaint && (!style.backgroundPath.empty() || style.hasBackgroundColor || style.hasBackgroundTint)) {
      window->ClearSurface(0xFFFF00FFu);
      DrawWindowBackground(window, style);
      if (style.hasCustomTitle) {
        window->DrawTextAt(style.titleX, style.titleY, style.customTitle.c_str(), 0, style.titleFontFamily,
                           style.titleFontSize, ColorRGB(style.titleColor), style.titleBold ? 1 : 0, 0);
      }
      DrawDecorations(window, style.decorations);
      DrawWindowBorders(window, style);
      return true;
    }

    return false;
  }
}
