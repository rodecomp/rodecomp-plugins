// Magnified sprites and scenery (Upscaling.h) on the game's own DirectX 9 renderer. Nothing is created and every draw is
// the game's while magnification is off.
// - CRendererDX9::DrawOpaqueQueues, DrawGroundQueues, DrawMultiTextureQueue, DrawAlphaQueues and DrawQueues (hooked) say
//   which stage a draw belongs to; the queues between them are the sorted ones. DrawQueues is also once per frame.
// - DeviceStateDX9::SetFVF (hooked) is what the game's three draw functions call right before they draw: there a filtered
//   draw gets a pixel shader, the game's two texture stages (DeviceStateDX9 has them) with the first lookup magnified.
//   A draw another plugin takes over never gets there, whatever the order of the hooks. Vertices, blending and alpha test
//   stay the device's. The enlarged page is in sampler 2, which the game never uses.
// - CRendererDX9::DrawPrimitive, DrawLightmappedPrimitive and DrawMultiTexturePrimitive (hooked) take the shader off
//   again, so the game's state cache stays true.
// - CTextureDX9's functions that write pixels (hooked) mark the enlarged page as old. A texture's end is known from an
//   object in its private data, which Direct3D releases with it.
// - DeviceOwnerDX9::Close (hooked) releases everything before the device goes. The device is a Direct3D 9Ex one: a reset
//   keeps its textures and shaders.
#include <d3d9.h>
#include <d3dcompiler.h>

#include "RoPlugin.h"
#include "Upscaling.h"

#include "Render/DX9/DeviceOwnerDX9.h"
#include "Render/DX9/RendererDX9.h"
#include "Render/DX9/TextureDX9.h"
#include "Render/Primitives/LightmappedPrimitive.h"
#include "Render/Primitives/RenderPrimitive.h"

#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
  constexpr const char* kName = "RendererCore";

  // The passes' reads, and integer operations shader model 3 does not have.
  const char passShader[] = R"hlsl(
#define uint float
#define uint2 float2
#define uint4 float4
sampler2D src : register(s0);
sampler2D aux : register(s1);
float2 extent : register(c0);
float2 srcTexel : register(c1);
float2 auxTexel : register(c2);
bool4 Bit(float4 v, float bit) { return frac((v + 0.25) / (2 * bit)) >= 0.5; }
int2 Third(int2 p) { return floor((p + 0.5) / 3); }
float4 Read(int2 p) { return tex2Dlod(src, float4((clamp(p, 0, extent - 1) + 0.5) * srcTexel, 0, 0)); }
float4 Other(int2 p) { return tex2Dlod(aux, float4((clamp(p, 0, extent - 1) + 0.5) * auxTexel, 0, 0)); }
)hlsl"
#include "Xbrz.h"
#include "ScaleFX.h"
R"hlsl(
float4 Main(float2 pos : VPOS) : COLOR0 { return PASS(int2(pos)); }
)hlsl";

  // RendererDX12's Magnify and texture stages. FILTER is a MagnifyFilter, the stages are the macros a variant is made for.
  const char drawShader[] = R"hlsl(
sampler2D texture0 : register(s0);
sampler2D texture1 : register(s1);
sampler2D enlarged : register(s2);
float2 size : register(c0);
float4 factor : register(c1);
float4 fogColor : register(c2);

float4 Tap(float2 uv) { return tex2Dlod(texture0, float4(uv, 0, 0)); }
float4 Associated(float4 c) { return float4(c.rgb * c.a, c.a); }

