#pragma once
// The passes that enlarge a sprite page three times (Upscaling.h), for OpenGL, Vulkan and WebGL. RendererDX12 has the same
// filters in HLSL (Xbrz.h, ScaleFX.h): change both. A renderer puts its #version line and "#define PASS <name>" first.
// Vulkan: scripts/native_shaders.py compiles them into RendererVulkan/ScaleShadersSPIRV.h.

inline constexpr const char* ScalePassNames[] = {"XbrCorners", "XbrOutput", "Metric", "Strength", "Junctions", "Tags", "ScaleOutput"};

inline constexpr const char* ScaleVertexShader = R"glsl(
#ifdef RO_VULKAN
#define VERTEX gl_VertexIndex
#else
#define VERTEX gl_VertexID
#endif
void main() {
  gl_Position = vec4(VERTEX == 1 ? 3.0 : -1.0, VERTEX == 2 ? 3.0 : -1.0, 0.0, 1.0);
}
)glsl";

// Texel positions count from the first row of the texture, in the pass that writes them and the one that reads them.
inline constexpr const char* ScaleFragmentCommon = R"glsl(
#ifdef RO_VULKAN
layout(push_constant) uniform Bounds { ivec2 extent; };
#elif defined(GL_ES)
uniform ivec2 extent;
#else
layout(location = 0) uniform ivec2 extent;
#endif
#ifdef GL_ES
uniform highp sampler2D source;
uniform highp sampler2D second;
#else
layout(binding = 0) uniform sampler2D source;
layout(binding = 1) uniform sampler2D second;
#endif
layout(location = 0) out vec4 result;
vec4 Read(ivec2 p) { return texelFetch(source, clamp(p, ivec2(0), extent - 1), 0); }
vec4 Other(ivec2 p) { return texelFetch(second, clamp(p, ivec2(0), extent - 1), 0); }
)glsl";

inline constexpr const char* XbrzFragment = R"glsl(
// xBRZ 3x. Distances use straight RGB at the shared opacity; hidden
// colours cannot introduce an edge or influence its direction.
float XbrDistance(vec4 a, vec4 b) {
    vec3 d = a.rgb - b.rgb;
    float y = dot(d, vec3(0.2627, 0.6780, 0.0593));
    vec3 ycc = vec3(y, (d.b - y) / 1.8814, (d.r - y) / 1.4746);
    return abs(a.a - b.a) + min(a.a, b.a) * length(ycc);
}

bool XbrNear(vec4 a, vec4 b) {
    return XbrDistance(a, b) < 30.0 / 255.0;
}

bool XbrSame(vec4 a, vec4 b) {
    return a == b || (a.a == 0.0 && b.a == 0.0);
}

// Local axes point towards the two neighbours sharing this corner.
// Compare the cost of continuing their diagonal with the crossing one.
uint XbrStrength(ivec2 p, ivec2 u, ivec2 v, vec4 c, vec4 r, vec4 b, vec4 br) {
    if (XbrSame(c, r) || XbrSame(c, b)) return 0u;
    float across = 4.0 * XbrDistance(r, b)
                 + XbrDistance(c, Read(p + u - v)) + XbrDistance(c, Read(p + v - u))
                 + XbrDistance(br, Read(p + 2*u)) + XbrDistance(br, Read(p + 2*v));
    float along = 4.0 * XbrDistance(c, br)
                + XbrDistance(r, Read(p - v)) + XbrDistance(b, Read(p - u))
                + XbrDistance(r, Read(p + 2*u + v)) + XbrDistance(b, Read(p + u + 2*v));
    if (across >= along) return 0u;
    return 3.6 * across < along ? 2u : 1u;
}

