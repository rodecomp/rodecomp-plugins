#pragma once

#include <windows.h>

#ifndef _WIN32
#define RENDERERCORE_API  // linked into the client, not a DLL
#elif defined(RENDERERCORE_EXPORTS)
#define RENDERERCORE_API __declspec(dllexport)
#else
#define RENDERERCORE_API __declspec(dllimport)
#endif
#ifdef RENDERERCORE_EXPORTS
void LogRenderer(const char* format, ...);
#endif

class CRenderSystemBase;
class RenderDevice;
struct RenderVertex;

// Game thread: storage for submitted effect vertices until Draw finishes consuming them.
// Returns null outside a plugin renderer. The caller fills every vertex it submits.
extern "C" RENDERERCORE_API RenderVertex* RendererCore_EffectVertices(unsigned count);

// One sample per second from the active driver's retired frame fences. Negative until ready.
extern "C" RENDERERCORE_API void RendererCore_PublishGpuFps(float fps);
extern "C" RENDERERCORE_API int RendererCore_GpuFps();

// Stable IDs shared by the graphics menu, saved settings and renderer plugins.
inline constexpr int BackendDX12 = 3;
inline constexpr int BackendOpenGL = 4;
inline constexpr int BackendVulkan = 5;
inline constexpr bool IsPluginBackend(int backend) {
  return backend >= BackendDX12 && backend <= BackendVulkan;
}

// Register during RoPlugin_Init. The label must remain valid while the plugin is loaded.
// A factory transfers ownership of a new device to the core, or returns nullptr on failure.
extern "C" RENDERERCORE_API bool RendererCore_Register(int id, const char* label, RenderDevice* (*create)());
// Call after resizing the window, then update the viewport with CRenderer::SetSize.
extern "C" RENDERERCORE_API long RendererCore_Resize(CRenderSystemBase* system, unsigned width, unsigned height, bool fullscreen);

// (6.0.0) How enlarged sprites and scenery are drawn, from the next frame on. Since 6.1.0 also with DirectX 7 and 9.
// RendererCore_RemoveAll puts the game's own sampling back.
enum class SpriteScaler : unsigned { Sharp, Xbrz, ScaleFX };
extern "C" RENDERERCORE_API void RendererCore_SetMagnification(bool sprites, bool world, SpriteScaler scaler);
// (6.0.0) Whether the game draws with a plugin renderer now.
extern "C" RENDERERCORE_API bool RendererCore_Active();

// Game thread only. Capture surrounds CView::Render, before UI submission. A failed replay
// requires the normal world render (camera, simulation and pick invalidation belong to the caller).
extern "C" RENDERERCORE_API bool RendererCore_BeginWorldCapture();
extern "C" RENDERERCORE_API void RendererCore_EndWorldCapture();
extern "C" RENDERERCORE_API bool RendererCore_ReplayWorld();
extern "C" RENDERERCORE_API void RendererCore_DropWorldSnapshot();
// 4.2. Game-thread only. A capture has one revision, shared by every replay. The layer
// retains its own immutable inputs, then publishes them through its normal frame slots.
struct WorldCapture {
  unsigned long long revision;
  const void* (*retainedCommand)(const void* original);
};
struct WorldParticipant {
  bool (*capture)(const WorldCapture&);
  bool (*valid)();
  void (*replay)();
  void (*drop)();
  void (*finish)();  // append transient draws after the capture boundary, even on failure
};
extern "C" RENDERERCORE_API bool RendererCore_SetWorldParticipant(const WorldParticipant* participant);
extern "C" RENDERERCORE_API bool RendererCore_CapturingWorld();
extern "C" RENDERERCORE_API bool RendererCore_HasWorldSnapshot();
extern "C" RENDERERCORE_API unsigned long long RendererCore_WorldRevision(bool* replay);
extern "C" RENDERERCORE_API void RendererCore_SetWorldDrawCheck(bool (*safe)(bool layerRegistered));
extern "C" RENDERERCORE_API bool RendererCore_RequestReadback();
// (4.4.0) Removes everything the calling plugin registered; a dependent with unload = "live" calls it from RoPlugin_Shutdown.
// The world participant, the world draw check, the alpha sprite drawer and the native world layer it set (the layer's
// release runs first, with the device alive); a render thread has run everything handed over when it returns.
// Backends (RendererCore_Register) stay: they register for the whole session.
extern "C" RENDERERCORE_API void RendererCore_RemoveAll();
#ifdef RENDERERCORE_EXPORTS
void InvalidateWorldResources();
void WorldPublished();
// The module `address` is in: the owner of a registration made from there (RendererCore_RemoveAll).
HMODULE CallerCore(void* address);
// RendererCore_RemoveAll: clears the alpha sprite drawer and the native world layer when `owner` set them.
void ForgetAlphaSpritesOf(HMODULE owner);
void ForgetNativeWorldOf(HMODULE owner);
// RendererCore_RemoveAll: puts the magnification settings back when `owner` made them.
void ForgetMagnificationOf(HMODULE owner);
#endif