float4 Magnify(float2 uv) {
  float2 dx = ddx(uv) * size, dy = ddy(uv) * size;
  // Fade into the game's own sampling near 1:1.
  float amount = 1 - smoothstep(0.444444, 1.0, max(dot(dx, dx), dot(dy, dy)));
  float4 nativeColor = tex2D(texture0, uv);
#if FILTER == 3
  float4 color = tex2Dlod(enlarged, float4(uv, 0, 0));
#else
  float2 p = uv * size - 0.5, f = frac(p), stepUV = 1 / size;
  float2 a = (floor(p) + 0.5) * stepUV, b = a + stepUV;
#if FILTER == 1
  float2 t = saturate((f - 0.5) / max(abs(dx) + abs(dy), 0.00001) + 0.5);
  float4 top = lerp(Associated(Tap(a)), Associated(Tap(float2(b.x, a.y))), t.x);
  float4 bottom = lerp(Associated(Tap(float2(a.x, b.y))), Associated(Tap(b)), t.x);
  float4 color = lerp(top, bottom, t.y);
  color.rgb /= max(color.a, 0.00001);
#else
  float2 lo = -0.5 * f * (1 - f) * (1 - f), hi = -0.5 * f * f * (1 - f);
  float2 mid = 1 - lo - hi;
  float2 right = f * (0.5 + f * (2 - 1.5 * f));
  float2 x0 = a - stepUV, x1 = a + stepUV * right / mid, x2 = b + stepUV;
  float4 row0 = lo.x * Tap(x0) + mid.x * Tap(float2(x1.x, x0.y)) + hi.x * Tap(float2(x2.x, x0.y));
  float4 row1 = lo.x * Tap(float2(x0.x, x1.y)) + mid.x * Tap(x1) + hi.x * Tap(float2(x2.x, x1.y));
  float4 row2 = lo.x * Tap(float2(x0.x, x2.y)) + mid.x * Tap(float2(x1.x, x2.y)) + hi.x * Tap(x2);
  float4 color = saturate(lo.y * row0 + mid.y * row1 + hi.y * row2);
#endif
#endif
  return lerp(nativeColor, color, amount);
}

float4 Argument(int arg, float4 current, float4 tex, float4 diffuse, float4 specular) {
  int source = arg % 16;
  float4 v = current;
  if (source == 0) v = diffuse;
  else if (source == 2) v = tex;
  else if (source == 3) v = factor;
  else if (source == 4) v = specular;
  if ((arg / 16) % 2 == 1) v = 1 - v;
  if ((arg / 32) % 2 == 1) v = v.aaaa;
  return v;
}

float4 Operation(int op, float4 a1, float4 a2, float4 current, float4 tex, float4 diffuse) {
  float4 r = a1;
  if (op == 3) r = a2;
  else if (op == 4) r = a1 * a2;
  else if (op == 5) r = a1 * a2 * 2;
  else if (op == 6) r = a1 * a2 * 4;
  else if (op == 7) r = a1 + a2;
  else if (op == 8) r = a1 + a2 - 0.5;
  else if (op == 9) r = (a1 + a2 - 0.5) * 2;
  else if (op == 10) r = a1 - a2;
  else if (op == 11) r = a1 + a2 - a1 * a2;
  else if (op == 12) r = lerp(a2, a1, diffuse.a);
  else if (op == 13) r = lerp(a2, a1, tex.a);
  else if (op == 14) r = lerp(a2, a1, factor.a);
  else if (op == 15) r = a1 + a2 * (1 - tex.a);
  else if (op == 16) r = lerp(a2, a1, current.a);
  else if (op == 18) r = a1 + a1.a * a2;
  else if (op == 19) r = a1 * a2 + a1.a;
  else if (op == 20) r = a1 + (1 - a1.a) * a2;
  else if (op == 21) r = (1 - a1) * a2 + a1.a;
  return saturate(r);
}

float4 Stage(int colorOp, int color1, int color2, int alphaOp, int alpha1, int alpha2,
             float4 tex, float4 current, float4 diffuse, float4 specular) {
  float4 result = current;
  result.rgb = Operation(colorOp, Argument(color1, current, tex, diffuse, specular), Argument(color2, current, tex, diffuse, specular),
                         current, tex, diffuse).rgb;
  if (alphaOp > 1)
    result.a = Operation(alphaOp, Argument(alpha1, current, tex, diffuse, specular).aaaa, Argument(alpha2, current, tex, diffuse, specular).aaaa,
                         current, tex, diffuse).a;
  return result;
}

