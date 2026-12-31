#include "RenderDevice.h"
#include "FrameStats.h"
#include "Upscaling.h"
#include <intrin.h>

void NativeGameDraw(RenderExtensions* world);
void DeleteNativeWorld(RenderExtensions* world);

#include <algorithm>
#include <cstring>

namespace {
  DWORD DwordBits(float value) {
    DWORD result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
  }
}

// DeviceStateDX9::Initialize reads these from a fresh D3D9 device; they are the documented D3D9 defaults.
DeviceStateDX12::DeviceStateDX12() : render{}, textureStage{}, sampler{}, textures{} {
  render[RS_ZENABLE] = DEPTH_TRUE;
  render[RS_FILLMODE] = FILLMODE_SOLID;
  render[RS_SHADEMODE] = SHADEMODE_GOURAUD;
  render[RS_ZWRITEENABLE] = TRUE;
  render[RS_LASTPIXEL] = TRUE;
  render[RS_SRCBLEND] = BLEND_ONE;
  render[RS_DESTBLEND] = BLEND_ZERO;
  render[RS_CULLMODE] = CULL_CCW;
  render[RS_ZFUNC] = CMP_LESSEQUAL;
  render[RS_ALPHAFUNC] = CMP_ALWAYS;
  render[RS_FOGEND] = DwordBits(1.0f);
  render[RS_FOGDENSITY] = DwordBits(1.0f);
  render[RS_STENCILFUNC] = CMP_ALWAYS;
  render[RS_STENCILFAIL] = STENCILOP_KEEP;
  render[RS_STENCILZFAIL] = STENCILOP_KEEP;
  render[RS_STENCILPASS] = STENCILOP_KEEP;
  render[RS_STENCILMASK] = 0xFFFFFFFFu;
  render[RS_STENCILWRITEMASK] = 0xFFFFFFFFu;
  render[RS_TEXTUREFACTOR] = 0xFFFFFFFFu;
  render[RS_CLIPPING] = TRUE;
  render[RS_LIGHTING] = TRUE;
  render[RS_COLORVERTEX] = TRUE;
  render[RS_LOCALVIEWER] = TRUE;
  render[RS_DIFFUSEMATERIALSOURCE] = MATERIAL_COLOR1;
  render[RS_SPECULARMATERIALSOURCE] = MATERIAL_COLOR2;
  render[RS_POINTSIZE] = DwordBits(1.0f);
  render[RS_POINTSIZE_MIN] = DwordBits(1.0f);
  render[RS_POINTSCALE_A] = DwordBits(1.0f);
  render[RS_POINTSIZE_MAX] = DwordBits(64.0f);
  render[RS_MULTISAMPLEANTIALIAS] = TRUE;
  render[RS_MULTISAMPLEMASK] = 0xFFFFFFFFu;
  render[RS_COLORWRITEENABLE] = 0x0000000Fu;
  render[RS_BLENDOP] = BLENDOP_ADD;
  render[RS_POSITIONDEGREE] = DEGREE_CUBIC;
  render[RS_NORMALDEGREE] = DEGREE_LINEAR;
  render[RS_MINTESSELLATIONLEVEL] = DwordBits(1.0f);
  render[RS_MAXTESSELLATIONLEVEL] = DwordBits(1.0f);
  render[RS_CCW_STENCILFAIL] = STENCILOP_KEEP;
  render[RS_CCW_STENCILZFAIL] = STENCILOP_KEEP;
  render[RS_CCW_STENCILPASS] = STENCILOP_KEEP;
  render[RS_CCW_STENCILFUNC] = CMP_ALWAYS;
  render[RS_COLORWRITEENABLE1] = 0x0000000Fu;
  render[RS_COLORWRITEENABLE2] = 0x0000000Fu;
  render[RS_COLORWRITEENABLE3] = 0x0000000Fu;
  render[RS_BLENDFACTOR] = 0xFFFFFFFFu;
  render[RS_SRCBLENDALPHA] = BLEND_ONE;
  render[RS_DESTBLENDALPHA] = BLEND_ZERO;
  render[RS_BLENDOPALPHA] = BLENDOP_ADD;

  for (UINT stage = 0; stage < 2; ++stage) {
    DWORD* ts = textureStage[stage];
    ts[TSS_COLOROP] = stage == 0 ? STAGEOP_MODULATE : STAGEOP_DISABLE;
    ts[TSS_COLORARG1] = STAGEARG_TEXTURE;
    ts[TSS_COLORARG2] = STAGEARG_CURRENT;
    ts[TSS_ALPHAOP] = stage == 0 ? STAGEOP_SELECTARG1 : STAGEOP_DISABLE;
    ts[TSS_ALPHAARG1] = STAGEARG_TEXTURE;
    ts[TSS_ALPHAARG2] = STAGEARG_CURRENT;
    ts[TSS_TEXCOORDINDEX] = stage;
    ts[TSS_COLORARG0] = STAGEARG_CURRENT;
    ts[TSS_ALPHAARG0] = STAGEARG_CURRENT;
    ts[TSS_RESULTARG] = STAGEARG_CURRENT;

    DWORD* ss = sampler[stage];
    ss[SAMP_ADDRESSU] = ADDRESS_WRAP;
    ss[SAMP_ADDRESSV] = ADDRESS_WRAP;
    ss[SAMP_ADDRESSW] = ADDRESS_WRAP;
    ss[SAMP_MAGFILTER] = FILTER_POINT;
    ss[SAMP_MINFILTER] = FILTER_POINT;
    ss[SAMP_MIPFILTER] = FILTER_NONE;
    ss[SAMP_MAXANISOTROPY] = 1;
  }
}

