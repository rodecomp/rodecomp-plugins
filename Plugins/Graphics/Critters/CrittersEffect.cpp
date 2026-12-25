// The creatures' pass and the pollen's, at RenderLayer's alpha stage (the sprites, the water and the torches drawn).
// Creatures: a quad each, 3.5 sizes about its middle, shaded by its kind and laid premultiplied over the picture,
// hidden behind what stands in front of it (the world's depth). Pollen: three layers of motes from far to near, each
// a cell of the screen a mote or none, moved by the camera's own moves (the near layer the most) and the shared wind,
// blended by their alpha over the whole picture. Integer operators Direct3D 9's shaders lack are not used.
#include "Critters.h"

#include "RoPlugin.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

namespace critters {
  namespace {
    using namespace reshade::api;

    const char kSource[] = R"(
uniform float4 Screen;  // target width, height, 1 / width, 1 / height
uniform float4 Decode;  // depth d -> view z = x / (1 - d / y); target pixels per game pixel; time (seconds)
uniform float4 Look;    // the creatures' light; the pollen's amount (1 = 100 %)
uniform float4 Motes;   // the camera's place along the view's across and down (game pixels); the wind's drift so far, how fast now
uniform float4 Sun;     // towards the sun or the moon (view space); the sky's night (0-1)

texture DepthTexture { Format = R32F; };
sampler Depth { Texture = DepthTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };

float DepthAt(float2 px) { return tex2Dlod(Depth, float4((floor(px) + 0.5) * Screen.zw, 0.0, 0.0)).r; }
float ViewZ(float d) { return d >= 0.99999 ? 1e6 : Decode.x / max(1.0 - d / Decode.y, 0.000001); }
float4 Clip(float2 px) { return float4(px.x * Screen.z * 2.0 - 1.0, 1.0 - px.y * Screen.w * 2.0, 0.0, 1.0); }

float hash12(float2 p) {
  float3 q = frac(float3(p.xyx) * 0.1031);
  q += dot(q, q.yzx + 33.33);
  return frac((q.x + q.y) * q.z);
}

float segment(float2 p, float2 a, float2 b) {
  float2 pa = p - a, ba = b - a;
  return length(pa - ba * saturate(dot(pa, ba) / max(dot(ba, ba), 1e-6)));
}

float2 turned(float2 d, float angle) {
  float c = cos(angle), s = sin(angle);
  return float2(d.x * c + d.y * s, -d.x * s + d.y * c);
}

struct CritterOut {
  float4 position : SV_Position;
  float2 d : TEXCOORD0;  // from its middle, in its sizes
  float4 s : TEXCOORD1;  // its middle (target pixels), size (pixels), view depth
  float4 q : TEXCOORD2;  // its kind, two numbers of its kind, alpha
  float4 r : TEXCOORD3;  // its heading on the screen, how flat a circle on the ground looks
  float4 u : TEXCOORD4;  // a dragonfly's water under it: target pixels, depth, 1 known
  float4 f : TEXCOORD5;  // a butterfly's forward (view space), its hindwings' lag
  float4 g : TEXCOORD6;  // a butterfly's right (view space, banked)
  float4 h : TEXCOORD7;  // a butterfly's up (view space, banked)
};
CritterOut VSCritter(float2 px : TEXCOORD0, float2 d : TEXCOORD1, float4 s : TEXCOORD2, float4 q : TEXCOORD3,
                     float4 r : TEXCOORD4, float4 u : TEXCOORD5, float4 f : TEXCOORD6, float4 g : TEXCOORD7,
                     float4 h : TEXCOORD8) {
  CritterOut o;
  o.position = Clip(px);
  o.d = d;
  o.s = s;
  o.q = q;
  o.r = r;
  o.u = u;
  o.f = f;
  o.g = g;
  o.h = h;
  return o;
}

// A butterfly's wing: two hinged at the body each side, forewing and hindwing, seen through the pixel (orthographic
// about the insect: it is tiny against its distance). Wing coordinates: w.x out from the body, w.y forwards, in wing
// lengths. Returns the outline's signed distance (< 0 inside); `rho` how far out (0 hinge, 1 edge), `th` the angle.
float wingShape(float2 w, bool fore, int species, out float rho, out float th) {
  th = atan2(w.y, max(w.x, 1e-4));
  float len = length(w);
  float edge;
  if (fore) {
    float k = saturate((th + 0.2) / 1.55);
    edge = 0.5 + 0.5 * pow(sin(3.14159 * k), 0.6) - 0.06 * k;   // apex forward and out, straight costa
    edge *= species == 3 ? 0.8 : 1.0;
    float inside = smoothstep(-0.25, -0.17, th) * smoothstep(1.4, 1.3, th);
    edge *= inside;
  } else {
    float k = saturate((th + 1.75) / 1.7);
    edge = 0.42 + 0.28 * pow(sin(3.14159 * k), 0.8);
    if (species == 1) edge += 0.42 * exp(-pow((th + 1.42) / 0.07, 2.0));  // the swallowtail's tail
    edge *= species == 3 ? 0.85 : 1.0;
    edge *= smoothstep(-1.8, -1.68, th) * smoothstep(0.02, -0.08, th);
    edge *= 1.0 - 0.035 * abs(sin(th * 13.0));  // scalloped
  }
  rho = len / max(edge, 1e-3);
  return len - edge;
}

)" R"(
// The pattern of a species on a wing, upper side or under; `glowing` its own light.
float3 wingPattern(int species, bool fore, bool upper, float rho, float th, out float glowing) {
  glowing = 0.0;
  float3 c;
  float margin = smoothstep(0.82, 0.9, rho);
  if (species == 0) {  // a white: cream, black tips and a spot, dusky base; under: yellow-green
    c = upper ? float3(0.95, 0.93, 0.84) : float3(0.88, 0.9, 0.66);
    if (fore && upper) {
      c = lerp(c, float3(0.13, 0.13, 0.14), smoothstep(0.72, 0.8, rho) * smoothstep(0.35, 0.6, th));
      c = lerp(c, float3(0.15, 0.15, 0.16), smoothstep(0.11, 0.07, length(float2(rho - 0.58, (th - 0.45) * 0.5))));
    }
    c = lerp(c, float3(0.45, 0.47, 0.46), smoothstep(0.3, 0.05, rho) * 0.7);
  } else if (species == 1) {  // a swallowtail: yellow barred black, black margin with lunules, blue and a red eye
    c = upper ? float3(0.98, 0.84, 0.38) : float3(0.95, 0.88, 0.6);
    float bars = fore ? smoothstep(0.62, 0.5, abs(frac(th * 2.2 + 0.3) - 0.5) * 2.0) * smoothstep(0.25, 0.4, rho) : 0.0;
    c = lerp(c, float3(0.08, 0.07, 0.06), bars * 0.85);
    float rim = smoothstep(0.7, 0.78, rho);
    float lunule = smoothstep(0.06, 0.02, abs(rho - 0.86)) * smoothstep(0.5, 0.3, abs(frac(th * 4.0) - 0.5) * 2.0);
    c = lerp(c, float3(0.08, 0.07, 0.06), rim * (1.0 - lunule));
    if (!fore) {
      c = lerp(c, float3(0.25, 0.42, 0.85), smoothstep(0.05, 0.02, abs(rho - 0.76)) * rim * 0.9);
      float eye = smoothstep(0.1, 0.05, length(float2(rho - 0.62, (th + 1.55) * 0.4)));
      c = lerp(c, float3(0.85, 0.22, 0.1), eye);
    }
    c = lerp(c, float3(0.1, 0.09, 0.08), smoothstep(0.25, 0.05, rho) * 0.8);
  } else if (species == 2) {  // an admiral: velvet black-brown, a red band, white spots at the tip; under: mottled
    c = upper ? float3(0.1, 0.08, 0.07) : float3(0.3, 0.24, 0.2);
    if (fore) {
      float band = smoothstep(0.08, 0.03, abs(rho * 0.9 - 0.55 + (th - 0.6) * 0.18)) * smoothstep(-0.1, 0.1, th);
      c = lerp(c, upper ? float3(0.92, 0.28, 0.1) : float3(0.75, 0.3, 0.3), band);
      float spots = smoothstep(0.06, 0.03, length(float2(rho - 0.8, (frac(th * 3.0 + 0.2) - 0.5) * 0.2))) * smoothstep(0.6, 0.8, th);
      c = lerp(c, float3(0.94, 0.94, 0.92), spots);
    } else {
      c = lerp(c, upper ? float3(0.9, 0.3, 0.1) : float3(0.4, 0.32, 0.25), smoothstep(0.7, 0.76, rho) * (1.0 - margin * 0.7));
    }
  } else {  // a blue: shimmering blue, a fine dark border and white fringe; under: grey with eyes
    c = upper ? float3(0.38, 0.55, 0.96) : float3(0.74, 0.72, 0.68);
    if (upper) {
      c *= 0.85 + 0.3 * smoothstep(0.9, 0.2, rho);
      c = lerp(c, float3(0.12, 0.13, 0.2), smoothstep(0.84, 0.88, rho));
    } else {
      float spot = smoothstep(0.05, 0.025, length(float2(rho - 0.55, (frac(th * 3.2) - 0.5) * 0.17)));
      c = lerp(c, float3(0.12, 0.11, 0.1), spot);
      c = lerp(c, float3(0.95, 0.55, 0.2), smoothstep(0.04, 0.02, abs(rho - 0.8)) * (fore ? 0.0 : 0.9));
    }
    c = lerp(c, float3(0.97, 0.97, 0.95), smoothstep(0.93, 0.97, rho));
  }
  return c;
}

// Radial veins from the hinge and the closed cell, a little darker.
float veins(float rho, float th) {
  float radial = smoothstep(0.055, 0.0, abs(frac(th * 2.6 + 0.15) - 0.5) - 0.012) * smoothstep(0.35, 0.45, rho);
  float cell = smoothstep(0.03, 0.0, abs(rho - 0.42)) * 0.6;
  float base = smoothstep(0.03, 0.0, abs(frac(th * 1.3) - 0.5) - 0.005) * smoothstep(0.45, 0.35, rho);
  return saturate(radial + cell + base) * smoothstep(0.9, 0.8, rho);
}

struct WingHit {
  float a, z;
  float3 c, glow;
};

// One wing (side -1 left, 1 right) raised `angle` radians from flat, seen at `d` (wing lengths from the body).
void wing(inout WingHit best, float2 d, float px, float3 F, float3 R, float3 U, float side, float angle, bool fore,
          int species, float3 sun, float night) {
  float3 O = R * (side * cos(angle)) + U * sin(angle);  // out from the body along the wing
  float3 N = U * cos(angle) - R * (side * sin(angle));  // the upper side's normal
  float nz = N.z;
  float edgeOn = abs(nz);
  nz = nz >= 0.0 ? max(nz, 0.02) : min(nz, -0.02);
  float z = -(N.x * d.x + N.y * d.y) / nz;
  float3 P = float3(d, z);
  float2 w = float2(dot(P, O), dot(P, F) + (fore ? -0.02 : 0.02));
  if (w.x <= 0.0) return;
  float rho, th;
  float sd = wingShape(w, fore, species, rho, th);
  float aa = px / max(edgeOn, 0.15);  // a pixel, stretched as the wing turns edge-on
  float a = smoothstep(aa, -aa, sd);
  if (a <= 0.0) return;
  bool upper = nz < 0.0;  // the viewer looks along +z
  float glowing;
  float3 c = wingPattern(species, fore, upper, rho, th, glowing);
  c *= 1.0 - 0.45 * veins(rho, th);
  // Lit by the sun on the side it faces, through the wing (translucent, warmer and stronger) on the other.
  float3 n = upper ? N : -N;
  float lit = dot(n, sun);
  float light = 0.45 + 0.75 * max(lit, 0.0) + 0.35 * max(-lit, 0.0) * (1.0 - night);
  c *= light;
  c *= 0.75 + 0.25 * smoothstep(0.0, 0.5, rho);  // shaded near the body
  float alpha = a * 0.96 * lerp(1.0, 0.75, smoothstep(0.15, 0.0, edgeOn));
  if (z < best.z) {
    // In front: over what was there.
    best.c = c * alpha + best.c * (1.0 - alpha);
    best.glow = glowing * float3(0.55, 1.0, 0.8) * night * a + best.glow * (1.0 - alpha);
    best.a = alpha + best.a * (1.0 - alpha);
    best.z = z;
  } else {
    best.c += c * alpha * (1.0 - best.a);
    best.glow += glowing * float3(0.55, 1.0, 0.8) * night * a * (1.0 - best.a);
    best.a += alpha * (1.0 - best.a);
  }
}

)" R"(
float4 PSCritter(CritterOut i) : SV_Target {
  float2 p = i.position.xy + RENDERLAYER_PIXEL_OFFSET;
  float2 d = i.d;
  float4 s = i.s, q = i.q, r = i.r;
  int kind = int(q.x + 0.5);
  float t = Decode.w;
  if (kind == 13) {  // under the sea: light from above in slanting bands, swaying
    float2 uv = p * Screen.zw;
    float band = 0.0;
    [unroll] for (int b = 0; b < 4; ++b) {
      float x = uv.x + uv.y * 0.35 + sin(t * 0.3 + float(b) * 1.7) * 0.04 - float(b) * 0.27 - 0.1;
      band += smoothstep(0.05, 0.0, abs(frac(x) - 0.5) - 0.02 * (1.0 + (b == 1 || b == 3 ? 1.0 : 0.0)));
    }
    return float4(float3(0.55, 0.8, 1.0) * band * 0.07 * (1.0 - uv.y * 0.7) * q.w, 0.0);
  }
  if (ViewZ(DepthAt(p)) < s.w - 0.8) discard;  // behind something
  float a = 0.0;
  float3 c = float3(0.0, 0.0, 0.0);
  float3 glow = float3(0.0, 0.0, 0.0);
  if (kind == 1) {  // a butterfly: q.y its wings' angle up from flat, q.z its species, i.f/i.g its body
    if (abs(d.x) > 1.3 || abs(d.y) > 1.3) discard;
    float3 F = i.f.xyz, R = i.g.xyz, U = i.h.xyz;
    float px = 1.0 / s.z;  // a target pixel in wing lengths
    int species = int(q.z + 0.5);
    float night = Sun.w;
    float3 sun = Sun.xyz;
    WingHit h;
    h.a = 0.0;
    h.z = 1e3;
    h.c = float3(0.0, 0.0, 0.0);
    h.glow = float3(0.0, 0.0, 0.0);
    [loop] for (int k4 = 0; k4 < 4; ++k4) {  // the hindwings, then the forewings over them
      float sd = (k4 == 0 || k4 == 2) ? -1.0 : 1.0;
      bool fore = k4 >= 2;
      float lean = 0.03 * sd;  // the two sides a hair apart
      wing(h, d, px, F, R, U, sd, q.y + (fore ? 0.0 : i.f.w) + lean, fore, species, sun, night);
    }
    // The body: a furry abdomen, thorax and head along its axis, and two clubbed antennae.
    float2 f2 = F.xy, u2 = U.xy, r2 = R.xy;
    float bodyD = segment(d, -0.5 * f2, 0.12 * f2) - 0.055 * lerp(1.0, 0.6, saturate(-dot(d, f2) / max(dot(f2, f2), 1e-4) * 2.0));
    float thorax = length(d - 0.08 * f2) - 0.075;
    float head = length(d - 0.2 * f2) - 0.05;
    float bd = min(bodyD, min(thorax, head));
    float body = smoothstep(px, -px, bd);
    float ant = 0.0;
    [unroll] for (int k = 0; k < 2; ++k) {
      float sk = k == 0 ? -1.0 : 1.0;
      float2 tip = 0.2 * f2 + 0.42 * f2 + 0.16 * sk * r2 + 0.12 * u2;
      float sa = segment(d, 0.22 * f2, tip);
      ant = max(ant, smoothstep(0.006 + px, 0.006, sa) * 0.8 + smoothstep(0.02 + px, 0.02, length(d - tip)));
    }
    float bodyZ = 0.0;
    float3 bodyC = float3(0.1, 0.085, 0.075) * (0.6 + 0.6 * saturate(dot(U, sun)));
    float ba = saturate(body + ant * 0.85);
    if (h.z < bodyZ - 0.03) {  // a wing in front of the body
      c = h.c + bodyC * ba * (1.0 - h.a);
      a = h.a + ba * (1.0 - h.a);
      glow = h.glow;
    } else {
      c = bodyC * ba + h.c * (1.0 - ba);
      a = ba + h.a * (1.0 - ba);
      glow = h.glow * (1.0 - ba);
    }
    // Premultiplied so far: back to plain for the common path (lit by Look.x there). At dusk a cold cast as they go.
    c = a > 1e-4 ? c / a : c;
    c *= lerp(float3(1.0, 1.0, 1.0), float3(0.62, 0.74, 1.0), night);
  } else if (kind == 2) {  // a dragonfly, over the water only
    if (i.u.w > 0.5) {
      float2 under = clamp(i.u.xy, float2(0.0, 0.0), Screen.xy - 1.0);
      if (ViewZ(DepthAt(under)) < i.u.z - 0.3) discard;  // ground there, not water
    }
    float2 l = turned(d, r.x);
    float body = smoothstep(0.09, 0.04, abs(l.y)) * step(-0.75, l.x) * step(l.x, 0.45);
    float flick = 0.6 + 0.4 * sin(q.y);
    float wings = 0.0;
    [unroll] for (int w = 0; w < 4; ++w) {
      float2 c0 = float2(w < 2 ? 0.18 : 0.0, (w == 0 || w == 2 ? 1.0 : -1.0) * 0.32);
      wings = max(wings, smoothstep(1.0, 0.7, length((l - c0) / float2(0.11, 0.36 * flick))));
    }
    c = lerp(float3(0.7, 0.8, 0.85), float3(0.12, 0.36, 0.42), body);
    a = max(body, wings * 0.5);  // clear wings, still readable over bright water
  } else if (kind == 6) {  // an ember
    glow = float3(1.0, 0.62, 0.22) * exp(-dot(d, d) * 3.0) * 1.4;
  } else if (kind == 8) {  // a drop
    c = float3(0.85, 0.93, 1.0);
    a = smoothstep(1.0, 0.6, length(d));
    glow = c * 0.15 * a;
  } else if (kind == 9) {  // a bubble: a bright rim, a glint
    a = smoothstep(0.25, 0.05, abs(length(d) - 0.8)) * 0.8;
    c = float3(0.8, 0.95, 1.0);
    glow = float3(1.0, 1.0, 1.0) * smoothstep(0.3, 0.1, length(d - float2(-0.35, -0.35))) * 0.6;
  } else if (kind == 10) {  // a falling drip: a streak q.y sizes long
    c = float3(0.8, 0.9, 1.0);
    a = smoothstep(0.9, 0.3, segment(d, float2(0.0, -q.y), float2(0.0, 0.0))) * 0.8;
  } else if (kind == 14) {  // a firefly: a yellow-green light and its soft halo, lit a while (q.y)
    float rr = dot(d, d);
    glow = float3(0.78, 1.0, 0.38) * (exp(-rr * 3.0) * 1.5 + exp(-rr * 0.35) * 0.3) * q.y;
  } else if (kind == 11) {  // a ring on the ground
    a = smoothstep(0.12, 0.0, abs(length(d / float2(1.0, r.y)) - 0.9)) * 0.7;
    c = float3(0.85, 0.92, 1.0);
  } else {  // a shadow on the ground
    a = smoothstep(1.0, 0.4, length(d / float2(1.0, r.y))) * 0.9;
  }
  a = saturate(a) * q.w;
  if (kind != 12) c *= Look.x;
  float3 o = c * a + glow * q.w;
  if (a < 0.002 && dot(o, o) < 1e-6) discard;
  return float4(o, a);
}

)" R"(
// Pollen: a layer's cells (80 game pixels times its depth), a mote in about a third of them, wandering slowly and
// catching the light now and then.
float moteShare(int layer, float2 p, float t, out float3 colour) {
  colour = float3(1.0, 0.95, 0.75);
  float depth = 0.6 + 0.5 * float(layer);
  float cell = 80.0 * depth;
  float2 fall = float2(5.0, -3.0);
  float2 q = p + Motes.xy * depth - fall * depth * t - float2(Motes.z * 0.4, 0.0) * depth;
  float2 id = floor(q / cell);
  float2 f = frac(q / cell);
  if (hash12(id + float2(91.0, 17.0) * float(layer + 1)) > 0.3 * Look.y) return 0.0;
  float2 h = float2(hash12(id + float(layer) * 17.0), hash12(id * 1.7 + float(layer) * 3.1));
  float2 d = (f - (0.2 + 0.6 * h)) * cell;  // from the mote, game pixels
  float reach = 3.0 * (0.8 + 0.6 * depth) + 8.49 * depth;
  if (dot(d, d) > reach * reach) return 0.0;
  d += float2(sin(t * 0.37 + h.x * 6.28), cos(t * 0.29 + h.y * 6.28)) * 6.0 * depth;
  float r = 0.8 + 0.6 * depth;
  float shape = exp(-dot(d, d) / (r * r)) * (0.55 + 0.45 * sin(t * (0.8 + h.y) + h.x * 20.0));
  return saturate(shape) * 0.55;
}

#if RENDERLAYER_INSTANCING
// Each instance covers one candidate cell per layer. Its three quads cover only
// the visible Gaussian support. Keep the original summed alpha at intersections.
struct MoteOut { float4 position : SV_Position; float layer : TEXCOORD0; };
MoteOut VSMote(float2 grid : TEXCOORD0, uint vertex : SV_VertexID) {
  MoteOut o;
  int layer = int(vertex) / 6;
  o.layer = float(layer);
  float depth = 0.6 + 0.5 * o.layer;
  float cell = 80.0 * depth;
  float t = Decode.w;
  float2 shift = Motes.xy * depth - float2(5.0, -3.0) * depth * t - float2(Motes.z * 0.4, 0.0) * depth;
  float2 id = floor(shift / cell) + grid;
  o.position = float4(0.0, 0.0, -1.0, 1.0);
  if (hash12(id + float2(91.0, 17.0) * float(layer + 1)) > 0.3 * Look.y) return o;
  float2 h = float2(hash12(id + float(layer) * 17.0), hash12(id * 1.7 + float(layer) * 3.1));
  float2 centre = (id + (0.2 + 0.6 * h)) * cell - shift;
  centre -= float2(sin(t * 0.37 + h.x * 6.28), cos(t * 0.29 + h.y * 6.28)) * 6.0 * depth;
  int k = int(vertex) - layer * 6;
  float2 side = float2(k == 0 || k == 2 || k == 3 ? -1.0 : 1.0, k == 0 || k == 1 || k == 4 ? -1.0 : 1.0);
  o.position = Clip(centre * Decode.z + side * (4.0 * (0.8 + 0.6 * depth) * Decode.z + 1.0));
  return o;
}
float4 PSPollen(MoteOut i) : SV_Target {
#else
float4 PSPollen(CritterOut i) : SV_Target {
#endif
  float2 p = (i.position.xy + RENDERLAYER_PIXEL_OFFSET) / Decode.z;  // game pixels
  float t = Decode.w;
  float strongest = 0.0, owner = 0.0;
  float a = 0.0;
  [unroll] for (int layer = 0; layer < 3; ++layer) {
    float3 colour;
    float s = moteShare(layer, p, t, colour);
    if (s > strongest) { strongest = s; owner = float(layer); }
    a += s;
  }
  if (a < 0.003) discard;
#if RENDERLAYER_INSTANCING
  if (abs(owner - i.layer) > 0.5) discard;
#endif
  return float4(1.0, 0.95, 0.75, saturate(a));
}

technique Critters {
  pass { VertexShader = VSCritter; PixelShader = PSCritter; BlendEnable = true; SrcBlend = ONE; DestBlend = INVSRCALPHA; RenderTargetWriteMask = 7; }
#if !RENDERLAYER_INSTANCING
  pass { VertexShader = VSCritter; PixelShader = PSPollen; BlendEnable = true; SrcBlend = SRCALPHA; DestBlend = INVSRCALPHA; RenderTargetWriteMask = 7; }
#endif
}
#if RENDERLAYER_INSTANCING
technique Pollen {
  pass { VertexShader = VSMote; PixelShader = PSPollen; BlendEnable = true; SrcBlend = SRCALPHA; DestBlend = INVSRCALPHA; RenderTargetWriteMask = 7; }
}
#endif
)";

    struct Vertex {
      float x, y;
      float d[2];
      float s[4], q[4], r[4], u[4], f[4], g[4], h[4];
    };
    const input_element kInputs[] = {
      {0, "TEXCOORD", 0, format::r32g32_float, 0, offsetof(Vertex, x)},
      {1, "TEXCOORD", 1, format::r32g32_float, 0, offsetof(Vertex, d)},
      {2, "TEXCOORD", 2, format::r32g32b32a32_float, 0, offsetof(Vertex, s)},
      {3, "TEXCOORD", 3, format::r32g32b32a32_float, 0, offsetof(Vertex, q)},
      {4, "TEXCOORD", 4, format::r32g32b32a32_float, 0, offsetof(Vertex, r)},
      {5, "TEXCOORD", 5, format::r32g32b32a32_float, 0, offsetof(Vertex, u)},
      {6, "TEXCOORD", 6, format::r32g32b32a32_float, 0, offsetof(Vertex, f)},
      {7, "TEXCOORD", 7, format::r32g32b32a32_float, 0, offsetof(Vertex, g)},
      {8, "TEXCOORD", 8, format::r32g32b32a32_float, 0, offsetof(Vertex, h)},
    };
    enum Pass : unsigned { kPassCritters, kPassPollen };

    struct State {
      device* owner = nullptr;
      bool failed = false, logged = false, pollenLogged = false;
      RenderLayerProgram* program = nullptr;
      int screen = -1, decode = -1, look = -1, motes = -1, sun = -1, depth = -1;
      std::vector<unsigned char> uniforms;
      std::vector<Vertex> vertices;
      RenderLayerProgram* pollen = nullptr;
      RenderLayerBuffer* grid = nullptr;
      unsigned columns = 0, rows = 0;
    } g_state;

    void Set(int at, float x, float y, float z, float w) {
      if (at < 0) return;
      const float values[4] = {x, y, z, w};
      std::memcpy(g_state.uniforms.data() + at, values, sizeof(values));
    }

    bool Prepare(const RenderLayerFrame& frame) {
      State& s = g_state;
      if (s.owner != frame.device) {
        ReleaseCrittersEffect(s.owner);
        s.owner = frame.device;
      }
      if (s.failed) return false;
      if (s.program) return true;
      std::string errors;
      s.program = RenderLayer_CreateProgram(frame.device, frame.format, kSource, kInputs, 9, errors, "Critters");
      if (frame.device->get_api() != device_api::d3d9) {
        const input_element grid = {0, "TEXCOORD", 0, format::r32g32_float, 0, 0, 2 * sizeof(float), 1};
        s.pollen = RenderLayer_CreateProgram(frame.device, frame.format, kSource, &grid, 1, errors, "Pollen");
        if (!s.pollen) {
          g_host->Log("%s: pollen shader: %s", kName, errors.c_str());
          s.failed = true;
          return false;
        }
        s.grid = RenderLayer_CreateBuffer(frame.device);
      }
      if (!s.program) {
        g_host->Log("%s: shader: %s", kName, errors.c_str());
        g_host->Log("%s: unavailable on this device (its shader could not be built)", kName);
        s.failed = true;
        return false;
      }
      s.screen = RenderLayer_Uniform(s.program, "Screen");
      s.decode = RenderLayer_Uniform(s.program, "Decode");
      s.look = RenderLayer_Uniform(s.program, "Look");
      s.motes = RenderLayer_Uniform(s.program, "Motes");
      s.sun = RenderLayer_Uniform(s.program, "Sun");
      s.depth = RenderLayer_Texture(s.program, "DepthTexture");
      s.uniforms.assign(RenderLayer_UniformSize(s.program), 0);
      return true;
    }

    // Six vertices of a quad over [x0, x1] x [y0, y1] carrying `v`'s sprite; d the corner from the middle in sizes.
    void Quad(std::vector<Vertex>& out, Vertex v, float x0, float y0, float x1, float y1) {
      const float corners[6][2] = {{x0, y0}, {x1, y0}, {x0, y1}, {x0, y1}, {x1, y0}, {x1, y1}};
      const float size = std::max(v.s[2], 1.0f);
      for (const auto& c : corners) {
        v.x = c[0];
        v.y = c[1];
        v.d[0] = (c[0] - v.s[0]) / size;
        v.d[1] = (c[1] - v.s[1]) / size;
        out.push_back(v);
      }
    }
  }

