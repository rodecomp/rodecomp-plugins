// Preview archive profiling, optional local GRF selection and embedded developer room resources.
#include "RoPlugin.h"
#include "Archive/PakRegistry.h"
#include <windows.h>
#include <cstring>

namespace {
  HMODULE module;
  const RoHostApi* api;
  decltype(&PakRegistry::Add) addArchive;
  decltype(&PakRegistry::Read) readResource;
  decltype(&PakRegistry::Exists) existsResource;

  SRWLOCK lock = SRWLOCK_INIT;
  LARGE_INTEGER frequency;
  struct Profile {
    unsigned long long calls, ticks;
    unsigned long long Microseconds() const {
      return ticks / frequency.QuadPart * 1000000 + ticks % frequency.QuadPart * 1000000 / frequency.QuadPart;
    }
  } adds, reads, checks;

  LONGLONG Now() {
    LARGE_INTEGER time;
    QueryPerformanceCounter(&time);
    return time.QuadPart;
  }

  bool Absolute(const wchar_t* path) {
    return (path[0] == L'\\' && path[1] == L'\\') ||
           (path[0] && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/'));
  }

  struct Trace {
    HANDLE file = INVALID_HANDLE_VALUE;
    ~Trace() {
      if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }

    void Open() {
      wchar_t path[32768];
      const DWORD n = GetEnvironmentVariableW(L"RO_PREVIEW_TRACE", path, _countof(path));
      if (!n) return;
      if (n < _countof(path) && Absolute(path)) {
        file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
          LARGE_INTEGER size;
          if (GetFileSizeEx(file, &size) && !size.QuadPart) return;
          CloseHandle(file);
          file = INVALID_HANDLE_VALUE;
        }
      }
      api->Log("PreviewScene: RO_PREVIEW_TRACE requires a new or empty writable absolute path");
    }

    void Record(const char* path) {
      // Write through to the OS even after the last stage report: the manager may terminate the child.
      const DWORD length = static_cast<DWORD>(std::strlen(path));
      DWORD written;
      if (WriteFile(file, path, length, &written, nullptr) && written == length &&
          WriteFile(file, "\n", 1, &written, nullptr) && written == 1) return;
      CloseHandle(file);
      file = INVALID_HANDLE_VALUE;
      api->Log("PreviewScene: RO_PREVIEW_TRACE write failed");
    }
  } trace;

  void Record(Profile& profile, LONGLONG start, const char* hit = nullptr) {
    const auto ticks = Now() - start;
    AcquireSRWLockExclusive(&lock);
    ++profile.calls;
    profile.ticks += ticks;
    if (hit && trace.file != INVALID_HANDLE_VALUE) trace.Record(hit);
    ReleaseSRWLockExclusive(&lock);
  }

  // CGPak::Open assumes that both header reads succeed. Check the compact writer's envelope and hold
  // the file against changes through Add; leave decoding and indexing to the client.
  bool CompactHeader(HANDLE file) {
#pragma pack(push, 1)
    struct Header {
      char signature[16], padding[14];
      std::uint64_t offset; // V2: low word offset, high word zero seed
      std::uint32_t count, version;
    } header;
#pragma pack(pop)
    static_assert(sizeof(Header) == 46);
    LARGE_INTEGER size;
    DWORD bytes;
    if (!GetFileSizeEx(file, &size) || !ReadFile(file, &header, sizeof(header), &bytes, nullptr) || bytes != sizeof(header))
      return false;
    const bool v3 = header.version == 0x300 && !std::memcmp(header.signature, "Event Horizon", 14);
    if (!v3) {
      if (header.version != 0x200 || std::memcmp(header.signature, "Master of Magic", 16) ||
          header.offset > UINT32_MAX || header.count <= 7) return false;
      header.count -= 7;
    }
    if (!header.count || header.offset > static_cast<std::uint64_t>(size.QuadPart) - sizeof(header)) return false;
    LARGE_INTEGER offset;
    offset.QuadPart = header.offset;
    std::uint32_t table[3]{}; // V3 adds a zero auxiliary length before the two sizes.
    const DWORD length = v3 ? 12 : 8;
    return SetFilePointerEx(file, offset, nullptr, FILE_CURRENT) &&
           ReadFile(file, table + (v3 ? 0 : 1), length, &bytes, nullptr) && bytes == length &&
           !table[0] && table[1] && table[2] <= UINT32_MAX - 8 && header.count <= table[2] / (v3 ? 23 : 19) &&
           sizeof(header) + header.offset + length + table[1] == static_cast<std::uint64_t>(size.QuadPart);
  }