float4 Main(float4 diffuse : COLOR0, float4 specular : COLOR1, float2 uv0 : TEXCOORD0, float2 uv1 : TEXCOORD1) : COLOR0 {
  float4 current = Stage(C0, C0A, C0B, A0, A0A, A0B, Magnify(UV0), diffuse, diffuse, specular);
#if C1 > 1
  current = Stage(C1, C1A, C1B, A1, A1A, A1B, tex2D(texture1, UV1), current, diffuse, specular);
#endif
#if SPECULAR
  current.rgb = saturate(current.rgb + specular.rgb);
#endif
#if FOG
  // The device's fog does not apply to this shader model. The game's vertices have its factor here.
  current.rgb = lerp(fogColor.rgb, current.rgb, specular.a);
#endif
  return current;
}
)hlsl";

  template <class T>
  void Drop(T*& object) {
    if (object) object->Release();
    object = nullptr;
  }

  IDirect3DPixelShader9* Compile(IDirect3DDevice9* device, const char* source, std::size_t size, const D3D_SHADER_MACRO* defines, const char* what) {
    ID3DBlob* code = nullptr;
    ID3DBlob* errors = nullptr;
    IDirect3DPixelShader9* shader = nullptr;
    // Without a source name: RenderLayer's shader cache leaves the call alone.
    HRESULT result = D3DCompile(source, size, nullptr, defines, nullptr, "Main", "ps_3_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
    if (SUCCEEDED(result)) result = device->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &shader);
    if (FAILED(result))
      LogRenderer("RendererCore: DirectX 9 shader %s failed (0x%08X): %s", what, static_cast<unsigned>(result),
                  errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
    Drop(code);
    Drop(errors);
    return shader;
  }

  // A texture that was drawn filtered. Its private data holds the only reference, so it ends with the texture, on
  // whatever thread; the drawing thread then drops its page (Forget).
  struct Source final : IUnknown {
    GpuResource resource;
    bool changed = false;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** object) override {
      *object = nullptr;
      return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&m_references); }
    ULONG STDMETHODCALLTYPE Release() override;

  private:
    LONG m_references = 0;
  };
  std::mutex g_sourcesLock;  // the three below; textures are also made on the map-loading thread
  std::unordered_map<IDirect3DTexture9*, Source*> g_sources;
  std::vector<Source*> g_ended;
  IDirect3DTexture9* g_lastTexture;  // g_sources' last answer
  Source* g_lastSource;

  ULONG Source::Release() {
    const LONG left = InterlockedDecrement(&m_references);
    if (left) return left;
    const std::lock_guard lock(g_sourcesLock);
    auto* texture = static_cast<IDirect3DTexture9*>(resource.native);
    const auto it = g_sources.find(texture);
    if (it != g_sources.end() && it->second == this) g_sources.erase(it);
    if (g_lastTexture == texture) g_lastTexture = nullptr;
    g_ended.push_back(this);
    return 0;
  }

  // {7C0B8C5E-5E0B-4E0C-9B57-3D1B6F0E2A91}
  constexpr GUID kSourceData = {0x7C0B8C5E, 0x5E0B, 0x4E0C, {0x9B, 0x57, 0x3D, 0x1B, 0x6F, 0x0E, 0x2A, 0x91}};

  Source* FindSource(IDirect3DTexture9* texture) {
    {
      const std::lock_guard lock(g_sourcesLock);
      if (g_lastTexture == texture) return g_lastSource;
      if (const auto it = g_sources.find(texture); it != g_sources.end()) {
        g_lastTexture = texture;
        return g_lastSource = it->second;
      }
    }
    D3DSURFACE_DESC description;
    if (FAILED(texture->GetLevelDesc(0, &description))) return nullptr;
    auto* source = new Source;
    source->resource = {description.Width, description.Height, texture, (description.Usage & D3DUSAGE_RENDERTARGET) != 0};
    if (FAILED(texture->SetPrivateData(kSourceData, static_cast<IUnknown*>(source), sizeof(IUnknown*), D3DSPD_IUNKNOWN))) {
      delete source;
      return nullptr;
    }
    const std::lock_guard lock(g_sourcesLock);
    g_sources[texture] = source;
    return source;
  }

  void MarkChanged(IDirect3DTexture9* texture) {
    const std::lock_guard lock(g_sourcesLock);
    if (g_sources.empty()) return;
    if (const auto it = g_sources.find(texture); it != g_sources.end()) it->second->changed = true;
  }

  class Scaler9 final : public ScalePasses {
  public:
    explicit Scaler9(DeviceOwnerDX9& owner) : m_owner(owner), m_device(owner.device), m_scaling(*this) {}
    ~Scaler9() override {
      m_scaling.Release();
      for (auto& shader : m_passes) Drop(shader);
      for (auto& variant : m_variants) Drop(variant.second);
    }
    Scaler9(const Scaler9&) = delete;
    Scaler9& operator=(const Scaler9&) = delete;

    DeviceOwnerDX9& Owner() { return m_owner; }
    SpriteScaling& Scaling() { return m_scaling; }

    void BeginFrame() {
      Forget();
      m_scaling.BeginFrame();
    }

    bool PrepareScaler(SpriteScaler scaler) override {
      const bool xbr = scaler == SpriteScaler::Xbrz;
      const auto first = unsigned(xbr ? ScalePass::XbrCorners : ScalePass::Metric);
      const auto last = unsigned(xbr ? ScalePass::XbrOutput : ScalePass::ScaleOutput);
      constexpr const char* names[] = {"XbrCorners", "XbrOutput", "Metric", "Strength", "Junctions", "Tags", "ScaleOutput"};
      for (unsigned i = first; i <= last; ++i) {
        if (m_passes[i]) continue;
        const D3D_SHADER_MACRO defines[] = {{"PASS", names[i]}, {nullptr, nullptr}};
        m_passes[i] = Compile(m_device, passShader, sizeof(passShader) - 1, defines, names[i]);
        if (!m_passes[i]) return false;
      }
      return true;
    }

    GpuResource* CreateScaleTarget(UINT width, UINT height) override {
      if (width > m_owner.caps.MaxTextureWidth || height > m_owner.caps.MaxTextureHeight) return nullptr;
      IDirect3DTexture9* native = nullptr;
      if (FAILED(m_device->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &native, nullptr))) return nullptr;
      return new GpuResource{width, height, native, true};
    }

    void ReleaseScaleTarget(GpuResource* texture) override {
      static_cast<IDirect3DTexture9*>(texture->native)->Release();
      delete texture;
    }

    void RunScalePass(ScalePass pass, GpuResource& input, GpuResource& second, GpuResource& output, UINT width, UINT height,
                      UINT sourceWidth, UINT sourceHeight) override {
      IDirect3DSurface9* surface = nullptr;
      if (FAILED(static_cast<IDirect3DTexture9*>(output.native)->GetSurfaceLevel(0, &surface))) return;
      // A texture still bound as an input cannot be the target.
      m_device->SetTexture(0, nullptr);
      m_device->SetTexture(1, nullptr);
      m_device->SetRenderTarget(0, surface);
      surface->Release();
      const D3DVIEWPORT9 viewport = {0, 0, width, height, 0, 1};
      m_device->SetViewport(&viewport);
      m_device->SetTexture(0, static_cast<IDirect3DTexture9*>(input.native));
      m_device->SetTexture(1, static_cast<IDirect3DTexture9*>(second.native));
      const float constants[3][4] = {{float(sourceWidth), float(sourceHeight)},
                                     {1.0f / input.width, 1.0f / input.height},
                                     {1.0f / second.width, 1.0f / second.height}};
      m_device->SetPixelShaderConstantF(0, constants[0], 3);
      m_device->SetPixelShader(m_passes[unsigned(pass)]);
      // Pixel centres are whole numbers.
      const float right = 2.0f * width - 0.5f, bottom = 2.0f * height - 0.5f;
      const float triangle[3][4] = {{-0.5f, -0.5f, 0, 1}, {right, -0.5f, 0, 1}, {-0.5f, bottom, 0, 1}};
      m_device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, triangle, sizeof(triangle[0]));
    }

    // The enlarged copy of the texture, made now when it is missing or old. The device is as the game left it afterwards.
    IDirect3DTexture9* Page(Source& source) {
      if (source.changed) {
        source.changed = false;
        m_scaling.Changed(source.resource);
      }
      PassState state(*this);
      GpuResource* page = m_scaling.Page(source.resource);
      return page ? static_cast<IDirect3DTexture9*>(page->native) : nullptr;
    }

    // The shader of the game's current texture stages with this filter, null when they cannot be drawn by one.
    IDirect3DPixelShader9* Variant(MagnifyFilter filter) {
      const DeviceStateDX9& state = m_owner.state;
      const DWORD(&a)[33] = state.textureStage[0];
      const DWORD(&b)[33] = state.textureStage[1];
      if (a[D3DTSS_COLOROP] <= D3DTOP_DISABLE || a[D3DTSS_TEXCOORDINDEX] > 1) return nullptr;
      const bool two = b[D3DTSS_COLOROP] > D3DTOP_DISABLE;
      if (two && b[D3DTSS_TEXCOORDINDEX] > 1) return nullptr;
      // Operations fit in 5 bits, arguments in 6.
      const auto stage = [](const DWORD(&s)[33]) {
        return std::uint64_t(s[D3DTSS_COLOROP] & 31) | std::uint64_t(s[D3DTSS_ALPHAOP] & 31) << 5 | std::uint64_t(s[D3DTSS_COLORARG1] & 63) << 10 |
               std::uint64_t(s[D3DTSS_COLORARG2] & 63) << 16 | std::uint64_t(s[D3DTSS_ALPHAARG1] & 63) << 22 |
               std::uint64_t(s[D3DTSS_ALPHAARG2] & 63) << 28 | std::uint64_t(s[D3DTSS_TEXCOORDINDEX] & 1) << 34;
      };
      const bool specular = state.render[D3DRS_SPECULARENABLE] != 0, fog = state.render[D3DRS_FOGENABLE] != 0;
      const Key key = {stage(a) | std::uint64_t(filter) << 40 | std::uint64_t(specular) << 48 | std::uint64_t(fog) << 49, two ? stage(b) : 0};
      if (key == m_lastKey) return m_last;
      auto found = m_variants.find(key);
      if (found == m_variants.end()) found = m_variants.emplace(key, Build(filter, a, two ? &b : nullptr, specular, fog)).first;
      m_lastKey = key;
      return m_last = found->second;
    }

    // Binds the filter for the draw that follows, or nothing when the game's own drawing is right.
    void Apply(RendererStage stage) {
      const DeviceStateDX9& state = m_owner.state;
      if (!state.textures[0]) return;
      const Magnification settings = {m_scaling.Sprites(), m_scaling.World(), SpriteScaler::Sharp};
      MagnifyFilter filter = MagnifyStage(settings, stage, state.render[D3DRS_ZENABLE] != D3DZB_FALSE);
      if (filter == MagnifyNone) return;
      Source* source = FindSource(static_cast<IDirect3DTexture9*>(state.textures[0]));
      if (!source || source->resource.renderTarget) return;
      IDirect3DTexture9* page = filter == MagnifySharp ? Page(*source) : nullptr;
      if (page) filter = MagnifyScaled;
      IDirect3DPixelShader9* shader = Variant(filter);
      if (!shader) return;
      const auto color = [](float (&out)[4], DWORD argb) {
        for (unsigned i = 0; i < 4; ++i) out[i] = ((argb >> (i == 3 ? 24 : 16 - 8 * i)) & 255) / 255.0f;
      };
      float constants[3][4] = {{float(source->resource.width), float(source->resource.height)}};
      color(constants[1], state.render[D3DRS_TEXTUREFACTOR]);
      color(constants[2], state.render[D3DRS_FOGCOLOR]);
      m_device->SetPixelShaderConstantF(0, constants[0], 3);
      m_device->SetPixelShader(shader);
      m_applied = true;
      if (page) {
        m_device->SetTexture(2, page);
        m_device->SetSamplerState(2, D3DSAMP_ADDRESSU, state.sampler[0][D3DSAMP_ADDRESSU]);
        m_device->SetSamplerState(2, D3DSAMP_ADDRESSV, state.sampler[0][D3DSAMP_ADDRESSV]);
        m_device->SetSamplerState(2, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        m_device->SetSamplerState(2, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
      }
    }

    void Remove() {
      if (!m_applied) return;
      m_applied = false;
      m_device->SetPixelShader(nullptr);
      m_device->SetTexture(2, nullptr);
    }

  private:
    struct Key {
      std::uint64_t first = ~0ull, second = 0;
      bool operator==(const Key&) const = default;
    };
    struct Hash {
      std::size_t operator()(const Key& key) const { return std::hash<std::uint64_t>()(key.first * 0x9E3779B97F4A7C15ull ^ key.second); }
    };

    // The state of the passes; the destructor puts the game's back. Only touches the device when a pass runs.
    struct PassState {
      explicit PassState(Scaler9& scaler) : scaler(scaler) { scaler.m_state = this; }
      ~PassState() {
        scaler.m_state = nullptr;
        if (!begun) return;
        IDirect3DDevice9* device = scaler.m_device;
        const DeviceStateDX9& cache = scaler.m_owner.state;
        device->SetRenderTarget(0, target);
        device->SetDepthStencilSurface(depth);
        device->SetViewport(&viewport);
        Drop(target);
        Drop(depth);
        device->SetPixelShader(nullptr);
        device->SetFVF(cache.fvf);
        for (const auto& state : kStates) device->SetRenderState(state.type, cache.render[state.type]);
        for (DWORD stage = 0; stage < 2; ++stage) {
          device->SetTexture(stage, cache.textures[stage]);
          for (const auto& state : kSamplers) device->SetSamplerState(stage, state.type, cache.sampler[stage][state.type]);
        }
      }
      void Begin() {
        IDirect3DDevice9* device = scaler.m_device;
        if (FAILED(device->GetRenderTarget(0, &target))) return;
        device->GetDepthStencilSurface(&depth);
        device->GetViewport(&viewport);
        begun = true;
        device->SetDepthStencilSurface(nullptr);
        device->SetFVF(D3DFVF_XYZRHW);
        for (const auto& state : kStates) device->SetRenderState(state.type, state.value);
        for (DWORD stage = 0; stage < 2; ++stage)
          for (const auto& state : kSamplers) device->SetSamplerState(stage, state.type, state.value);
      }

      struct RenderState { D3DRENDERSTATETYPE type; DWORD value; };
      struct SamplerState { D3DSAMPLERSTATETYPE type; DWORD value; };
      static constexpr RenderState kStates[] = {
        {D3DRS_ZENABLE, D3DZB_FALSE}, {D3DRS_ZWRITEENABLE, FALSE}, {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_ALPHABLENDENABLE, FALSE},
        {D3DRS_FOGENABLE, FALSE}, {D3DRS_CULLMODE, D3DCULL_NONE}, {D3DRS_STENCILENABLE, FALSE}, {D3DRS_SCISSORTESTENABLE, FALSE},
        {D3DRS_COLORWRITEENABLE, 15}, {D3DRS_SRGBWRITEENABLE, FALSE}};
      static constexpr SamplerState kSamplers[] = {
        {D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP}, {D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP}, {D3DSAMP_MAGFILTER, D3DTEXF_POINT},
        {D3DSAMP_MINFILTER, D3DTEXF_POINT}, {D3DSAMP_MIPFILTER, D3DTEXF_NONE}};
      Scaler9& scaler;
      IDirect3DSurface9* target = nullptr;
      IDirect3DSurface9* depth = nullptr;
      D3DVIEWPORT9 viewport = {};
      bool begun = false;
    };

    bool RoomForPasses(unsigned) override {
      if (!m_state->begun) m_state->Begin();
      return m_state->begun;
    }

    // Drops the pages of textures that are gone.
    void Forget() {
      std::vector<Source*> ended;
      {
        const std::lock_guard lock(g_sourcesLock);
        ended.swap(g_ended);
      }
      for (Source* source : ended) {
        m_scaling.Retired(source->resource);
        delete source;
      }
    }

    IDirect3DPixelShader9* Build(MagnifyFilter filter, const DWORD (&a)[33], const DWORD (*b)[33], bool specular, bool fog) {
      static constexpr const char* names[] = {"FILTER", "SPECULAR", "UV0", "UV1", "C0", "C0A", "C0B", "A0", "A0A", "A0B",
                                              "C1", "C1A", "C1B", "A1", "A1A", "A1B", "FOG"};
      std::string values[std::size(names)];
      values[0] = std::to_string(unsigned(filter));
      values[1] = specular ? "1" : "0";
      values[2] = a[D3DTSS_TEXCOORDINDEX] ? "uv1" : "uv0";
      values[3] = b && (*b)[D3DTSS_TEXCOORDINDEX] ? "uv1" : "uv0";
      values[16] = fog ? "1" : "0";
      static constexpr D3DTEXTURESTAGESTATETYPE states[] = {D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP, D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2};
      for (unsigned i = 0; i < 6; ++i) {
        values[4 + i] = std::to_string(a[states[i]]);
        values[10 + i] = b ? std::to_string((*b)[states[i]]) : "1";
      }
      D3D_SHADER_MACRO defines[std::size(names) + 1] = {};
      for (std::size_t i = 0; i < std::size(names); ++i) defines[i] = {names[i], values[i].c_str()};
      return Compile(m_device, drawShader, sizeof(drawShader) - 1, defines, "for texture stages");
    }

    DeviceOwnerDX9& m_owner;
    IDirect3DDevice9* m_device;
    SpriteScaling m_scaling;
    IDirect3DPixelShader9* m_passes[unsigned(ScalePass::Count)] = {};
    std::unordered_map<Key, IDirect3DPixelShader9*, Hash> m_variants;
    Key m_lastKey;
    IDirect3DPixelShader9* m_last = nullptr;
    PassState* m_state = nullptr;
    bool m_applied = false;
  };

  std::unique_ptr<Scaler9> g_scaler9;
  DeviceOwnerDX9* g_refused;  // a device without this shader model
  RendererStage g_stage = RendererStageOther;
  bool g_drawing;  // inside one of the game's draw functions

  // Before the game draws its queues: the filters of this frame, null when the game draws alone.
  void BeginFrame(DeviceOwnerDX9& owner) {
    if (!g_scaler9) {
      const Magnification settings = CurrentMagnification();
      if ((!settings.sprites && !settings.world) || g_refused == &owner) return;
      if (owner.caps.PixelShaderVersion < D3DPS_VERSION(3, 0)) {
        g_refused = &owner;
        LogRenderer("RendererCore: this graphics card cannot enlarge sprites and scenery with DirectX 9");
        return;
      }
      g_scaler9 = std::make_unique<Scaler9>(owner);
    }
    g_scaler9->BeginFrame();
  }

  void (CRendererDX9::*g_drawQueues)();
  void (CRendererDX9::*g_drawOpaque)();
  void (CRendererDX9::*g_drawGround)();
  void (CRendererDX9::*g_drawAuxiliary)();
  void (CRendererDX9::*g_drawAlpha)();
  void (CRendererDX9::*g_draw)(RenderCommand*);
  void (CRendererDX9::*g_drawLightmapped)(LightmappedPrimitive*);
  void (CRendererDX9::*g_drawMultiTexture)(LightmappedCommand*);
  HRESULT (DeviceStateDX9::*g_setFvf)(DWORD);
  HRESULT (DeviceOwnerDX9::*g_close)();

  struct RendererHook : CRendererDX9 {
    void QueuesDetour() {
      BeginFrame(*this->device);
      (this->*g_drawQueues)();
      g_stage = RendererStageOther;
    }
    void OpaqueDetour() {
      g_stage = RendererStageOpaque;
      (this->*g_drawOpaque)();
    }
    void GroundDetour() {
      g_stage = RendererStageGround;
      (this->*g_drawGround)();
    }
    // The sorted queues follow this one.
    void AuxiliaryDetour() {
      g_stage = RendererStageAuxiliary;
      (this->*g_drawAuxiliary)();
      g_stage = RendererStageSorted;
    }
    void AlphaDetour() {
      g_stage = RendererStageAlpha;
      (this->*g_drawAlpha)();
    }

    template <class Command>
    void Filtered(void (CRendererDX9::*draw)(Command*), Command* command) {
      if (!g_scaler9 || g_stage == RendererStageOther) return (this->*draw)(command);
      g_drawing = true;
      (this->*draw)(command);
      g_drawing = false;
      g_scaler9->Remove();
    }
    void DrawDetour(RenderCommand* command) { this->Filtered(g_draw, command); }
    void LightmappedDetour(LightmappedPrimitive* command) { this->Filtered(g_drawLightmapped, command); }
    void MultiTextureDetour(LightmappedCommand* command) { this->Filtered(g_drawMultiTexture, command); }
  };

  struct StateHook : DeviceStateDX9 {
    HRESULT FvfDetour(DWORD value) {
      const HRESULT result = (this->*g_setFvf)(value);
      if (g_drawing) g_scaler9->Apply(g_stage);
      return result;
    }
  };

  struct OwnerHook : DeviceOwnerDX9 {
    HRESULT CloseDetour() {
      g_scaler9.reset();
      g_refused = nullptr;
      return (this->*g_close)();
    }
  };

  void (CTextureDX9::*g_upload)(int, int, int, int, const std::uint32_t*, int, int);
  void (CTextureDX9::*g_uploadSprite)(int, int, int, int, const SpriteRleImage*, const std::uint32_t*);
  void (CTextureDX9::*g_unlock)();
  void (CTextureDX9::*g_releaseDC)(HDC);
  void (CTextureDX9::*g_fill)(const RECT*, std::uint32_t);
  bool (CTextureDX9::*g_copy)(CTexture*, int, int, int, int, int, int, int, int);

  struct TextureHook : CTextureDX9 {
    void UploadDetour(int x, int y, int width, int height, const std::uint32_t* pixels, int option, int sourceWidth) {
      (this->*g_upload)(x, y, width, height, pixels, option, sourceWidth);
      MarkChanged(this->NativeTexture());
    }
    void UploadSpriteDetour(int x, int y, int width, int height, const SpriteRleImage* image, const std::uint32_t* palette) {
      (this->*g_uploadSprite)(x, y, width, height, image, palette);
      MarkChanged(this->NativeTexture());
    }
    void UnlockDetour() {
      (this->*g_unlock)();
      MarkChanged(this->NativeTexture());
    }
    void ReleaseDCDetour(HDC dc) {
      (this->*g_releaseDC)(dc);
      MarkChanged(this->NativeTexture());
    }
    void FillDetour(const RECT* rectangle, std::uint32_t color) {
      (this->*g_fill)(rectangle, color);
      MarkChanged(this->NativeTexture());
    }
    bool CopyDetour(CTexture* source, int sourceX, int sourceY, int sourceWidth, int sourceHeight, int x, int y, int width, int height) {
      const bool copied = (this->*g_copy)(source, sourceX, sourceY, sourceWidth, sourceHeight, x, y, width, height);
      MarkChanged(this->NativeTexture());
      return copied;
    }
  };
}

