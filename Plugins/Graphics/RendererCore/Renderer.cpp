#include "Renderer.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMgr.h"
#include "Contents/World/World.h"
#include "Render/Primitives/LightmappedPrimitive.h"
#include "Render/Primitives/RenderPrimitive.h"
#include "Render/Primitives/TextureQuad.h"
#include "Render/Primitives/UIRPData.h"
#include "Render/Textures/TextureCache.h"
#include "Resource/Bitmap/BitmapResource.h"
#include "Resource/Bitmap/TextureNames.h"
#include "UI/Window/UIWindowMgr.h"
#include "Contents/Configuration/ServiceOptions.h"
#include "UI/GameSettings/TalkType.h"

#include "RendererCoreApi.h"

#include "FrameStats.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <cstdio>
#include <functional>
#include <memory>
#include <new>
#include <timeapi.h>

namespace {
  DWORD FtoDW(float value) {
    return std::bit_cast<DWORD>(value);
  }

  class ScreenshotOverlay : public UIRPData {
  public:
    const std::list<RenderCommand*>& Primitives() const {
      return this->m_primitives;
    }
  };

  UINT PrimitiveCount(PrimitiveKind type, UINT count) {
    switch (type) {
      case PRIM_POINTLIST: return count;
      case PRIM_LINELIST: return count / 2;
      case PRIM_LINESTRIP: return count ? count - 1 : 0;
      case PRIM_TRIANGLESTRIP:
      case PRIM_TRIANGLEFAN: return count > 2 ? count - 2 : 0;
      default: return count / 3;
    }
  }

  // 24-bit bottom-up BMP of rows x rectangle, as D3DXSaveSurfaceToFile(D3DXIFF_BMP).
  bool WriteBitmap(const char* filename, const std::uint32_t* pixels, UINT pitch, const RECT& area) {
    const LONG width = area.right - area.left;
    const LONG height = area.bottom - area.top;
    const DWORD rowSize = (static_cast<DWORD>(width) * 3 + 3) & ~3u;
    std::FILE* file = core::CreatePicture(filename);
    if (!file) {
      return false;
    }

    BITMAPFILEHEADER header{};
    header.bfType = 0x4D42;
    header.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    header.bfSize = header.bfOffBits + rowSize * height;
    BITMAPINFOHEADER information{};
    information.biSize = sizeof(information);
    information.biWidth = width;
    information.biHeight = height;
    information.biPlanes = 1;
    information.biBitCount = 24;
    information.biCompression = BI_RGB;
    information.biSizeImage = rowSize * height;
    bool written = std::fwrite(&header, sizeof(header), 1, file) == 1 && std::fwrite(&information, sizeof(information), 1, file) == 1;

    std::vector<std::uint8_t> row(rowSize, 0);
    for (LONG y = height - 1; written && y >= 0; --y) {
      const std::uint32_t* source = pixels + static_cast<std::size_t>(area.top + y) * pitch + area.left;
      for (LONG x = 0; x < width; ++x) {
        row[x * 3 + 0] = static_cast<std::uint8_t>(source[x]);
        row[x * 3 + 1] = static_cast<std::uint8_t>(source[x] >> 8);
        row[x * 3 + 2] = static_cast<std::uint8_t>(source[x] >> 16);
      }
      written = std::fwrite(row.data(), rowSize, 1, file) == 1;
    }

    return std::fclose(file) == 0 && written;
  }

}

void PluginRenderer::SetCamera(const float*, const float*, const float*) {
}

// DX9 sets fixed-function light 0, which pre-transformed (XYZRHW) vertices never use.
void PluginRenderer::SetLighting(const float*, const float*, const float*) {
}

void PluginRenderer::SetClearColor(unsigned color) {
  this->clearColor = color;
}

float PluginRenderer::FPS() const {
  return this->fps;
}

void PluginRenderer::Clear(int clearColor) {
  this->device->Clear(clearColor != 0, true, 0xFF000000u);
}

void PluginRenderer::ClearWorld() {
  unsigned color = this->clearColor;
  if (this->fog.enabled == 1 && static_cast<CGameMode*>(g_modeMgr.GetGameMode())->scene->backgroundFog == 1) {
    color = this->BlendColor(this->clearColor, g_worldOverlayColor);
  }

  this->device->Clear(true, true, color);
}

void PluginRenderer::Draw(
  PrimitiveKind type, const void* vertices, int vertexCount, UINT stride, const std::uint16_t* indices, UINT indexCount, bool lightmapped
) {
  if (indexCount) {
    this->device->Draw(type, PrimitiveCount(type, indexCount), vertices, vertexCount, stride, indices, indexCount, lightmapped);
  } else {
    this->device->Draw(type, PrimitiveCount(type, vertexCount), vertices, vertexCount, stride, nullptr, 0, lightmapped);
  }
}

