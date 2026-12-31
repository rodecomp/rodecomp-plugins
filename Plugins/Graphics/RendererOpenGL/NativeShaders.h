#pragma once

// Shared two-stage shader. OpenGL prepends #version 450 core; scripts/native_shaders.py
// compiles the same sources with RO_VULKAN for NativeShadersSPIRV.h. Both blocks match DrawConstants.
inline constexpr const char* NativeVertexShader = R"glsl(
#ifdef RO_VULKAN
layout(push_constant, std140)
#else
layout(std140, binding = 0)
#endif
uniform DrawConstants {
  vec2 targetSize;
  uint color0Op, color0Arg1, color0Arg2;
  uint alpha0Op, alpha0Arg1, alpha0Arg2;
  uint color1Op, color1Arg1, color1Arg2;
  uint alpha1Op, alpha1Arg1, alpha1Arg2;
  uvec2 address, coordinate;
  uint alphaTest, alphaFunction, alphaReference;
  uint fog, fogColor, textureFactor;
};

layout(location = 0) in vec4 position;
layout(location = 1) in vec4 diffuseBGRA;
layout(location = 2) in vec4 specularBGRA;
layout(location = 3) in vec2 texcoord0;
layout(location = 4) in vec2 texcoord1;

layout(location = 0) out vec4 diffuse;
layout(location = 1) out vec4 specular;
layout(location = 2) out vec2 uv0;
layout(location = 3) out vec2 uv1;

void main() {
  // D3D9 pixel centers are integers. Row zero is the first texture row on both APIs:
  // the bottom row in OpenGL (flipped only at present), the top row in Vulkan.
  vec2 xy = (position.xy + 0.5) / targetSize * 2.0 - 1.0;
  float z = position.z;
#ifndef RO_VULKAN
  z = z * 2.0 - 1.0;
#endif
  float w = position.w > 0.0 ? 1.0 / position.w : 1.0;
  gl_Position = vec4(xy * w, z * w, w);
  gl_PointSize = 1.0;
  diffuse = diffuseBGRA.bgra;
  specular = specularBGRA.bgra;
  uv0 = texcoord0;
  uv1 = texcoord1;
}
)glsl";

inline constexpr const char* NativeFragmentShader = R"glsl(
#ifdef RO_VULKAN
layout(push_constant, std140)
#else
layout(std140, binding = 0)
#endif
uniform DrawConstants {
  vec2 targetSize;
  uint color0Op, color0Arg1, color0Arg2;
  uint alpha0Op, alpha0Arg1, alpha0Arg2;
  uint color1Op, color1Arg1, color1Arg2;
  uint alpha1Op, alpha1Arg1, alpha1Arg2;
  uvec2 address, coordinate;
  uint alphaTest, alphaFunction, alphaReference;
  uint fog, fogColor, textureFactor;
};

// The device selects the sampler for each stage from address (mode and filter).
layout(binding = 0) uniform sampler2D texture0;
layout(binding = 1) uniform sampler2D texture1;
layout(location = 0) in vec4 diffuse;
layout(location = 1) in vec4 specular;
layout(location = 2) in vec2 uv0;
layout(location = 3) in vec2 uv1;
layout(location = 0) out vec4 result;

// Lookups of the first texture and of its enlarged copy (Upscaling.h). Sprite batches and WebGL have their own.
#ifndef RO_LOOKUPS
vec4 First(vec2 uv) { return textureLod(texture0, uv, 0.0); }
vec2 FirstSize() { return vec2(textureSize(texture0, 0)); }
vec4 Enlarged(vec2 uv) { return textureLod(texture1, uv, 0.0); }
vec2 EnlargedSize() { return vec2(textureSize(texture1, 0)); }
#endif

vec4 Associated(vec4 c) { return vec4(c.rgb * c.a, c.a); }

// RendererDX12's Magnify: the filter is in address.x from bit 16 on. The device then binds a linear sampler, whatever
// the game asked for.
vec4 Magnify(vec2 uv) {
  uint filterId = address.x >> 16;
  if (filterId == 0u) return First(uv);
  vec2 size = FirstSize();
  vec2 dx = dFdx(uv) * size, dy = dFdy(uv) * size;
  // Fade into the game's own sampling near 1:1.
  float amount = 1.0 - smoothstep(0.444444, 1.0, max(dot(dx, dx), dot(dy, dy)));
  vec4 nativeColor = vec4(0.0);
  if (amount < 1.0) {
    nativeColor = First((address.x & 256u) != 0u ? uv : (floor(uv * size) + 0.5) / size);
    if (amount == 0.0) return nativeColor;
  }
  if (filterId == 3u) {
    if (EnlargedSize() == size * 3.0) return mix(nativeColor, Enlarged(uv), amount);
    filterId = 1u;
  }
  vec2 p = uv * size - 0.5, f = fract(p), stepUV = 1.0 / size;
  vec2 a = (floor(p) + 0.5) * stepUV, b = a + stepUV;
  vec4 color;
  if (filterId == 1u) {
    // Sharp bilinear: each pixel transition takes one screen pixel. Invisible texels cannot colour a silhouette.
    vec2 t = clamp((f - 0.5) / max(abs(dx) + abs(dy), 0.00001) + 0.5, 0.0, 1.0);
    vec4 top = mix(Associated(First(a)), Associated(First(vec2(b.x, a.y))), t.x);
    vec4 bottom = mix(Associated(First(vec2(a.x, b.y))), Associated(First(b)), t.x);
    color = mix(top, bottom, t.y);
    color.rgb /= max(color.a, 0.00001);
  } else {
    // Catmull-Rom in 9 taps.
    vec2 lo = -0.5 * f * (1.0 - f) * (1.0 - f), hi = -0.5 * f * f * (1.0 - f);
    vec2 mid = 1.0 - lo - hi;
    vec2 right = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 x0 = a - stepUV, x1 = a + stepUV * right / mid, x2 = b + stepUV;
    vec4 row0 = lo.x * First(x0) + mid.x * First(vec2(x1.x, x0.y)) + hi.x * First(vec2(x2.x, x0.y));
    vec4 row1 = lo.x * First(vec2(x0.x, x1.y)) + mid.x * First(x1) + hi.x * First(vec2(x2.x, x1.y));
    vec4 row2 = lo.x * First(vec2(x0.x, x2.y)) + mid.x * First(vec2(x1.x, x2.y)) + hi.x * First(x2);
    color = clamp(lo.y * row0 + mid.y * row1 + hi.y * row2, 0.0, 1.0);
  }
  return mix(nativeColor, color, amount);
}