bool InstallUpscalingDX9(const RoHostApi* host) {
  return ro::Hook(host, &CRendererDX9::DrawQueues, &RendererHook::QueuesDetour, g_drawQueues, kName) &&
         ro::Hook(host, &CRendererDX9::DrawOpaqueQueues, &RendererHook::OpaqueDetour, g_drawOpaque, kName) &&
         ro::Hook(host, &CRendererDX9::DrawGroundQueues, &RendererHook::GroundDetour, g_drawGround, kName) &&
         ro::Hook(host, &CRendererDX9::DrawMultiTextureQueue, &RendererHook::AuxiliaryDetour, g_drawAuxiliary, kName) &&
         ro::Hook(host, &CRendererDX9::DrawAlphaQueues, &RendererHook::AlphaDetour, g_drawAlpha, kName) &&
         ro::HookVirtual<&CRendererDX9::DrawPrimitive>(host, &RendererHook::DrawDetour, g_draw, kName) &&
         ro::HookVirtual<&CRendererDX9::DrawLightmappedPrimitive>(host, &RendererHook::LightmappedDetour, g_drawLightmapped, kName) &&
         ro::HookVirtual<&CRendererDX9::DrawMultiTexturePrimitive>(host, &RendererHook::MultiTextureDetour, g_drawMultiTexture, kName) &&
         ro::Hook(host, &DeviceStateDX9::SetFVF, &StateHook::FvfDetour, g_setFvf, kName) &&
         ro::Hook(host, &DeviceOwnerDX9::Close, &OwnerHook::CloseDetour, g_close, kName) &&
         ro::HookVirtual<&CTextureDX9::Upload>(host, &TextureHook::UploadDetour, g_upload, kName) &&
         ro::HookVirtual<&CTextureDX9::UploadSprite>(host, &TextureHook::UploadSpriteDetour, g_uploadSprite, kName) &&
         ro::HookVirtual<&CTextureDX9::Unlock>(host, &TextureHook::UnlockDetour, g_unlock, kName) &&
         ro::HookVirtual<&CTextureDX9::ReleaseDC>(host, &TextureHook::ReleaseDCDetour, g_releaseDC, kName) &&
         ro::HookVirtual<&CTextureDX9::Fill>(host, &TextureHook::FillDetour, g_fill, kName) &&
         ro::HookVirtual<&CTextureDX9::CopyTexture>(host, &TextureHook::CopyDetour, g_copy, kName);
}
