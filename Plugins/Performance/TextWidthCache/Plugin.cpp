// TextWidthCache: UIWindow::TextWidth measures a string's width in pixels. Each call builds a TextContext on the
// window's surface (CDC::GetDC, GetCurrentObject, SetBkMode), selects the font and asks GDI for the extent, then
// releases the DC. The name over the character under the cursor (UINameBalloonText::SetName, from
// CGameMode::UpdateNameBalloon) measures its lines on every frame, so the same strings are measured again and again.
// - UIWindow::TextWidth: the width is remembered per (text, font family, height, bold, italic) as the font resolves
//   them: TextContext::SetFont (with the hooks other plugins chain on it) runs on a scratch context, which only fills
//   fields, and its family, height, charset, bold and italic are part of the key. A width depends on nothing else:
//   TextContext::Measure selects FontCache::Get(those values) and measures with GetTextExtentPoint32W (ABC widths
//   when italic), the inline charset markers are part of the text, and nothing in the game changes a DC's mapping
//   mode or character spacing. A width of 0 for a non-empty string (no DC) is not remembered.
// - UIWindow::TextHeight: the same measure's height, remembered the same way. A balloon over a monster that talks
//   (UIBalloonText::FitText, UITransBalloonText::Paint) asks it for every line; a hundred monsters spawning at once
//   ask it hundreds of times in one frame.
// - TextContext::DrawPart (TextRaster): every piece of text the game draws ends in DrawPart, which converts the bytes
//   with CodePage(m_charset), selects FontCache::Get(family, height, charset, bold, italic) and calls TextOutW on the
//   surface's DC. Window surfaces are 32-bit top-down DIB sections (CDCBitmap), so the pixels TextOutW writes for a
//   given (bytes, m_charset, charset, HFONT, text colour) are always the same, relative to (x, y). The second time a
//   piece of text is drawn it is drawn once more into a private DIB, twice, over two different backgrounds: the
//   pixels that come out the same are the glyphs (with the alpha either written or left as it was), anything else
//   (anti-aliased or ClearType edges, a glyph touching the scratch border) marks the text as not cacheable and it is
//   always drawn by GDI. Later draws write the remembered runs straight into the surface's DIB, clipped to its size.
//   The surface is never kept: each draw asks the DC for its selected bitmap. A draw is left to GDI whenever the DC
//   is not in the game's state (TRANSPARENT background, top-left alignment, MM_TEXT, no clip region, no transform,
//   no layout mirroring, no character extra, zero origins) or its bitmap is not a 32-bit top-down DIB. The font is
//   still selected into the DC as the original does. Memory is bounded (RasterMemoryMB), least recently drawn first.
//   Glyph atlas: a layout does not depend on the colour. The first time a font draws a character, the character is
//   rasterised alone into a persistent per-font atlas (runs); a text is laid out from its glyphs at the pen positions
//   GetTextExtentExPointW reports, and that layout is kept only when it covers exactly the pixels TextOutW wrote for
//   the whole string (kerning, linked fonts, combining marks, complex scripts and anything else that differs keep
//   the string's own runs; non-simple scripts skip the glyph composition). The pixel value a colour becomes is learned
//   from a rasterisation in that colour, so the same text in a new colour (outlines, shadows, name colours) is
//   confirmed once by rasterising, then replayed. Per context, the DC's mapping, clip region and bitmap are checked
//   once (the constructor hook resets it) and the font is selected only when it changes. There is no GPU text path
//   to target: DrawPart always writes the CPU DIB of a window surface (or the back buffer's DC), which the renderer
//   uploads as one texture, so the batching here is per surface.
// - TextContext::MeasurePart (LayoutCache): the size of a part depends on its bytes, charset, font and italic only;
//   every Measure, DrawPair (the second part of an inline-charset pair) and Draw step answers from the cache, and the
//   font is still selected into the DC.
// Verify (setting, off by default): every remembered answer is measured or rasterised again by the original and
// compared (text is then drawn by GDI, and a layout is compared with a new rasterisation); RoPluginHost.log gets a
// "verify:" line each second with the answers compared and the mismatches, and the caches' counters.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Render/Text/FontCache.h"
#include "Render/Text/TextContext.h"
#include "UI/Window/UIWindow.h"
#include "Utility/Text/TextTokens.h"

#include <cstdint>
#include <cstring>
#include <list>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <windows.h>

namespace {
  constexpr const char* kName = "TextWidthCache";
  constexpr std::size_t kMaxEntries = 8192;

  using Measure = int (UIWindow::*)(const char*, unsigned, int, int, unsigned char, unsigned char);
  Measure g_textWidth;
  Measure g_textHeight;

  struct Cache {
    std::unordered_map<std::string, int> values;
    std::uint32_t generation = 0;
  } g_widths, g_heights;
  std::string g_key;

  const RoHostApi* g_host;
  bool g_verify;
  std::uint32_t g_verified, g_mismatches, g_logged;
  DWORD g_lastReport;

  void Report();

  void Check(const char* what, const char* text, unsigned length, int original, int cached) {
    ++g_verified;
    if (original != cached) {
      ++g_mismatches;
      if (g_logged < 20) {
        ++g_logged;
        g_host->Log("%s: verify: %s(\"%.*s\") mismatch: original %d, cached %d", kName, what, static_cast<int>(length), text,
                    original, cached);
      }
    }
    Report();
  }