// Each byte stores a footprint (1 round, 2 diagonal, 3 shallow,
// 4 steep, 5 both) and bit 3 selects the second neighbour.
uint XbrShape(uint strength, uint sideU, uint sideV, vec4 c,
              vec4 r, vec4 b, vec4 br, vec4 tr, vec4 bl, vec4 l, vec4 t) {
    if (strength == 0u) return 0u;
    uint pick = XbrDistance(c, r) <= XbrDistance(c, b) ? 0u : 8u;
    if (strength == 1u) {
        bool overlap = (sideU != 0u && !XbrNear(c, bl)) || (sideV != 0u && !XbrNear(c, tr));
        bool bend = !XbrNear(c, br) && XbrNear(bl, b) && XbrNear(b, br)
                 && XbrNear(br, r) && XbrNear(r, tr);
        if (overlap || bend) return pick + 1u;
    }
    float horizontal = XbrDistance(r, bl);
    float vertical = XbrDistance(b, tr);
    bool shallow = 2.2 * horizontal <= vertical && !XbrSame(c, bl) && !XbrSame(l, bl);
    bool steep = 2.2 * vertical <= horizontal && !XbrSame(c, tr) && !XbrSame(t, tr);
    return pick + 2u + (shallow ? 1u : 0u) + (steep ? 2u : 0u);
}

vec4 XbrCorners(ivec2 p) {
    ivec2 x = ivec2(1, 0), y = ivec2(0, 1);
    vec4 c = Read(p), r = Read(p+x), b = Read(p+y), l = Read(p-x), t = Read(p-y);
    vec4 br = Read(p+x+y), tr = Read(p+x-y), tl = Read(p-x-y), bl = Read(p-x+y);
    uint se = XbrStrength(p, x, y, c, r, b, br);
    uint ne = XbrStrength(p, -y, x, c, t, r, tr);
    uint nw = XbrStrength(p, -x, -y, c, l, t, tl);
    uint sw = XbrStrength(p, y, -x, c, b, l, bl);
    return vec4(XbrShape(se, ne, sw, c, r, b, br, tr, bl, l, t),
                  XbrShape(ne, nw, se, c, t, r, tr, tl, br, b, l),
                  XbrShape(nw, sw, ne, c, l, t, tl, bl, tr, r, b),
                  XbrShape(sw, se, nw, c, b, l, bl, br, tl, t, r)) / 255.0;
}

// q ranges from -1 to 1 around the centre of a rotated 3x3 block.
float XbrCoverage(uint shape, ivec2 q) {
    if (shape == 0u) return 0.0;
    if (q.x == 1 && q.y == 1)
        return shape == 1u ? 0.45 : (shape == 2u ? 0.875 : 1.0);
    if (shape == 1u) return 0.0;
    if (q.x + q.y == 1) {
        if (shape == 2u) return 0.125;
        return shape == 5u || shape == (q.y == 1 ? 3u : 4u) ? 0.75 : 0.25;
    }
    if (q.y == 1 && (shape == 3u || shape == 5u)) return 0.25;
    if (q.x == 1 && (shape == 4u || shape == 5u)) return 0.25;
    return 0.0;
}

vec4 XbrOutput(ivec2 p) {
    ivec2 origin = p / 3;
    ivec2 q = p - 3 * origin - 1;
    vec4 c = Read(origin);
    if (q == ivec2(0)) return c;
    uvec4 flags = uvec4(round(Other(origin) * 255.0));
    if (flags == uvec4(0u)) return c;
    vec4 result = vec4(c.rgb * c.a, c.a);
    ivec2 u = ivec2(1, 0), v = ivec2(0, 1);
    for (int k = 0; k < 4; ++k) {
        float weight = XbrCoverage(flags[k] & 7u, q);
        if (weight > 0.0) {
            vec4 sampleColor = Read(origin + ((flags[k] & 8u) != 0u ? v : u));
            sampleColor.rgb *= sampleColor.a;
            result = mix(result, sampleColor, weight);
        }
        q = ivec2(-q.y, q.x);
        ivec2 next = -v;
        v = u;
        u = next;
    }
    if (result.a > 0.0) result.rgb /= result.a;
    return result;
}
)glsl";

inline constexpr const char* ScaleFXFragment = R"glsl(
/*
   ScaleFX by Sp00kyFox, 2017-03-01, ported to PPSSPP
   GLSL 3x sprite adaptation (PPSSPP defaults)

   ScaleFX is an edge interpolation algorithm specialized in pixel art. It
   interpolates edges up to level 6 and makes smooth transitions between
   different slopes, using only colors present in the original.

   Copyright (c) 2016 Sp00kyFox - ScaleFX@web.de

   Permission is hereby granted, free of charge, to any person obtaining a copy
   of this software and associated documentation files (the "Software"), to deal
   in the Software without restriction, including without limitation the rights
   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
   copies of the Software, and to permit persons to whom the Software is
   furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in
   all copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
   THE SOFTWARE.
*/


