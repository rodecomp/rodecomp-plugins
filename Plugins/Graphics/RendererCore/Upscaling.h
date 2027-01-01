#pragma once
// Magnified sprites and scenery, for every renderer: which draws are filtered, and the enlarged copies of sprite pages.
// A renderer only runs shader passes (ScalePasses) and samples with the filter it is given.
#include "FrameStats.h"
#include "NativeDevice.h"
#include <unordered_map>

// Bits 16 and up of DrawConstants::address[0], read by the pixel shaders.
enum MagnifyFilter : unsigned {
  MagnifyNone,
  MagnifySharp,    // sharp bilinear
  MagnifySmooth,   // Catmull-Rom
  MagnifyScaled,   // an enlarged page: three texels per original one, the centre of each block is the original texel
};
inline constexpr unsigned MagnifyShift = 16;

// What RendererCore_SetMagnification asked for. Any thread.
struct Magnification {
  bool sprites, world;
  SpriteScaler scaler;
};
Magnification CurrentMagnification();
// The filter of a draw in this stage, before looking for an enlarged page.
MagnifyFilter MagnifyStage(const Magnification& settings, RendererStage stage, bool depthTest);

enum class ScalePass : unsigned { XbrCorners, XbrOutput, Metric, Strength, Junctions, Tags, ScaleOutput, Count };

struct ScalePasses {
  virtual ~ScalePasses() = default;
  // Builds the passes of this scaler; called again for every page until it succeeds or the cache gives up.
  virtual bool PrepareScaler(SpriteScaler scaler) = 0;
  // Room to record this many passes now. False leaves the page as it is for this draw.
  virtual bool RoomForPasses(unsigned) { return true; }
  virtual GpuResource* CreateScaleTarget(UINT width, UINT height) = 0;
  virtual void ReleaseScaleTarget(GpuResource* texture) = 0;
  // Fills the upper left width x height texels of `output`. `source` is the size of the page that is enlarged.
  virtual void RunScalePass(ScalePass pass, GpuResource& input, GpuResource& second, GpuResource& output,
                            UINT width, UINT height, UINT sourceWidth, UINT sourceHeight) = 0;
};

// Drawing thread, under the device lock.
class SpriteScaling {
public:
  explicit SpriteScaling(ScalePasses& passes) : m_passes(passes) {}
  SpriteScaling(const SpriteScaling&) = delete;
  SpriteScaling& operator=(const SpriteScaling&) = delete;
  // Takes over changed settings and drops pages not drawn for a while.
  RENDERERCORE_API void BeginFrame();
  bool Sprites() const { return m_sprites; }
  bool World() const { return m_world; }
  // Pages are enlarged by xBRZ or ScaleFX, not filtered while drawing.
  bool Enlarging() const { return m_scaler != SpriteScaler::Sharp; }
  // The filter of a draw in this stage, before looking for an enlarged page.
  RENDERERCORE_API MagnifyFilter Filter(RendererStage stage, std::uint32_t key) const;
  // The enlarged copy of a page, made or refreshed when needed; null when it has to be drawn as it is.
  RENDERERCORE_API GpuResource* Page(GpuResource& source);
  RENDERERCORE_API void Changed(const GpuResource& source);   // its pixels
  RENDERERCORE_API void Retired(const GpuResource& source);
  RENDERERCORE_API void Release();                            // everything, while the device still works
  RENDERERCORE_API void Redraw();                             // the textures were made again and only the game's have their pixels

private:
  struct Entry { GpuResource* image; unsigned lastFrame; bool dirty; };
  void Drop(Entry& entry);
  ScalePasses& m_passes;
  std::unordered_map<const GpuResource*, Entry> m_pages;
  GpuResource* m_work[3] = {};
  unsigned long long m_bytes = 0;
  unsigned m_frame = 0;
  SpriteScaler m_scaler = SpriteScaler::Sharp;
  bool m_sprites = false, m_world = false, m_failed = false;
};