  // TextContext::SetFont only writes the context's fields: a zeroed context receives the resolved font.
  union ScratchContext {
    ScratchContext() { std::memset(bytes, 0, sizeof(bytes)); }
    ~ScratchContext() {}  // no DC was taken: nothing to release
    TextContext context;
    unsigned char bytes[sizeof(TextContext)];
  };

  void AppendInt(std::string& key, int value) {
    key.append(reinterpret_cast<const char*>(&value), sizeof(value));
  }

  struct WindowHook : UIWindow {
    int Cached(Cache& cache, Measure original, const char* what, const char* text, unsigned bytes, int family, int height,
               unsigned char bold, unsigned char italic) {
      if (!text || !OptimizeSwitch_Enabled()) return (this->*original)(text, bytes, family, height, bold, italic);
      const unsigned length = bytes ? bytes : static_cast<unsigned>(std::strlen(text));
      if (!length) return 0;

      const auto generation = OptimizeSwitch_Generation();
      if (cache.generation != generation) {
        cache.values.clear();
        cache.generation = generation;
      }

      ScratchContext scratch;
      TextContext& font = scratch.context;
      font.SetFont(family, height, bold, italic);
      g_key.clear();
      AppendInt(g_key, font.m_family);
      AppendInt(g_key, font.m_height);
      AppendInt(g_key, static_cast<int>(font.m_charset));
      AppendInt(g_key, (font.m_bold << 8) | font.m_italic);
      AppendInt(g_key, g_inlineCharset);
      g_key.append(text, length);

      const auto found = cache.values.find(g_key);
      if (found != cache.values.end()) {
        if (g_verify) Check(what, text, length, (this->*original)(text, bytes, family, height, bold, italic), found->second);
        return found->second;
      }

      const int value = (this->*original)(text, bytes, family, height, bold, italic);
      if (value != 0) {
        if (cache.values.size() >= kMaxEntries) cache.values.clear();
        cache.values.emplace(g_key, value);
      }
      return value;
    }

    int TextWidthDetour(const char* text, unsigned bytes, int family, int height, unsigned char bold, unsigned char italic) {
      return this->Cached(g_widths, g_textWidth, "TextWidth", text, bytes, family, height, bold, italic);
    }

    int TextHeightDetour(const char* text, unsigned bytes, int family, int height, unsigned char bold, unsigned char italic) {
      return this->Cached(g_heights, g_textHeight, "TextHeight", text, bytes, family, height, bold, italic);
    }
  };

  // ---- Shared text state ---------------------------------------------------------------------------------------

  void (TextContext::*g_drawPart)(int, int, const char*, int, unsigned);
  SIZE (TextContext::*g_measurePart)(const char*, int, unsigned);
  TextContext* (TextContext::*g_construct)(CDC&);

  bool g_rasterOn, g_layoutOn;
  std::uint32_t g_textGeneration;
  DWORD g_textThread;

  void ClearRasters();
  void ClearLayouts();

  // Every cache below is touched from the thread that first draws or measures text only, and forgotten when
  // OptimizeSwitch's generation changes.
  bool TextThread() {
    const DWORD thread = GetCurrentThreadId();
    if (!g_textThread) g_textThread = thread;
    if (thread != g_textThread || !OptimizeSwitch_Enabled()) return false;
    const auto generation = OptimizeSwitch_Generation();
    if (g_textGeneration != generation) {
      ClearRasters();
      ClearLayouts();
      g_textGeneration = generation;
    }
    return true;
  }

  // FontCache::Get searches its vector on every call and never deletes a font while the game runs: the handle for a
  // (family, height, charset, bold, italic) is remembered.
  std::unordered_map<std::uint64_t, HFONT> g_fonts;

  HFONT FontFor(int family, int height, unsigned charset, unsigned char bold, unsigned char italic) {
    if (static_cast<unsigned>(family) > 0xFFFF || static_cast<unsigned>(height) > 0xFFFF || charset > 0xFF) {
      return g_fontCache.Get(family, height, charset, bold, italic);
    }
    const std::uint64_t key = (static_cast<std::uint64_t>(family) << 40) | (static_cast<std::uint64_t>(height) << 24) |
                              (static_cast<std::uint64_t>(charset) << 16) | (static_cast<std::uint64_t>(bold) << 8) | italic;
    const auto found = g_fonts.find(key);
    if (found != g_fonts.end()) return found->second;
    HFONT font = g_fontCache.Get(family, height, charset, bold, italic);
    if (font) g_fonts.emplace(key, font);
    return font;
  }

  // ---- Per-context DC state --------------------------------------------------------------------------------------

  struct Target {
    std::uint8_t* bits;
    int width, height, stride;
  };

  // The context text is drawn with now. Its DC's mapping, transform, layout, character extra, origins, clip region and
  // bitmap are checked once per context (the game changes none of them; a TextContext only sets colours and the
  // background mode, which are checked on every draw). The constructor hook forgets it, so a context built at the
  // same address is checked again.
  struct ContextState {
    const TextContext* context = nullptr;
    HDC dc = nullptr;
    HGDIOBJ font = nullptr;  // the font this plugin or the original last selected into dc
    enum : std::uint8_t { Unknown, Plain, Other } mapping = Unknown, surface = Unknown;
    Target target = {};
  } g_context;

