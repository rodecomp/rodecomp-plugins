#pragma once
// The sprite and scenery filters on the processor, for DirectX 7 (UpscalingDX7.cpp), which has no shaders. xBRZ and
// ScaleFX are ScaleShaders.h's passes, rounded to 8 bits where those store a pass: change both.
//
// Every filter enlarges a box of cells (texels of the original) and reads at most Reach() cells around it, so a part of a
// page can be redone alone with the result a whole page gives.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <emmintrin.h>
#include <vector>

namespace scalecpu {
  using Texel = std::uint32_t;  // A8R8G8B8

  // Half-open.
  struct Box {
    int left, top, right, bottom;
    int Width() const { return right - left; }
    int Height() const { return bottom - top; }
    bool Empty() const { return left >= right || top >= bottom; }
  };
  inline Box Grow(const Box& box, int by) { return {box.left - by, box.top - by, box.right + by, box.bottom + by}; }
  inline Box Intersect(const Box& a, const Box& b) {
    return {std::max(a.left, b.left), std::max(a.top, b.top), std::min(a.right, b.right), std::min(a.bottom, b.bottom)};
  }
  inline Box Union(const Box& a, const Box& b) {
    if (a.Empty()) return b;
    if (b.Empty()) return a;
    return {std::min(a.left, b.left), std::min(a.top, b.top), std::max(a.right, b.right), std::max(a.bottom, b.bottom)};
  }

  enum class Filter { Nearest, Xbrz, ScaleFX, CatmullRom };

  constexpr int Reach(Filter filter) {
    switch (filter) {
      case Filter::Nearest: return 1;
      case Filter::ScaleFX: return 6;  // tags 3, junctions 1, strength 1, metric 1
      default: return 2;
    }
  }

  // Values at the cells of `box`.
  template <class T>
  struct Plane {
    std::vector<T> values;
    Box box{};
    int stride = 0;
    void Reset(const Box& area) {
      box = area;
      stride = area.Width();
      const auto size = std::size_t(stride) * area.Height();
      if (values.size() < size) values.resize(size);
    }
    T* At(int x, int y) { return values.data() + std::ptrdiff_t(y - box.top) * stride + (x - box.left); }
    const T* At(int x, int y) const { return const_cast<Plane*>(this)->At(x, y); }
    // Cells outside the page repeat its edge, as the shaders' clamped reads of a pass do.
    void RepeatEdges(const Box& page) {
      const Box inside = Intersect(box, page);
      for (int y = inside.top; y < inside.bottom; ++y) {
        T* const row = At(box.left, y);
        std::fill(row, row + (inside.left - box.left), row[inside.left - box.left]);
        std::fill(row + (inside.right - box.left), row + stride, row[inside.right - box.left - 1]);
      }
      for (int y = box.top; y < box.bottom; ++y) {
        if (y >= inside.top && y < inside.bottom) continue;
        const T* const edge = At(box.left, y < inside.top ? inside.top : inside.bottom - 1);
        std::copy(edge, edge + stride, At(box.left, y));
      }
    }
  };

  // Kept between calls so that enlarging allocates nothing once warm.
  struct Workspace {
    Plane<Texel> source;  // the cells to enlarge and Reach() around them, filled by the caller
    Plane<__m128> metric, strength, rows;
    Plane<std::uint8_t> busy;
    Plane<std::uint32_t> junctions;
  };

  struct Output {
    Texel* texels;  // of the first cell
    std::ptrdiff_t stride;
    int scale;
    Texel* Block(int column, int row) const { return texels + row * scale * stride + column * scale; }
    void Fill(Texel* block, Texel value) const {
      for (int y = 0; y < scale; ++y, block += stride)
        for (int x = 0; x < scale; ++x) block[x] = value;
    }
    // A 3x3 block in this scale, by the area each texel covers. It reads no other block, so wrapping stays right.
    void Store(Texel* block, const Texel (&from)[9]) const;
  };

  namespace detail {
    struct Unit {
      float value[256];
      Unit() { for (int i = 0; i < 256; ++i) value[i] = float(i) / 255.0f; }
    };
    inline const Unit unit;
    inline float Alpha(Texel t) { return unit.value[t >> 24]; }
    inline float Red(Texel t) { return unit.value[t >> 16 & 255]; }
    inline float Green(Texel t) { return unit.value[t >> 8 & 255]; }
    inline float Blue(Texel t) { return unit.value[t & 255]; }