void PluginRenderer::DrawPrimitive(RenderCommand* primitive) {
  // A draw the game makes outside the queues reads its memory now: on the render thread, waited for.
  if (this->device->Deferring()) {
    this->device->extensions->SyncCall([&] { this->DrawPrimitive(primitive); });
    return;
  }
  if (primitive->vertexCount <= 0 || (device->extensions && device->extensions->RunDrawCallbacks(primitive))) {
    return;
  }

  this->Draw(
    static_cast<PrimitiveKind>(primitive->primitiveType), primitive->vertices, primitive->vertexCount, sizeof(RenderVertex), primitive->indices,
    primitive->indexCount, false
  );
}

void PluginRenderer::DrawLightmapped(const LightmappedCommand* primitive) {
  if (this->device->Deferring()) {
    this->device->extensions->SyncCall([&] { this->DrawLightmapped(primitive); });
    return;
  }
  if (primitive->vertexCount <= 0) {
    return;
  }

  this->Draw(
    static_cast<PrimitiveKind>(primitive->primitiveType), primitive->vertices, primitive->vertexCount, sizeof(LightmappedVertex),
    primitive->indices, primitive->indexCount, true
  );
}

void PluginRenderer::DrawLightmappedPrimitive(LightmappedPrimitive* primitive) {
  this->DrawLightmapped(primitive);
}

void PluginRenderer::DrawMultiTexturePrimitive(LightmappedCommand* primitive) {
  this->DrawLightmapped(primitive);
}

void PluginRenderer::SetFog(int enabled) {
  // Fog is computed per vertex from the specular alpha in the shader, which D3DPRASTERCAPS_FOGVERTEX reports.
  this->fog.dirty = 1;
  this->fog.supported = 1;
  this->fog.enabled = enabled;
  g_fogRange = 1;
  g_fogVertexMode = FOGMODE_LINEAR;
}

// DX9 also sets world/view/projection transforms, which have no effect on pre-transformed vertices.
// The fog as CaptureState read it from the game when the frame was queued.
void PluginRenderer::ApplyFog() {
  const PluginFrameQueues& q = *this->m_queues;
  if (q.fogDirty) {
    this->device->state.SetRenderState(RS_FOGCOLOR, q.fogColor);
    this->device->state.SetRenderState(RS_RANGEFOGENABLE, q.fogRange);
    this->device->state.SetRenderState(RS_FOGSTART, FtoDW(q.fogStart));
    this->device->state.SetRenderState(RS_FOGEND, FtoDW(q.fogEnd));
    this->device->state.SetRenderState(RS_FOGDENSITY, FtoDW(q.fogDensity));
    this->device->state.SetRenderState(RS_FOGTABLEMODE, FOGMODE_NONE);
    this->device->state.SetRenderState(RS_FOGVERTEXMODE, q.fogVertexMode);
  }

  this->device->state.SetRenderState(RS_FOGENABLE, q.fogEnabled);
}

void PluginRenderer::CaptureState(PluginFrameQueues& q) {
  BuildTimer timer(RendererBuildCapture);
  q.fogDirty = this->fog.dirty == 1;
  if (q.fogDirty) {
    q.fogStart = g_depthStart * 1490.0f + 10.0f;
    q.fogEnd = g_depthEnd * 1490.0f + 10.0f;
    q.fogColor = g_worldOverlayColor;
    q.fogRange = g_fogRange;
    q.fogDensity = g_fogDensity;
    q.fogVertexMode = g_fogVertexMode;
    this->fog.dirty = 0;
  }
  q.fogEnabled = this->fog.enabled;
  q.twoPass = this->twoPass;
  q.lightmapOn = g_serviceOptions.Get(TT_LIGHTMAP_ON_OFF) != 0;
  q.multitexture = g_multitexture;
  q.sequence = this->m_sequence++;
  this->CaptureWorld(q);
}