  void DrawCritters(const RenderLayerFrame& frame, const CrittersFrame& in) {
    const bool pollen = in.pollen.amount > 0.0f;
    if ((in.sprites.empty() && !in.seaLight && !pollen) || in.gameWidth <= 0 || !Prepare(frame)) return;
    State& s = g_state;
    const float w = float(frame.width), h = float(frame.height);
    const float k = w / float(in.gameWidth);  // target pixels per game pixel
    const bool needsDepth = !in.sprites.empty() || in.seaLight;
    const resource_view depth = needsDepth ? RenderLayer_ReadDepth(frame) : resource_view{};
    if (needsDepth && depth == 0) return;
    Set(s.screen, w, h, 1.0f / w, 1.0f / h);
    Set(s.decode, in.nearZ, in.farScale, k, in.time);
    Set(s.look, in.light, in.pollen.amount, 0.0f, 0.0f);
    Set(s.motes, in.pollen.shift[0], in.pollen.shift[1], in.pollen.drift, in.pollen.blow);
    Set(s.sun, in.sun[0], in.sun[1], in.sun[2], in.night);
    resource_view textures[1] = {};
    if (s.depth >= 0) textures[s.depth] = depth;

    s.vertices.clear();
    for (const Drawn& d : in.sprites) {
      Vertex v{};
      v.s[0] = d.x * k;
      v.s[1] = d.y * k;
      v.s[2] = std::max(d.size * k, 1.0f);
      v.s[3] = d.depth;
      v.q[0] = d.kind, v.q[1] = d.p1, v.q[2] = d.p2, v.q[3] = d.alpha;
      v.r[0] = d.angle, v.r[1] = d.squash;
      v.u[0] = d.waterX * k, v.u[1] = d.waterY * k, v.u[2] = d.waterDepth, v.u[3] = d.water;
      for (int c = 0; c < 3; ++c) v.f[c] = d.forward[c], v.g[c] = d.right[c], v.h[c] = d.up[c];
      v.f[3] = d.lag;
      const float reach = v.s[2] * (d.kind == float(Butterfly) ? 1.3f : 3.5f);
      const float x0 = std::max(0.0f, v.s[0] - reach), y0 = std::max(0.0f, v.s[1] - reach);
      const float x1 = std::min(w, v.s[0] + reach), y1 = std::min(h, v.s[1] + reach);
      if (x1 > x0 && y1 > y0) Quad(s.vertices, v, x0, y0, x1, y1);
    }
    if (in.seaLight) {
      Vertex v{};
      v.s[2] = 1.0f;
      v.q[0] = float(SeaLight);
      v.q[3] = 1.0f;
      Quad(s.vertices, v, 0.0f, 0.0f, w, h);
    }
    if (!s.vertices.empty()) {
      RenderLayer_BindPass(s.program, frame, kPassCritters, s.uniforms.data(), textures);
      RenderLayer_Draw(frame, s.vertices.data(), static_cast<unsigned>(s.vertices.size()), sizeof(Vertex));
      RenderLayer_MarkGpu(frame, "critters");
      if (!s.logged) g_host->Log("%s: drawing the living creatures", kName);
      s.logged = true;
    }
    if (pollen) {
      if (s.pollen) {
        const unsigned columns = static_cast<unsigned>(std::ceil(w / (48 * k))) + 1;
        const unsigned rows = static_cast<unsigned>(std::ceil(h / (48 * k))) + 1;
        if (s.columns != columns || s.rows != rows) {
          struct Cell { float x, y; };
          std::vector<Cell> grid;
          grid.reserve(columns * rows);
          for (unsigned y = 0; y < rows; ++y)
            for (unsigned x = 0; x < columns; ++x) grid.push_back({float(x), float(y)});
          if (!RenderLayer_UploadBuffer(frame, s.grid, grid.data(), grid.size() * sizeof(Cell))) return;
          s.columns = columns;
          s.rows = rows;
        }
        RenderLayer_BindPass(s.pollen, frame, 0, s.uniforms.data(), textures);
        RenderLayer_DrawInstances(frame, s.grid, 2 * sizeof(float), 18, columns * rows);
      } else {
        s.vertices.clear();
        Quad(s.vertices, Vertex{}, 0.0f, 0.0f, w, h);
        RenderLayer_BindPass(s.program, frame, kPassPollen, s.uniforms.data(), textures);
        RenderLayer_Draw(frame, s.vertices.data(), 6, sizeof(Vertex));
      }
      RenderLayer_MarkGpu(frame, "pollen");
      if (!s.pollenLogged) g_host->Log("%s: drawing pollen in the air", kName);
      s.pollenLogged = true;
    }
  }

  void PrepareCrittersEffect() { RenderLayer_PrepareProgram(kSource, "Critters"); }

  void ReleaseCrittersEffect(device* device) {
    if (!device || device != g_state.owner) return;
    if (g_state.grid) RenderLayer_DestroyBuffer(device, g_state.grid);
    if (g_state.pollen) RenderLayer_DestroyProgram(g_state.pollen);
    RenderLayer_DestroyProgram(g_state.program);
    const bool logged = g_state.logged, pollenLogged = g_state.pollenLogged;
    g_state = {};
    g_state.logged = logged;
    g_state.pollenLogged = pollenLogged;
  }
}