  ContextState& StateOf(const TextContext* context, HDC dc) {
    if (g_context.context != context || g_context.dc != dc) {
      g_context = ContextState{};
      g_context.context = context;
      g_context.dc = dc;
    }
    return g_context;
  }

  // Only DrawPart and MeasurePart select fonts while a context lives; with both hooked the selected one is known.
  void SelectFont(ContextState& state, HFONT font) {
    if (g_rasterOn && g_layoutOn && state.font == font) return;
    SelectObject(state.dc, font);
    state.font = font;
  }

  HRGN g_clipProbe;

  bool DibTarget(HDC dc, Target& target) {
    HGDIOBJ bitmap = GetCurrentObject(dc, OBJ_BITMAP);
    DIBSECTION section;
    if (!bitmap || GetObjectW(bitmap, sizeof(section), &section) != sizeof(section)) return false;
    if (!section.dsBm.bmBits || section.dsBm.bmBitsPixel != 32 || section.dsBmih.biHeight >= 0 ||
        section.dsBmih.biCompression != BI_RGB) {
      return false;
    }
    target.bits = static_cast<std::uint8_t*>(section.dsBm.bmBits);
    target.width = section.dsBm.bmWidth;
    target.height = section.dsBm.bmHeight;
    target.stride = section.dsBm.bmWidthBytes;
    return true;
  }

  // Sizes are measured in logical units: the DC must map them 1:1 and add no character spacing.
  bool PlainMapping(ContextState& state) {
    if (state.mapping == ContextState::Unknown) {
      HDC dc = state.dc;
      POINT origin;
      const bool plain = GetMapMode(dc) == MM_TEXT && GetGraphicsMode(dc) == GM_COMPATIBLE && GetLayout(dc) == 0 &&
                         GetTextCharacterExtra(dc) == 0 && GetViewportOrgEx(dc, &origin) && !origin.x && !origin.y &&
                         GetWindowOrgEx(dc, &origin) && !origin.x && !origin.y;
      state.mapping = plain ? ContextState::Plain : ContextState::Other;
    }
    return state.mapping == ContextState::Plain;
  }

  // The DC must be exactly as the game leaves it for TextOutW to write what the scratch rasterisation wrote.
  bool PlainContext(ContextState& state) {
    if (!PlainMapping(state)) return false;
    if (state.surface == ContextState::Unknown) {
      if (!g_clipProbe) g_clipProbe = CreateRectRgn(0, 0, 0, 0);
      const bool plain = g_clipProbe && GetClipRgn(state.dc, g_clipProbe) == 0 && DibTarget(state.dc, state.target);
      state.surface = plain ? ContextState::Plain : ContextState::Other;
    }
    return state.surface == ContextState::Plain && GetBkMode(state.dc) == TRANSPARENT &&
           !(GetTextAlign(state.dc) & (TA_UPDATECP | TA_RIGHT | TA_CENTER | TA_BOTTOM | TA_BASELINE | TA_RTLREADING));
  }

  // ---- Metric cache (TextContext::MeasurePart) -------------------------------------------------------------------

  std::unordered_map<std::string, SIZE> g_metrics;
  std::string g_metricKey;
  std::uint32_t g_metricHits, g_metricMisses;

  void ClearLayouts() { g_metrics.clear(); }

  // ---- Glyph atlas and text layouts ------------------------------------------------------------------------------

  // One horizontal run of glyph pixels, relative to the pen position passed to TextOutW.
  struct Run {
    std::int16_t dy, dx;
    std::uint16_t length;
  };

  // What TextOutW wrote into the scratch DIB.
  struct Raster {
    bool cacheable = false;
    bool keepAlpha = false;  // TextOutW left the destination's alpha byte as it was
    std::uint32_t value = 0;  // the pixel TextOutW wrote (rgb only when keepAlpha); meaningless without runs
    std::vector<Run> runs;
    int pad = 0, width = 0, height = 0;  // the scratch area the runs were found in
  };

  // The pixel a text colour becomes, learned from the rasterisations made in that colour.
  struct Pixel {
    bool keepAlpha;
    std::uint32_t value;
  };
  std::unordered_map<COLORREF, Pixel> g_pixels;

  // Persistent glyph atlas: the pixels of one character of one font, drawn alone, as runs in g_atlasRuns.
  struct Glyph {
    std::uint32_t first;
    std::uint16_t count;
    bool usable;  // rasterised without blending or clipping
  };
  std::unordered_map<std::uint64_t, Glyph> g_glyphs;
  std::vector<Run> g_atlasRuns;

  // A character of a layout: its glyph's runs, drawn dx pixels right of the pen.
  struct Placed {
    std::uint32_t first;
    std::uint16_t count;
    std::int16_t dx;
  };

  // How a piece of text is drawn, for any colour: composed from atlas glyphs, or (complex scripts, kerning, linked
  // fonts, anything whose glyphs drawn one by one are not the string drawn at once) its own runs.
  struct Layout {
    enum : std::uint8_t { Uncacheable, Glyphs, Runs } kind = Uncacheable;
    std::vector<Placed> placed;
    std::vector<Run> runs;
  };