void DeviceStateDX12::Begin() {
  textures[0] = nullptr;
  textures[1] = nullptr;
}

void DeviceStateDX12::End() {
  textures[0] = nullptr;
  textures[1] = nullptr;
}

void DeviceStateDX12::SetRenderState(RenderStateId state, DWORD value) {
  if (static_cast<UINT>(state) < 210 && render[state] != value) {
    render[state] = value;
    ++version;
  }
}

void DeviceStateDX12::SetSamplerState(UINT stage, SamplerStateId state, DWORD value) {
  if (stage < 2 && static_cast<UINT>(state) < 14 && sampler[stage][state] != value) {
    sampler[stage][state] = value;
    ++version;
  }
}

void DeviceStateDX12::SetTexture(UINT stage, GpuResource* texture) {
  if (stage < 2) {
    textures[stage] = texture;
  }
}

void DeviceStateDX12::SetTextureStageState(UINT stage, StageStateId state, DWORD value) {
  if (stage < 2 && static_cast<UINT>(state) < 33 && textureStage[stage][state] != value) {
    textureStage[stage][state] = value;
    ++version;
  }
}

ScopedDeviceStateDX12::ScopedDeviceStateDX12(DeviceStateDX12& state) : m_state(&state) {
  std::memcpy(m_render, state.render, sizeof(m_render));
  std::memcpy(m_textureStage, state.textureStage, sizeof(m_textureStage));
  std::memcpy(m_sampler, state.sampler, sizeof(m_sampler));
}

ScopedDeviceStateDX12::~ScopedDeviceStateDX12() {
  std::memcpy(m_state->render, m_render, sizeof(m_render));
  std::memcpy(m_state->textureStage, m_textureStage, sizeof(m_textureStage));
  std::memcpy(m_state->sampler, m_sampler, sizeof(m_sampler));
  ++m_state->version;
}