    // blue, green, red, alpha from 0 to 1.
    inline __m128 Load(Texel t) {
      const __m128i zero = _mm_setzero_si128();
      const __m128i wide = _mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(int(t)), zero), zero);
      return _mm_div_ps(_mm_cvtepi32_ps(wide), _mm_set1_ps(255.0f));
    }
    inline Texel Pack(__m128 v) {
      const __m128i wide = _mm_cvtps_epi32(_mm_mul_ps(v, _mm_set1_ps(255.0f)));
      const __m128i words = _mm_packs_epi32(wide, wide);
      return Texel(_mm_cvtsi128_si32(_mm_packus_epi16(words, words)));
    }
    // What a pass reads back from an 8-bit target.
    inline __m128 Stored(__m128 v) {
      const __m128 limited = _mm_min_ps(_mm_max_ps(v, _mm_setzero_ps()), _mm_set1_ps(1.0f));
      return _mm_div_ps(_mm_cvtepi32_ps(_mm_cvtps_epi32(_mm_mul_ps(limited, _mm_set1_ps(255.0f)))), _mm_set1_ps(255.0f));
    }
    inline __m128 Spread(float v) { return _mm_set1_ps(v); }
    inline __m128 Associate(__m128 c) {
      const __m128 a = _mm_shuffle_ps(c, c, _MM_SHUFFLE(3, 3, 3, 3));
      const __m128 alphaLane = _mm_castsi128_ps(_mm_setr_epi32(0, 0, 0, -1));
      return _mm_or_ps(_mm_andnot_ps(alphaLane, _mm_mul_ps(c, a)), _mm_and_ps(alphaLane, c));
    }
    inline __m128 Dissociate(__m128 c) {
      const float a = _mm_cvtss_f32(_mm_shuffle_ps(c, c, _MM_SHUFFLE(3, 3, 3, 3)));
      return a > 0.0f ? _mm_div_ps(c, _mm_setr_ps(a, a, a, 1.0f)) : c;
    }

    // ---- xBRZ

    inline float XbrDistance(Texel a, Texel b) {
      if (a == b) return 0.0f;
      const float r = Red(a) - Red(b), g = Green(a) - Green(b), bl = Blue(a) - Blue(b);
      const float y = r * 0.2627f + g * 0.6780f + bl * 0.0593f;
      const float cb = (bl - y) / 1.8814f, cr = (r - y) / 1.4746f;
      return std::fabs(Alpha(a) - Alpha(b)) + std::min(Alpha(a), Alpha(b)) * std::sqrt(y * y + cb * cb + cr * cr);
    }
    inline bool XbrNear(Texel a, Texel b) { return XbrDistance(a, b) < 30.0f / 255.0f; }
    inline bool XbrSame(Texel a, Texel b) { return a == b || !((a | b) >> 24); }

    // `p` is the cell, u and v the offsets of the two neighbours sharing the corner.
    inline unsigned XbrStrength(const Texel* p, std::ptrdiff_t u, std::ptrdiff_t v) {
      const Texel c = p[0], r = p[u], b = p[v], br = p[u + v];
      if (XbrSame(c, r) || XbrSame(c, b)) return 0;
      const float across = 4.0f * XbrDistance(r, b) + XbrDistance(c, p[u - v]) + XbrDistance(c, p[v - u]) +
                           XbrDistance(br, p[2 * u]) + XbrDistance(br, p[2 * v]);
      const float along = 4.0f * XbrDistance(c, br) + XbrDistance(r, p[-v]) + XbrDistance(b, p[-u]) +
                          XbrDistance(r, p[2 * u + v]) + XbrDistance(b, p[u + 2 * v]);
      if (across >= along) return 0;
      return 3.6f * across < along ? 2 : 1;
    }

    inline unsigned XbrShape(unsigned strength, unsigned sideU, unsigned sideV, const Texel* p, std::ptrdiff_t u, std::ptrdiff_t v) {
      if (!strength) return 0;
      const Texel c = p[0], r = p[u], b = p[v], br = p[u + v], tr = p[u - v], bl = p[v - u], l = p[-u], t = p[-v];
      const unsigned pick = XbrDistance(c, r) <= XbrDistance(c, b) ? 0 : 8;
      if (strength == 1) {
        const bool overlap = (sideU && !XbrNear(c, bl)) || (sideV && !XbrNear(c, tr));
        if (overlap || (!XbrNear(c, br) && XbrNear(bl, b) && XbrNear(b, br) && XbrNear(br, r) && XbrNear(r, tr))) return pick + 1;
      }
      const float horizontal = XbrDistance(r, bl), vertical = XbrDistance(b, tr);
      const bool shallow = 2.2f * horizontal <= vertical && !XbrSame(c, bl) && !XbrSame(l, bl);
      const bool steep = 2.2f * vertical <= horizontal && !XbrSame(c, tr) && !XbrSame(t, tr);
      return pick + 2 + (shallow ? 1 : 0) + (steep ? 2 : 0);
    }

    constexpr float XbrCoverage(int shape, int x, int y) {
      if (shape == 0) return 0.0f;
      if (x == 1 && y == 1) return shape == 1 ? 0.45f : shape == 2 ? 0.875f : 1.0f;
      if (shape == 1) return 0.0f;
      if (x + y == 1) {
        if (shape == 2) return 0.125f;
        return shape == 5 || shape == (y == 1 ? 3 : 4) ? 0.75f : 0.25f;
      }
      if (y == 1 && (shape == 3 || shape == 5)) return 0.25f;
      if (x == 1 && (shape == 4 || shape == 5)) return 0.25f;
      return 0.0f;
    }
    // By shape, corner and texel of the block: the block turns a quarter for each corner.
    struct XbrWeights {
      float value[6][4][9]{};
      constexpr XbrWeights() {
        for (int shape = 0; shape < 6; ++shape)
          for (int texel = 0; texel < 9; ++texel) {
            int x = texel % 3 - 1, y = texel / 3 - 1;
            for (int corner = 0; corner < 4; ++corner) {
              value[shape][corner][texel] = XbrCoverage(shape, x, y);
              const int turned = -y;
              y = x;
              x = turned;
            }
          }
      }
    };
    inline constexpr XbrWeights xbrWeights;

    inline void Xbrz(const Box& cells, const Plane<Texel>& source, const Output& out) {
      const std::ptrdiff_t s = source.stride;
      const std::ptrdiff_t u[4] = {1, -s, -1, s}, v[4] = {s, 1, -s, -1};
      for (int y = cells.top; y < cells.bottom; ++y) {
        const Texel* p = source.At(cells.left, y);
        for (int column = 0; column < cells.Width(); ++column, ++p) {
          Texel* const block = out.Block(column, y - cells.top);
          unsigned strength[4], any = 0;
          for (int k = 0; k < 4; ++k) any |= strength[k] = XbrStrength(p, u[k], v[k]);
          if (!any) {
            out.Fill(block, *p);
            continue;
          }
          __m128 colour[9];
          std::fill_n(colour, 9, Associate(Load(*p)));
          for (int k = 0; k < 4; ++k) {
            const unsigned flags = XbrShape(strength[k], strength[(k + 1) & 3], strength[(k + 3) & 3], p, u[k], v[k]);
            if (!flags) continue;
            const __m128 other = Associate(Load(p[flags & 8 ? v[k] : u[k]]));
            const float* const weights = xbrWeights.value[flags & 7][k];
            for (int i = 0; i < 9; ++i) {
              if (weights[i] == 0.0f) continue;
              colour[i] = _mm_add_ps(_mm_mul_ps(colour[i], Spread(1.0f - weights[i])), _mm_mul_ps(other, Spread(weights[i])));
            }
          }
          Texel texels[9];
          for (int i = 0; i < 9; ++i) texels[i] = i == 4 ? *p : Pack(Dissociate(colour[i]));
          out.Store(block, texels);
        }
      }
    }

    // ---- ScaleFX. In each vector x, y, z, w are lanes 0 to 3, as in the shader.

    inline float SfxDistance(Texel a, Texel b) {
      if (a == b) return 0.0f;
      const float r = 0.5f * (Red(a) + Red(b));
      const float dr = Red(a) - Red(b), dg = Green(a) - Green(b), db = Blue(a) - Blue(b);
      const float length = std::sqrt((2.0f + r) * dr * dr + 4.0f * dg * dg + (3.0f - r) * db * db);
      return std::max(std::fabs(Alpha(a) - Alpha(b)), std::min(Alpha(a), Alpha(b)) * length / 3.0f);
    }

    template <int x, int y, int z, int w>
    __m128 Swizzle(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(w, z, y, x)); }

    // The metrics around the four corners of a cell.
    struct SfxCorners {
      __m128 corner, ax, ay, bx, by;
      SfxCorners(const __m128* e, std::ptrdiff_t s) {
        const auto lane = [e](std::ptrdiff_t at, int index) { return reinterpret_cast<const float*>(e + at)[index]; };
        corner = _mm_setr_ps(lane(-1, 2), lane(1, 0), lane(s, 2), lane(s, 0));
        ax = _mm_setr_ps(lane(-1, 3), lane(0, 3), lane(0, 3), lane(-1, 3));
        ay = _mm_setr_ps(lane(0, 1), lane(0, 1), lane(s, 1), lane(s, 1));
        bx = _mm_setr_ps(lane(-s - 1, 3), lane(-s, 3), lane(s, 3), lane(s - 1, 3));
        by = _mm_setr_ps(lane(-1, 1), lane(1, 1), lane(s + 1, 1), lane(s - 1, 1));
      }
    };

    // Squared, as Junctions uses it.
    inline __m128 SfxStrength(const SfxCorners& c) {
      const __m128 zero = _mm_setzero_ps(), one = Spread(1.0f);
      const __m128 difference = _mm_sub_ps(c.ax, c.ay);
      const __m128 wider = _mm_cmpgt_ps(_mm_add_ps(_mm_min_ps(c.ax, c.bx), c.ax), _mm_add_ps(_mm_min_ps(c.ay, c.by), c.ay));
      const __m128 signedDifference = _mm_xor_ps(difference, _mm_andnot_ps(wider, Spread(-0.0f)));
      const __m128 first = _mm_max_ps(_mm_sub_ps(one, _mm_mul_ps(Spread(2.0f), c.corner)), zero);
      const __m128 second = _mm_min_ps(_mm_max_ps(_mm_add_ps(_mm_sub_ps(one, c.corner), signedDifference), zero), one);
      const __m128 stored = Stored(_mm_sqrt_ps(_mm_mul_ps(_mm_mul_ps(first, second), _mm_mul_ps(c.ax, c.ay))));
      return _mm_mul_ps(stored, stored);
    }

    // The corner where cells a b / d e meet: their strengths there, and which of them win the vote (all bits set).
    struct SfxJunction {
      __m128 strength, vote;
      SfxJunction(const __m128& a, const __m128& b, const __m128& e, const __m128& d) {
        const auto pick = [&](int i, int j, int k, int l) {
          const auto lane = [](const __m128& v, int index) { return reinterpret_cast<const float*>(&v)[index]; };
          return _mm_setr_ps(lane(a, i), lane(b, j), lane(e, k), lane(d, l));
        };
        const __m128 zero = _mm_setzero_ps();
        strength = pick(2, 3, 0, 1);
        const __m128 m = _mm_sub_ps(_mm_mul_ps(Spread(2.0f), strength), _mm_add_ps(pick(1, 2, 3, 0), pick(3, 0, 1, 2)));
        const __m128 next = Swizzle<1, 2, 3, 0>(m), previous = Swizzle<3, 0, 1, 2>(m), opposite = Swizzle<2, 3, 0, 1>(m);
        const __m128 alone = _mm_and_ps(_mm_cmple_ps(next, zero), _mm_cmple_ps(previous, zero));
        const __m128 majority = _mm_cmpgt_ps(_mm_add_ps(m, opposite), _mm_add_ps(next, previous));
        vote = _mm_and_ps(_mm_cmpgt_ps(m, zero), _mm_or_ps(alone, majority));
      }
    };

    // One byte per corner: 1 corner, 2 horizontal, 4 vertical, 8 orientation.
    inline std::uint32_t SfxJunctions(const __m128* metric, std::ptrdiff_t metricStride, const __m128* s, std::ptrdiff_t stride) {
      const __m128 zero = _mm_setzero_ps();
      const SfxJunction jx(s[-stride - 1], s[-stride], s[0], s[-1]), jy(s[-stride], s[-stride + 1], s[1], s[0]),
                        jz(s[0], s[1], s[stride + 1], s[stride]), jw(s[-1], s[0], s[stride], s[stride - 1]);
      // Turned so that lane k of x is the corner in question of junction k, y, z and w the ones after it.
      __m128 x = Swizzle<2, 3, 0, 1>(jx.vote), y = Swizzle<3, 0, 1, 2>(jy.vote), z = jz.vote, w = Swizzle<1, 2, 3, 0>(jw.vote);
      _MM_TRANSPOSE4_PS(x, y, z, w);
      __m128 sx = Swizzle<2, 3, 0, 1>(jx.strength), sy = Swizzle<3, 0, 1, 2>(jy.strength), sz = jz.strength,
             sw = Swizzle<1, 2, 3, 0>(jw.strength);
      _MM_TRANSPOSE4_PS(sx, sy, sz, sw);
      const __m128 stronger = _mm_or_ps(z, _mm_cmpgt_ps(_mm_add_ps(sx, sz), _mm_add_ps(sy, sw)));
      const __m128 injected = _mm_or_ps(x, _mm_andnot_ps(_mm_or_ps(y, w), _mm_and_ps(_mm_cmpgt_ps(sx, zero), stronger)));
      const __m128 between = _mm_and_ps(Swizzle<3, 0, 1, 2>(injected), Swizzle<1, 2, 3, 0>(injected));
      const __m128 kept = _mm_and_ps(injected, _mm_or_ps(x, _mm_andnot_ps(between, _mm_cmpeq_ps(zero, zero))));

      const SfxCorners c(metric, metricStride);
      const auto lane = [metric](std::ptrdiff_t at, int index) { return reinterpret_cast<const float*>(metric + at)[index]; };
      const __m128 outer = _mm_setr_ps(lane(0, 0), lane(0, 2), lane(metricStride + 1, 0), lane(metricStride - 1, 2));
      const __m128 clear = _mm_and_ps(
        _mm_cmpge_ps(c.corner, _mm_max_ps(_mm_min_ps(c.ax, c.ay), _mm_min_ps(c.bx, c.by))),
        _mm_cmpge_ps(outer, _mm_max_ps(_mm_min_ps(c.ax, c.by), _mm_min_ps(c.bx, c.ay))));
      const __m128 h = _mm_min_ps(c.ax, c.bx), v = _mm_min_ps(c.ay, c.by);
      const auto spread = [](__m128 mask, int value) {
        return _mm_and_si128(_mm_castps_si128(mask), _mm_set1_epi32(value));
      };
      const __m128i bits = _mm_or_si128(
        _mm_or_si128(spread(kept, 1), spread(_mm_and_ps(_mm_cmplt_ps(h, v), clear), 2)),
        _mm_or_si128(spread(_mm_and_ps(_mm_cmpgt_ps(h, v), clear), 4),
                     spread(_mm_cmpgt_ps(_mm_add_ps(h, c.ax), _mm_add_ps(v, c.ay)), 8)));
      const __m128i words = _mm_packs_epi32(bits, bits);
      return std::uint32_t(_mm_cvtsi128_si32(_mm_packus_epi16(words, words)));
    }

    // The offset each texel of the block takes its colour from: 0 the cell, 1 and 2 left, 3 and 4 right, 5 and 6 up,
    // 7 and 8 down.
    inline void SfxTags(const std::uint32_t* p, std::ptrdiff_t s, int (&from)[9]) {
      enum { X, Y, Z, W };
      const auto bit = [](std::uint32_t cell, int corner, unsigned mask) { return (cell >> (8 * corner) & mask) != 0; };
      const auto c = [&](std::uint32_t cell, int corner) { return bit(cell, corner, 1); };
      const auto h = [&](std::uint32_t cell, int a, int b) { return bit(cell, a, 2) && bit(cell, b, 2); };
      const auto v = [&](std::uint32_t cell, int a, int b) { return bit(cell, a, 4) && bit(cell, b, 4); };
      const auto o = [&](std::uint32_t cell, int corner) { return bit(cell, corner, 8); };
      const std::uint32_t E = p[0], D = p[-1], D0 = p[-2], D1 = p[-3], F = p[1], F0 = p[2], F1 = p[3],
                          B = p[-s], B0 = p[-2 * s], B1 = p[-3 * s], H = p[s], H0 = p[2 * s], H1 = p[3 * s];
      const bool ecx = c(E, X), ecy = c(E, Y), ecz = c(E, Z), ecw = c(E, W);
      const bool eox = o(E, X), eoy = o(E, Y), eoz = o(E, Z), eow = o(E, W);

      // Level 2 edges (left, right / up, down)
      const bool l2xx = ecx && bit(E, Y, 2) && c(D, Z), l2xy = ecy && bit(E, X, 2) && c(F, W);
      const bool l2yx = ecy && bit(E, Z, 4) && c(B, W), l2yy = ecz && bit(E, Y, 4) && c(H, X);
      const bool l2zx = ecw && bit(E, Z, 2) && c(D, Y), l2zy = ecz && bit(E, W, 2) && c(F, X);
      const bool l2wx = ecx && bit(E, W, 4) && c(B, Z), l2wy = ecw && bit(E, X, 4) && c(H, Y);
      // Level 3 corners (horizontal, vertical)
      const bool l3xx = l2xy && h(D, Y, X) && bit(F, Z, 2), l3xy = l2wy && v(B, W, X) && bit(H, Z, 4);
      const bool l3yx = l2xx && h(F, X, Y) && bit(D, W, 2), l3yy = l2yy && v(B, Z, Y) && bit(H, W, 4);
      const bool l3zx = l2zx && h(F, W, Z) && bit(D, X, 2), l3zy = l2yx && v(H, Y, Z) && bit(B, X, 4);
      const bool l3wx = l2zy && h(D, Z, W) && bit(F, Y, 2), l3wy = l2wx && v(H, X, W) && bit(B, Y, 4);
      // Level 4 corners (horizontal, vertical)
      const bool l4xx = c(D, X) && bit(D, Y, 2) && h(E, X, Y) && h(F, X, Y) && c(D0, Z) && bit(D0, W, 2);
      const bool l4xy = c(B, X) && bit(B, W, 4) && v(E, X, W) && v(H, X, W) && c(B0, Z) && bit(B0, Y, 4);
      const bool l4yx = c(F, Y) && bit(F, X, 2) && h(E, Y, X) && h(D, Y, X) && c(F0, W) && bit(F0, Z, 2);
      const bool l4yy = c(B, Y) && bit(B, Z, 4) && v(E, Y, Z) && v(H, Y, Z) && c(B0, W) && bit(B0, X, 4);
      const bool l4zx = c(F, Z) && bit(F, W, 2) && h(E, Z, W) && h(D, Z, W) && c(F0, X) && bit(F0, Y, 2);
      const bool l4zy = c(H, Z) && bit(H, Y, 4) && v(E, Z, Y) && v(B, Z, Y) && c(H0, X) && bit(H0, W, 4);
      const bool l4wx = c(D, W) && bit(D, Z, 2) && h(E, W, Z) && h(F, W, Z) && c(D0, Y) && bit(D0, X, 2);
      const bool l4wy = c(H, W) && bit(H, X, 4) && v(E, W, X) && v(B, W, X) && c(H0, Y) && bit(H0, Z, 4);
      // Level 5 edges (left, right / up, down)
      const bool l5xx = l4xx && h(F0, X, Y) && h(D1, Z, W), l5xy = l4yx && h(D0, Y, X) && h(F1, W, Z);
      const bool l5yx = l4yy && v(H0, Y, Z) && v(B1, W, X), l5yy = l4zy && v(B0, Z, Y) && v(H1, X, W);
      const bool l5zx = l4wx && h(F0, W, Z) && h(D1, Y, X), l5zy = l4zx && h(D0, Z, W) && h(F1, X, Y);
      const bool l5wx = l4xy && v(H0, X, W) && v(B1, Z, Y), l5wy = l4wy && v(B0, W, X) && v(H1, Y, Z);
      // Level 6 corners (horizontal, vertical)
      const bool l6xx = l5xy && h(D1, Y, X), l6xy = l5wy && v(B1, W, X);
      const bool l6yx = l5xx && h(F1, X, Y), l6yy = l5yy && v(B1, Z, Y);
      const bool l6zx = l5zx && h(F1, W, Z), l6zy = l5yx && v(H1, Y, Z);
      const bool l6wx = l5zy && h(D1, Z, W), l6wy = l5wx && v(H1, X, W);

      const bool dox = o(D, X), dow = o(D, W), foy = o(F, Y), foz = o(F, Z), box = o(B, X), boy = o(B, Y), hoz = o(H, Z), how = o(H, W);
      from[0] = (ecx && eox) || (l3xx && eoy) || (l4xx && dox) || (l6xx && foy) ? 5
        : ecx || (l3xy && !eow) || (l4xy && !box) || (l6xy && !how) ? 1
        : l3xx ? 3 : l3xy ? 7 : l4xx ? 2 : l4xy ? 6 : l6xx ? 4 : l6xy ? 8 : 0;
      from[2] = (ecy && eoy) || (l3yx && eox) || (l4yx && foy) || (l6yx && dox) ? 5
        : ecy || (l3yy && !eoz) || (l4yy && !boy) || (l6yy && !hoz) ? 3
        : l3yx ? 1 : l3yy ? 7 : l4yx ? 4 : l4yy ? 6 : l6yx ? 2 : l6yy ? 8 : 0;
      from[8] = (ecz && eoz) || (l3zx && eow) || (l4zx && foz) || (l6zx && dow) ? 7
        : ecz || (l3zy && !eoy) || (l4zy && !hoz) || (l6zy && !boy) ? 3
        : l3zx ? 1 : l3zy ? 5 : l4zx ? 4 : l4zy ? 8 : l6zx ? 2 : l6zy ? 6 : 0;
      from[6] = (ecw && eow) || (l3wx && eoz) || (l4wx && dow) || (l6wx && foz) ? 7
        : ecw || (l3wy && !eox) || (l4wy && !how) || (l6wy && !box) ? 1
        : l3wx ? 3 : l3wy ? 5 : l4wx ? 2 : l4wy ? 8 : l6wx ? 4 : l6wy ? 6 : 0;
      from[1] = (l2xx && eox) || (l2xy && eoy) || (l5xx && dox) || (l5xy && foy) ? 5
        : l2xx ? 1 : l2xy ? 3 : l5xx ? 2 : l5xy ? 4
        : ecx && c(D, Z) && ecy && c(F, W) ? (eox ? (eoy ? 5 : 3) : 1) : 0;
      from[5] = (l2yx && !eoy) || (l2yy && !eoz) || (l5yx && !boy) || (l5yy && !hoz) ? 3
        : l2yx ? 5 : l2yy ? 7 : l5yx ? 6 : l5yy ? 8
        : ecy && c(B, W) && ecz && c(H, X) ? (!eoy ? (!eoz ? 3 : 7) : 5) : 0;
      from[7] = (l2zx && eow) || (l2zy && eoz) || (l5zx && dow) || (l5zy && foz) ? 7
        : l2zx ? 1 : l2zy ? 3 : l5zx ? 2 : l5zy ? 4
        : ecz && c(F, X) && ecw && c(D, Y) ? (eoz ? (eow ? 7 : 1) : 3) : 0;
      from[3] = (l2wx && !eox) || (l2wy && !eow) || (l5wx && !box) || (l5wy && !how) ? 1
        : l2wx ? 5 : l2wy ? 7 : l5wx ? 6 : l5wy ? 8
        : ecw && c(H, Y) && ecx && c(B, Z) ? (!eow ? (!eox ? 1 : 5) : 7) : 0;
      from[4] = 0;
    }

    inline void ScaleFX(const Box& cells, const Box& page, Workspace& work, const Output& out) {
      const Plane<Texel>& source = work.source;
      const auto each = [&](const Box& area, auto&& cell) {
        const Box inside = Intersect(area, page);
        for (int y = inside.top; y < inside.bottom; ++y)
          for (int x = inside.left; x < inside.right; ++x) cell(x, y);
      };
      const __m128 zero = _mm_setzero_ps();

      work.metric.Reset(Grow(cells, 5));
      each(work.metric.box, [&](int x, int y) {
        const Texel* const e = source.At(x, y);
        const Texel* const above = e - source.stride;
        __m128& metric = *work.metric.At(x, y);
        if (e[0] == above[-1] && e[0] == above[0] && e[0] == above[1] && e[0] == e[1]) metric = zero;
        else metric = Stored(_mm_setr_ps(SfxDistance(e[0], above[-1]), SfxDistance(e[0], above[0]),
                                         SfxDistance(e[0], above[1]), SfxDistance(e[0], e[1])));
      });
      work.metric.RepeatEdges(page);

      // A cell is busy when its metric or strength is not zero; junctions among idle cells are all zero.
      work.strength.Reset(Grow(cells, 4));
      work.busy.Reset(work.strength.box);
      each(work.strength.box, [&](int x, int y) {
        const __m128* const metric = work.metric.At(x, y);
        const __m128 strength = SfxStrength(SfxCorners(metric, work.metric.stride));
        *work.strength.At(x, y) = strength;
        *work.busy.At(x, y) = std::uint8_t(_mm_movemask_ps(_mm_cmpneq_ps(_mm_or_ps(strength, *metric), zero)));
      });
      work.strength.RepeatEdges(page);
      work.busy.RepeatEdges(page);

      work.junctions.Reset(Grow(cells, 3));
      each(work.junctions.box, [&](int x, int y) {
        const std::uint8_t* const b = work.busy.At(x, y);
        const std::ptrdiff_t s = work.busy.stride;
        const bool idle = !(b[-s - 1] | b[-s] | b[-s + 1] | b[-1] | b[0] | b[1] | b[s - 1] | b[s] | b[s + 1]);
        *work.junctions.At(x, y) = idle ? 0 : SfxJunctions(work.metric.At(x, y), work.metric.stride, work.strength.At(x, y), work.strength.stride);
      });
      work.junctions.RepeatEdges(page);

      const std::ptrdiff_t s = source.stride;
      const std::ptrdiff_t offsets[9] = {0, -1, -2, 1, 2, -s, -2 * s, s, 2 * s};
      for (int y = cells.top; y < cells.bottom; ++y) {
        const Texel* p = source.At(cells.left, y);
        const std::uint32_t* flags = work.junctions.At(cells.left, y);
        for (int column = 0; column < cells.Width(); ++column, ++p, ++flags) {
          Texel* const block = out.Block(column, y - cells.top);
          // Every level needs a corner or an edge of the cell itself.
          if (!(*flags & 0x07070707u)) {
            out.Fill(block, *p);
            continue;
          }
          int from[9];
          SfxTags(flags, work.junctions.stride, from);
          Texel texels[9];
          for (int i = 0; i < 9; ++i) texels[i] = p[offsets[from[i]]];
          out.Store(block, texels);
        }
      }
    }

    // ---- Nearest: sampled linearly, a transition is one texel of the enlarged page. The border of an invisible texel takes
    // its neighbour's colour, so that the transition does not darken a silhouette.

    inline void Nearest(const Box& cells, const Plane<Texel>& source, const Output& out) {
      const std::ptrdiff_t s = source.stride;
      const int last = out.scale - 1;
      for (int y = cells.top; y < cells.bottom; ++y) {
        const Texel* p = source.At(cells.left, y);
        for (int column = 0; column < cells.Width(); ++column, ++p) {
          Texel* const block = out.Block(column, y - cells.top);
          out.Fill(block, *p);
          const auto visible = [&](std::ptrdiff_t at) { return (p[at] >> 24) != 0; };
          if (visible(0) || !(visible(-s - 1) || visible(-s) || visible(-s + 1) || visible(-1) || visible(1) ||
                              visible(s - 1) || visible(s) || visible(s + 1))) continue;
          for (int row = 0; row <= last; ++row)
            for (int x = 0; x <= last; ++x) {
              const std::ptrdiff_t side = x == 0 ? -1 : x == last ? 1 : 0, above = row == 0 ? -s : row == last ? s : 0;
              const std::ptrdiff_t from = visible(side) ? side : visible(above) ? above : visible(side + above) ? side + above : 0;
              if (from) block[row * out.stride + x] = p[from] & 0xFFFFFF;
            }
        }
      }
    }

    // ---- Catmull-Rom

    inline void CatmullRom(const Box& cells, Workspace& work, const Output& out) {
      const Plane<Texel>& source = work.source;
      const int scale = out.scale;
      struct Phase { __m128 weight[4]; int first; } phases[8];
      for (int i = 0; i < scale; ++i) {
        float f = (float(i) + 0.5f) / float(scale) - 0.5f;
        phases[i].first = f < 0.0f ? -2 : -1;
        if (f < 0.0f) f += 1.0f;
        const float w0 = -0.5f * f * (1.0f - f) * (1.0f - f), w3 = -0.5f * f * f * (1.0f - f);
        const float w2 = f * (0.5f + f * (2.0f - 1.5f * f));
        phases[i].weight[0] = Spread(w0);
        phases[i].weight[1] = Spread(1.0f - w0 - w3 - w2);
        phases[i].weight[2] = Spread(w2);
        phases[i].weight[3] = Spread(w3);
      }
      const auto blend = [](const Phase& phase, const __m128* from, std::ptrdiff_t step) {
        return _mm_add_ps(
          _mm_add_ps(_mm_mul_ps(phase.weight[0], from[0]), _mm_mul_ps(phase.weight[1], from[step])),
          _mm_add_ps(_mm_mul_ps(phase.weight[2], from[2 * step]), _mm_mul_ps(phase.weight[3], from[3 * step])));
      };
      const int width = cells.Width();
      work.metric.Reset({cells.left - 2, 0, cells.right + 2, 1});
      work.rows.Reset({0, cells.top - 2, width * scale, cells.bottom + 2});
      for (int y = cells.top - 2; y < cells.bottom + 2; ++y) {
        const Texel* const row = source.At(cells.left - 2, y);
        __m128* const colours = work.metric.values.data();
        for (int x = 0; x < width + 4; ++x) colours[x] = Load(row[x]);
        __m128* to = work.rows.At(0, y);
        for (int x = 0; x < width; ++x)
          for (int i = 0; i < scale; ++i) *to++ = blend(phases[i], colours + x + 2 + phases[i].first, 1);
      }
      for (int y = cells.top; y < cells.bottom; ++y)
        for (int i = 0; i < scale; ++i) {
          const __m128* const from = work.rows.At(0, y + phases[i].first);
          Texel* const to = out.texels + (std::ptrdiff_t(y - cells.top) * scale + i) * out.stride;
          for (int x = 0; x < width * scale; ++x) to[x] = Pack(blend(phases[i], from + x, work.rows.stride));
        }
    }
  }

  inline void Output::Store(Texel* block, const Texel (&from)[9]) const {
    if (scale == 3) {
      for (int y = 0; y < 3; ++y, block += stride) std::copy_n(from + 3 * y, 3, block);
      return;
    }
    static constexpr float two[2][3] = {{2.0f / 3, 1.0f / 3, 0}, {0, 1.0f / 3, 2.0f / 3}};
    static constexpr float four[4][3] = {{1, 0, 0}, {1.0f / 3, 2.0f / 3, 0}, {0, 2.0f / 3, 1.0f / 3}, {0, 0, 1}};
    const float (*const weights)[3] = scale == 2 ? two : four;
    __m128 colour[9];
    for (int i = 0; i < 9; ++i) colour[i] = detail::Associate(detail::Load(from[i]));
    for (int y = 0; y < scale; ++y, block += stride)
      for (int x = 0; x < scale; ++x) {
        __m128 sum = _mm_setzero_ps();
        for (int i = 0; i < 9; ++i)
          sum = _mm_add_ps(sum, _mm_mul_ps(colour[i], _mm_set1_ps(weights[y][i / 3] * weights[x][i % 3])));
        block[x] = detail::Pack(detail::Dissociate(sum));
      }
  }

  // Enlarges `cells` of `page` from work.source, which holds them grown by Reach(filter). xBRZ and ScaleFX make 3x; 2x and
  // 4x are resampled from it. Catmull-Rom takes 2x to 8x, Nearest any scale.
  inline void Enlarge(Filter filter, const Box& cells, const Box& page, Workspace& work, const Output& out) {
    switch (filter) {
      case Filter::Nearest: return detail::Nearest(cells, work.source, out);
      case Filter::Xbrz: return detail::Xbrz(cells, work.source, out);
      case Filter::ScaleFX: return detail::ScaleFX(cells, page, work, out);
      case Filter::CatmullRom: return detail::CatmullRom(cells, work, out);
    }
  }

  // The next mipmap level, width x height texels; strides in texels.
  inline void Halve(const Texel* from, std::ptrdiff_t fromStride, Texel* to, std::ptrdiff_t toStride, int width, int height) {
    constexpr Texel even = 0x00FF00FF, round = 0x00020002;
    const __m128i zero = _mm_setzero_si128();
    for (int y = 0; y < height; ++y, from += 2 * fromStride, to += toStride) {
      int x = 0;
      for (; x + 2 <= width; x += 2) {
        const __m128i upper = _mm_loadu_si128(reinterpret_cast<const __m128i*>(from + 2 * x));
        const __m128i lower = _mm_loadu_si128(reinterpret_cast<const __m128i*>(from + 2 * x + fromStride));
        const __m128i left = _mm_add_epi16(_mm_unpacklo_epi8(upper, zero), _mm_unpacklo_epi8(lower, zero));
        const __m128i right = _mm_add_epi16(_mm_unpackhi_epi8(upper, zero), _mm_unpackhi_epi8(lower, zero));
        const __m128i sum = _mm_add_epi16(_mm_unpacklo_epi64(left, right), _mm_unpackhi_epi64(left, right));
        const __m128i mean = _mm_srli_epi16(_mm_add_epi16(sum, _mm_set1_epi16(2)), 2);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(to + x), _mm_packus_epi16(mean, mean));
      }
      for (; x < width; ++x) {
        const Texel a = from[2 * x], b = from[2 * x + 1], c = from[2 * x + fromStride], d = from[2 * x + 1 + fromStride];
        const Texel low = (a & even) + (b & even) + (c & even) + (d & even) + round;
        const Texel high = (a >> 8 & even) + (b >> 8 & even) + (c >> 8 & even) + (d >> 8 & even) + round;
        to[x] = (low >> 2 & even) | (high >> 2 & even) << 8;
      }
    }
  }
}
