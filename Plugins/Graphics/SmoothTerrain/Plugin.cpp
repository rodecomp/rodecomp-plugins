// LoadMapEffects runs after ground, water and model placement, before deferred loading starts.
// Build immutable visual patches there. DrawLightmapped uses them on the native path; RendererCore,
// RealTimeShadows and EnhancedWater read the same patches when populating their own caches.
// Loaded into a running game, it applies from the next map load. Nothing of the game is changed: without the plugin
// the original quads are drawn again. Its readers look the export up for each pass over the ground (Terrain).
#include "RoPlugin.h"
#include "SmoothTerrainApi.h"
#include "Contents/Ground/GroundGeometry.h"
#include "Contents/Models/ModelActor.h"
#include "Contents/World/World.h"
#include "Contents/World/WorldModelLoading.h"
#include "Resource/World/WorldResource.h"
#include "Render/Textures/Texture.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace {
constexpr char kName[] = "SmoothTerrain";
const RoHostApi* g_host;
decltype(&CWorld::InitWorld) g_init;
bool g_loading;
decltype(&CWorld::LoadMapEffects) g_load;
decltype(&GroundGeometry::DrawLightmapped) g_draw;
std::unordered_map<const GroundQuad*, TerrainPatch> g_patches;

std::vector<GroundQuad> g_parts;

// Uniform cubic B-spline basis and its first derivative, in cell coordinates.
struct Basis {
  float b[4], d[4];
  explicit Basis(float t) {
    const float s = 1 - t;
    b[0] = s*s*s/6; b[1] = (4 - 6*t*t + 3*t*t*t)/6;
    b[2] = (4 - 6*s*s + 3*s*s*s)/6; b[3] = t*t*t/6;
    d[0] = -s*s/2; d[1] = t*(1.5f*t - 2);
    d[2] = s*(2 - 1.5f*s); d[3] = t*t/2;
  }
};

bool ManMade(const CTexture* texture) {
  if (!texture) return true;
  for (const char* word : {"road", "pave", "tile", "brick", "stair", "step", "floor", "bridge", "wood", "plank", "wall"}) {
    const auto length = std::strlen(word);
    for (const char* p = texture->m_name; *p; ++p) if (!_strnicmp(p, word, length)) return true;
  }
  return false;
}

// Interpolate the original strip, not a rectangle in texture space. This preserves rotated UVs,
// baked lightmap seams and the original diagonal. Use the original albedo and lighting as the base.
GroundVertex Sample(const GroundVertex* corners, float x, float z) {
  const bool secondTriangle = x + z > 1;
  const auto& a = corners[secondTriangle ? 3 : 0];
  const auto& b = corners[1];
  const auto& c = corners[2];
  const float u = secondTriangle ? 1 - z : x, v = secondTriangle ? 1 - x : z;
  const auto mix = [&](float p, float q, float r) { return (1-u-v)*p + u*q + v*r; };
  GroundVertex result = a;
  for (int i = 0; i < 3; ++i) result.position[i] = mix(a.position[i], b.position[i], c.position[i]);
  result.u = mix(a.u,b.u,c.u); result.v = mix(a.v,b.v,c.v);
  result.lightU = mix(a.lightU,b.lightU,c.lightU); result.lightV = mix(a.lightV,b.lightV,c.lightV);
  result.color = 0;
  for (unsigned shift = 0; shift < 32; shift += 8)
    result.color |= static_cast<unsigned>(mix((a.color >> shift)&255, (b.color >> shift)&255, (c.color >> shift)&255) + 0.5f) << shift;
  return result;
}

// GroundGeometry::Build already lights the original corners. Apply only the change in diffuse
// response from the new tangent plane, preserving painted colour and ambient lighting.
float Response(float dx, float dz, float step) {
  const auto& l = g_worldLightDirection;
  return std::max(0.0f, (step * l.y - dx * l.x - dz * l.z) / std::sqrt(step * step + dx * dx + dz * dz));
}
void Relight(GroundVertex& v, float oldLight, float light) {
  const auto channel = [&](unsigned char colour, float diffuse, float ambient) {
    const float base = std::min(1.0f, ambient + diffuse * oldLight);
    const float target = std::min(1.0f, ambient + diffuse * light);
    const float ratio = base > 0.01f ? std::clamp(target / base, 0.8f, 1.2f) : 1.0f;
    return static_cast<unsigned char>(std::min(255.0f, colour * ratio + 0.5f));
  };
  auto& c = v.colorChannels;
  c.red = channel(c.red, g_worldDiffuse.x, g_worldAmbient.x);
  c.green = channel(c.green, g_worldDiffuse.y, g_worldAmbient.y);
  c.blue = channel(c.blue, g_worldDiffuse.z, g_worldAmbient.z);
}