void RenderDevice::Draw(PrimitiveKind type, UINT primitiveCount, const void* vertices, UINT vertexCount, UINT stride, const std::uint16_t* indices,
                      UINT indexCount, bool lightmapped) {
  const std::lock_guard<RenderLock> lock(m_lock);
  if (m_lost) return;
  if (primitiveCount == 0 || vertexCount == 0) {
    return;
  }

  DrawTopology topology;
  std::uint32_t topologyType = 0;
  UINT count;
  switch (type) {
    case PRIM_POINTLIST:
      topology = TOPOLOGY_POINTLIST;
      topologyType = 2;
      count = primitiveCount;
      break;
    case PRIM_LINELIST:
      topology = TOPOLOGY_LINELIST;
      topologyType = 1;
      count = primitiveCount * 2;
      break;
    case PRIM_LINESTRIP:
      topology = TOPOLOGY_LINESTRIP;
      topologyType = 1;
      count = primitiveCount + 1;
      break;
    case PRIM_TRIANGLESTRIP:
      topology = TOPOLOGY_TRIANGLESTRIP;
      count = primitiveCount + 2;
      break;
    case PRIM_TRIANGLEFAN:
      topology = TOPOLOGY_TRIANGLELIST;
      count = primitiveCount * 3;
      break;
    default:
      topology = TOPOLOGY_TRIANGLELIST;
      count = primitiveCount * 3;
      break;
  }

  if (type == PRIM_TRIANGLEFAN) {
    m_fanIndices.resize(count);
    for (UINT i = 0; i < primitiveCount; ++i) {
      std::uint16_t* triangle = &m_fanIndices[i * 3];
      if (indices) {
        triangle[0] = indices[0];
        triangle[1] = indices[i + 1];
        triangle[2] = indices[i + 2];
      } else {
        triangle[0] = 0;
        triangle[1] = std::uint16_t(i + 1);
        triangle[2] = std::uint16_t(i + 2);
      }
    }
    indices = m_fanIndices.data();
  } else if (indices) {
    count = std::min(count, indexCount);
  }

  const DerivedState& derived = Pipeline(lightmapped);
  const auto key = derived.key | (topologyType << keyTopologyShift);
  CountDraw(vertexCount, topologyType ? 0 : (topology == TOPOLOGY_TRIANGLESTRIP ? count - 2 : count / 3));
  SubmitDraw(topology, count, vertices, vertexCount, stride, indices, key, derived.constants);
}

// DrawQueues holds the device lock for these scene-only fast paths.
static AlphaSprites alphaSprites;
static HMODULE alphaSpritesOwner;

void RendererCore_SetAlphaSprites(AlphaSprites draw) {
  alphaSprites = draw;
  alphaSpritesOwner = CallerCore(_ReturnAddress());
}

void ForgetAlphaSpritesOf(HMODULE owner) {
  if (alphaSpritesOwner != owner) return;
  alphaSprites = nullptr;
  alphaSpritesOwner = nullptr;
}

bool RenderDevice::DrawAlphaSprites(const SpriteSource* sprites, UINT count) {
  // RendererDX12's (it casts `fast` to its device): native renderers have extensions too, for world callbacks.
  if (!extensions || native || !alphaSprites || m_lost || Target() || state.textureStage[1][TSS_COLOROP] != STAGEOP_DISABLE)
    return false;
  const auto& derived = Pipeline(false);
  if (!alphaSprites(fast, sprites, count, derived.key, derived.constants)) return false;
  CountDraw(count * 4, count * 2);
  CountDraw(count * 4, count * 2);
  return true;
}

bool RenderDevice::DrawSprites(SpriteQuad* quads, UINT count) {
  if (m_lost || Target() || state.textureStage[1][TSS_COLOROP] != STAGEOP_DISABLE) return false;
  const auto& derived = Pipeline(false);
  if (const unsigned filter = MagnifySprites(quads, count, derived.key, derived.constants)) {
    DrawConstants constants = derived.constants;
    constants.address[0] |= filter << MagnifyShift;
    if (!fast->Sprites(quads, count, derived.key, constants)) return false;
  } else if (!fast->Sprites(quads, count, derived.key, derived.constants)) return false;
  if (native) NativeGameDraw(extensions);
  CountDraw(count * 4, count * 2);
  return true;
}

const RenderDevice::DerivedState& RenderDevice::Pipeline(bool lightmapped) {
  GpuResource* output = Target();
  const bool textureTarget = output != nullptr;
  const GpuResource scene{width, height};
  const GpuResource& target = output ? *output : scene;
  DerivedState& derived = m_derived;
  if (!m_optimized || derived.version != state.version || derived.target != output || derived.lightmapped != lightmapped ||
      derived.targetWidth != target.width || derived.targetHeight != target.height) {
    derived.version = state.version;
    derived.target = output;
    derived.targetWidth = target.width;
    derived.targetHeight = target.height;
    derived.lightmapped = lightmapped;
    DeriveState(derived, target, textureTarget, lightmapped);
  }
  return derived;
}