// Compare visible colors, not the hidden RGB of transparent texels. Keep
// opacity edges even for black sprites; opaque colors use the original metric.
float SfxDistance(vec4 a, vec4 b) {
    float r = 0.5 * (a.r + b.r);
    vec3 d = a.rgb - b.rgb;
    vec3 c = vec3(2.0 + r, 4.0, 3.0 - r);
    return max(abs(a.a - b.a), min(a.a, b.a) * sqrt(dot(c * d, d)) / 3.0);
}

vec4 Metric(ivec2 p) {
    vec4 E = Read(p);
    return vec4(SfxDistance(E, Read(p + ivec2(-1, -1))), SfxDistance(E, Read(p + ivec2(0, -1))),
                  SfxDistance(E, Read(p + ivec2(1, -1))), SfxDistance(E, Read(p + ivec2(1, 0))));
}

// Threshold 0.5, including antialiased edges. Encode sqrt for 8-bit storage.
float SfxStrength(float d, vec2 a, vec2 b) {
    float diff = a.x - a.y;
    float wght1 = max(1.0 - 2.0 * d, 0.0);
    float wght2 = clamp((1.0 - d) + (min(a.x, b.x) + a.x > min(a.y, b.y) + a.y ? diff : -diff), 0.0, 1.0);
    return (wght1 * wght2) * (a.x * a.y);
}

vec4 Strength(ivec2 p) {
    // grid   metric  pattern
    // A B    x y z   x y
    // D E F    o w   w z
    // G H I
    vec4 A = Read(p + ivec2(-1, -1));
    vec4 B = Read(p + ivec2(0, -1));
    vec4 D = Read(p + ivec2(-1, 0));
    vec4 E = Read(p);
    vec4 F = Read(p + ivec2(1, 0));
    vec4 G = Read(p + ivec2(-1, 1));
    vec4 H = Read(p + ivec2(0, 1));
    vec4 I = Read(p + ivec2(1, 1));

    return sqrt(vec4(
        SfxStrength(D.z, vec2(D.w, E.y), vec2(A.w, D.y)),
        SfxStrength(F.x, vec2(E.w, E.y), vec2(B.w, F.y)),
        SfxStrength(H.z, vec2(E.w, H.y), vec2(H.w, I.y)),
        SfxStrength(H.x, vec2(D.w, H.y), vec2(G.w, G.y))));
}

vec4 SfxSquared(ivec2 p) {
    vec4 s = Read(p);
    return s * s;
}

// corner dominance at junctions
vec4 SfxDominance(vec3 x, vec3 y, vec3 z, vec3 w) {
    return 2.0 * vec4(x.y, y.y, z.y, w.y) - (vec4(x.x, y.x, z.x, w.x) + vec4(x.z, y.z, z.z, w.z));
}

// majority vote for ambiguous dominance junctions
vec4 SfxVote(vec4 d) {
    vec4 alone = vec4(lessThanEqual(d.yzwx, vec4(0.0))) * vec4(lessThanEqual(d.wxyz, vec4(0.0)));
    return vec4(greaterThan(d, vec4(0.0))) * max(alone, vec4(greaterThan(d + d.zwxy, d.yzwx + d.wxyz)));
}

// necessary but not sufficient junction condition for orthogonal edges
float SfxClear(vec2 crn, vec2 a, vec2 b) {
    return (crn.x >= max(min(a.x, a.y), min(b.x, b.y))) && (crn.y >= max(min(a.x, b.y), min(b.x, a.y))) ? 1.0 : 0.0;
}

// Inject strength without creating new contradictions. The corner in question is x.
float SfxInject(vec4 j, vec4 s) {
    return j.x != 0.0 || (j.y == 0.0 && j.w == 0.0 && s.x > 0.0 && (j.z != 0.0 || s.x + s.z > s.y + s.w)) ? 1.0 : 0.0;
}

