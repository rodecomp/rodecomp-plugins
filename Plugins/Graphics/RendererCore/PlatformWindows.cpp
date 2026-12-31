// Platform.h on Windows: the window, GDI text, the clock and the files of screenshots.
#include "Platform.h"
#include "OptimizeSwitchApi.h"

#include "Render/DX7/RenderSystemDX7.h"
#include "Resource/Bitmap/IJL15Runtime.h"

#include <vector>

namespace core {
  // DeviceOwnerDX9::CreateDevice: the configured mode in fullscreen, the client area in a window.
  bool SceneSize(HWND window, bool fullscreen, UINT& width, UINT& height) {
    width = g_configuredScreenWidth;
    height = g_configuredScreenHeight;
    if (!fullscreen) {
      RECT rectangle;
      GetClientRect(window, &rectangle);
      width = rectangle.right - rectangle.left;
      height = rectangle.bottom - rectangle.top;
    }
    return true;
  }

  bool Uncapped() {
    const HMODULE vsync = GetModuleHandleA("VSync.dll");
    using Off = bool (*)();
    const auto off = vsync ? reinterpret_cast<Off>(GetProcAddress(vsync, "VSync_Off")) : nullptr;
    return off && off();
  }

  void HoldPointer(HWND window) {
    RECT rectangle;
    GetWindowRect(window, &rectangle);
    ClipCursor(&rectangle);
  }

  bool Optimized() { return OptimizeSwitch_Enabled(); }

  long long Ticks() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
  }

  std::FILE* CreatePicture(const char* filename) {
    std::FILE* file = nullptr;
    return fopen_s(&file, filename, "wb") == 0 ? file : nullptr;
  }

  // JPEG through the exe's ijl15.dll, as the DX7 renderer saves screenshots.
  bool WriteJpeg(const char* filename, const std::uint32_t* pixels, UINT pitch, const RECT& area) {
    using Init = int(__stdcall*)(IJL15Properties*);
    using Write = int(__stdcall*)(IJL15Properties*, int);
    using Free = int(__stdcall*)(IJL15Properties*);
    HMODULE library = GetModuleHandleA("ijl15.dll");
    if (!library) {
      return false;
    }
    const auto init = reinterpret_cast<Init>(GetProcAddress(library, "ijlInit"));
    const auto write = reinterpret_cast<Write>(GetProcAddress(library, "ijlWrite"));
    const auto free = reinterpret_cast<Free>(GetProcAddress(library, "ijlFree"));
    if (!init || !write || !free) {
      return false;
    }

    const LONG width = area.right - area.left;
    const LONG height = area.bottom - area.top;
    const LONG rowSize = (width * 3 + 3) & ~3;
    std::vector<std::uint8_t> dib(static_cast<std::size_t>(rowSize) * height, 0);
    for (LONG y = 0; y < height; ++y) {
      const std::uint32_t* source = pixels + static_cast<std::size_t>(area.top + y) * pitch + area.left;
      std::uint8_t* output = dib.data() + static_cast<std::size_t>(y) * rowSize;
      for (LONG x = 0; x < width; ++x) {
        output[x * 3 + 0] = static_cast<std::uint8_t>(source[x]);
        output[x * 3 + 1] = static_cast<std::uint8_t>(source[x] >> 8);
        output[x * 3 + 2] = static_cast<std::uint8_t>(source[x] >> 16);
      }
    }

    auto properties = std::make_unique<IJL15Properties>();
    SecureZeroMemory(properties.get(), sizeof(IJL15Properties));
    if (init(properties.get()) != 0) {
      return false;
    }
    properties->dibBytes = dib.data();
    properties->dibWidth = width;
    properties->dibHeight = height;
    properties->dibPadding = rowSize - width * 3;
    properties->dibChannels = 3;
    properties->dibColor = 2;
    properties->jpegFile = filename;
    properties->jpegWidth = width;
    properties->jpegHeight = height;
    const bool written = write(properties.get(), 8) == 0;
    free(properties.get());
    return written;
  }

  namespace {
    struct Dib final : Canvas {
      ~Dib() override {
        if (dc) {
          SelectObject(dc, previous);
          DeleteDC(dc);
        }
        if (bitmap) DeleteObject(bitmap);
      }
      void Flush() override { GdiFlush(); }
      HBITMAP bitmap = nullptr;
      HGDIOBJ previous = nullptr;
    };
  }

  std::unique_ptr<Canvas> OpenCanvas(UINT width, UINT height) {
    BITMAPINFO information{};
    information.bmiHeader.biSize = sizeof(information.bmiHeader);
    information.bmiHeader.biWidth = static_cast<LONG>(width);
    information.bmiHeader.biHeight = -static_cast<LONG>(height);
    information.bmiHeader.biPlanes = 1;
    information.bmiHeader.biBitCount = 32;
    information.bmiHeader.biCompression = BI_RGB;
    auto canvas = std::make_unique<Dib>();
    void* bits = nullptr;
    canvas->bitmap = CreateDIBSection(nullptr, &information, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!canvas->bitmap) return nullptr;
    canvas->dc = CreateCompatibleDC(nullptr);
    if (!canvas->dc) return nullptr;
    canvas->pixels = static_cast<std::uint32_t*>(bits);
    canvas->previous = SelectObject(canvas->dc, canvas->bitmap);
    return canvas;
  }
}