  struct LayoutEntry {
    Layout layout;
    std::list<const std::string*>::iterator use;
    std::size_t bytes;
  };

  std::unordered_map<std::string, LayoutEntry> g_layouts;
  std::list<const std::string*> g_layoutUse;  // most recently drawn first
  std::unordered_set<std::uint64_t> g_seen;    // keys drawn once: laid out on their second draw
  std::size_t g_layoutBytes;
  std::size_t g_rasterBudget;
  std::string g_rasterKey;
  std::vector<WCHAR> g_wide;
  std::vector<int> g_extents;
  std::vector<std::uint32_t> g_first;
  std::vector<std::uint8_t> g_grid;

  // Raster cache counters, reported with the verify line.
  struct Counters {
    std::uint32_t hits, glyphHits, misses, captures, uncacheable, bypassed, evictions, glyphsRasterised;
  } g_counters;

  // The private DIB text is rasterised into.
  struct Scratch {
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    std::uint32_t* pixels = nullptr;
    int width = 0, height = 0;

    bool Reserve(int w, int h) {
      if (!this->dc) {
        this->dc = CreateCompatibleDC(nullptr);
        if (!this->dc) return false;
        SetBkMode(this->dc, TRANSPARENT);
      }
      if (this->bitmap && w <= this->width && h <= this->height) return true;
      const int newWidth = w > this->width ? w : this->width;
      const int newHeight = h > this->height ? h : this->height;
      BITMAPINFO info = {};
      info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      info.bmiHeader.biWidth = newWidth;
      info.bmiHeader.biHeight = -newHeight;
      info.bmiHeader.biPlanes = 1;
      info.bmiHeader.biBitCount = 32;
      info.bmiHeader.biCompression = BI_RGB;
      void* bits = nullptr;
      HBITMAP created = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
      if (!created) return false;
      if (this->bitmap) {
        SelectObject(this->dc, this->previous);
        DeleteObject(this->bitmap);
      }
      this->bitmap = created;
      this->previous = SelectObject(this->dc, created);
      this->pixels = static_cast<std::uint32_t*>(bits);
      this->width = newWidth;
      this->height = newHeight;
      return true;
    }
  } g_scratch;

  constexpr std::uint32_t kFillA = 0xFF000000u;
  constexpr std::uint32_t kFillB = 0x00FFFFFFu;
  constexpr int kMaxScratch = 2048;
  constexpr int kMaxGlyphText = 256;  // longer text keeps its own runs

  void Fill(std::uint32_t value, int w, int h) {
    for (int row = 0; row < h; ++row) {
      std::uint32_t* line = g_scratch.pixels + static_cast<std::size_t>(row) * g_scratch.width;
      for (int column = 0; column < w; ++column) line[column] = value;
    }
  }

  // Draws the text twice into the scratch DIB, over two backgrounds, and derives the pixels TextOutW writes. Not
  // cacheable when any pixel depends on the background (blended edges) or the glyphs reach the scratch border.
  // Expects the font selected into the scratch DC and its colour set (Prepare).
  Raster Rasterise(const WCHAR* wide, int count) {
    Raster raster;
    if (count <= 0) return raster;
    SIZE size = {};
    if (!GetTextExtentPoint32W(g_scratch.dc, wide, count, &size)) return raster;
    const int pad = size.cy > 8 ? size.cy : 8;
    const int w = size.cx + 2 * pad;
    const int h = size.cy + 2 * pad;
    if (w > kMaxScratch || h > 512 || !g_scratch.Reserve(w, h)) return raster;

    Fill(kFillA, w, h);
    GdiFlush();
    if (!TextOutW(g_scratch.dc, pad, pad, wide, count)) return raster;
    GdiFlush();
    g_first.resize(static_cast<std::size_t>(w) * h);
    for (int row = 0; row < h; ++row) {
      std::memcpy(&g_first[static_cast<std::size_t>(row) * w], g_scratch.pixels + static_cast<std::size_t>(row) * g_scratch.width,
                  sizeof(std::uint32_t) * w);
    }
    Fill(kFillB, w, h);
    GdiFlush();
    if (!TextOutW(g_scratch.dc, pad, pad, wide, count)) return raster;
    GdiFlush();

    bool haveValue = false;
    for (int row = 0; row < h; ++row) {
      const std::uint32_t* a = &g_first[static_cast<std::size_t>(row) * w];
      const std::uint32_t* b = g_scratch.pixels + static_cast<std::size_t>(row) * g_scratch.width;
      int start = -1;
      for (int column = 0; column <= w; ++column) {
        bool written = false;
        if (column < w) {
          const std::uint32_t va = a[column], vb = b[column];
          if (va == kFillA && vb == kFillB) {
            written = false;
          } else if ((va & 0xFFFFFFu) != (vb & 0xFFFFFFu)) {
            return Raster();  // blended with the background
          } else {
            const bool keep = va != vb;
            if (keep && ((va >> 24) != (kFillA >> 24) || (vb >> 24) != (kFillB >> 24))) return Raster();
            const std::uint32_t value = keep ? (va & 0xFFFFFFu) : va;
            if (!haveValue) {
              haveValue = true;
              raster.keepAlpha = keep;
              raster.value = value;
            } else if (raster.keepAlpha != keep || raster.value != value) {
              return Raster();
            }
            if (row == 0 || row == h - 1 || column == 0 || column == w - 1) return Raster();
            written = true;
          }
        }
        if (written && start < 0) {
          start = column;
        } else if (!written && start >= 0) {
          raster.runs.push_back(Run{static_cast<std::int16_t>(row - pad), static_cast<std::int16_t>(start - pad),
                                    static_cast<std::uint16_t>(column - start)});
          start = -1;
        }
      }
    }
    raster.cacheable = true;
    raster.pad = pad;
    raster.width = w;
    raster.height = h;
    return raster;
  }

