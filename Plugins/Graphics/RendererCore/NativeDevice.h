#pragma once
#include <windows.h>
#include <cstdint>
#include <memory>
#include <vector>

#include "DrawStates.h"
#include "RendererCoreApi.h"

// Packed by RenderDevice::DeriveState for all three pipeline implementations.
inline constexpr std::uint32_t keySrcShift = 0;
inline constexpr std::uint32_t keyDstShift = 4;
inline constexpr std::uint32_t keyOpShift = 8;
inline constexpr std::uint32_t keyBlend = 1u << 11;
inline constexpr std::uint32_t keyZEnable = 1u << 12;
inline constexpr std::uint32_t keyZWrite = 1u << 13;
inline constexpr std::uint32_t keyZFuncShift = 14;
inline constexpr std::uint32_t keyCullShift = 18;
inline constexpr std::uint32_t keyTopologyShift = 20;
inline constexpr std::uint32_t keyLightmapped = 1u << 22;
inline constexpr std::uint32_t keyTextureTarget = 1u << 24;

// DX9's X8R8G8B8 scene reads as opaque. Holy Shield uses SRCALPHA/DESTALPHA
// for additive light, independent of alpha written by earlier draws.
inline DWORD OpaqueBlend(DWORD blend, bool textureTarget) {
  if (!textureTarget) {
    if (blend == BLEND_DESTALPHA) return BLEND_ONE;
    if (blend == BLEND_INVDESTALPHA || blend == BLEND_SRCALPHASAT) return BLEND_ZERO;
  }
  return blend;
}

struct GpuResource {
  UINT width = 0, height = 0;
  void* native = nullptr;
  bool renderTarget = false;
};

struct DrawConstants {
  float targetWidth;
  float targetHeight;
  std::uint32_t stage[2][6];
  std::uint32_t address[2];
  std::uint32_t coordinate[2];
  std::uint32_t alphaTest;
  std::uint32_t alphaFunction;
  std::uint32_t alphaReference;
  std::uint32_t fog;
  std::uint32_t fogColor;
  std::uint32_t textureFactor;
};
static_assert(sizeof(DrawConstants) == 96);

// One submission interface for the game's transformed vertices, two texture stages and BGRA surfaces.
struct FastDraw;
struct NativeDevice {
  FastDraw* fast = nullptr;
  bool fastEnabled = false;
  virtual ~NativeDevice() = default;
  // GL binds its thread-local context once for an entire queue pass under the device lock.
  struct QueueContext {
    void* data[2] = {};
    void (*restore)(void**) = nullptr;
    ~QueueContext() { if (restore) restore(data); }
  };
  virtual void BindQueueContext(QueueContext&) {}
  virtual HRESULT Initialize(HWND window, UINT width, UINT height, const char* displayDevice, bool uncapped) = 0;
  virtual HRESULT Resize(UINT width, UINT height) = 0;
  virtual HRESULT Present(bool uncapped) = 0;
  virtual bool Flush() = 0;
  virtual bool CreateTexture(GpuResource& texture, bool renderTarget) = 0;
  virtual void ReleaseTexture(GpuResource& texture) = 0;
  virtual void UploadTexture(GpuResource& texture, const std::uint32_t* pixels, UINT pitchPixels, UINT x, UINT y, UINT width, UINT height) = 0;
  virtual void CopyTexture(GpuResource& destination, GpuResource& source) = 0;
  virtual std::vector<std::uint32_t> ReadScene() = 0;
  virtual void WriteScene(const std::uint32_t* pixels) = 0;
  virtual void Blit(GpuResource& source, const RECT& from, const RECT& to) = 0;
  virtual void Clear(GpuResource* target, bool color, bool depth, DWORD argb) = 0;
  virtual void Draw(GpuResource* target, DrawTopology topology, UINT count, const void* vertices, UINT vertexCount,
                    UINT stride, const std::uint16_t* indices, std::uint32_t key, const DrawConstants& constants,
                    GpuResource* texture0, GpuResource* texture1) = 0;
};

RENDERERCORE_API RenderDevice* WrapNativeDevice(NativeDevice* driver);
