// What the shared renderer asks of the system it runs on. PlatformWindows.cpp and FrameThread.cpp answer here; a client
// for another system compiles the shared files unchanged and has its own answers.
// Shared: DrawStates.h, NativeDevice.h, FastDraw.h, QueueBatch.h, NativeWorld.*, Queues.cpp, RenderDevice.*, Renderer.*,
// RenderSystem.*, Surface.*, Texture.* and Upscaling.*. Windows only: the other .cpp files.
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>

namespace core {
  // The size of the picture: the configured mode in full screen, else the window's client area.
  bool SceneSize(HWND window, bool fullscreen, UINT& width, UINT& height);
  // Whether frames are presented without waiting for the screen.
  bool Uncapped();
  // Keeps the pointer in a full-screen window.
  void HoldPointer(HWND window);
  // Whether optimizations are on (/optimize).
  bool Optimized();
  long long Ticks();

  // Screenshots: BGRA rows, `pitch` pixels apart.
  std::FILE* CreatePicture(const char* filename);
  bool WriteJpeg(const char* filename, const std::uint32_t* pixels, UINT pitch, const RECT& area);

  // A picture the game draws text on: top-down BGRA rows without gaps. The alpha of what is drawn has no meaning.
  struct Canvas {
    virtual ~Canvas() = default;
    // Everything drawn is in `pixels` after this.
    virtual void Flush() {}
    HDC dc = nullptr;
    std::uint32_t* pixels = nullptr;
  };
  std::unique_ptr<Canvas> OpenCanvas(UINT width, UINT height);
}

#ifdef _WIN32
// Recursive lock taken once per draw call. Windows' locks (std::recursive_mutex through the game's old MSVCP140,
// critical sections, SRW locks) all go through ntdll's AutoBoost ownership tracking on release, which costs as much
// as the draw call itself. The lock is all but uncontended (only the map-loading thread competes, during loads), so
// it is an atomic owner id: free to take and release without contention, and the waiting thread yields its time
// slice while another holds it.
class RenderLock {
public:
  RenderLock() = default;
  RenderLock(const RenderLock&) = delete;
  RenderLock& operator=(const RenderLock&) = delete;
  void lock() {
    const LONG self = static_cast<LONG>(GetCurrentThreadId());
    if (m_owner == self) {
      ++m_depth;
      return;
    }
    for (unsigned spins = 0; _InterlockedCompareExchange(&m_owner, self, 0) != 0; ++spins) {
      if (spins < 64) {
        YieldProcessor();
      } else {
        SwitchToThread();
      }
    }
    m_depth = 1;
  }
  void unlock() {
    if (--m_depth == 0) {
      _InterlockedExchange(&m_owner, 0);
    }
  }

private:
  // Thread id of the holder, 0 when free. Compared to their own id by other threads, which it never holds for them.
  volatile LONG m_owner = 0;
  unsigned m_depth = 0;
};
#else
using RenderLock = std::recursive_mutex;
#endif