  bool Prepare(HFONT font, COLORREF color) {
    if (!font || !g_scratch.Reserve(1, 1) || !SelectObject(g_scratch.dc, font)) return false;
    SetTextColor(g_scratch.dc, color);
    return true;
  }

  // Coverage comparison on a grid the size of `whole`'s scratch area: 1 = drawn by the candidate, 2 = by both.
  bool Mark(const Run* runs, std::size_t count, int dx, const Raster& whole) {
    for (std::size_t i = 0; i < count; ++i) {
      const int row = runs[i].dy + whole.pad;
      const int left = runs[i].dx + dx + whole.pad;
      if (row < 0 || row >= whole.height || left < 0 || left + runs[i].length > whole.width) return false;
      std::memset(&g_grid[static_cast<std::size_t>(row) * whole.width + left], 1, runs[i].length);
    }
    return true;
  }

  bool MarkLayout(const Layout& layout, const Raster& whole) {
    g_grid.assign(static_cast<std::size_t>(whole.width) * whole.height, 0);
    if (layout.kind == Layout::Runs) return Mark(layout.runs.data(), layout.runs.size(), 0, whole);
    for (const Placed& placed : layout.placed) {
      if (!Mark(&g_atlasRuns[placed.first], placed.count, placed.dx, whole)) return false;
    }
    return true;
  }

  // True when the marked grid holds exactly the pixels of `whole`.
  bool SameAsMarked(const Raster& whole) {
    for (const Run& run : whole.runs) {
      std::uint8_t* cell = &g_grid[static_cast<std::size_t>(run.dy + whole.pad) * whole.width + run.dx + whole.pad];
      for (int i = 0; i < run.length; ++i) {
        if (!cell[i]) return false;
        cell[i] = 2;
      }
    }
    for (const std::uint8_t cell : g_grid) {
      if (cell == 1) return false;
    }
    return true;
  }

  bool SamePixel(const Raster& a, const Pixel& b) { return a.runs.empty() || (a.keepAlpha == b.keepAlpha && a.value == b.value); }

  // Characters TextOutW may shape, reorder, combine or substitute: such text keeps its own runs. Whatever this misses
  // is caught by comparing the composed glyphs with the whole string.
  bool Simple(const WCHAR* wide, int count) {
    for (int i = 0; i < count; ++i) {
      const unsigned c = wide[i];
      if (c < 0x0300) continue;
      if (c <= 0x036F || (c >= 0x0483 && c <= 0x0489) || (c >= 0x0590 && c <= 0x08FF) || (c >= 0x0900 && c <= 0x0DFF) ||
          (c >= 0x0E00 && c <= 0x0FFF) || (c >= 0x1000 && c <= 0x109F) || (c >= 0x1100 && c <= 0x11FF) ||
          (c >= 0x1780 && c <= 0x18AF) || (c >= 0x1A00 && c <= 0x1AFF) || (c >= 0x1B00 && c <= 0x1DFF) ||
          (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) ||
          (c >= 0x20D0 && c <= 0x20FF) || (c >= 0x302A && c <= 0x302F) || (c >= 0x3099 && c <= 0x309A) ||
          (c >= 0xA800 && c <= 0xABFF) || (c >= 0xD800 && c <= 0xDFFF) || (c >= 0xFB1D && c <= 0xFDFF) ||
          (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xFE20 && c <= 0xFE2F) || (c >= 0xFE70 && c <= 0xFEFF) || c == 0xFFFC ||
          c == 0xFFFD) {
        return false;
      }
    }
    return true;
  }

