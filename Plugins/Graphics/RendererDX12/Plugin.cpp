// Register the DirectX 12 driver with RendererCore. RenderThread permits the queue tuner
// to draw and present on a separate thread while the game prepares the next frame.
// Restart-only: it is a renderer backend owning the DirectX 12 device the game draws with.
#include "RoPlugin.h"
#include "RendererDX12Api.h"

namespace {
  constexpr const char* kName = "RendererDX12";
  unsigned g_presentationRate;
  RenderDevice* CreateDevice() {
    auto* device = new DeviceDX12;
    device->SetPresentationRate(g_presentationRate);
    return device;
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  SetLogDX12(host->Log);
  if (host->version >= 6 && host->SettingInt) g_presentationRate = unsigned(host->SettingInt(kName, "PresentationRate"));
  if (host->version >= 6 && host->SettingBool(kName, "RenderThread")) {
    SetRenderThreadDX12(true);
    host->Log("%s: separate render thread enabled", kName);
  }
  if (!RendererCore_Register(BackendDX12, "DirectX 12", &CreateDevice)) return false;
  RendererCore_SetWorldDrawCheck(WorldDrawSafeDX12);
  RendererCore_SetAlphaSprites([](FastDraw* driver, const SpriteSource* sprites, UINT count, std::uint32_t key,
                                  const DrawConstants& constants) {
    return static_cast<DeviceDX12*>(driver)->SubmitSprites(sprites, count, key, constants, true);
  });
  return true;
}