void Build(const CWorld& world) {
  const auto& g = *world.ground;
  const int w = g.width, h = g.height;
  const float step = g.cellSize;
  std::vector<unsigned char> refine(g.cells.size());
  std::unordered_map<const CTexture*, bool> hard;
  unsigned coast = 0;
  for (int z = 1; z < h - 1; ++z) {
    for (int x = 1; x < w - 1; ++x) {
      const int i = z * w + x;
      const auto& cell = g.cells[i];
      if (!cell.top || cell.side1 || cell.side2) continue;
      const auto* y = cell.heights;
      const auto range = std::minmax_element(y, y + 4);
      const float relief = *range.second - *range.first;
      if (relief > step * 1.5f) continue;
      const auto* texture = cell.top->texture;
      auto [it, fresh] = hard.try_emplace(texture);
      if (fresh) it->second = ManMade(texture);
      if (it->second) continue;
      const float level = g.WaterLevel(x, z);
      // A bank can extend a full cell above the waterline. Reserve its
      // landward face too, before distant hills consume the geometry budget.
      const bool beach = *range.first <= level + step * 0.35f && *range.second >= level - step * 1.1f;
      if (!beach && relief > step * 0.85f) continue;
      // Allow one shoulder cell beside a natural slope. Pinning the entire
      // flat plateau forces the reconstructed surface to crease at its rim.
      const bool parallel = (y[0] == y[1] && y[2] == y[3]) || (y[0] == y[2] && y[1] == y[3]);
      if (relief < 0.025f || (!beach && parallel)) {
        if (*range.first <= level + step && *range.second >= level - step * 1.2f) refine[i] = 3;
      } else {
        refine[i] = beach ? 2 : 1;
      }
    }
  }
  // Pin the cell containing the placement origin, not the whole canopy of a palm.
  const auto protect = [&](float x, float z) {
    const int col = static_cast<int>(std::floor(x / step)) + w / 2;
    const int row = static_cast<int>(std::floor(z / step)) + h / 2;
    if (col >= 0 && col < w && row >= 0 && row < h) refine[row*w + col] = 0;
  };
  for (const auto* model : world.models) if (model) protect(model->position.x, model->position.z);
  for (const auto& pending : g_deferredWorldModels) {
    const auto& p = pending.placement->position;
    protect(p.x, p.z);
  }

  for (int i = w; i < w*(h-1); ++i) {
    if (refine[i] != 3) continue;
    for (int d : {-w-1,-w,1-w,-1,1,w-1,w,w+1}) {
      if (refine[i+d] == 2) { refine[i] = 4; break; }
    }
  }
  for (auto& kind : refine) {
    if (kind == 3) kind = 0;
    if (kind == 4) kind = 2;
  }

  // Spend extra quads rather than cells. Reserve coast coverage before upgrading
  // curved stretches; a missed upgrade always leaves a valid coarser level.
  const DWORD started = GetTickCount();
  std::vector<unsigned char> divisions(refine.size());
  constexpr int kExtraQuads = 60000;
  int budget = kExtraQuads;
  unsigned counts[9] = {};
  for (int kind : {2, 1}) {
    for (int n : {2, 4, 8}) {
      if (n == 8 && kind == 1) continue;
      const int cost = n*n - (n/2)*(n/2);
      for (int i = w; i < w*(h-1) && budget >= cost; ++i) {
        if (refine[i] != kind) continue;
        if (n > 2) {
          const auto* y = g.cells[i].heights;
          const float cross = std::abs(y[0]-y[1]-y[2]+y[3]);
          const float oblique = std::min(std::abs(y[1]+y[3]-y[0]-y[2]), std::abs(y[2]+y[3]-y[0]-y[1])) * 0.5f;
          float bend = 0;
          for (int axis : {1, w}) {
            if (!refine[i-axis] || !refine[i+axis]) continue;
            const int j = axis == 1 ? 1 : 2;
            bend = std::max(bend, std::abs(g.cells[i-axis].heights[0] + y[j] - 2*y[0]));
            bend = std::max(bend, std::abs(g.cells[i+axis].heights[j] + y[0] - 2*y[j]));
          }
          if (n == 8) {
            const float level = g.WaterLevel(i%w, i/w);
            const auto range = std::minmax_element(y,y+4);
            if (*range.first > level || *range.second < level - step*0.35f) continue;
          }
          if (std::max({cross, oblique, bend}) < step * (n == 8 ? 0.23f : 0.055f)) continue;
        }
        divisions[i] = static_cast<unsigned char>(n);
        budget -= cost;
      }
    }
  }
  const auto total = std::count_if(divisions.begin(), divisions.end(), [](int n) { return n != 0; });
  g_parts.resize(total + kExtraQuads - budget);
  g_patches.reserve(total);
  size_t offset = 0;
  Basis basis[] = {Basis(0), Basis(.125f), Basis(.25f), Basis(.375f), Basis(.5f), Basis(.625f), Basis(.75f), Basis(.875f), Basis(1)};
  for (int i = w; i < w*(h-1); ++i) {
    const int n = divisions[i];
    if (!n) continue;
    const auto& cell = g.cells[i];
    const auto* y = cell.heights;
    // Each movable knot needs all four incident faces, with no height split.
    // Their outer vertices supply its entire 3x3 spline support at the knot.
    float freeCorner[4] = {};
    float control[4][4] = {};
    for (int z = 0; z < 4; ++z) for (int x = 0; x < 4; ++x) {
      // Pick the same owner from both sides of a knot, even beside a hole.
      // A discontinuity locks the incident corners below.
      const int knot = i + x - 1 + (z - 1)*w;
      const int column = i%w + x - 1;
      for (int k = 0; k < 4; ++k) {
        const int owner = knot - (k&1) - (k>>1)*w;
        if (owner < 0 || owner >= w*h || column < (k&1) || column - (k&1) >= w) continue;
        if (!g.cells[owner].top) continue;
        control[z][x] = g.cells[owner].heights[k];
        break;
      }
    }
    for (int k = 0; k < 4; ++k) {
      const int a = k & 1 ? 1 : -1, b = k & 2 ? w : -w;
      const auto matches = [&](int delta, int flip) {
        return divisions[i+delta] && g.cells[i+delta].heights[k^flip] == y[k];
      };
      if (!matches(a,1) || !matches(b,2) || !matches(a+b,3)) continue;
      // All four surrounding edges must also agree at their outer ends.
      const auto* diagonal = g.cells[i+a+b].heights;
      if (g.cells[i+a].heights[k^3] == y[k^2] && g.cells[i+b].heights[k^3] == y[k^1] &&
          diagonal[k^2] == g.cells[i+a].heights[k] && diagonal[k^1] == g.cells[i+b].heights[k])
        freeCorner[k] = 1;
    }
    // Use shared corner responses as the reference: subtracting a triangle's
    // flat normal here would stamp its diagonal onto already-lit vertex colours.
    float reference[4];
    for (int k = 0; k < 4; ++k) {
      const int x = 1+(k&1), z = 1+(k>>1);
      reference[k] = Response(control[z][x+1]-control[z][x-1], control[z+1][x]-control[z-1][x], 2*step);
    }
    GroundVertex grid[9][9];
    for (int row = 0; row <= n; ++row) for (int col = 0; col <= n; ++col) {
      const float x = float(col)/n, z = float(row)/n;
      auto& v = grid[row][col];
      v = Sample(cell.top->vertices, x, z);
      const bool secondTriangle = x+z > 1;
      const float dx = y[secondTriangle ? 3 : 1] - y[secondTriangle ? 2 : 0];
      const float dz = y[secondTriangle ? 3 : 2] - y[secondTriangle ? 1 : 0];
      const auto& u = basis[8*col/n];
      const auto& t = basis[8*row/n];
      float height = 0, sx = 0, sz = 0;
      for (int r = 0; r < 4; ++r) {
        float value = 0, slope = 0;
        for (int c = 0; c < 4; ++c) {
          value += control[r][c]*u.b[c];
          slope += control[r][c]*u.d[c];
        }
        height += value*t.b[r]; sx += slope*t.b[r]; sz += value*t.d[r];
      }
      // Tensor-product smoothing moves the old corners too. Fade to the exact
      // native strip at protected edges, including the derivative of the fade.
      const float a = x*x*(3-2*x), b = z*z*(3-2*z);
      const float top = (1-a)*freeCorner[0]+a*freeCorner[1];
      const float bottom = (1-a)*freeCorner[2]+a*freeCorner[3];
      const float weight = (1-b)*top+b*bottom;
      const float wx = 6*x*(1-x)*((1-b)*(freeCorner[1]-freeCorner[0])+b*(freeCorner[3]-freeCorner[2]));
      const float wz = 6*z*(1-z)*(bottom-top);
      const float delta = height-v.position[1];
      const float move = std::clamp(delta, -1.5f, 1.5f);
      v.position[1] += weight*move;
      const float blend = move == delta ? weight : 0;
      const float old = (1-z)*((1-x)*reference[0]+x*reference[1]) + z*((1-x)*reference[2]+x*reference[3]);
      const float light = Response(dx+blend*(sx-dx)+wx*move, dz+blend*(sz-dz)+wz*move,step);
      Relight(v, old, old + weight*(light-old));
    }
    const auto stitch = [&](int neighbour, int x, int z, int dx, int dz) {
      const int m = divisions[neighbour];
      if (!m || m >= n) return;
      const int stride = n/m;
      for (int j = 1; j < n; ++j) {
        const int lo = j - j%stride, hi = lo + stride;
        const float t = float(j-lo)/stride;
        grid[z+j*dz][x+j*dx].position[1] = (1-t)*grid[z+lo*dz][x+lo*dx].position[1] + t*grid[z+hi*dz][x+hi*dx].position[1];
      }
    };
    stitch(i-w,0,0,1,0); stitch(i+w,0,n,1,0);
    stitch(i-1,0,0,0,1); stitch(i+1,n,0,0,1);
    auto& patch = g_patches.try_emplace(cell.top).first->second;
    patch = {g_parts.data()+offset, n};
    for (int row = 0; row < n; ++row) for (int col = 0; col < n; ++col) {
      auto& q = g_parts[offset++];
      q = *cell.top;
      for (int j = 0; j < 4; ++j) {
        q.vertices[j] = grid[row+(j>>1)][col+(j&1)];
      }
    }
    ++counts[n];
    coast += refine[i] == 2;
  }
  g_host->Log("%s: %u coastal; 2x2=%u 4x4=%u 8x8=%u; %u extra quads, %u ms tessellation", kName,
              coast, counts[2], counts[4], counts[8], kExtraQuads-budget, unsigned(GetTickCount()-started));
}

