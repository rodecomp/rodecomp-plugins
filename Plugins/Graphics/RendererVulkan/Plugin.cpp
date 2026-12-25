// Registers the Vulkan driver with RendererCore.
// Restart-only: it is a renderer backend owning the Vulkan device the game draws with.
#include "VulkanDevice.h"

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  return RendererCore_Register(BackendVulkan, "Vulkan", &CreateVulkanDevice);
}