void SwapQueues(CRenderer& game, PluginFrameQueues& q) {
  game.opaqueQueue.swap(q.opaque);
  game.preOpaqueQueue.swap(q.preOpaque);
  game.postOpaqueQueue.swap(q.postOpaque);
  game.secondaryOpaqueQueue.swap(q.secondaryOpaque);
  game.customBlendQueue.swap(q.customBlend);
  game.floorCustomBlendQueue.swap(q.topmostCustomBlend);
  game.depthSortedAlphaQueue.swap(q.depthSortedAlpha);
  game.alphaTestedQueue.swap(q.alphaTested);
  game.noDepthAlphaQueue.swap(q.noDepthAlpha);
  game.alphaQueue.swap(q.alpha);
  game.secondaryAlphaQueue.swap(q.secondaryAlpha);
  game.depthSortedAdditiveQueue.swap(q.depthSortedAdditive);
  game.additiveQueue.swap(q.additive);
  game.noDepthAdditiveQueue.swap(q.noDepthAdditive);
  game.floorAlphaQueue.swap(q.topmostAlpha);
  game.highAlphaRefQueue.swap(q.highAlphaRef);
  game.noDepthCustomBlendQueue.swap(q.noDepthCustomBlend);
  game.multiTextureQueue.swap(q.auxiliary);
}

PluginFrameQueues::~PluginFrameQueues() {
  // The vertex pool's blocks are the game's type: deleted as RenderVertexPool deletes them.
  for (auto* block : this->vertexActive) delete block;
}

// RenderThread off: the game's own queues are drawn here, as before (swapped in and back for ClearFrame). On: they
// are moved into a frame packet (Snapshot), which the render thread draws while the game builds the next.
bool PluginRenderer::Draw() {
  if (this->DrawOnThread()) return true;
  RenderDevice* const device = this->device;
  auto* ext = device->extensions;
  PluginFrameQueues& q = this->m_direct;
  this->CaptureState(q);
  SwapQueues(*this, q);
  this->lightmappedFirst.swap(q.lightmapped);
  if (ext) ext->Publish(q.sequence);
  WorldPublished();
  device->state.Begin();
  if (ext) ext->drawing = {true, q.sequence, nullptr, nullptr, nullptr};
  this->DrawQueues(q);
  effects.Reset();
  replayWorld.reset();
  if (ext) {
    ext->drawing.active = false;
    ext->FrameDrawn(q.sequence);
  }
  this->m_queues = nullptr;
  SwapQueues(*this, q);
  this->lightmappedFirst.swap(q.lightmapped);
  this->ClearFrame();
  device->state.End();
  return true;
}

void PluginRenderer::Present(bool) {
  this->BeforePresent();
  ++this->frame;
  ++this->frames;
  const unsigned now = timeGetTime();
  const unsigned elapsed = now - this->lastTick;

  if (elapsed >= 1000) {
    const unsigned count = this->frames;
    this->frames = 0;
    this->lastTick = now;
    this->fps = static_cast<float>(count) / (static_cast<float>(elapsed) / 1000.0f);
  }

  static constexpr char source[] = "Renderer.cpp";
  g_renderDiagnostic.line = __LINE__;
  g_renderDiagnostic.file = source;
  this->PresentFrame();
  g_renderDiagnostic.line = __LINE__;
  g_renderDiagnostic.file = source;
}

void PluginRenderer::CaptureBackBuffer() {
  this->m_captured = this->device->ReadScene();
}

void PluginRenderer::RestoreBackBuffer() {
  if (this->m_captured.size() != static_cast<std::size_t>(this->device->width) * this->device->height) {
    this->m_captured.clear();
    return;
  }

  this->device->WriteScene(this->m_captured.data());
}

bool PluginRenderer::RenderToTexture(int width, int height, const std::list<RenderCommand*>& primitives, CTexture*& texture) {
  // Draws the game's commands as they are now: on the render thread after every frame queued so far, waited for.
  if (this->device->Deferring()) {
    bool drawn = false;
    this->device->extensions->SyncCall([&] { drawn = this->RenderToTexture(width, height, primitives, texture); });
    return drawn;
  }
  PluginTexture* target;
  if (texture) {
    target = static_cast<PluginTexture*>(texture);
  } else {
    target = new (std::nothrow) PluginTexture(*this->device);
    if (!target) {
      return false;
    }

    if (!target->CreateRenderTarget(width, height)) {
      delete target;
      return false;
    }

    texture = target;
  }

  GpuResource* resource = target->Resource();
  if (!resource) {
    return false;
  }

  this->device->SetRenderTarget(resource);
  {
    ScopedDeviceStateDX12 restore(this->device->state);
    this->device->state.SetRenderState(RS_ZENABLE, DEPTH_FALSE);
    this->device->state.SetRenderState(RS_FOGENABLE, 0);
    this->device->state.SetRenderState(RS_ALPHAREF, 1);
    this->device->state.SetRenderState(RS_ALPHATESTENABLE, 1);
    this->device->state.SetRenderState(RS_ALPHABLENDENABLE, 1);
    this->device->Clear(true, false, 0);

    for (const auto& primitive : primitives) {
      this->device->state.SetTexture(0, this->Texture(primitive->texture));
      this->DrawPrimitive(primitive);
    }
  }
  this->device->SetRenderTarget(nullptr);

  return true;
}

