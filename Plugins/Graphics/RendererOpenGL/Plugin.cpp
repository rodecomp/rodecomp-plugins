// Registers the OpenGL driver with RendererCore.
// Restart-only: it is a renderer backend owning the OpenGL context the game draws with.
#include "OpenGLDevice.h"

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  return RendererCore_Register(BackendOpenGL, "OpenGL", &CreateOpenGLDevice);
}