struct WorldHook : CWorld {
  void InitDetour() {
    g_patches.clear();
    g_loading = true;
    (this->*g_init)();
    g_loading = false;
  }
  void LoadDetour() {
    // ReloadScene calls LoadMapEffects again with deferred loading already in progress.
    if (g_loading) Build(*this);
    (this->*g_load)();
  }
};
struct GroundHook : GroundGeometry {
  void DrawDetour(const float* matrix, const GroundQuad& quad, bool clip) {
    const auto* patch = SmoothTerrain_PatchV2(&quad);
    if (!patch || quad.selected) return (this->*g_draw)(matrix, quad, clip);
    for (const auto& part : *patch) (this->*g_draw)(matrix, part, clip);
  }
};
}

extern "C" __declspec(dllexport) const TerrainPatch* SmoothTerrain_PatchV2(const GroundQuad* top) {
  const auto it = g_patches.find(top);
  return it == g_patches.end() ? nullptr : &it->second;
}

RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  return ro::Hook(host, &CWorld::InitWorld, &WorldHook::InitDetour, g_init, kName) &&
         ro::Hook(host, &CWorld::LoadMapEffects, &WorldHook::LoadDetour, g_load, kName) &&
         ro::Hook(host, &GroundGeometry::DrawLightmapped, &GroundHook::DrawDetour, g_draw, kName);
}
