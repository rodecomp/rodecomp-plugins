#include "RenderSystem.h"

#include "Renderer.h"
#include "RendererCoreApi.h"

#include "Render/DX7/RenderSystemDX7.h"

#include <new>

PluginRenderSystem::~PluginRenderSystem() {
  this->PluginRenderSystem::Close();
}

std::int32_t PluginRenderSystem::Backend() {
  return m_backend;
}

HRESULT PluginRenderSystem::Initialize(HWND window) {
  if (!window) {
    return E_INVALIDARG;
  }

  // DeviceOwnerDX9::CreateDevice: the configured mode in fullscreen, the client area in a window.
  this->m_fullscreen = g_configuredFullscreen != 0;
  UINT width = 0, height = 0;
  if (!core::SceneSize(window, this->m_fullscreen, width, height)) return E_FAIL;
  const HRESULT result = m_device->Initialize(window, width, height, g_configuredDeviceName, core::Uncapped());
  if (FAILED(result)) return result;
  m_device->Clear(true, true, 0xFF000000u);
  auto& state = m_device->state;
  // DeviceOwnerDX9::SetInitialStates: the game relies on these instead of the D3D9 defaults.
  state.SetRenderState(RS_CULLMODE, CULL_NONE);
  state.SetRenderState(RS_ZFUNC, CMP_LESSEQUAL);
  state.SetRenderState(RS_ALPHATESTENABLE, 1);
  state.SetRenderState(RS_ALPHAFUNC, CMP_GREATEREQUAL);
  state.SetRenderState(RS_ALPHAREF, 240);
  state.SetRenderState(RS_ZENABLE, DEPTH_TRUE);
  state.SetRenderState(RS_ZWRITEENABLE, 1);
  state.SetRenderState(RS_SRCBLEND, BLEND_SRCALPHA);
  state.SetRenderState(RS_DESTBLEND, BLEND_INVSRCALPHA);
  state.SetTextureStageState(0, TSS_TEXCOORDINDEX, 0);
  state.SetTextureStageState(0, TSS_COLOROP, STAGEOP_MODULATE);
  state.SetTextureStageState(0, TSS_COLORARG1, STAGEARG_TEXTURE);
  state.SetTextureStageState(0, TSS_COLORARG2, STAGEARG_DIFFUSE);
  state.SetTextureStageState(0, TSS_ALPHAOP, STAGEOP_MODULATE);
  state.SetTextureStageState(0, TSS_ALPHAARG1, STAGEARG_TEXTURE);
  state.SetTextureStageState(0, TSS_ALPHAARG2, STAGEARG_DIFFUSE);
  state.SetTextureStageState(1, TSS_TEXCOORDINDEX, 1);
  state.SetTextureStageState(1, TSS_COLORARG1, STAGEARG_TEXTURE);
  state.SetTextureStageState(1, TSS_COLOROP, STAGEOP_DISABLE);
  state.SetTextureStageState(1, TSS_COLORARG2, STAGEARG_CURRENT);
  state.SetTextureStageState(1, TSS_ALPHAOP, STAGEOP_DISABLE);
  for (UINT stage = 0; stage < 2; ++stage) {
    state.SetSamplerState(stage, SAMP_MINFILTER, FILTER_LINEAR);
    state.SetSamplerState(stage, SAMP_MAGFILTER, FILTER_LINEAR);
    state.SetSamplerState(stage, SAMP_MIPFILTER, FILTER_LINEAR);
  }
  state.SetSamplerState(0, SAMP_ADDRESSU, ADDRESS_CLAMP);
  state.SetSamplerState(0, SAMP_ADDRESSV, ADDRESS_CLAMP);
  state.SetSamplerState(1, SAMP_ADDRESSU, ADDRESS_BORDER);
  state.SetSamplerState(1, SAMP_ADDRESSV, ADDRESS_BORDER);
  state.SetSamplerState(1, SAMP_BORDERCOLOR, 0xFF000000u);
  this->RestoreAfterActivation();
  return S_OK;
}

HRESULT PluginRenderSystem::Resize(UINT width, UINT height, bool fullscreen) {
  RendererCore_DropWorldSnapshot();
  const HRESULT result = this->m_device->Resize(width, height);
  if (FAILED(result)) {
    return result;
  }
  this->m_fullscreen = fullscreen;
  // The game's back-buffer surface was sized at creation; the next BackBufferSurface() makes one of the new size.
  this->m_backBuffer = nullptr;
  this->RestoreAfterActivation();
  return S_OK;
}

HRESULT PluginRenderSystem::Close() {
  this->m_defaultTexture.reset();
  this->m_backBuffer = nullptr;
  this->m_device.reset();
  return S_OK;
}

// CRenderSystemDX9 answers presentation.Windowed == 0.
bool PluginRenderSystem::IsFullscreen() {
  return this->m_fullscreen;
}

std::uint32_t PluginRenderSystem::Width() {
  return this->m_device->width;
}

std::uint32_t PluginRenderSystem::Height() {
  return this->m_device->height;
}

CRenderer* PluginRenderSystem::CreateRenderer() {
  auto* renderer = new PluginRenderer(*this->m_device);
  renderer->SetSize(this->PluginRenderSystem::Width(), this->PluginRenderSystem::Height());
  return renderer;
}

void PluginRenderSystem::DestroyRenderer(CRenderer* renderer) {
  delete renderer;
}

CSurface* PluginRenderSystem::CreateSurface(std::uint32_t width, std::uint32_t height) {
  return new (std::nothrow) PluginSurface(*this->m_device, width, height);
}

CTexture* PluginRenderSystem::CreateTexture(std::uint32_t width, std::uint32_t height, std::int32_t format, bool dynamic, bool renderTarget) {
  return new (std::nothrow) PluginTexture(*this->m_device, width, height, format, dynamic, renderTarget);
}

CSurface* PluginRenderSystem::CreateWallpaperSurface(std::uint32_t width, std::uint32_t height) {
  if (width <= MaxTextureDimension && height <= MaxTextureDimension) {
    return this->PluginRenderSystem::CreateTexture(width, height, TextureFormat::A1R5G5B5, false, false);
  }

  return this->PluginRenderSystem::CreateSurface(width, height);
}

CTexture* PluginRenderSystem::DefaultTexture() {
  if (!this->m_defaultTexture) {
    this->m_defaultTexture = std::make_unique<PluginTexture>(*this->m_device);
  }

  return this->m_defaultTexture.get();
}

std::shared_ptr<CSurface> PluginRenderSystem::BackBufferSurface() {
  if (!this->m_backBuffer) {
    this->m_backBuffer = std::make_shared<PluginSurface>(*this->m_device);
  }

  return this->m_backBuffer;
}

// DX9 toggles autogenerated mipmaps; textures here have a single level, sampled as before.
void PluginRenderSystem::UpdateMipmapFiltering() {
}

void PluginRenderSystem::PrepareErrorDialog() {
}

void PluginRenderSystem::EvictManagedTextures() {
}

HRESULT PluginRenderSystem::RestoreAfterActivation() {
  if (this->m_fullscreen && this->m_device->window) {
    core::HoldPointer(this->m_device->window);
  }

  return S_OK;
}

HRESULT PluginRenderSystem::Present(bool) {
  return this->m_device->Present();
}