vec4 Argument(uint arg, vec4 current, vec4 tex, vec4 factor) {
  uint source = arg & 0xFu;
  vec4 v = current;
  if (source == 0u) v = diffuse;
  else if (source == 2u) v = tex;
  else if (source == 3u) v = factor;
  else if (source == 4u) v = specular;
  if ((arg & 0x10u) != 0u) v = 1.0 - v;
  if ((arg & 0x20u) != 0u) v = v.aaaa;
  return v;
}

vec4 Operation(uint op, vec4 a1, vec4 a2, vec4 current, vec4 tex, vec4 factor) {
  vec4 r = a1;
  if (op == 3u) r = a2;
  else if (op == 4u) r = a1 * a2;
  else if (op == 5u) r = a1 * a2 * 2.0;
  else if (op == 6u) r = a1 * a2 * 4.0;
  else if (op == 7u) r = a1 + a2;
  else if (op == 8u) r = a1 + a2 - 0.5;
  else if (op == 9u) r = (a1 + a2 - 0.5) * 2.0;
  else if (op == 10u) r = a1 - a2;
  else if (op == 11u) r = a1 + a2 - a1 * a2;
  else if (op == 12u) r = mix(a2, a1, diffuse.a);
  else if (op == 13u) r = mix(a2, a1, tex.a);
  else if (op == 14u) r = mix(a2, a1, factor.a);
  else if (op == 15u) r = a1 + a2 * (1.0 - tex.a);
  else if (op == 16u) r = mix(a2, a1, current.a);
  else if (op == 18u) r = a1 + a1.a * a2;
  else if (op == 19u) r = a1 * a2 + a1.a;
  else if (op == 20u) r = a1 + (1.0 - a1.a) * a2;
  else if (op == 21u) r = (1.0 - a1) * a2 + a1.a;
  else if (op == 24u) r = vec4(dot(a1.rgb - 0.5, a2.rgb - 0.5) * 4.0);
  return clamp(r, 0.0, 1.0);
}

vec4 Stage(uint colorOp, uint colorArg1, uint colorArg2, uint alphaOp, uint alphaArg1, uint alphaArg2,
           vec4 tex, vec4 current, vec4 factor) {
  vec4 c1 = Argument(colorArg1, current, tex, factor);
  vec4 c2 = Argument(colorArg2, current, tex, factor);
  vec3 rgb = Operation(colorOp, c1, c2, current, tex, factor).rgb;
  float a = current.a;
  if (alphaOp > 1u) {
    vec4 x1 = Argument(alphaArg1, current, tex, factor);
    vec4 x2 = Argument(alphaArg2, current, tex, factor);
    a = Operation(alphaOp, x1.aaaa, x2.aaaa, current, tex, factor).a;
  }
  return vec4(rgb, a);
}

bool AlphaPasses(uint value) {
  if (alphaFunction == 1u) return false;
  if (alphaFunction == 2u) return value < alphaReference;
  if (alphaFunction == 3u) return value == alphaReference;
  if (alphaFunction == 4u) return value <= alphaReference;
  if (alphaFunction == 5u) return value > alphaReference;
  if (alphaFunction == 6u) return value != alphaReference;
  if (alphaFunction == 7u) return value >= alphaReference;
  return true;
}

void main() {
  vec4 current = diffuse;
  if (color0Op > 1u) {
    vec4 factor = unpackUnorm4x8(textureFactor).bgra;
    vec4 tex0 = Magnify(coordinate.x == 1u ? uv1 : uv0);
    current = Stage(color0Op, color0Arg1, color0Arg2, alpha0Op, alpha0Arg1, alpha0Arg2, tex0, diffuse, factor);
    if (color1Op > 1u) {
      vec4 tex1 = texture(texture1, coordinate.y == 1u ? uv1 : uv0);
      current = Stage(color1Op, color1Arg1, color1Arg2, alpha1Op, alpha1Arg1, alpha1Arg2, tex1, current, factor);
    }
  }
  if (alphaTest != 0u && !AlphaPasses(uint(roundEven(clamp(current.a, 0.0, 1.0) * 255.0)))) discard;
  if ((fog & 2u) != 0u) current.rgb = clamp(current.rgb + specular.rgb, 0.0, 1.0);
  if ((fog & 1u) != 0u) current.rgb = mix(unpackUnorm4x8(fogColor).bgr, current.rgb, specular.a);
  result = current;
}
)glsl";
