#include "WaterEffect.h"

#include "Water.h"

#include "RoPlugin.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>
#include <windows.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace enhanced {
  namespace {
    using namespace reshade::api;

    // Vertices arrive in the game's screen pixels (Direct3D 9 pixel centres); RenderLayer's convention puts them on
    // the same pixels on every device (RenderLayerApi.h).
    // MSVC caps a string literal at 16 KB even after concatenation (C2026): the source is two literals joined once.
    const char kSourceHead[] = R"(
uniform float4 Target;    // 2 / width, 2 / height, the projection's depth numerator, screen centre x
uniform float4 Screen;    // 1 / width, 1 / height, 1 / tile, seconds
uniform float4 Eye;       // eye, strength
uniform float4 Light;     // towards light, highlight multiplier (negative encodes fog as -1-scale)
uniform float4 Decode;    // depth decode offset, scale; the game's alpha test: lowest and highest alpha passing (0..255)
uniform float4 Sky;       // reflected sky, screen centre y
uniform float4 Sun;       // reflected light, direct illumination on the bed
uniform float4 Shallow;   // scattered light, palette weight
uniform float4 Offshore;  // deep water, glint strength
uniform float4 Wake;      // wake grid origin x, z (world), 1 / its size, 1 while anything moves in it (Wake.h)
uniform float4 FogColor;  // fog, pixels per unit of RayX.xyz at unit rhw
uniform float4 RayX;      // world ray change across screen, light travel x per depth
uniform float4 RayY;      // world ray change down screen, light travel z per depth
// CRenderer::Project of a world point p, from the eye: view z = dot(ViewZ.xyz, p - Eye), and the pixel is
// centre + dot(RayX.xyz, p - Eye) * rhw * FogColor.w (RayX is the projection's x row over its scale; y likewise).
uniform float4 ViewZ;     // view z row, pixels per unit of RayY.xyz at unit rhw
uniform float4 Preview;   // foam, ripple slope, refraction, sky reflection

texture WaterTexture { Format = RGBA8; };
texture PictureTexture { Format = RGBA8; };
texture DepthTexture { Format = R32F; };
texture3D CausticTexture { Width = 256; Height = 256; Depth = 64; Format = RG8; };
texture FoamTexture { Format = RGBA8; };
texture3D RippleTexture { Width = 128; Height = 128; Depth = 64; Format = RG8; };
texture WakeTexture { Width = 128; Height = 128; Format = RGBA8; };
// The texture repeats: the game maps one repeat onto 4 cells and clamps.
sampler Water { Texture = WaterTexture; AddressU = WRAP; AddressV = WRAP; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };
sampler Picture { Texture = PictureTexture; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };
sampler Depth { Texture = DepthTexture; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };
sampler3D Caustic { Texture = CausticTexture; AddressU = WRAP; AddressV = WRAP; AddressW = WRAP; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };
sampler Foam { Texture = FoamTexture; AddressU = WRAP; AddressV = WRAP; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };
sampler3D Ripple { Texture = RippleTexture; AddressU = WRAP; AddressV = WRAP; AddressW = WRAP; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };
sampler WakeMap { Texture = WakeTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };

struct WaterOut {
  float4 position : SV_Position;
  float4 diffuse : TEXCOORD0;
  float4 specular : TEXCOORD1;
  float2 uv : TEXCOORD2;
  float4 world : TEXCOORD3;   // map water plane, view depth
  float4 rest : TEXCOORD4;    // the surface at rest (xz), distance to the beach in ground cells (w)
};

float3 Surface(float2 uv) { return tex2Dlod(Water, float4(uv, 0.0, 0.0)).rgb; }
float SceneDepth(float2 uv) { return Decode.x / max(1.0 - tex2Dlod(Depth, float4(uv, 0.0, 0.0)).r / Decode.y, 0.000001); }
float Hash(float n) { return frac(sin(n * 12.9898) * 43758.5453); }
// World scale: a walk cell is 5 world units, about a metre, so gravity is 9.81 m/s^2 = 49 units/s^2. Every wave speed
// follows from it (Airy: w^2 = g k tanh(k h)); with a smaller g the whole sea moves in slow motion, like jelly.
static const float Gravity = 49.0;
// Long swells affect lighting, not mesh height or refraction. Drag bunches the shorter waves near the crests.
static const float SeaAmplitude = 5.0;
static const float SeaDrag = 0.16;
float3 WindSea(float2 xz, int count, float deep, float pixelSize) {
  float k = 6.2831853 / 46.0;
  const float k0 = k;
  float weight = 0.2 * SeaAmplitude;
  float3 sea = 0.0;
  float2 p = xz;
  [unroll] for (int i = 0; i < count; ++i) {
    float angle = 0.64 + 1.3 * sin(i * 1232.3999);
    float2 direction = float2(cos(angle), sin(angle));
    float s, c;
    sincos(k * dot(direction, p) - sqrt(Gravity * k) * Screen.w + i * 2.39996, s, c);
    float wave = exp(s - 1.0);
    float keep = saturate(6.2831853 / k / (4.0 * pixelSize) - 1.0) * saturate(k * deep * 2.0 - 1.0);
    sea += float3(wave - 0.47, direction * (wave * c * k)) * (weight * keep);
    p -= direction * (wave * c * weight * SeaDrag / (0.2 * SeaAmplitude * k0));
    weight *= 0.8;
    k *= 1.18;
  }
  return sea;
}
// The waves lose height over the beach, where the breakers take over (Crest: waves feel the bottom); none at the
// waterline, so the surface meets the sand where the game put it.
float OpenSea(float coast) { return saturate(coast * 0.3 - 0.15) * Eye.w; }
// Smooth both ends of the steep face. A discontinuous derivative draws a sharp cut in reflected light.
float2 Breaker(float age, float rise) {
  float span = age < rise ? rise : rise - 1.0;
  float x = age < rise ? age / span : (age - 1.0) / span;
  return float2(x * x * (3.0 - 2.0 * x), 6.0 * x * (1.0 - x) / span);
}
// Shore breakers: two sets of swell come in along lines of equal distance to the beach, their fronts bent and their
// heights varied by slow interfering sines and from one wave to the next. Over the beach they are waves longer than
// the water is deep, so they travel at sqrt(g h) (Jeschke & Wojtan 2023, Eq. 3) and slow down as the bed rises; they
// grow by Green's law (H ~ h^-1/4) until H reaches 0.78 h (McCowan) and break, and the broken bore keeps that ratio
// up to the waterline, where it falls to nothing. The bed deepens BedSlope world units per ground cell from the
// waterline (the vertices cannot read the depth). phase: in periods, a set's crest where it is whole; steep: d phase
// / d coast; broken: 1 once the wave there has broken. early: how much sooner it breaks here than its mean, so a crest
// breaks in sections, from its peaks along its length, rather than all at once in a straight line.
static const float BedSlope = 2.0;
static const float2 SetPeriod = float2(4.6, 6.3);
void ShoreSets(float2 p, float coast, float2 delay, float2 early, out float2 phase, out float2 height, out float2 broken, out float2 steep) {
  // Interfering swell groups overtake each other. Keep these bends smooth across adjacent water quads.
  float2 bends = 0.5 + 0.32 * sin(float2(dot(p, float2(1.7, 2.3)), dot(p, float2(-2.1, 1.3))) + Screen.w * float2(0.22, -0.17))
                      + 0.18 * sin(float2(dot(p, float2(-4.3, 1.2)), dot(p, float2(2.5, 3.8))) - Screen.w * float2(0.37, 0.29));
  float c = max(coast, 0.0);
  float h = c * BedSlope;
  float cell = 0.25 / Screen.z;
  float speed = sqrt(Gravity * BedSlope);
  // Travel time from the waterline out to here: the time t(c) = integral of cell / sqrt(g h) over the distance.
  float travel = 2.0 * cell * sqrt(c) / speed;
  phase = (Screen.w + travel) / SetPeriod + float2(p.x, -p.y) * 0.37 + bends * float2(0.66, 0.38) + delay;
  steep = cell / (speed * sqrt(max(c, 0.05)) * SetPeriod);
  float2 wave = floor(phase);
  float2 offshore = float2(1.0, 0.65) * (0.55 + 0.6 * bends.y) * (0.7 + 0.6 * float2(Hash(wave.x), Hash(wave.y + 37.0))) *
                    saturate((6.5 - coast) * 0.5) * Eye.w;
  float2 shoaled = offshore * pow(10.4 / max(h, 0.4), 0.25);
  height = min(shoaled, 0.78 * h);
  broken = saturate((shoaled / max(0.78 * h, 0.001) - 0.92 + early) * 6.0);
}
// The sea's animated texture, as the game plays its own 32 water frames: the caustic bake's ripples (Ripples.rg8,
// the very surface whose light dances on the bed), 64 frames looping in 2.66 s. Hex-tiling (Mikkelsen, "Practical
// Real-Time Hex-Tiling", JCGT 2022, after Heitz and Neyret's by-example noise): the plane is split into hexagons,
// each reads the texture shifted and turned at random, and the three nearest blend with weights sharpened by a
// power of 7, so no repeat lines up. Normal maps keep their contrast this way (the paper's point), and every read is
// rotated back so the ripples still travel one way. Returns the slope at unit rms per axis.
float2 HexHash(float2 p) { return frac(sin(float2(dot(p, float2(127.1, 311.7)), dot(p, float2(269.5, 183.3)))) * 43758.5453); }
float2 HexRipples(float2 st, float slice) {
  st *= 3.4641016;  // 2 sqrt(3): one hexagon per unit
  float2 skewed = float2(st.x - 0.57735027 * st.y, 1.15470054 * st.y);
  float2 base = floor(skewed);
  float3 t = float3(frac(skewed), 0.0);
  t.z = 1.0 - t.x - t.y;
  float s = step(0.0, -t.z), s2 = 2.0 * s - 1.0;
  float3 w = float3(-t.z * s2, s - t.y * s2, s - t.x * s2);
  float2 v[3] = {base + float2(s, s), base + float2(s, 1.0 - s), base + float2(1.0 - s, s)};
  w = pow(w, 7.0);
  w /= w.x + w.y + w.z;
  float2 slope = 0.0;
  [unroll] for (int i = 0; i < 3; ++i) {
    float2 centre = float2(v[i].x + 0.5 * v[i].y, v[i].y * 0.8660254) / 3.4641016;
    float angle = (HexHash(v[i]).x - 0.5) * 1.2;
    float c = cos(angle), n = sin(angle);
    float2 local = st / 3.4641016 - centre;
    float2 uv = float2(c * local.x - n * local.y, n * local.x + c * local.y) + centre + HexHash(v[i] + 17.0);
    float2 d = tex3Dlod(Ripple, float4(uv, slice, 0.0)).rg * 8.0 - 4.0;
    slope += w[i] * float2(c * d.x + n * d.y, -n * d.x + c * d.y);
  }
  return slope;
}
// Shore foam seen from above is a sheet that the backwash tears into lace (bake_water.py, foam): holes open where
// the baked order is lowest, grow and join as the foam drains, and foam piles up brighter along each hole's edge.
// Thresholding a fixed mask by the foam's life (Yingst, Alford and Parberry 2011) makes the holes grow in place
// instead of fading. life: 1 for a whole sheet, 0 when it is gone. Returns the cover (x), brightness (y) and the
// baked order (z), which also makes the wave front's rim lumpy.
float3 Lace(float2 uv, float life) {
  float2 raft = tex2Dlod(Foam, float4(uv, 0.0, 0.0)).rg;
  float cut = 1.0 - life;
  float cover = saturate((raft.r - cut) * 40.0 + 0.5) * saturate(life * 8.0);
  float edge = 1.0 - saturate((raft.r - cut) * 14.0);
  return float3(cover, 0.8 + 0.14 * raft.g + 0.22 * edge, raft.r);
}
)";
    const char kSourceTail[] = R"(