void RenderDevice::DeriveState(DerivedState& derived, const GpuResource& target, bool textureTarget, bool lightmapped) {
  const DWORD* rs = state.render;
  std::uint32_t key = (rs[RS_CULLMODE] & 3) << keyCullShift;
  if (rs[RS_ALPHABLENDENABLE]) {
    key |= keyBlend | ((rs[RS_SRCBLEND] & 15) << keySrcShift) | ((rs[RS_DESTBLEND] & 15) << keyDstShift) | ((rs[RS_BLENDOP] & 7) << keyOpShift);
  }
  if (!textureTarget && rs[RS_ZENABLE]) {
    key |= keyZEnable | ((rs[RS_ZFUNC] & 15) << keyZFuncShift);
    if (rs[RS_ZWRITEENABLE]) {
      key |= keyZWrite;
    }
  }
  if (lightmapped) key |= keyLightmapped;
  if (textureTarget) key |= keyTextureTarget;
  derived.key = key;

  DrawConstants& constants = derived.constants;
  constants.targetWidth = float(target.width);
  constants.targetHeight = float(target.height);
  for (UINT stage = 0; stage < 2; ++stage) {
    const DWORD* ts = state.textureStage[stage];
    const DWORD* ss = state.sampler[stage];
    constants.stage[stage][0] = ts[TSS_COLOROP];
    constants.stage[stage][1] = ts[TSS_COLORARG1];
    constants.stage[stage][2] = ts[TSS_COLORARG2];
    constants.stage[stage][3] = ts[TSS_ALPHAOP];
    constants.stage[stage][4] = ts[TSS_ALPHAARG1];
    constants.stage[stage][5] = ts[TSS_ALPHAARG2];
    const bool linearFilter = ss[SAMP_MAGFILTER] >= FILTER_LINEAR || ss[SAMP_MINFILTER] >= FILTER_LINEAR;
    constants.address[stage] = (ss[SAMP_ADDRESSU] & 0xFF) | (linearFilter ? 0x100u : 0u);
    constants.coordinate[stage] = lightmapped ? (ts[TSS_TEXCOORDINDEX] & 1) : 0;
  }
  constants.alphaTest = rs[RS_ALPHATESTENABLE] ? 1 : 0;
  constants.alphaFunction = rs[RS_ALPHAFUNC];
  constants.alphaReference = rs[RS_ALPHAREF] & 0xFF;
  constants.fog = ((rs[RS_FOGENABLE] && rs[RS_FOGTABLEMODE] == FOGMODE_NONE) ? 1u : 0u) | (rs[RS_SPECULARENABLE] ? 2u : 0u);
  constants.fogColor = rs[RS_FOGCOLOR];
  constants.textureFactor = rs[RS_TEXTUREFACTOR];
}

// NativeWorld.cpp: the queues' world callbacks for a driver that offers them, else null.
RenderExtensions* MakeNativeWorldExtensions(RenderDevice& owner, NativeDevice* driver);
void ForgetNativeWorld(RenderDevice& owner);