bool PluginRenderer::SaveScreenshot(const char* filename, int format, CTexture* overlay, const tagRECT* rectangle) {
  // The overlay is drawn onto the last frame: on the render thread once every frame queued so far is drawn.
  if (this->device->Deferring()) {
    bool saved = false;
    this->device->extensions->SyncCall([&] { saved = this->SaveScreenshot(filename, format, overlay, rectangle); });
    return saved;
  }
  if (overlay) {
    unsigned x = rectangle ? static_cast<unsigned>(rectangle->right) : this->device->width;
    unsigned y = rectangle ? static_cast<unsigned>(rectangle->bottom) : this->device->height;
    x -= overlay->Width();
    y -= overlay->Height();
    ScreenshotOverlay drawing;
    drawing.Draw(x, y, overlay, 0xFFFFFFFFu, 0, 0, false);

    this->device->state.Begin();
    {
      ScopedDeviceStateDX12 restore(this->device->state);
      this->device->state.SetRenderState(RS_ZENABLE, DEPTH_FALSE);
      this->device->state.SetRenderState(RS_FOGENABLE, 0);
      this->device->state.SetRenderState(RS_ALPHAREF, 1);
      this->device->state.SetRenderState(RS_ALPHATESTENABLE, 1);
      this->device->state.SetRenderState(RS_ALPHABLENDENABLE, 1);

      for (RenderCommand* command : drawing.Primitives()) {
        this->device->state.SetTexture(0, this->Texture(command->texture));
        this->DrawPrimitive(command);
      }
    }
    this->device->state.End();
  }

  const std::vector<std::uint32_t> pixels = this->device->ReadScene();
  const LONG width = static_cast<LONG>(this->device->width);
  const LONG height = static_cast<LONG>(this->device->height);
  if (pixels.size() != static_cast<std::size_t>(width) * height) {
    return false;
  }

  RECT area = rectangle ? *rectangle : RECT{0, 0, width, height};
  area.left = std::clamp<LONG>(area.left, 0, width);
  area.top = std::clamp<LONG>(area.top, 0, height);
  area.right = std::clamp<LONG>(area.right, area.left, width);
  area.bottom = std::clamp<LONG>(area.bottom, area.top, height);
  if (area.right == area.left || area.bottom == area.top) {
    return false;
  }

  // D3DXIFF_BMP = 0, D3DXIFF_JPG = 1.
  return format == 1 ? core::WriteJpeg(filename, pixels.data(), width, area) : WriteBitmap(filename, pixels.data(), width, area);
}

bool PluginRenderer::SaveBitmapResource(const char* filename, int format, CBitmapRes* bitmap) {
  CTexture* overlay = nullptr;

  if (bitmap) {
    const auto& image = bitmap->image;
    overlay = g_texMgr.CreateFromPixels(image.width, image.height, image.pixels, image.alpha != 0, 0, false, false, false);
  }

  const bool saved = this->SaveScreenshot(filename, format, overlay, nullptr);
  delete overlay;
  return saved;
}

int PluginRenderer::SaveBitmap(const char* filename, CBitmapRes* overlay) {
  return this->SaveBitmapResource(filename, 0, overlay);
}

int PluginRenderer::SaveJpeg(const char* filename, CBitmapRes* overlay) {
  return this->SaveBitmapResource(filename, 1, overlay);
}

void PluginRenderer::DrawFPS() {
}

bool PluginRenderer::SaveScreenshotWithLogo(std::string filename) {
  CTexture* overlay = g_texMgr.Load(ResolveUiFileName("scr_logo.bmp"), 0, false, true, false);

  return this->SaveScreenshot(filename.c_str(), 1, overlay, nullptr);
}

int PluginRenderer::LockBackBuffer() {
  this->m_lockedBackBuffer = this->device->ReadScene();
  if (this->m_lockedBackBuffer.empty()) {
    return 0;
  }

  this->backBuffer.pixels = this->m_lockedBackBuffer.data();
  this->backBuffer.pitch = static_cast<int>(this->device->width * 4);
  this->backBuffer.bitsPerPixel = 32;
  return 1;
}

void PluginRenderer::UnlockBackBuffer() {
  if (this->m_lockedBackBuffer.empty()) {
    return;
  }

  this->device->WriteScene(this->m_lockedBackBuffer.data());
  this->m_lockedBackBuffer.clear();
  this->backBuffer.pixels = nullptr;
}