  std::uint64_t GlyphKey(HFONT font, WCHAR c) {
    return (static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(font)) << 16) | c;
  }

  // Lays the text out from atlas glyphs (rasterising the ones the atlas lacks) at the pen positions GDI reports, and
  // keeps the layout only when it covers exactly the pixels TextOutW wrote for the whole string.
  bool ComposeGlyphs(HFONT font, const WCHAR* wide, int count, const Raster& whole, Layout& layout) {
    if (count > kMaxGlyphText || !Simple(wide, count)) return false;
    g_extents.resize(static_cast<std::size_t>(count));
    SIZE size;
    if (!GetTextExtentExPointW(g_scratch.dc, wide, count, 0, nullptr, g_extents.data(), &size)) return false;
    layout.placed.clear();
    layout.placed.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
      const int dx = i ? g_extents[static_cast<std::size_t>(i) - 1] : 0;
      if (dx < -0x8000 || dx > 0x7FFF) return false;
      const auto key = GlyphKey(font, wide[i]);
      auto found = g_glyphs.find(key);
      if (found == g_glyphs.end()) {
        Raster glyph = Rasterise(&wide[i], 1);
        ++g_counters.glyphsRasterised;
        Glyph entry = {static_cast<std::uint32_t>(g_atlasRuns.size()), 0, glyph.cacheable && glyph.runs.size() <= 0xFFFF &&
                                                                              SamePixel(glyph, Pixel{whole.keepAlpha, whole.value})};
        if (entry.usable) {
          entry.count = static_cast<std::uint16_t>(glyph.runs.size());
          g_atlasRuns.insert(g_atlasRuns.end(), glyph.runs.begin(), glyph.runs.end());
        }
        found = g_glyphs.emplace(key, entry).first;
      }
      if (!found->second.usable) return false;
      if (found->second.count) layout.placed.push_back(Placed{found->second.first, found->second.count, static_cast<std::int16_t>(dx)});
    }
    layout.kind = Layout::Glyphs;
    if (MarkLayout(layout, whole) && SameAsMarked(whole)) return true;
    layout.kind = Layout::Uncacheable;
    layout.placed.clear();
    return false;
  }

  Layout BuildLayout(HFONT font, COLORREF color, const WCHAR* wide, int count) {
    Layout layout;
    // The atlas is only ever appended to; past its half of the budget everything is forgotten and rebuilt.
    if (g_atlasRuns.size() * sizeof(Run) > g_rasterBudget / 2) ClearRasters();
    if (!Prepare(font, color)) return layout;
    Raster whole = Rasterise(wide, count);
    if (!whole.cacheable) return layout;
    if (!whole.runs.empty()) {
      const auto known = g_pixels.emplace(color, Pixel{whole.keepAlpha, whole.value}).first;
      if (!SamePixel(whole, known->second)) return layout;  // the colour came out differently before
    }
    if (ComposeGlyphs(font, wide, count, whole, layout)) return layout;
    layout.kind = Layout::Runs;
    layout.runs = std::move(whole.runs);
    layout.runs.shrink_to_fit();
    return layout;
  }

  // The same text in another colour (or, verifying, the same colour again): rasterised once more and compared with the
  // layout; the colour's pixel is learned when it matches.
  bool Confirm(const Layout& layout, HFONT font, COLORREF color, const WCHAR* wide, int count) {
    if (!Prepare(font, color)) return false;
    const Raster whole = Rasterise(wide, count);
    if (!whole.cacheable || !MarkLayout(layout, whole) || !SameAsMarked(whole)) return false;
    if (whole.runs.empty()) return true;
    const auto known = g_pixels.find(color);
    if (known != g_pixels.end()) return SamePixel(whole, known->second);
    g_pixels.emplace(color, Pixel{whole.keepAlpha, whole.value});
    return true;
  }

  void ReplayRuns(const Run* runs, std::size_t count, const Target& target, int x, int y, const Pixel& pixel) {
    for (std::size_t i = 0; i < count; ++i) {
      const Run& run = runs[i];
      const int row = y + run.dy;
      if (row < 0 || row >= target.height) continue;
      int left = x + run.dx;
      int right = left + run.length;
      if (left < 0) left = 0;
      if (right > target.width) right = target.width;
      if (left >= right) continue;
      auto* line = reinterpret_cast<std::uint32_t*>(target.bits + static_cast<std::size_t>(row) * target.stride);
      if (pixel.keepAlpha) {
        for (int column = left; column < right; ++column) line[column] = (line[column] & 0xFF000000u) | pixel.value;
      } else {
        for (int column = left; column < right; ++column) line[column] = pixel.value;
      }
    }
  }

  void Replay(ContextState& state, const Layout& layout, int x, int y, const Pixel& pixel) {
    GdiFlush();  // GDI drawing still batched for this thread lands before the pixels written here
    if (layout.kind == Layout::Runs) {
      ReplayRuns(layout.runs.data(), layout.runs.size(), state.target, x, y, pixel);
      return;
    }
    for (const Placed& placed : layout.placed) {
      ReplayRuns(&g_atlasRuns[placed.first], placed.count, state.target, x + placed.dx, y, pixel);
    }
  }

  bool Empty(const Layout& layout) { return layout.kind == Layout::Runs ? layout.runs.empty() : layout.placed.empty(); }

  std::uint64_t HashKey(const std::string& key) {
    std::uint64_t hash = 14695981039346656037ull;
    for (const char c : key) hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return hash;
  }

  void ClearRasters() {
    g_layouts.clear();
    g_layoutUse.clear();
    g_seen.clear();
    g_glyphs.clear();
    g_atlasRuns.clear();
    g_pixels.clear();
    g_fonts.clear();
    g_layoutBytes = 0;
  }

  void Store(const std::string& key, Layout&& layout) {
    std::size_t bytes = key.size() * 2 + layout.placed.size() * sizeof(Placed) + layout.runs.size() * sizeof(Run) + 96;
    if (bytes > g_rasterBudget / 8) {
      // Too big to keep: remembered as drawn by GDI, so it is not laid out again on every draw.
      layout = Layout();
      bytes = key.size() * 2 + 96;
    }
    while (g_layoutBytes + bytes > g_rasterBudget / 2 && !g_layoutUse.empty()) {
      const auto oldest = g_layouts.find(*g_layoutUse.back());
      g_layoutBytes -= oldest->second.bytes;
      g_layoutUse.pop_back();
      g_layouts.erase(oldest);
      ++g_counters.evictions;
    }
    const auto inserted = g_layouts.emplace(key, LayoutEntry{std::move(layout), {}, bytes}).first;
    g_layoutUse.push_front(&inserted->first);
    inserted->second.use = g_layoutUse.begin();
    g_layoutBytes += bytes;
  }

  void Report() {
    const DWORD now = GetTickCount();
    if (now - g_lastReport < 1000) return;
    g_lastReport = now;
    g_host->Log("%s: verify: %u answers compared, %u mismatches; metrics: %u hits, %u misses; raster: %u hits (%u from glyphs), "
                "%u misses, %u laid out, %u not cacheable, %u left to GDI, %u evicted, %u layouts (%u bytes), %u glyphs "
                "(%u rasterised, %u atlas bytes)",
                kName, g_verified, g_mismatches, g_metricHits, g_metricMisses, g_counters.hits, g_counters.glyphHits,
                g_counters.misses, g_counters.captures, g_counters.uncacheable, g_counters.bypassed, g_counters.evictions,
                static_cast<unsigned>(g_layouts.size()), static_cast<unsigned>(g_layoutBytes),
                static_cast<unsigned>(g_glyphs.size()), g_counters.glyphsRasterised,
                static_cast<unsigned>(g_atlasRuns.size() * sizeof(Run)));
    g_verified = g_mismatches = g_metricHits = g_metricMisses = 0;
    g_counters = Counters{};
  }

  struct TextHook : TextContext {
    TextContext* ConstructDetour(CDC& surface) {
      if (g_context.context == this) g_context = ContextState{};
      return (this->*g_construct)(surface);
    }

    // MeasurePart converts with CodePage(charset), selects FontCache::Get(family, height, charset, bold, italic) and
    // asks GetTextExtentPoint32W (and the ABC widths when italic is 1): the size depends on the bytes, charset, font
    // and italic only. The font is still selected into the DC, as the original leaves it.
    SIZE MeasurePartDetour(const char* text, int bytes, unsigned charset) {
      if (!text || bytes <= 0 || !this->m_dc || !TextThread()) return (this->*g_measurePart)(text, bytes, charset);
      ContextState& state = StateOf(this, this->m_dc);
      if (!PlainMapping(state)) {
        const SIZE size = (this->*g_measurePart)(text, bytes, charset);
        state.font = nullptr;
        return size;
      }
      HFONT font = FontFor(this->m_family, this->m_height, charset, this->m_bold, this->m_italic);
      g_metricKey.clear();
      AppendInt(g_metricKey, static_cast<int>(charset));
      AppendInt(g_metricKey, static_cast<int>(reinterpret_cast<std::uintptr_t>(font)));
      AppendInt(g_metricKey, this->m_italic == 1);
      g_metricKey.append(text, static_cast<std::size_t>(bytes));

      const auto found = g_metrics.find(g_metricKey);
      if (found != g_metrics.end()) {
        if (g_verify) {
          const SIZE original = (this->*g_measurePart)(text, bytes, charset);
          state.font = font;
          Check("MeasurePart.cx", text, static_cast<unsigned>(bytes), original.cx, found->second.cx);
          Check("MeasurePart.cy", text, static_cast<unsigned>(bytes), original.cy, found->second.cy);
        } else {
          SelectFont(state, font);
        }
        ++g_metricHits;
        return found->second;
      }

      ++g_metricMisses;
      const SIZE size = (this->*g_measurePart)(text, bytes, charset);
      state.font = font;
      if (size.cx || size.cy) {
        if (g_metrics.size() >= kMaxEntries) g_metrics.clear();
        g_metrics.emplace(g_metricKey, size);
      }
      return size;
    }

    void Original(ContextState& state, HFONT font, int x, int y, const char* text, int bytes, unsigned charset) {
      (this->*g_drawPart)(x, y, text, bytes, charset);
      state.font = font;
    }

    void DrawPartDetour(int x, int y, const char* text, int bytes, unsigned charset) {
      if (!text || bytes <= 0 || !this->m_dc || !TextThread()) {
        (this->*g_drawPart)(x, y, text, bytes, charset);
        if (g_context.context == this) g_context.font = nullptr;
        return;
      }
      ContextState& state = StateOf(this, this->m_dc);
      HFONT font = FontFor(this->m_family, this->m_height, charset, this->m_bold, this->m_italic);
      if (!PlainContext(state)) {
        ++g_counters.bypassed;
        this->Original(state, font, x, y, text, bytes, charset);
        return;
      }

      const COLORREF color = GetTextColor(state.dc);
      g_rasterKey.clear();
      AppendInt(g_rasterKey, static_cast<int>(this->m_charset));
      AppendInt(g_rasterKey, static_cast<int>(charset));
      AppendInt(g_rasterKey, static_cast<int>(reinterpret_cast<std::uintptr_t>(font)));
      g_rasterKey.append(text, static_cast<std::size_t>(bytes));

      const auto found = g_layouts.find(g_rasterKey);
      if (found != g_layouts.end()) {
        g_layoutUse.splice(g_layoutUse.begin(), g_layoutUse, found->second.use);
        const Layout& layout = found->second.layout;
        if (layout.kind == Layout::Uncacheable) {
          ++g_counters.uncacheable;
          this->Original(state, font, x, y, text, bytes, charset);
          return;
        }
        if (g_verify) {
          const int count = this->Widen(text, bytes);
          Check("DrawPart", text, static_cast<unsigned>(bytes), Confirm(layout, font, color, g_wide.data(), count) ? 1 : 0, 1);
          this->Original(state, font, x, y, text, bytes, charset);
          return;
        }
        SelectFont(state, font);
        if (Empty(layout)) {
          ++g_counters.hits;
          return;
        }
        auto pixel = g_pixels.find(color);
        if (pixel == g_pixels.end()) {
          // A colour not drawn yet: learned from one rasterisation, compared with the layout.
          const int count = this->Widen(text, bytes);
          if (!Confirm(layout, font, color, g_wide.data(), count)) {
            ++g_counters.uncacheable;
            this->Original(state, font, x, y, text, bytes, charset);
            return;
          }
          pixel = g_pixels.find(color);
        }
        ++g_counters.hits;
        if (layout.kind == Layout::Glyphs) ++g_counters.glyphHits;
        Replay(state, layout, x, y, pixel->second);
        return;
      }

      ++g_counters.misses;
      if (g_seen.size() >= 16384) g_seen.clear();
      if (g_seen.insert(HashKey(g_rasterKey)).second) {
        this->Original(state, font, x, y, text, bytes, charset);
        return;
      }

      const int count = this->Widen(text, bytes);
      Layout layout = BuildLayout(font, color, g_wide.data(), count);
      ++g_counters.captures;
      const auto pixel = g_pixels.find(color);
      if (layout.kind != Layout::Uncacheable && (Empty(layout) || pixel != g_pixels.end())) {
        SelectFont(state, font);
        if (!Empty(layout)) Replay(state, layout, x, y, pixel->second);
      } else {
        ++g_counters.uncacheable;
        this->Original(state, font, x, y, text, bytes, charset);
      }
      Store(g_rasterKey, std::move(layout));
    }

    // The conversion DrawPart makes: the context's charset decides the code page, whatever font is selected.
    int Widen(const char* text, int bytes) {
      g_wide.resize(static_cast<std::size_t>(bytes) + 1);
      return MultiByteToWideChar(CodePage(this->m_charset), 0, text, bytes, g_wide.data(), bytes + 1);
    }
  };
}

