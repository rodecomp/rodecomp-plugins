extern "C" {
#include "../ThirdParty/lua/src/lua.h"
}

#include "RoPlugin.h"
#include "Startup.h"

#include "Contents/UserData/AccountLinkedUserDataMgr.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>

namespace {
  const RoHostApi* g_host;
  decltype(&lua_load) g_load;
  decltype(&D3DCompile) g_compile;
  decltype(&D3DReadFileToBlob) g_readBlob;
  decltype(&D3DWriteBlobToFile) g_writeBlob;
  std::uint64_t g_compilerId;
  // Folders with a trailing backslash; empty: no cache. The private one is deleted with this worker.
  std::string g_cache;
  std::string g_private;
  std::wstring g_shaders, g_privateShaders;  // the same two folders for the W file functions

  // Below this a table compiles in a few milliseconds.
  constexpr std::uint64_t kLarge = 1 << 20;

  struct Hash {
    std::uint64_t value = 14695981039346656037ull;  // FNV-1a
    void Add(const void* data, std::size_t size) {
      for (std::size_t i = 0; i < size; ++i) value = (value ^ static_cast<const unsigned char*>(data)[i]) * 1099511628211ull;
    }
  };

  // The compiler or exe build a cached form belongs to.
  void AddModule(Hash& hash, HMODULE module) {
    const auto* base = reinterpret_cast<const unsigned char*>(module);
    const auto* header = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    hash.Add(&header->FileHeader.TimeDateStamp, sizeof(header->FileHeader.TimeDateStamp));
    hash.Add(&header->OptionalHeader.SizeOfImage, sizeof(header->OptionalHeader.SizeOfImage));
  }

  struct CompiledFile {
    std::FILE* file;
    char buffer[1 << 16];
  };

  const char* ReadChunk(lua_State*, void* data, std::size_t* size) {
    auto* compiled = static_cast<CompiledFile*>(data);
    *size = std::fread(compiled->buffer, 1, sizeof(compiled->buffer), compiled->file);
    return *size ? compiled->buffer : nullptr;
  }

  int WriteChunk(lua_State*, const void* data, std::size_t size, void* file) {
    return std::fwrite(data, 1, size, static_cast<std::FILE*>(file)) != size;
  }

  // The compiled table is a complete file, or none: it is written in the worker's folder and moved into the cache.
  void Keep(lua_State* state, const char* name, const std::string& path, const std::string& version) {
    const std::string part = g_private + version;
    std::FILE* out = std::fopen(part.c_str(), "wb");
    if (!out) return;
    const bool written = lua_dump(state, WriteChunk, out) == 0;
    if ((std::fclose(out) != 0) | !written) {
      DeleteFileA(part.c_str());
      return;
    }
    // Versions of the same table that are out of date.
    WIN32_FIND_DATAA found;
    const HANDLE search = FindFirstFileA((g_cache + path + "*.luac").c_str(), &found);
    if (search != INVALID_HANDLE_VALUE) {
      do DeleteFileA((g_cache + found.cFileName).c_str());
      while (FindNextFileA(search, &found));
      FindClose(search);
    }
    if (MoveFileExA(part.c_str(), (g_cache + version).c_str(), MOVEFILE_REPLACE_EXISTING))
      g_host->Log("PreviewScene: compiled %s kept for the next preview", name);
    else DeleteFileA(part.c_str());
  }