  HRSRC RoomFile(const char* path) {
    if (!path || (_strnicmp(path, "data\\ro_lab", 11) && _strnicmp(path, "data\\texture\\ro_lab", 19))) return nullptr;
    struct Asset { const char* path; int id; };
    static constexpr Asset files[] = {
#include "../../../previews/room/RoomAssets.inc"
    };
    for (const Asset& asset : files) {
      if (!_stricmp(path, asset.path)) return FindResourceA(module, MAKEINTRESOURCEA(asset.id), MAKEINTRESOURCEA(10));
    }
    return nullptr;
  }

  struct Registry : PakRegistry {
    bool Mount(const char* path) {
      const auto count = m_archives.size();
      if ((this->*addArchive)(path)) return true;
      // PakRegistry pushes the new pair before calling Open, even when Open fails.
      if (m_archives.size() > count) {
        delete m_archives.front().first;
        delete m_archives.front().second;
        m_archives.pop_front();
      }
      return false;
    }

    bool MountCompact() {
      wchar_t path[32768];
      const DWORD n = GetEnvironmentVariableW(L"RO_PREVIEW_GRF", path, _countof(path));
      if (!n) return false;
      // CMemMapPakFile opens with CreateFileA. Do not silently substitute another filename.
      char filename[32768];
      BOOL substituted = FALSE;
      const bool utf8 = GetACP() == CP_UTF8;
      bool mounted = false;
      if (n < _countof(path) && Absolute(path) &&
          WideCharToMultiByte(CP_ACP, utf8 ? WC_ERR_INVALID_CHARS : WC_NO_BEST_FIT_CHARS, path, -1, filename,
                              sizeof(filename), nullptr, utf8 ? nullptr : &substituted) && !substituted) {
        HANDLE file = CreateFileA(filename, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
          mounted = CompactHeader(file) && Mount(filename);
          CloseHandle(file);
        }
      }
      if (mounted) api->Log("PreviewScene: mounted RO_PREVIEW_GRF instead of data.grf");
      else api->Log("PreviewScene: RO_PREVIEW_GRF mount failed, using data.grf");
      return mounted;
    }

    bool AddDetour(const char* path) {
      const auto start = Now();
      const bool added = (!_stricmp(path, "data.grf") && MountCompact()) || Mount(path);
      Record(adds, start);
      return added;
    }

    bool ExistsDetour(const char* path, bool looseOnly) const {
      const auto start = Now();
      const bool found = RoomFile(path) || (this->*existsResource)(path, looseOnly);
      Record(checks, start, found ? path : nullptr);
      return found;
    }

    void* ReadDetour(const char* path, std::uint32_t* size, bool looseOnly) {
      const auto start = Now();
      const HRSRC file = RoomFile(path);
      void* out = file ? ReadRoom(file, size) : (this->*readResource)(path, size, looseOnly);
      Record(reads, start, out ? path : nullptr);
      return out;
    }

    static void* ReadRoom(HRSRC file, std::uint32_t* size) {
      const DWORD bytes = SizeofResource(module, file);
      const void* src = LockResource(LoadResource(module, file));
      if (!bytes || !src) return nullptr;
      // PakRegistry::Free releases archive reads with VirtualFree. The loaders expect writable bytes.
      void* out = VirtualAlloc(nullptr, bytes + 8, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
      if (!out) return nullptr;
      std::memcpy(out, src, bytes);
      *size = bytes;
      return out;
    }
  };
}

namespace preview {
  void ReportArchive(const char* stage) {
    if (!api) return;
    AcquireSRWLockShared(&lock);
    const Profile add = adds, read = reads, exists = checks;
    if (trace.file != INVALID_HANDLE_VALUE) FlushFileBuffers(trace.file);
    ReleaseSRWLockShared(&lock);
    api->Log("PreviewScene: %s archive Add %llu calls %llu us, Read %llu calls %llu us, Exists %llu calls %llu us",
             stage, add.calls, add.Microseconds(), read.calls, read.Microseconds(), exists.calls, exists.Microseconds());
  }

  bool MountRoom(const RoHostApi* host, const char* name) {
    api = host;
    QueryPerformanceFrequency(&frequency);
    trace.Open();
    return GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCSTR>(&MountRoom), &module) &&
           ro::Hook(host, &PakRegistry::Add, &Registry::AddDetour, addArchive, name) &&
           ro::Hook(host, &PakRegistry::Read, &Registry::ReadDetour, readResource, name) &&
           ro::Hook(host, &PakRegistry::Exists, &Registry::ExistsDetour, existsResource, name);
  }
}
