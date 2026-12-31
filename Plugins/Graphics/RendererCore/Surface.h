#ifndef RAGEXE_PLUGIN_RENDERERCORE_SURFACE_H
#define RAGEXE_PLUGIN_RENDERERCORE_SURFACE_H

#include "Render/Textures/Surface.h"

#include "RenderDevice.h"

#include <cstdint>
#include <memory>
#include <vector>

// CSurfaceDX9's two kinds: an off-screen X8R8G8B8 surface (CPU pixels mirrored in a GPU texture so Draw/Stretch can
// blit it onto the scene), or the back buffer itself (the scene, read back for Lock/GetDC and written on release).
class PluginSurface : public CSurface {
public:
  PluginSurface(RenderDevice& device, int width, int height);
  // The back buffer.
  explicit PluginSurface(RenderDevice& device);
  ~PluginSurface() override;
  std::uint32_t Width() override;
  std::uint32_t Height() override;
  bool Resize(int width, int height) override;
  SurfaceLock Lock() override;
  void Unlock() override;
  bool GetDC(HDC* output) override;
  void ReleaseDC(HDC dc) override;
  void Upload(int x, int y, int width, int height, const std::uint32_t* pixels, int option, int sourceWidth) override;
  void Fill(const RECT* rectangle, std::uint32_t color) override;
  void Draw(int x, int y, int width, int height, std::uint32_t color) override;
  void Stretch(int x, int y, int width, int height) override;

private:
  bool Allocate();
  void Release();
  // Makes m_pixels current (reads the scene for the back buffer).
  bool Acquire();
  // Publishes rectangle of m_pixels to the GPU.
  void Commit(const RECT& rectangle);
  RECT Bounds() const;
  RECT ClipToScene(const RECT& rectangle) const;

  RenderDevice* m_device;
  bool m_backBuffer;
  std::uint32_t m_width = 0;
  std::uint32_t m_height = 0;
  GpuResource* m_gpu = nullptr;  // handed to RenderDevice::RetireTexture on release
  std::vector<std::uint32_t> m_pixels;
  bool m_locked = false;
  std::unique_ptr<core::Canvas> m_canvas;  // while the game holds a DC
};

#endif