  // luaL_loadfile names a chunk "@<file>", with the file that was opened: every plugin that redirects or watches script
  // loads has done so by now. The compiled form is what the exe's own compiler made of this very file (path, size,
  // time) in this very exe, debug information included, so the script runs as it does from source.
  int LoadDetour(lua_State* state, lua_Reader reader, void* data, const char* chunk) {
    WIN32_FILE_ATTRIBUTE_DATA file;
    char full[MAX_PATH];
    DWORD length;
    if (g_cache.empty() || !chunk || *chunk != '@' || !GetFileAttributesExA(chunk + 1, GetFileExInfoStandard, &file) ||
        ((std::uint64_t{file.nFileSizeHigh} << 32) | file.nFileSizeLow) < kLarge ||
        !(length = GetFullPathNameA(chunk + 1, sizeof(full), full, nullptr)) || length >= sizeof(full))
      return g_load(state, reader, data, chunk);

    Hash path;
    path.Add(full, length);
    path.Add(chunk, std::strlen(chunk));  // kept in the compiled form, for error messages
    Hash version;
    version.Add(&file.ftLastWriteTime, sizeof(file.ftLastWriteTime));
    version.Add(&file.nFileSizeHigh, sizeof(file.nFileSizeHigh));
    version.Add(&file.nFileSizeLow, sizeof(file.nFileSizeLow));
    AddModule(version, GetModuleHandleA(nullptr));
    char table[24], name[48];
    std::snprintf(table, sizeof(table), "%016llx-", path.value);
    std::snprintf(name, sizeof(name), "%s%016llx.luac", table, version.value);

    // Lua cannot grow its string table while its collector sweeps strings. A table with tens of thousands of strings
    // loaded in that phase ends up in long chains, ten times slower: finish the cycle first.
    lua_gc(state, LUA_GCCOLLECT, 0);
    const std::string cached = g_cache + name;
    CompiledFile compiled;
    if ((compiled.file = std::fopen(cached.c_str(), "rb"))) {
      const int result = g_load(state, &ReadChunk, &compiled, chunk);
      std::fclose(compiled.file);
      if (result == 0) return 0;
      g_host->Log("PreviewScene: compiled %s is unusable (%s), reading the source", chunk + 1, lua_tostring(state, -1));
      lua_pop(state, 1);
      DeleteFileA(cached.c_str());
    }
    const int result = g_load(state, reader, data, chunk);
    if (result == 0) Keep(state, chunk + 1, table, name);
    return result;
  }

  // RendererDX12 compiles its own shaders at each start (over a second, nearly all in two pixel shaders). RenderLayer's
  // are kept here too: its own cache answers only calls that come straight from RenderLayer, and this hook is in between.
  // The key is everything that decides the output.
  HRESULT WINAPI CompileDetour(LPCVOID source, SIZE_T size, LPCSTR name, const D3D_SHADER_MACRO* defines, ID3DInclude* include,
                               LPCSTR entry, LPCSTR target, UINT flags, UINT effectFlags, ID3DBlob** code, ID3DBlob** errors) {
    if (g_shaders.empty() || include || !source || !entry || !target || !code)
      return g_compile(source, size, name, defines, include, entry, target, flags, effectFlags, code, errors);
    Hash key;
    key.Add(&g_compilerId, sizeof(g_compilerId));
    key.Add(source, size);
    for (const char* text : {name ? name : "", entry, target}) key.Add(text, std::strlen(text) + 1);
    for (const D3D_SHADER_MACRO* define = defines; define && define->Name; ++define) {
      key.Add(define->Name, std::strlen(define->Name) + 1);
      if (define->Definition) key.Add(define->Definition, std::strlen(define->Definition) + 1);
    }
    key.Add(&flags, sizeof(flags));
    key.Add(&effectFlags, sizeof(effectFlags));
    wchar_t file[32];
    swprintf_s(file, L"%016llx.dxbc", key.value);
    const std::wstring cached = g_shaders + file;
    if (GetFileAttributesW(cached.c_str()) != INVALID_FILE_ATTRIBUTES && SUCCEEDED(g_readBlob(cached.c_str(), code))) {
      // A DXBC container states its own size.
      const auto* words = static_cast<const std::uint32_t*>((*code)->GetBufferPointer());
      if ((*code)->GetBufferSize() >= 32 && !std::memcmp(words, "DXBC", 4) && words[6] == (*code)->GetBufferSize()) {
        if (errors) *errors = nullptr;
        return S_OK;
      }
      (*code)->Release();
      *code = nullptr;
      DeleteFileW(cached.c_str());
    }
    const HRESULT result = g_compile(source, size, name, defines, include, entry, target, flags, effectFlags, code, errors);
    if (SUCCEEDED(result)) {
      const std::wstring part = g_privateShaders + file;
      if (FAILED(g_writeBlob(*code, part.c_str(), TRUE)) || !MoveFileExW(part.c_str(), cached.c_str(), MOVEFILE_REPLACE_EXISTING))
        DeleteFileW(part.c_str());
    }
    return result;
  }