// Project the native quad without a second height offset. Only the optical surface moves.
WaterOut VSWater(float4 rest : TEXCOORD0, float4 diffuse : TEXCOORD1, float4 specular : TEXCOORD2, float2 uv : TEXCOORD3) {
  float coast = rest.w;
  float3 world = rest.xyz;

  float3 fromEye = world - Eye.xyz;
  float viewZ = dot(ViewZ.xyz, fromEye);
  float rhw = Target.z / viewZ;
  float2 pixel = float2(dot(RayX.xyz, fromEye) * FogColor.w, dot(RayY.xyz, fromEye) * ViewZ.w) * rhw + float2(Target.w, Sky.w);
  float depth = (viewZ - Decode.x) * 1.0067114 * rhw;
  float w = viewZ / Target.z;
  float2 clipXY = float2((pixel.x + 0.5) * Target.x - 1.0, 1.0 - (pixel.y + 0.5) * Target.y);
  WaterOut o;
  o.position = float4(clipXY * w, depth * w, w);
  o.diffuse = diffuse;
  o.specular = specular;
  o.uv = uv;
  o.world = float4(world, viewZ);
  o.rest = float4(rest.xz, 0.0, coast);
  return o;
}

float4 PSWater(float4 pixel : SV_Position, float4 diffuse : TEXCOORD0, float4 specular : TEXCOORD1, float2 uv : TEXCOORD2, float4 world : TEXCOORD3, float4 rest : TEXCOORD4) : SV_Target {
  float2 screen = (pixel.xy + RENDERLAYER_PIXEL_OFFSET) * Screen.xy;
  float depth = world.w;
  float behind = SceneDepth(screen);
  // The game's depth test: the pass draws without the depth buffer, to read it.
  if (behind < depth) discard;

  float3 toEye = Eye.xyz - world.xyz;
  float3 view = normalize(toEye);
  float time = Screen.w, strength = Eye.w;
  float coast = rest.w;

  // How much water is under the pixel, straight down: the bottom lies further along the view ray.
  float deep = max((behind / depth - 1.0) * (world.y - Eye.y), 0.0);
  float2 wx = ddx(rest.xy), wy = ddy(rest.xy);
  float pixelSize = max(max(length(wx), length(wy)), 0.02);

  // The long waves, computed: only the eight longer than 6 world units, the swell the eye follows across the sea.
  float open = OpenSea(coast);
  float3 sea = WindSea(rest.xy, 8, deep, pixelSize) * open;
  // The short waves, played from the ripple texture at two scales, 16 and 6.2 world units a repeat, the finer one at
  // its own deep-water rate (sqrt(16 / 6.2) faster). Waves finer than four pixels fade instead of shimmering. Calm
  // water still ripples: a little remains on a palette's sheltered maps (open = 0 at the waterline).
  // The ripples and the bed's light are one bake: the same slice keeps them in step. The baked ripples turn
  // 1.7 sqrt(n) times per loop with n per repeat, 19 world units on the bed: at real gravity (w = sqrt(g k)) a loop
  // lasts 1.7 / sqrt(g / (2 pi 19)) = 2.66 s. Hardware filtering joins adjacent slices, the last and first too.
  float slice = frac(time * 0.376) + 0.5 / 64.0;
  // Drifting gusts leave smooth patches. A second, oblique train of short ripples crosses the first;
  // vary its phase locally so the two loops don't restart together across the whole bay.
  float2 gust = tex2Dlod(Foam, float4(rest.xy / 139.0 - time * float2(0.011, 0.006), 0.0, 0.0)).ba - 0.5;
  float2 crossSea = tex3Dlod(Ripple, float4(rest.yx / 6.2 + gust * 0.17, frac(time * 0.604 + gust.y * 0.11), 0.0)).gr * 8.0 - 4.0;
  // Half the earlier slope: at the old weight the short ripples read as a coarse texture.
  float rippleWeight = 0.0335 * strength * saturate(1.0 / pixelSize - 1.0) * (1.0 + gust.x * 1.25);
  float2 ripples = (HexRipples(rest.xy / 16.0 + gust * 0.12, slice) +
                    crossSea * (0.55 * saturate(6.2 / (16.0 * pixelSize) - 1.0))) * rippleWeight;
  ripples *= Preview.y;
  sea.yz += ripples;
  // Wakes (Wake.h): what moves in the water sends rings out across it and bends the view of the bottom like any
  // other wave. The simulated patch follows the player and fades out towards its edge.
  float2 wakeUV = (rest.xy - Wake.xy) * Wake.z;
  float4 wake = tex2Dlod(WakeMap, float4(wakeUV, 0.0, 0.0));
  float2 wakeEdge = saturate(min(wakeUV, 1.0 - wakeUV) * 12.0);
  float wakeAmount = Wake.w * wakeEdge.x * wakeEdge.y;
  sea.yz += (wake.rg - 128.0 / 255.0) * (255.0 / 508.0) * wakeAmount;
  float churned = wake.b * wakeAmount;

  // Breakers. Where a crest breaks first follows the wind sea riding on it (its peaks spill sooner) and a slow
  // noise along the shore, so a wave breaks in sections and the white water spreads sideways from them.
  float2 p = rest.xy * Screen.z;
  float2 eddy = tex2Dlod(Foam, float4(p * 0.83 + gust * 0.18 + time * float2(0.014, -0.023), 0.0, 0.0)).ba - 0.5;
  // Turbulence rides the approaching waves, not the camera. Offset travel time at three scales:
  // broad wave groups, smaller tongues and a frayed lip. The two sets sample independent channels.
  float2 tongues = tex2Dlod(Foam, float4(p.yx * 2.13 + eddy * 0.12 + time * float2(-0.057, 0.041), 0.0, 0.0)).ba - 0.5;
  float2 lip = tex2Dlod(Foam, float4(p * 4.71 + tongues * 0.08 + time * float2(0.073, 0.092), 0.0, 0.0)).ba - 0.5;
  float2 delay = 0.24 * eddy + 0.104 * tongues + 0.042 * lip;
  float2 early = sea.x * 0.05 + 0.35 * gust.yx + 0.42 * eddy.yx + 0.27 * tongues;
  float2 arrival, sets, broken, steep;
  ShoreSets(p, coast, delay, early, arrival, sets, broken, steep);
  float2 age = frac(arrival);
  float2 rise = 0.12 + 0.09 * tongues.yx;
  float2 energy = smoothstep(-0.44, 0.16, eddy.yx + 0.65 * tongues + 0.3 * lip.yx);
  sets *= 0.35 + 0.65 * energy;
  float2 fronts = saturate(min(age * float2(8.0, 6.0), 1.28 - age * float2(1.7, 1.95)));
  float surge = max(fronts.x, fronts.y * 0.76);
  float shore = saturate(1.0 - deep * 0.205) * saturate(1.35 - coast * 0.48);

  // The breakers' slope follows the distance's world gradient, recovered from its screen derivatives (Outerra).
  float area = wx.x * wy.y - wx.y * wy.x;
  float2 towardsSea = float2(ddx(coast) * wy.y - ddy(coast) * wx.y, ddy(coast) * wx.x - ddx(coast) * wy.x) /
                      (abs(area) > 0.000001 ? area : 0.000001);
  towardsSea *= min(1.0, 0.5 / max(length(towardsSea), 0.000001));
  float2 landward = -towardsSea / max(length(towardsSea), 0.000001);
  float2 first = Breaker(age.x, rise.x), second = Breaker(age.y, rise.y);
  float2 lift = sets * float2(first.x, second.x);
  float blend = smoothstep(-0.15, 0.15, lift.x - lift.y);
  float2 breakerSlope = towardsSea * lerp(sets.y * second.y * steep.y, sets.x * first.y * steep.x, blend);
  breakerSlope *= 0.2 / sqrt(0.04 + dot(breakerSlope, breakerSlope));
  // Before it breaks a wave's face is glassy and lit through; once broken, white water: foam rolls down its face and
  // is left behind it, then drains (the guide's 3.6.10: foam where the surface is torn).
  float crest = saturate(max(lift.x * (1.0 - broken.x), lift.y * (1.0 - broken.y)) * 0.6);
  float tumbling = max(broken.x * fronts.x * energy.x, broken.y * fronts.y * energy.y * 0.8);

  float3 surface = Surface(uv);
  float2 slope = sea.yz + breakerSlope;
  // World y grows downwards: up is -y.
  float3 normal = normalize(float3(-slope.x, -1.0, -slope.y));

  // The whole wind sea bends the view into the water; breakers change reflection and foam, not the bed position.
  // The ripples alone were far too faint to see through, and nothing remained with ripples at 0.
  float3 bending = normalize(float3(-sea.y, -1.0, -sea.z));
  float2 bend = float2(dot(bending, RayX.xyz), dot(bending, RayY.xyz));
  bend += float2(RayX.y, RayY.y);
  float2 bent = saturate(screen - bend * (0.06 * Preview.z * saturate(deep * 0.25)));
  float bentBehind = SceneDepth(bent);
  float3 delta = RayX.xyz * (bent.x - screen.x) + RayY.xyz * (bent.y - screen.y);
  float3 offset = delta * bentBehind - toEye * (bentBehind / depth - 1.0);
  if (bentBehind < depth || offset.y < 0.0) {
    bent = screen;
    offset = -toEye * (behind / depth - 1.0);
  }
  float bentDeep = offset.y;
  float3 bottom = tex2Dlod(Picture, float4(bent, 0.0, 0.0)).rgb;

  // Back-project the receiver towards the sun. Green stores the defocused version.
  float2 bed = (world.xz + offset.xz - bentDeep * float2(RayX.w, RayY.w)) * (1.0 / 19.0);
  float blur = saturate(abs(bentDeep - 5.5) * 0.11 - 0.18);
  float2 lightField = tex3Dlod(Caustic, float4(bed, slice, 0.0)).rg;
  float irradiance = lerp(lightField.x, lightField.y, blur);
  // Waves focus sunlight only while the surface is smooth: breaking and the bubbles a breaker leaves behind scatter
  // it (Dera and Stramski 1986). The surf zone stays dull until each set has passed and calmed.
  float surf = saturate(max(sets.x, sets.y) * 0.6);
  float churn = surf * max(fronts.x, 0.6 * fronts.y);
  float calm = saturate(1.0 - 1.4 * churn - 0.6 * surf - tumbling);
  float focus = saturate((min(deep, bentDeep) - 0.5) * 0.60) * saturate((18.0 - bentDeep) * 0.08) * calm;
  bottom *= 1.0 + (irradiance * (255.0 / 64.0) - 1.0) * focus * Sun.w;

  // Red fades first. Replace lost light with tinted scatter, then let the map's own texture
  // and offshore blue take over. Both palette weights vanish in caves and marshes.
  // Absorption by channel, and the fade to the map texture (w), from the palette weight.
  float4 extinction = float4(0.085, 0.040, 0.028, 0.13) + float4(0.075, 0.045, 0.037, -0.045) * Shallow.w;
  float4 transmission = exp(-bentDeep * extinction);
  float3 tint = lerp(Shallow.rgb, Offshore.rgb, saturate((bentDeep - 3.0) * 0.045));
  float3 through = lerp(tint * diffuse.rgb * Shallow.w, bottom, transmission.rgb);
  // Palette strength varies with daylight. Don't let nightfall expose the game's repeating bitmap.
  surface = (Shallow.w > 0.0 ? tint : surface) * diffuse.rgb;
  float3 colour = lerp(through, surface, (1.0 - transmission.w) * (0.55 + 0.45 * diffuse.a));

  // Subsurface light (Atlas, GDC 2018, via Acerola's FFTWater): light scattered back out of the water body, strongest
  // where the wave stands high and its face looks towards the sun from behind (thin water glows turquoise). It is what
  // makes a crest read as a lit volume of water rather than a painted stripe.
  float direct = saturate(Offshore.w);
  // Only water raised above the mean is thin enough to glow: flat water at rest has none, or looking towards the sun
  // would turn the whole sea a flat bright cyan.
  float height = saturate(sea.x / (0.6 * SeaAmplitude)) + crest;
  float backlit = pow(saturate(dot(Light.xyz, -view)), 4.0) * pow(0.5 - 0.5 * dot(Light.xyz, normal), 3.0);
  float facingSun = saturate(dot(normal, Light.xyz));
  float3 scatter = Shallow.rgb * diffuse.rgb * (height * 0.22 * (backlit * 2.0 + 0.5 * facingSun) + crest * 0.18);
  colour += scatter * direct;
  // The relief: slopes turned to the sun catch more of it than the flat sea, their backs less (Lambert on the wave
  // normal against the flat surface's). Seen from above this, more than the sky, is what draws each wave.
  float flatSun = max(saturate(-Light.y), 0.15);
  colour *= 1.0 + clamp(facingSun / flatSun - 1.0, -0.35, 0.45) * 0.45 * direct;

  // The sky by Fresnel (Schlick, water's 0.02 head on), brighter towards the horizon.
  float facing = saturate(dot(normal, view));
  float fresnel = 0.02 + 0.98 * pow(1.0 - facing, 5.0);
  float3 reflected = reflect(-view, normal);
  float3 sky = Sky.rgb * lerp(1.18, 0.86, saturate(-reflected.y));
  // Seen from above, Fresnel alone reflects 2 to 5 % and the sky is close to the water's own blue: add a sheen
  // the slider can actually move.
  colour = lerp(colour, sky * 1.12, saturate((fresnel * 1.6 + 0.12) * Preview.w) * strength);
  // The sun: GGX on the analytic normal (Walter et al. 2007). The waves too fine to shade still tilt the facets, so
  // their slope variance widens the lobe as the pixel grows (Toksvig): the glitter spreads into a sun path far away
  // and stays a crisp dance of sparkles up close, never a flat blotch.
  float3 halfway = normalize(Light.xyz + view);
  float nh = saturate(dot(normal, halfway));
  float roughness = sqrt(0.016 + saturate(pixelSize * 0.004) + 0.08 * crest + 0.3 * tumbling);
  float a2 = roughness * roughness * roughness * roughness;
  float lobe = nh * nh * (a2 - 1.0) + 1.0;
  float ggx = a2 / (3.14159 * lobe * lobe);
  float schlick = 0.02 + 0.98 * pow(1.0 - saturate(dot(view, halfway)), 5.0);
  float highlight = ggx * schlick * facingSun / (4.0 * max(facing, 0.2));
  float glintScale = Light.w < 0.0 ? -1.0 - Light.w : Light.w;
  colour += Sun.rgb * (highlight / (1.0 + highlight)) * Offshore.w * glintScale;
  // The mirror image of the sun usually lies off screen from the game's high camera, so the lobe above shows
  // nothing. Short ripple facets tilt far more than the mean surface: let the steepest catch the sun as sparkles.
  float3 facet = normalize(float3(-ripples.x * 9.0 - sea.y, -1.0, -ripples.y * 9.0 - sea.z));
  float sparkle = pow(saturate(dot(facet, halfway)), 96.0) * saturate(1.5 - pixelSize);
  colour += Sun.rgb * sparkle * 0.85 * Offshore.w * glintScale * strength;

  // Each breaker leaves a foam sheet: a thick, bright rim right at its leading edge, then a whole sheet behind it
  // that the backwash tears into lace, its holes opening and joining until only threads are left. The sheet rides
  // the swash up the beach and back (the bulk flow is its flow map, the guide's 9.6.7), and every wave brings a fresh
  // one. Two sets, two sheets at different sizes, so their holes never line up.
  // Model the bulk displacement separately from crest travel (guide §9.6.7). Reverse while the
  // foam is still visible; the previous half-period turnaround happened after it had drained.
  float2 runup = saturate(age * (2.1 + 0.3 * gust.x));
  float2 excursion = 4.0 * runup * (1.0 - runup) * 0.052;
  float2 wave = floor(arrival);
  float wash = shore * strength;
  float2 drift = ripples * 0.015 + eddy * 0.055;
  // Whole at the edge (life 1), torn over the next half of the period. Only broken waves carry foam.
  float2 life = saturate(1.0 - max(age - 0.04, 0.0) * float2(2.45, 2.15)) * smoothstep(0.0, 0.052, age);
  float2 active = broken * wash * saturate(0.82 + eddy.y + gust.x * 0.6);
  // Backtrace the swash: a positive displacement towards land samples from further out to sea.
  float3 sheetA = Lace((p - landward * excursion.x) * 1.67 + float2(Hash(wave.x + 3.1), Hash(wave.x + 7.7)) + drift,
                       life.x * active.x);
  float3 sheetB = Lace((p - landward * excursion.y).yx * 1.33 + float2(Hash(wave.y + 5.3), Hash(wave.y + 1.9)) + drift,
                       life.y * active.y);
  float2 front = age - 0.055 + (float2(sheetA.z, sheetB.z) - 0.5) * 0.026;
  float2 rimBand = saturate(1.0 - abs(front) * float2(27.0, 25.0)) * active;
  float rim = max(rimBand.x, rimBand.y);
  float foam = saturate(max(max(sheetA.x * sheetA.y, sheetB.x * sheetB.y) * 0.74, rim) * Preview.x);
  // Water a wading character churns: bubbles that open into lace and drain as it settles.
  float3 bubbles = Lace(rest.xy * 0.11 + drift, saturate(churned * 1.6));
  foam = max(foam, bubbles.x * bubbles.y * saturate(churned * 3.0) * 0.85);
  // In shadow the film reflects the local water and sky, not a constant white light. Keep the sand visible
  // through thin remnants. The same illumination applies to the suspended air beneath the crest.
  float3 ambient = colour * 0.58 + Sky.rgb * 0.42;
  float3 foamColour = ambient + (0.36 * Sky.rgb + 0.64 * Sun.rgb) * diffuse.rgb * (0.30 + 0.42 * direct);
  colour = lerp(colour, foamColour, saturate(foam) * (0.68 + 0.32 * direct));
  colour = lerp(colour, Shallow.rgb * diffuse.rgb, wash * surge * 0.12 * (1.0 - foam));

  if (Light.w < 0.0) colour = lerp(FogColor.rgb, colour, specular.a);
  // A soft edge where the water meets the land; the swash's thin sheet first.
  float alpha = smoothstep(0.0, 0.72, deep - (1.0 - surge) * strength * 0.14);
  // The game's alpha test, which pipelines do not have.
  float level = floor(alpha * 255.0 + 0.5);
  if (level < Decode.z || level > Decode.w) discard;
  return float4(colour, alpha);
}