namespace {
  class NativeRenderer final : public RenderDevice {
  public:
    explicit NativeRenderer(NativeDevice* driver) : m_driver(driver) { native = driver; }
    ~NativeRenderer() override {
      ForgetNativeWorld(*this);
      if (m_scaling) m_scaling->Release();
      m_driver.reset();
    }
    HRESULT Initialize(HWND handle, UINT w, UINT h, const char* display, bool uncapped) override {
      window = handle;
      width = w;
      height = h;
      m_uncapped = uncapped;
      native->fastEnabled = fastEnabled;
      const HRESULT result = native->Initialize(handle, w, h, display, uncapped);
      if (SUCCEEDED(result)) {
        fast = native->fast;
        m_world.reset(MakeNativeWorldExtensions(*this, native));
        extensions = m_world.get();
        if (auto* passes = dynamic_cast<ScalePasses*>(native)) {
          if (m_scaling) m_scaling->Redraw();
          else m_scaling = std::make_unique<SpriteScaling>(*passes);
          m_scaling->BeginFrame();
        }
      }
      return result;
    }
    HRESULT Resize(UINT w, UINT h) override {
      auto lock = HoldLock();
      if (!w || !h) return E_INVALIDARG;
      const HRESULT result = native->Resize(w, h);
      if (SUCCEEDED(result)) {
        width = w;
        height = h;
      }
      return result;
    }
    HRESULT Present() override {
      auto lock = HoldLock();
      const HRESULT result = native->Present(m_uncapped);
      if (m_scaling) m_scaling->BeginFrame();
      return result;
    }
    void Clear(bool color, bool depth, DWORD argb) override {
      auto lock = HoldLock();
      native->Clear(m_target, color, depth, argb);
    }
    GpuResource* Target() override { return m_target; }
    void SetRenderTarget(GpuResource* target) override {
      auto lock = HoldLock();
      m_target = target;
    }
    void SubmitDraw(DrawTopology topology, UINT count, const void* vertices, UINT vertexCount, UINT stride,
                    const std::uint16_t* indices, std::uint32_t key, const DrawConstants& constants) override {
      GpuResource* const first = state.textures[0];
      GpuResource* second = state.textures[1];
      unsigned filter = m_scaling && first && !first->renderTarget ? m_scaling->Filter(RendererCore_CurrentStage(), key) : MagnifyNone;
      if (filter == MagnifySharp && constants.stage[1][0] <= 1)
        if (GpuResource* page = m_scaling->Page(*first)) {
          second = page;
          filter = MagnifyScaled;
        }
      NativeGameDraw(extensions);
      if (!filter)
        return native->Draw(m_target, topology, count, vertices, vertexCount, stride, indices, key, constants, first, second);
      DrawConstants filtered = constants;
      filtered.address[0] |= filter << MagnifyShift;
      native->Draw(m_target, topology, count, vertices, vertexCount, stride, indices, key, filtered, first, second);
    }
    unsigned MagnifySprites(SpriteQuad* quads, UINT count, std::uint32_t key, const DrawConstants&) override {
      const unsigned filter = m_scaling ? m_scaling->Filter(RendererCore_CurrentStage(), key) : MagnifyNone;
      if (filter != MagnifySharp || !m_scaling->Enlarging()) return filter;
      // A quad without a page keeps its own texture there, which the shader draws sharp bilinear.
      const GpuResource* last = nullptr;
      GpuResource* page = nullptr;
      for (UINT i = 0; i < count; ++i) {
        GpuResource* const texture = quads[i].texture;
        if (texture != last) {
          last = texture;
          page = texture ? m_scaling->Page(*texture) : nullptr;
          if (!page) page = texture;
        }
        quads[i].enlarged = page;
      }
      return MagnifyScaled;
    }
    void Blit(GpuResource& source, const RECT& from, const RECT& to) override {
      auto lock = HoldLock();
      native->Blit(source, from, to);
    }
    GpuResource* AllocateTexture(UINT w, UINT h, bool target) override {
      auto lock = HoldLock();
      auto texture = std::make_unique<GpuResource>();
      texture->width = w;
      texture->height = h;
      texture->renderTarget = target;
      if (!native->CreateTexture(*texture, target)) return nullptr;
      TextureCreated(w, h);
      return texture.release();
    }
    void RetireTexture(const void*, GpuResource* texture) override {
      auto lock = HoldLock();
      if (texture == m_target) m_target = nullptr;
      for (auto& bound : state.textures) if (bound == texture) bound = nullptr;
      TextureRetired(texture->width, texture->height);
      if (m_scaling) m_scaling->Retired(*texture);
      native->ReleaseTexture(*texture);
      delete texture;
    }
    void UploadTexture(GpuResource& texture, const std::uint32_t* pixels, UINT pitch, UINT x, UINT y, UINT w, UINT h) override {
      auto lock = HoldLock();
      if (w && h) {
        CountUpload(w, h);
        if (m_scaling) m_scaling->Changed(texture);
        native->UploadTexture(texture, pixels, pitch, x, y, w, h);
      }
    }
    std::vector<std::uint32_t> ReadScene() override {
      auto lock = HoldLock();
      return native->ReadScene();
    }
    void WriteScene(const std::uint32_t* pixels) override {
      auto lock = HoldLock();
      native->WriteScene(pixels);
    }
  private:
    std::unique_ptr<RenderExtensions, decltype(&DeleteNativeWorld)> m_world{nullptr, DeleteNativeWorld};
    std::unique_ptr<NativeDevice> m_driver;
    std::unique_ptr<SpriteScaling> m_scaling;  // for a driver that runs its passes
    GpuResource* m_target = nullptr;
    bool m_uncapped = false;
  };
}

RenderDevice* WrapNativeDevice(NativeDevice* driver) {
  return new NativeRenderer(driver);
}