  DWORD WINAPI LoadDriver(void*) {
    // One device exists per adapter and process: while this one is held, the renderer's own creation finds the driver
    // loaded and the device made. Never released: it goes with the process.
    if (const HMODULE d3d12 = LoadLibraryW(L"d3d12.dll")) {
      static ID3D12Device* device;
      if (const auto create = reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(GetProcAddress(d3d12, "D3D12CreateDevice")))
        create(nullptr, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), reinterpret_cast<void**>(&device));
    }
    return 0;
  }

  DWORD WINAPI LoadFonts(void*) {
    static ULONG_PTR token;  // never shut down: the fonts stay with it
    const Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return 0;
    Gdiplus::Bitmap bitmap(1, 1);
    Gdiplus::Graphics graphics(&bitmap);
    const Gdiplus::Font font(L"Segoe UI Semibold", 14.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::RectF bounds;
    graphics.MeasureString(L"0", 1, &font, Gdiplus::PointF{}, &bounds);
    return 0;
  }
}

namespace preview {
  bool InstallCompiledCache(const RoHostApi* host) {
    g_host = host;
    char state[MAX_PATH];
    const DWORD length = GetEnvironmentVariableA("RO_PREVIEW_STATE", state, sizeof(state));
    if (length && length < sizeof(state)) {
      // Next to the workers' private folders.
      const std::string path(state, length);
      const auto parent = path.find_last_of("\\/");
      if (parent != std::string::npos) {
        g_private = path + "\\";
        g_cache = path.substr(0, parent + 1) + "compiled\\";
        if (!CreateDirectoryA(g_cache.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) g_cache.clear();
      }
    }
    wchar_t wide[MAX_PATH];
    const DWORD wideLength = GetEnvironmentVariableW(L"RO_PREVIEW_STATE", wide, MAX_PATH);
    if (!g_cache.empty() && wideLength && wideLength < MAX_PATH) {
      const std::wstring path(wide, wideLength);
      g_privateShaders = path + L"\\";
      g_shaders = path.substr(0, path.find_last_of(L"\\/") + 1) + L"compiled\\";
    }
    if (!ro::Hook(host, &lua_load, &LoadDetour, g_load, "PreviewScene")) return false;
    const HMODULE compiler = LoadLibraryW(L"d3dcompiler_47.dll");
    if (!compiler) return true;  // no DirectX 12 renderer without it
    g_readBlob = reinterpret_cast<decltype(g_readBlob)>(GetProcAddress(compiler, "D3DReadFileToBlob"));
    g_writeBlob = reinterpret_cast<decltype(g_writeBlob)>(GetProcAddress(compiler, "D3DWriteBlobToFile"));
    if (!g_readBlob || !g_writeBlob) return true;
    Hash id;
    AddModule(id, compiler);
    g_compilerId = id.value;
    return ro::HookSystem(host, "d3dcompiler_47.dll", "D3DCompile", &CompileDetour, g_compile, "PreviewScene");
  }

  void WarmDevice(const char* provider) {
    if (!GetModuleHandleW(L"RendererDX12.dll") || !std::strcmp(provider, "RendererOpenGL") ||
        !std::strcmp(provider, "RendererVulkan")) return;
    // These diagnostics must be switched on before the first device exists.
    for (const char* option : {"RENDERERDX12_DEBUG", "RENDERERDX12_DRED"})
      if (GetEnvironmentVariableA(option, nullptr, 0)) return;
    if (const HANDLE thread = CreateThread(nullptr, 0, &LoadDriver, nullptr, 0, nullptr)) CloseHandle(thread);
  }

  void WarmFonts() {
    if (const HANDLE thread = CreateThread(nullptr, 0, &LoadFonts, nullptr, 0, nullptr)) {
      SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL);
      CloseHandle(thread);
    }
  }

  void CompleteAccount() {
    // A replay never logs in, so the game reports that loading the account's settings failed. Give it the answer for an
    // account without saved settings (type 2: no data to apply).
    if (g_accountLinkedUserDataMgr && !g_accountLinkedUserDataMgr->m_loaded)
      g_accountLinkedUserDataMgr->CompleteLoad(AsyncDiagnostic(true, "", "", 0), 1, "Preview", "{\"Type\":2}");
  }
}