technique Water {
  pass {
    VertexShader = VSWater;
    PixelShader = PSWater;
    PrimitiveTopology = TRIANGLESTRIP;
    BlendEnable = true;
    SrcBlend = SRCALPHA;
    DestBlend = INVSRCALPHA;
    SrcBlendAlpha = SRCALPHA;
    DestBlendAlpha = INVSRCALPHA;
  }
}
)";

    const std::string& Source() {
      static const std::string source = std::string(kSourceHead) + kSourceTail;
      return source;
    }

    const input_element kInputs[] = {
      {0, "TEXCOORD", 0, format::r32g32b32a32_float, 0, offsetof(WaterVertex, worldX)},
      {1, "TEXCOORD", 1, format::b8g8r8a8_unorm, 0, offsetof(WaterVertex, diffuse)},
      {2, "TEXCOORD", 2, format::b8g8r8a8_unorm, 0, offsetof(WaterVertex, specular)},
      {3, "TEXCOORD", 3, format::r32g32_float, 0, offsetof(WaterVertex, u)},
    };

    // Direct3D 12 holds the uniforms as root constants: with the two descriptor tables, at most 15 rows.
    enum Row { kTarget, kScreen, kEye, kLight, kDecode, kSky, kSun, kShallow, kOffshore, kWake, kFogColor, kRayX, kRayY,
               kViewZ, kPreview, kRows };
    static_assert(kRows * 4 + 2 <= 64, "root signature limit");
    const char* const kRowNames[kRows] = {"Target", "Screen", "Eye", "Light", "Decode", "Sky", "Sun", "Shallow", "Offshore",
                                         "Wake", "FogColor", "RayX", "RayY", "ViewZ", "Preview"};

    struct State {
      device* owner = nullptr;
      bool failed = false;
      RenderLayerProgram* program = nullptr;
      int rows[kRows] = {};
      int water = -1, picture = -1, depth = -1, caustic = -1, foam = -1, ripple = -1, wake = -1;
      resource patterns[3] = {};
      resource_view patternViews[3] = {};
      resource wakes = {};
      resource_view wakeView = {};
      unsigned wakeRevision = 0;  // the WakeImage revision last uploaded
      std::vector<unsigned char> uniforms;
      resource copy = {};
      resource_view copyView = {};
      unsigned width = 0, height = 0;
      format copyFormat = format::unknown;
      // What the last bind used: a quad that finds its pass still bound changes only what differs.
      resource_view boundTexture = {};
      float boundAlpha[2] = {};
      unsigned markedIndex = 0;  // the frame whose water start was marked
      bool marked = false;
    } g_state;

    void ReleaseCopy() {
      if (g_state.copyView != 0) g_state.owner->destroy_resource_view(g_state.copyView);
      if (g_state.copy != 0) g_state.owner->destroy_resource(g_state.copy);
      g_state.copy = {};
      g_state.copyView = {};
      g_state.width = g_state.height = 0;
    }

    bool Fail(device* device, const char* why) {
      g_host->Log("%s: water pass unavailable (%s); the game's water is kept", kName, why);
      ReleaseWaterEffect(g_state.owner);
      g_state.owner = device;
      g_state.failed = true;
      return false;
    }

    bool UploadPattern(const RenderLayerFrame& frame, int index, unsigned size, unsigned layers, format fmt, unsigned pitch) {
      const auto module = reinterpret_cast<HMODULE>(&__ImageBase);
      const auto data = FindResourceW(module, MAKEINTRESOURCEW(101 + index), MAKEINTRESOURCEW(10));
      if (!data || SizeofResource(module, data) != pitch * size * layers) return false;
      const void* pixels = LockResource(LoadResource(module, data));
      if (!pixels) return false;
      const auto type = layers > 1 ? resource_type::texture_3d : resource_type::texture_2d;
      const auto view = layers > 1 ? resource_view_type::texture_3d : resource_view_type::texture_2d;
      const resource_desc desc(type, size, size, static_cast<uint16_t>(layers), 1, fmt, 1, memory_heap::default_,
                               resource_usage::copy_dest | resource_usage::shader_resource);
      auto& image = g_state.patterns[index];
      return frame.device->create_resource(desc, nullptr, resource_usage::shader_resource, &image) &&
             frame.device->create_resource_view(image, resource_usage::shader_resource, resource_view_desc(view, fmt, 0, 1, 0, 1),
                                                &g_state.patternViews[index]) &&
             RenderLayer_UpdateTexture(frame, image, pixels, pitch, pitch * size);
    }

    // Still water until the first wakes arrive.
    bool CreateWakes(const RenderLayerFrame& frame) {
      const resource_desc desc(kWakeSize, kWakeSize, 1, 1, format::r8g8b8a8_unorm, 1, memory_heap::default_,
                               resource_usage::copy_dest | resource_usage::shader_resource);
      std::vector<unsigned> still(kWakeSize * kWakeSize, 0xFF008080u);
      return frame.device->create_resource(desc, nullptr, resource_usage::shader_resource, &g_state.wakes) &&
             frame.device->create_resource_view(g_state.wakes, resource_usage::shader_resource,
                                                resource_view_desc(format::r8g8b8a8_unorm), &g_state.wakeView) &&
             RenderLayer_UpdateTexture(frame, g_state.wakes, still.data(), kWakeSize * 4, kWakeSize * kWakeSize * 4);
    }

    void Textures(resource_view (&views)[7], resource_view water, resource_view depth) {
      views[g_state.water] = water;
      views[g_state.picture] = g_state.copyView;
      views[g_state.depth] = depth;
      views[g_state.caustic] = g_state.patternViews[0];
      views[g_state.foam] = g_state.patternViews[1];
      views[g_state.ripple] = g_state.patternViews[2];
      views[g_state.wake] = g_state.wakeView;
    }

    bool Prepare(const RenderLayerFrame& frame) {
      if (g_state.owner != frame.device) {
        ReleaseWaterEffect(g_state.owner);
        g_state.owner = frame.device;
      }
      if (g_state.failed) return false;
      if (!g_state.program) {
        std::string errors;
        g_state.program = RenderLayer_CreateProgram(frame.device, frame.format, Source().c_str(), kInputs, 4, errors);
        if (!g_state.program) {
          g_host->Log("%s: water shader: %s", kName, errors.c_str());
          return Fail(frame.device, "its shader could not be built");
        }
        for (int i = 0; i < kRows; ++i) g_state.rows[i] = RenderLayer_Uniform(g_state.program, kRowNames[i]);
        g_state.water = RenderLayer_Texture(g_state.program, "WaterTexture");
        g_state.picture = RenderLayer_Texture(g_state.program, "PictureTexture");
        g_state.depth = RenderLayer_Texture(g_state.program, "DepthTexture");
        g_state.caustic = RenderLayer_Texture(g_state.program, "CausticTexture");
        g_state.foam = RenderLayer_Texture(g_state.program, "FoamTexture");
        g_state.ripple = RenderLayer_Texture(g_state.program, "RippleTexture");
        g_state.wake = RenderLayer_Texture(g_state.program, "WakeTexture");
        if (g_state.water < 0 || g_state.picture < 0 || g_state.depth < 0 || g_state.caustic < 0 || g_state.foam < 0 ||
            g_state.ripple < 0 || g_state.wake < 0)
          return Fail(frame.device, "missing water texture binding");
        if (!UploadPattern(frame, 0, 256, 64, format::r8g8_unorm, 512) ||
            !UploadPattern(frame, 1, 512, 1, format::r8g8b8a8_unorm, 512 * 4) ||
            !UploadPattern(frame, 2, 128, 64, format::r8g8_unorm, 256))
          return Fail(frame.device, "could not upload sunlight, foam or ripples");
        if (!CreateWakes(frame)) return Fail(frame.device, "could not create the wakes");
        g_state.uniforms.assign(RenderLayer_UniformSize(g_state.program), 0);
        g_host->Log("%s: water pass ready", kName);
      }
      if (g_state.width != frame.width || g_state.height != frame.height || g_state.copyFormat != frame.format) {
        ReleaseCopy();
        const resource_desc desc(frame.width, frame.height, 1, 1, frame.format, 1, memory_heap::default_,
                                 resource_usage::copy_dest | resource_usage::shader_resource);
        if (!frame.device->create_resource(desc, nullptr, resource_usage::shader_resource, &g_state.copy) ||
            !frame.device->create_resource_view(g_state.copy, resource_usage::shader_resource, resource_view_desc(format_to_default_typed(frame.format)),
                                                &g_state.copyView))
          return Fail(frame.device, "the picture could not be copied");
        g_state.width = frame.width;
        g_state.height = frame.height;
        g_state.copyFormat = frame.format;
      }
      return true;
    }

    void Set(Row row, float x, float y, float z, float w) {
      if (g_state.rows[row] < 0) return;
      const float values[4] = {x, y, z, w};
      std::memcpy(g_state.uniforms.data() + g_state.rows[row], values, sizeof(values));
    }
  }

  bool DrawWaterQuad(const RenderLayerDraw& draw, const WaterFrame& water, const WaterVertex* quad) {
    const RenderLayerFrame& frame = *draw.frame;
    if (!Prepare(frame)) return false;
    // Before the picture is read: a renderer may need it out of the depth buffer's role.
    const resource_view depth = RenderLayer_ReadDepth(frame);
    if (depth == 0) return false;
    if (!draw.continued) {
      // The frame's first run marks where the water starts; Water.cpp marks the end of the alpha queues.
      if (!g_state.marked || g_state.markedIndex != frame.publishedIndex) {
        RenderLayer_MarkGpu(frame, "before water");
        g_state.marked = true;
        g_state.markedIndex = frame.publishedIndex;
      }
      const bool copied = water.readWhole ? RenderLayer_CopyTarget(frame, g_state.copy)
                                          : RenderLayer_CopyTargetRect(frame, g_state.copy, water.readLeft, water.readTop, water.readRight, water.readBottom);
      if (!copied) return Fail(frame.device, "the picture could not be copied");
      const WakeImage* wake = water.wake;
      if (wake && wake->active && wake->revision != g_state.wakeRevision &&
          RenderLayer_UpdateTexture(frame, g_state.wakes, wake->texels.data(), kWakeSize * 4, kWakeSize * kWakeSize * 4))
        g_state.wakeRevision = wake->revision;
    }
    // Still bound from the last quad: only what differs changes. The uniforms differ only with the alpha range (the
    // two passes of the game's alpha queue), which takes the full bind below.
    if (draw.bound && draw.alphaMin == g_state.boundAlpha[0] && draw.alphaMax == g_state.boundAlpha[1]) {
      if (draw.texture != g_state.boundTexture) {
        resource_view textures[7];
        Textures(textures, draw.texture, depth);
        RenderLayer_BindTextures(g_state.program, frame, 0, textures);
        g_state.boundTexture = draw.texture;
      }
      return RenderLayer_Draw(frame, quad, 4, sizeof(WaterVertex));
    }
    {
      Set(kTarget, 2.0f / frame.width, 2.0f / frame.height, water.numerator, water.viewport[2]);
      Set(kScreen, 1.0f / frame.width, 1.0f / frame.height, 1.0f / std::max(water.tile, 1.0f), water.seconds);
      Set(kEye, water.eye[0], water.eye[1], water.eye[2], std::clamp(water.strength, 0.0f, 1.0f));
      Set(kLight, water.towardsLight[0], water.towardsLight[1], water.towardsLight[2],
          water.fog ? -1.0f-water.highlightScale : water.highlightScale);
      Set(kDecode, water.depthDecode[0], water.depthDecode[1], draw.alphaMin, draw.alphaMax);
      Set(kSky, water.sky[0], water.sky[1], water.sky[2], water.viewport[3]);
      Set(kSun, water.sun[0], water.sun[1], water.sun[2], water.caustics);
      Set(kShallow, water.shallow[0], water.shallow[1], water.shallow[2], water.tint);
      Set(kOffshore, water.offshore[0], water.offshore[1], water.offshore[2], water.glints);
      Set(kPreview, water.foamScale, water.rippleScale, water.bendScale, water.reflectionScale);
      const bool wakes = water.wake && water.wake->active;
      Set(kWake, wakes ? water.wake->origin[0] : 0.0f, wakes ? water.wake->origin[1] : 0.0f, 1.0f / (kWakeSize * kWakeCell),
          wakes ? 1.0f : 0.0f);
      // RayX.xyz is the projection's x row * width / (scale x * numerator): this undoes it, scale included.
      Set(kFogColor, water.fogColor[0], water.fogColor[1], water.fogColor[2],
          water.viewport[0] * water.viewport[0] * water.numerator / frame.width);
      Set(kRayX, water.right[0] * frame.width, water.right[1] * frame.width, water.right[2] * frame.width, water.sunShift[0]);
      Set(kRayY, water.down[0] * frame.height, water.down[1] * frame.height, water.down[2] * frame.height, water.sunShift[1]);
      const float* m = water.view;
      Set(kViewZ, m[2], m[5], m[8], water.viewport[1] * water.viewport[1] * water.numerator / frame.height);
      resource_view textures[7];
      Textures(textures, draw.texture, depth);
      RenderLayer_BindPass(g_state.program, frame, 0, g_state.uniforms.data(), textures);
      g_state.boundTexture = draw.texture;
      g_state.boundAlpha[0] = draw.alphaMin;
      g_state.boundAlpha[1] = draw.alphaMax;
    }
    return RenderLayer_Draw(frame, quad, 4, sizeof(WaterVertex));
  }

  void PrepareWaterEffect() {
    RenderLayer_PrepareProgram(Source().c_str());
  }

  bool WaterEffectFailed() {
    return g_state.failed;
  }

  void ReleaseWaterEffect(device* device) {
    if (!device || device != g_state.owner) return;
    ReleaseCopy();
    for (auto view : g_state.patternViews) if (view != 0) device->destroy_resource_view(view);
    for (auto image : g_state.patterns) if (image != 0) device->destroy_resource(image);
    if (g_state.wakeView != 0) device->destroy_resource_view(g_state.wakeView);
    if (g_state.wakes != 0) device->destroy_resource(g_state.wakes);
    RenderLayer_DestroyProgram(g_state.program);
    g_state = {};
  }
}