vec4 Junctions(ivec2 p) {
    // grid   metric  pattern
    // A B C  x y z   x y
    // D E F    o w   w z
    // G H I

    // metric data
    vec4 A = Other(p + ivec2(-1, -1));
    vec4 B = Other(p + ivec2(0, -1));
    vec4 D = Other(p + ivec2(-1, 0));
    vec4 E = Other(p);
    vec4 F = Other(p + ivec2(1, 0));
    vec4 G = Other(p + ivec2(-1, 1));
    vec4 H = Other(p + ivec2(0, 1));
    vec4 I = Other(p + ivec2(1, 1));

    // strength data
    vec4 As = SfxSquared(p + ivec2(-1, -1));
    vec4 Bs = SfxSquared(p + ivec2(0, -1));
    vec4 Cs = SfxSquared(p + ivec2(1, -1));
    vec4 Ds = SfxSquared(p + ivec2(-1, 0));
    vec4 Es = SfxSquared(p);
    vec4 Fs = SfxSquared(p + ivec2(1, 0));
    vec4 Gs = SfxSquared(p + ivec2(-1, 1));
    vec4 Hs = SfxSquared(p + ivec2(0, 1));
    vec4 Is = SfxSquared(p + ivec2(1, 1));

    // strength and dominance at the four junctions
    vec4 jSx = vec4(As.z, Bs.w, Es.x, Ds.y);
    vec4 jSy = vec4(Bs.z, Cs.w, Fs.x, Es.y);
    vec4 jSz = vec4(Es.z, Fs.w, Is.x, Hs.y);
    vec4 jSw = vec4(Ds.z, Es.w, Hs.x, Gs.y);
    vec4 jx = SfxVote(SfxDominance(As.yzw, Bs.zwx, Es.wxy, Ds.xyz));
    vec4 jy = SfxVote(SfxDominance(Bs.yzw, Cs.zwx, Fs.wxy, Es.xyz));
    vec4 jz = SfxVote(SfxDominance(Es.yzw, Fs.zwx, Is.wxy, Hs.xyz));
    vec4 jw = SfxVote(SfxDominance(Ds.yzw, Es.zwx, Hs.wxy, Gs.xyz));

    vec4 res = vec4(
        SfxInject(jx.zwxy, jSx.zwxy),
        SfxInject(jy.wxyz, jSy.wxyz),
        SfxInject(jz, jSz),
        SfxInject(jw.yzwx, jSw.yzwx));

    // single pixel and end of line detection
    res = min(res * (vec4(jx.z, jy.w, jz.x, jw.y) + (1.0 - res.wxyz * res.yzwx)), 1.0);

    vec4 cleared = vec4(
        SfxClear(vec2(D.z, E.x), vec2(D.w, E.y), vec2(A.w, D.y)),
        SfxClear(vec2(F.x, E.z), vec2(E.w, E.y), vec2(B.w, F.y)),
        SfxClear(vec2(H.z, I.x), vec2(E.w, H.y), vec2(H.w, I.y)),
        SfxClear(vec2(H.x, G.z), vec2(D.w, H.y), vec2(G.w, G.y)));

    vec4 h = vec4(min(D.w, A.w), min(E.w, B.w), min(E.w, H.w), min(D.w, G.w));
    vec4 v = vec4(min(E.y, D.y), min(E.y, F.y), min(H.y, I.y), min(H.y, G.y));

    vec4 orien = vec4(greaterThan(h + vec4(D.w, E.w, E.w, D.w), v + vec4(E.y, E.y, H.y, H.y)));  // orientation
    vec4 hori  = vec4(lessThan(h, v)) * cleared;  // horizontal edges
    vec4 vert  = vec4(greaterThan(h, v)) * cleared;  // vertical edges

    return (res + 2.0 * hori + 4.0 * vert + 8.0 * orien) / 15.0;
}

uvec4 SfxFlags(ivec2 p) {
    return uvec4(round(Read(p) * 15.0));
}