namespace {
  void ResetCaches() {
    g_widths = Cache{};
    g_heights = Cache{};
    ClearRasters();
    ClearLayouts();
    g_textGeneration = 0;
    g_textThread = 0;
    g_context = ContextState{};
    g_verified = g_mismatches = g_logged = g_metricHits = g_metricMisses = 0;
    g_counters = Counters{};
    g_lastReport = 0;
  }
}

// Fonts replaces the game's fonts when it is loaded or unloaded: every remembered handle, size and glyph is dropped.
RO_PLUGIN_EXPORT void TextWidthCache_ForgetV1() { ResetCaches(); }

// Only the hooks remain. The caches are freed (the fonts in them are FontCache's, not deleted here) and the scratch
// DIB, its DC and the clip probe region are deleted.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  ResetCaches();
  if (g_scratch.dc) {
    if (g_scratch.bitmap) SelectObject(g_scratch.dc, g_scratch.previous);
    DeleteDC(g_scratch.dc);
  }
  if (g_scratch.bitmap) DeleteObject(g_scratch.bitmap);
  g_scratch = Scratch{};
  if (g_clipProbe) DeleteObject(g_clipProbe);
  g_clipProbe = nullptr;
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  ResetCaches();
  g_host = host;
  g_verify = g_rasterOn = false;
  long long megabytes = 8;
  g_layoutOn = true;
  if (host->version >= 6) {
    g_verify = host->SettingBool(kName, "Verify");
    g_rasterOn = host->SettingBool(kName, "TextRaster");
    g_layoutOn = host->SettingBool(kName, "LayoutCache");
    megabytes = host->SettingInt(kName, "RasterMemoryMB");
  }
  if (megabytes < 1) megabytes = 1;
  g_rasterBudget = static_cast<std::size_t>(megabytes) * 1024 * 1024;
  if (g_verify) host->Log("%s: verifying every remembered size and text raster against the original", kName);
  host->Log("%s: text size cache inside windows %s", kName, g_layoutOn ? "on" : "off");
  if (g_rasterOn) {
    host->Log("%s: text raster cache (glyph atlas) on, up to %lld MB", kName, megabytes);
  } else {
    host->Log("%s: text raster cache off", kName);
  }
  const bool text = g_rasterOn || g_layoutOn;
  return ro::Hook(host, &UIWindow::TextWidth, &WindowHook::TextWidthDetour, g_textWidth, kName) &&
         ro::Hook(host, &UIWindow::TextHeight, &WindowHook::TextHeightDetour, g_textHeight, kName) &&
         (!text || ro::HookNamed(host, "??0TextContext@@QAE@AAVCDC@@@Z", &TextHook::ConstructDetour, g_construct, kName)) &&
         (!g_layoutOn || ro::Hook(host, &TextContext::MeasurePart, &TextHook::MeasurePartDetour, g_measurePart, kName)) &&
         (!g_rasterOn || ro::Hook(host, &TextContext::DrawPart, &TextHook::DrawPartDetour, g_drawPart, kName));
}
