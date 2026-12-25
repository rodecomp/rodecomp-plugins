#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace impact {
  constexpr int Width = 128, Height = 160, Atlas = 512;
  enum Style { Original, Prism, Inferno, Candy, Storm };
  struct Finish {
    Style style;
    unsigned stops[5];
    unsigned ink;
    float weight, slant, outline, gloss;
    int extrusion;
    bool operator==(const Finish&) const = default;
  };

  inline unsigned Mix(unsigned a, unsigned b, float t) {
    const unsigned f = static_cast<unsigned>(std::clamp(t, 0.f, 1.f) * 256);
    const unsigned rb = ((a & 0xFF00FF)*(256-f) + (b & 0xFF00FF)*f) >> 8;
    const unsigned g = ((a & 0xFF00)*(256-f) + (b & 0xFF00)*f) >> 8;
    return (rb & 0xFF00FF) | (g & 0xFF00);
  }

  // Positive inside, in eighths of a texel. The stored masks are 4x supersampled before downsampling.
  inline float Distance(const std::uint8_t* field, int x, int y) {
    if (static_cast<unsigned>(x) >= Width || static_cast<unsigned>(y) >= Height) return -16.f;
    return (field[y*Width+x] - 128) * 0.125f;
  }

  // The spare strip below the third glyph row holds one radial burst, sampled only on critical hits.
  inline void BakeBurst(std::uint32_t* pixels) {
    for (int y = 0; y < 32; ++y) {
      for (int x = 0; x < 128; ++x) {
        const float u = (x - 63.5f)/63.f, v = (y - 15.5f)/15.f;
        const float r = std::sqrt(u*u + v*v);
        const float angle = std::atan2(v,u);
        const float ray = std::max(0.f,std::cos(12*angle + .6f*std::sin(5*angle)));
        const float strength = std::clamp((1-r)*2.f,0.f,1.f) * ray*ray*ray;
        pixels[(480+y)*Atlas+x] = 0xFFD34C | (static_cast<unsigned>(strength*255) << 24);
      }
    }
  }

  // At combat size one screen pixel covers about three atlas texels. Filter the signed distances
  // before compositing: a single-texel ramp aliases when the renderer minifies without mipmaps.
  inline float Coverage(float distance) {
    return std::clamp(.5f + distance / 3.f, 0.f, 1.f);
  }

  inline void Bake(const Finish& finish, const std::uint8_t* fields, std::uint32_t* pixels) {
    const auto* c = finish.stops;
    const float gloss = finish.gloss;
    const float rim = finish.outline * 2.45f;
    const float weight = (finish.weight - 4.2f) * 2.f;
    const float lean = finish.style == Inferno ? finish.slant - .12f : finish.slant * (finish.style == Candy ? .65f : 1.f);
    const unsigned side = Mix(c[4], finish.ink, .44f);
    const unsigned edge = Mix(c[0], c[2], .32f);
    for (int i = 0; i < 12; ++i) {
      const auto* field = fields + i*Width*Height;
      for (int y = 0; y < Height; ++y) {
        auto* row = pixels + ((i/4)*Height+y)*Atlas + (i%4)*Width;
        const float v = (y-20.f)/112.f;
        const float skew = (y-76)*lean;
        const int offset = static_cast<int>(std::floor(skew));
        const float frac = skew-offset;
        for (int x = 0; x < Width; ++x) {
          const int u = x+offset;
          const auto sample = [&](int dx, int dy) {
            return Distance(field,u+dx,y+dy)*(1-frac) + Distance(field,u+dx+1,y+dy)*frac;
          };
          const float d = sample(0,0) + weight;
          // Sweep the outline towards the lower left. Keep the outer contour continuous at narrow joins.
          float back = d;
          if (d < 1.5f) {
            for (int k = finish.extrusion; k > 0; k -= 2)
              back = std::max(back, sample(k/2,-k)+weight);
          }
          if (back + rim <= -1.5f) { row[x] = finish.ink; continue; }
          const float t = v + (finish.style == Candy ? .09f*(x-64)*(x-64)/4096.f : .035f*(x-64)/64.f);
          const unsigned upper = Mix(c[0], c[1], t/.44f);
          const unsigned lower = Mix(c[3], c[4], (t-.52f)/.48f);
          const unsigned band = t < .47f ? Mix(upper,c[2],(t-.42f)/.05f) : Mix(c[2],lower,(t-.47f)/.035f);
          unsigned face = Mix(Mix(c[1],c[4],v), band, gloss * 1.8f);
          const float lip = sample(0,2)-sample(0,-2);
          const float bevel = std::clamp((4.f-d)*.25f,0.f,1.f);
          face = Mix(face,lip > 0 ? 0xFFFFFF : side, std::abs(lip)*gloss*bevel*.32f);
          unsigned rgb = Mix(finish.ink,side,Coverage(back+rim*.36f));
          rgb = Mix(rgb,finish.ink,Coverage(d+rim));
          rgb = Mix(rgb,edge,Coverage(d+rim*.32f));
          rgb = Mix(rgb,face,Coverage(d));
          row[x] = rgb | (static_cast<unsigned>(255*Coverage(back+rim)) << 24);
        }
      }
    }
  }
}