vec4 Tags(ivec2 p) {
    // grid   corners  mids
    //   B    x   y      x
    // D E F           w   y
    //   H    w   z      z

    // read data
    uvec4 E = SfxFlags(p);
    uvec4 D = SfxFlags(p + ivec2(-1, 0)), D0 = SfxFlags(p + ivec2(-2, 0)), D1 = SfxFlags(p + ivec2(-3, 0));
    uvec4 F = SfxFlags(p + ivec2(1, 0)), F0 = SfxFlags(p + ivec2(2, 0)), F1 = SfxFlags(p + ivec2(3, 0));
    uvec4 B = SfxFlags(p + ivec2(0, -1)), B0 = SfxFlags(p + ivec2(0, -2)), B1 = SfxFlags(p + ivec2(0, -3));
    uvec4 H = SfxFlags(p + ivec2(0, 1)), H0 = SfxFlags(p + ivec2(0, 2)), H1 = SfxFlags(p + ivec2(0, 3));

    // extract data
    bvec4 Ec = notEqual(E & 1u, uvec4(0u)), Eh = notEqual(E & 2u, uvec4(0u)), Ev = notEqual(E & 4u, uvec4(0u)), Eo = notEqual(E & 8u, uvec4(0u));
    bvec4 Dc = notEqual(D & 1u, uvec4(0u)), Dh = notEqual(D & 2u, uvec4(0u)), Do = notEqual(D & 8u, uvec4(0u)), D0c = notEqual(D0 & 1u, uvec4(0u)), D0h = notEqual(D0 & 2u, uvec4(0u)), D1h = notEqual(D1 & 2u, uvec4(0u));
    bvec4 Fc = notEqual(F & 1u, uvec4(0u)), Fh = notEqual(F & 2u, uvec4(0u)), Fo = notEqual(F & 8u, uvec4(0u)), F0c = notEqual(F0 & 1u, uvec4(0u)), F0h = notEqual(F0 & 2u, uvec4(0u)), F1h = notEqual(F1 & 2u, uvec4(0u));
    bvec4 Bc = notEqual(B & 1u, uvec4(0u)), Bv = notEqual(B & 4u, uvec4(0u)), Bo = notEqual(B & 8u, uvec4(0u)), B0c = notEqual(B0 & 1u, uvec4(0u)), B0v = notEqual(B0 & 4u, uvec4(0u)), B1v = notEqual(B1 & 4u, uvec4(0u));
    bvec4 Hc = notEqual(H & 1u, uvec4(0u)), Hv = notEqual(H & 4u, uvec4(0u)), Ho = notEqual(H & 8u, uvec4(0u)), H0c = notEqual(H0 & 1u, uvec4(0u)), H0v = notEqual(H0 & 4u, uvec4(0u)), H1v = notEqual(H1 & 4u, uvec4(0u));

    // Filter all corners.
    bool lvl1x = Ec.x, lvl1y = Ec.y, lvl1z = Ec.z, lvl1w = Ec.w;

    // lvl2 mid (left, right / up, down)
    bvec2 lvl2x = bvec2((Ec.x && Eh.y) && Dc.z, (Ec.y && Eh.x) && Fc.w);
    bvec2 lvl2y = bvec2((Ec.y && Ev.z) && Bc.w, (Ec.z && Ev.y) && Hc.x);
    bvec2 lvl2z = bvec2((Ec.w && Eh.z) && Dc.y, (Ec.z && Eh.w) && Fc.x);
    bvec2 lvl2w = bvec2((Ec.x && Ev.w) && Bc.z, (Ec.w && Ev.x) && Hc.y);

    // lvl3 corners (hori, vert)
    bvec2 lvl3x = bvec2(lvl2x.y && (Dh.y && Dh.x) && Fh.z, lvl2w.y && (Bv.w && Bv.x) && Hv.z);
    bvec2 lvl3y = bvec2(lvl2x.x && (Fh.x && Fh.y) && Dh.w, lvl2y.y && (Bv.z && Bv.y) && Hv.w);
    bvec2 lvl3z = bvec2(lvl2z.x && (Fh.w && Fh.z) && Dh.x, lvl2y.x && (Hv.y && Hv.z) && Bv.x);
    bvec2 lvl3w = bvec2(lvl2z.y && (Dh.z && Dh.w) && Fh.y, lvl2w.x && (Hv.x && Hv.w) && Bv.y);

    // lvl4 corners (hori, vert)
    bvec2 lvl4x = bvec2((Dc.x && Dh.y && Eh.x && Eh.y && Fh.x && Fh.y) && (D0c.z && D0h.w), (Bc.x && Bv.w && Ev.x && Ev.w && Hv.x && Hv.w) && (B0c.z && B0v.y));
    bvec2 lvl4y = bvec2((Fc.y && Fh.x && Eh.y && Eh.x && Dh.y && Dh.x) && (F0c.w && F0h.z), (Bc.y && Bv.z && Ev.y && Ev.z && Hv.y && Hv.z) && (B0c.w && B0v.x));
    bvec2 lvl4z = bvec2((Fc.z && Fh.w && Eh.z && Eh.w && Dh.z && Dh.w) && (F0c.x && F0h.y), (Hc.z && Hv.y && Ev.z && Ev.y && Bv.z && Bv.y) && (H0c.x && H0v.w));
    bvec2 lvl4w = bvec2((Dc.w && Dh.z && Eh.w && Eh.z && Fh.w && Fh.z) && (D0c.y && D0h.x), (Hc.w && Hv.x && Ev.w && Ev.x && Bv.w && Bv.x) && (H0c.y && H0v.z));

    // lvl5 mid (left, right / up, down)
    bvec2 lvl5x = bvec2(lvl4x.x && (F0h.x && F0h.y) && (D1h.z && D1h.w), lvl4y.x && (D0h.y && D0h.x) && (F1h.w && F1h.z));
    bvec2 lvl5y = bvec2(lvl4y.y && (H0v.y && H0v.z) && (B1v.w && B1v.x), lvl4z.y && (B0v.z && B0v.y) && (H1v.x && H1v.w));
    bvec2 lvl5z = bvec2(lvl4w.x && (F0h.w && F0h.z) && (D1h.y && D1h.x), lvl4z.x && (D0h.z && D0h.w) && (F1h.x && F1h.y));
    bvec2 lvl5w = bvec2(lvl4x.y && (H0v.x && H0v.w) && (B1v.z && B1v.y), lvl4w.y && (B0v.w && B0v.x) && (H1v.y && H1v.z));

    // lvl6 corners (hori, vert)
    bvec2 lvl6x = bvec2(lvl5x.y && (D1h.y && D1h.x), lvl5w.y && (B1v.w && B1v.x));
    bvec2 lvl6y = bvec2(lvl5x.x && (F1h.x && F1h.y), lvl5y.y && (B1v.z && B1v.y));
    bvec2 lvl6z = bvec2(lvl5z.x && (F1h.w && F1h.z), lvl5y.x && (H1v.y && H1v.z));
    bvec2 lvl6w = bvec2(lvl5z.y && (D1h.z && D1h.w), lvl5w.x && (H1v.x && H1v.w));

    // subpixels - 0 = E, 1 = D, 2 = D0, 3 = F, 4 = F0, 5 = B, 6 = B0, 7 = H, 8 = H0
    vec4 crn;
    crn.x = (lvl1x && Eo.x || lvl3x.x && Eo.y || lvl4x.x && Do.x || lvl6x.x && Fo.y) ? 5.0 :
        (lvl1x || lvl3x.y && !Eo.w || lvl4x.y && !Bo.x || lvl6x.y && !Ho.w) ? 1.0 : lvl3x.x ? 3.0 : lvl3x.y ? 7.0 : lvl4x.x ? 2.0 : lvl4x.y ? 6.0 : lvl6x.x ? 4.0 : lvl6x.y ? 8.0 : 0.0;
    crn.y = (lvl1y && Eo.y || lvl3y.x && Eo.x || lvl4y.x && Fo.y || lvl6y.x && Do.x) ? 5.0 :
        (lvl1y || lvl3y.y && !Eo.z || lvl4y.y && !Bo.y || lvl6y.y && !Ho.z) ? 3.0 : lvl3y.x ? 1.0 : lvl3y.y ? 7.0 : lvl4y.x ? 4.0 : lvl4y.y ? 6.0 : lvl6y.x ? 2.0 : lvl6y.y ? 8.0 : 0.0;
    crn.z = (lvl1z && Eo.z || lvl3z.x && Eo.w || lvl4z.x && Fo.z || lvl6z.x && Do.w) ? 7.0 :
        (lvl1z || lvl3z.y && !Eo.y || lvl4z.y && !Ho.z || lvl6z.y && !Bo.y) ? 3.0 : lvl3z.x ? 1.0 : lvl3z.y ? 5.0 : lvl4z.x ? 4.0 : lvl4z.y ? 8.0 : lvl6z.x ? 2.0 : lvl6z.y ? 6.0 : 0.0;
    crn.w = (lvl1w && Eo.w || lvl3w.x && Eo.z || lvl4w.x && Do.w || lvl6w.x && Fo.z) ? 7.0 :
        (lvl1w || lvl3w.y && !Eo.x || lvl4w.y && !Ho.w || lvl6w.y && !Bo.x) ? 1.0 : lvl3w.x ? 3.0 : lvl3w.y ? 5.0 : lvl4w.x ? 2.0 : lvl4w.y ? 8.0 : lvl6w.x ? 4.0 : lvl6w.y ? 6.0 : 0.0;

    vec4 mid;
    mid.x = (lvl2x.x &&  Eo.x || lvl2x.y &&  Eo.y || lvl5x.x &&  Do.x || lvl5x.y &&  Fo.y) ? 5.0 :
        lvl2x.x ? 1.0 : lvl2x.y ? 3.0 : lvl5x.x ? 2.0 : lvl5x.y ? 4.0 : (Ec.x && Dc.z && Ec.y && Fc.w) ? (Eo.x ? (Eo.y ? 5.0 : 3.0) : 1.0) : 0.0;
    mid.y = (lvl2y.x && !Eo.y || lvl2y.y && !Eo.z || lvl5y.x && !Bo.y || lvl5y.y && !Ho.z) ? 3.0 :
        lvl2y.x ? 5.0 : lvl2y.y ? 7.0 : lvl5y.x ? 6.0 : lvl5y.y ? 8.0 : (Ec.y && Bc.w && Ec.z && Hc.x) ? (!Eo.y ? (!Eo.z ? 3.0 : 7.0) : 5.0) : 0.0;
    mid.z = (lvl2z.x &&  Eo.w || lvl2z.y &&  Eo.z || lvl5z.x &&  Do.w || lvl5z.y &&  Fo.z) ? 7.0 :
        lvl2z.x ? 1.0 : lvl2z.y ? 3.0 : lvl5z.x ? 2.0 : lvl5z.y ? 4.0 : (Ec.z && Fc.x && Ec.w && Dc.y) ? (Eo.z ? (Eo.w ? 7.0 : 1.0) : 3.0) : 0.0;
    mid.w = (lvl2w.x && !Eo.x || lvl2w.y && !Eo.w || lvl5w.x && !Bo.x || lvl5w.y && !Ho.w) ? 1.0 :
        lvl2w.x ? 5.0 : lvl2w.y ? 7.0 : lvl5w.x ? 6.0 : lvl5w.y ? 8.0 : (Ec.w && Hc.y && Ec.x && Bc.z) ? (!Eo.w ? (!Eo.x ? 1.0 : 5.0) : 7.0) : 0.0;

    return (crn + 9.0 * mid) / 80.0;
}

vec4 ScaleOutput(ivec2 p) {
    uvec2 cell = uvec2(p) / 3u;
    uvec2 fp = uvec2(p) - cell * 3u;
    uvec4 tags = uvec4(round(Read(ivec2(cell)) * 80.0));
    uvec4 mid = tags / 9u;
    uvec4 crn = tags - 9u * mid;
    int sp;
    if (fp.y == 0u) {
        sp = int(fp.x == 0u ? crn.x : (fp.x == 1u ? mid.x : crn.y));
    } else if (fp.y == 1u) {
        sp = int(fp.x == 0u ? mid.w : (fp.x == 1u ? 0u : mid.y));
    } else {
        sp = int(fp.x == 0u ? crn.w : (fp.x == 1u ? mid.z : crn.z));
    }

    ivec2 offset = ivec2(0, 0);
    if (sp > 4)
        offset.y = sp > 6 ? sp - 6 : 4 - sp;
    else
        offset.x = sp > 2 ? sp - 2 : -sp;
    return Other(ivec2(cell) + offset);
}
)glsl";

inline constexpr const char* ScaleFragmentMain = R"glsl(
void main() { result = PASS(ivec2(gl_FragCoord.xy)); }
)glsl";
