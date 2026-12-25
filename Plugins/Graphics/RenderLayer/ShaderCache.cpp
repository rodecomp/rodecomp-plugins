// Programs without compiling on the game's thread (RenderLayer_PrepareProgram, OptimizeSwitch on).
//
// RenderLayer_CreateProgram runs ReShade's FX compiler, whose Direct3D code generator calls D3DCompile for each pass's
// vertex and pixel shader. An effect creates its program when it first draws, so that compile lands in one frame:
// LitWindows' two techniques took about 210 ms of a 245 ms frame the first time windows came into view.
// - D3DCompile (d3dcompiler_47, HookSystem): a call from RenderLayer's own code without a source name, defines or
//   include handler is answered from a table of compiled bytecode keyed by everything that decides the output: the
//   HLSL text, entry point, profile, flags and the compiler DLL (its timestamp and size). A miss compiles once (calls
//   for the same key made meanwhile wait for it), and the bytecode and the compiler's messages are kept and appended
//   to plugins\RenderLayer.shadercache, read back at the next start. The caller gets the same bytes the compiler
//   gives, so pipelines and the picture are the same.
// - D3DDisassemble: ReShade disassembles every shader it compiles into a listing RenderLayer never reads; that call
//   from RenderLayer's code fails at once.
// - RenderLayer_PrepareProgram: an effect names its source and technique up front (plugin start); once the renderer
//   is created (WarmFor) a worker thread generates and compiles them for that device, filling the table before the
//   effect first draws. A program still compiling then waits for it, never compiles it a second time.
// OptimizeSwitch off: both detours call the original, nothing is read from or added to the table, as before.
// RENDERLAYER_SHADERCHECK=1 (environment): every answer from the table is compiled again by the original and the bytes
// compared; mismatches are logged (count and the entry point), checked answers once a second at most.
#include "RoPlugin.h"

#include "Layer.h"

#include <d3dcompiler.h>
#include <intrin.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
  using renderlayer::kName;
  using reshade::api::device_api;

  const RoHostApi* g_host;
  decltype(&D3DCompile) g_compile;
  decltype(&D3DDisassemble) g_disassemble;
  // OptimizeSwitch is looked up, not declared as a dependency: a new required dependency would be a major version of
  // RenderLayer for every effect plugin, for a switch that only matters when it is loaded. Absent: always on.
  // Plugins load in dependency order only, so it is looked up at the first compile, not in RoPlugin_Init.
  bool (*g_optimizeEnabled)();
  INIT_ONCE g_optimizeLookup = INIT_ONCE_STATIC_INIT;
  std::uintptr_t g_selfStart, g_selfEnd;
  std::uint64_t g_compilerId;
  bool g_check;
  std::wstring g_path;

  struct Key {
    std::uint64_t a, b;
    bool operator==(const Key& o) const { return a == o.a && b == o.b; }
  };
  struct KeyHash {
    size_t operator()(const Key& k) const { return static_cast<size_t>(k.a ^ (k.b >> 7)); }
  };
  struct Entry {
    bool ready = false;
    HRESULT result = S_OK;
    std::string code, messages;
  };

  SRWLOCK g_lock = SRWLOCK_INIT;
  CONDITION_VARIABLE g_done = CONDITION_VARIABLE_INIT;
  std::unordered_map<Key, Entry, KeyHash> g_table;

  struct Prepared {
    std::string source, technique;
    bool named;
    HMODULE owner;  // the plugin that prepared it (RenderLayer_RemoveAll)
  };
  std::vector<Prepared> g_prepared;  // under g_lock
  device_api g_warmApi;
  bool g_warming;                     // under g_lock: a worker runs
  HANDLE g_wake;
  DWORD g_workerId;

  volatile LONG g_checked, g_mismatches;
  DWORD g_lastCheckLog;

  BOOL CALLBACK LookUpOptimizeSwitch(INIT_ONCE*, void*, void**) {
    if (const HMODULE optimize = GetModuleHandleA("OptimizeSwitch.dll"))
      g_optimizeEnabled = reinterpret_cast<bool (*)()>(GetProcAddress(optimize, "OptimizeSwitch_Enabled"));
    return TRUE;
  }

  bool Enabled() {
    InitOnceExecuteOnce(&g_optimizeLookup, &LookUpOptimizeSwitch, nullptr, nullptr);
    return !g_optimizeEnabled || g_optimizeEnabled();
  }

  bool FromSelf(void* returnAddress) {
    const auto at = reinterpret_cast<std::uintptr_t>(returnAddress);
    return at >= g_selfStart && at < g_selfEnd;
  }

  // Two 64-bit FNV-1a lanes with different seeds over every input that decides the compiler's output.
  struct Hasher {
    std::uint64_t a = 0xCBF29CE484222325ull, b = 0x84222325CBF29CE4ull;
    void Add(const void* data, size_t size) {
      const auto* p = static_cast<const unsigned char*>(data);
      for (size_t i = 0; i < size; ++i) {
        a = (a ^ p[i]) * 0x100000001B3ull;
        b = (b ^ p[i]) * 0x100000001B3ull + 0x9E37;
      }
    }
    void Add(const char* text) {
      const size_t n = text ? std::strlen(text) + 1 : 0;
      Add(&n, sizeof(n));
      if (n) Add(text, n);
    }
  };

  Key MakeKey(const void* source, size_t size, const char* entry, const char* target, UINT flags1, UINT flags2) {
    Hasher h;
    h.Add(&g_compilerId, sizeof(g_compilerId));
    h.Add(&size, sizeof(size));
    h.Add(source, size);
    h.Add(entry);
    h.Add(target);
    h.Add(&flags1, sizeof(flags1));
    h.Add(&flags2, sizeof(flags2));
    return {h.a, h.b};
  }

  ID3DBlob* Blob(const std::string& bytes) {
    ID3DBlob* blob = nullptr;
    if (FAILED(D3DCreateBlob(bytes.size(), &blob)) || !blob) return nullptr;
    std::memcpy(blob->GetBufferPointer(), bytes.data(), bytes.size());
    return blob;
  }

  // File: "RLSC1\0\0\0", then records {Key, HRESULT, u32 code size, code, u32 message size, messages}. A truncated
  // last record (a crash while writing) is ignored.
  constexpr char kMagic[8] = {'R', 'L', 'S', 'C', '1', 0, 0, 0};

  void LoadFile() {
    HANDLE file = CreateFileW(g_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    std::string data(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    const bool ok = size.QuadPart < (256 << 20) && ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &read, nullptr) &&
                    read == data.size();
    CloseHandle(file);
    if (!ok || data.size() < sizeof(kMagic) || std::memcmp(data.data(), kMagic, sizeof(kMagic)) != 0) return;
    size_t at = sizeof(kMagic);
    unsigned count = 0;
    const auto take = [&](void* out, size_t n) {
      if (data.size() - at < n) return false;
      std::memcpy(out, data.data() + at, n);
      at += n;
      return true;
    };
    for (;;) {
      Key key;
      Entry entry;
      std::uint32_t codeSize, messageSize;
      if (!take(&key, sizeof(key)) || !take(&entry.result, sizeof(entry.result)) || !take(&codeSize, sizeof(codeSize)) ||
          data.size() - at < codeSize)
        break;
      entry.code.assign(data.data() + at, codeSize);
      at += codeSize;
      if (!take(&messageSize, sizeof(messageSize)) || data.size() - at < messageSize) break;
      entry.messages.assign(data.data() + at, messageSize);
      at += messageSize;
      entry.ready = true;
      g_table[key] = std::move(entry);
      ++count;
    }
    g_host->Log("%s: %u compiled shaders read from RenderLayer.shadercache", kName, count);
  }

  void Append(const Key& key, const Entry& entry) {
    HANDLE file = CreateFileW(g_path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    std::string record;
    if (size.QuadPart == 0) record.append(kMagic, sizeof(kMagic));
    const auto put = [&](const void* p, size_t n) { record.append(static_cast<const char*>(p), n); };
    const auto codeSize = static_cast<std::uint32_t>(entry.code.size());
    const auto messageSize = static_cast<std::uint32_t>(entry.messages.size());
    put(&key, sizeof(key));
    put(&entry.result, sizeof(entry.result));
    put(&codeSize, sizeof(codeSize));
    record += entry.code;
    put(&messageSize, sizeof(messageSize));
    record += entry.messages;
    DWORD written = 0;
    WriteFile(file, record.data(), static_cast<DWORD>(record.size()), &written, nullptr);
    CloseHandle(file);
  }

  HRESULT Answer(const Entry& entry, ID3DBlob** code, ID3DBlob** messages) {
    if (code) *code = entry.code.empty() ? nullptr : Blob(entry.code);
    if (messages) *messages = entry.messages.empty() ? nullptr : Blob(entry.messages);
    return entry.result;
  }

  void Check(const Entry& entry, const void* source, SIZE_T size, LPCSTR entryPoint, LPCSTR target, UINT flags1, UINT flags2) {
    ID3DBlob* fresh = nullptr;
    ID3DBlob* freshMessages = nullptr;
    const HRESULT result = g_compile(source, size, nullptr, nullptr, nullptr, entryPoint, target, flags1, flags2, &fresh, &freshMessages);
    const bool same = result == entry.result && (fresh ? fresh->GetBufferSize() : 0) == entry.code.size() &&
                      (!fresh || std::memcmp(fresh->GetBufferPointer(), entry.code.data(), entry.code.size()) == 0);
    if (fresh) fresh->Release();
    if (freshMessages) freshMessages->Release();
    const LONG checked = InterlockedIncrement(&g_checked);
    if (!same) {
      const LONG mismatches = InterlockedIncrement(&g_mismatches);
      g_host->Log("%s: shader check: MISMATCH for %s (%s), %ld so far", kName, entryPoint ? entryPoint : "?", target ? target : "?", mismatches);
    }
    const DWORD now = GetTickCount();
    if (now - g_lastCheckLog >= 1000) {
      g_lastCheckLog = now;
      g_host->Log("%s: shader check: %ld cached shaders compared with a fresh compile, %ld mismatches", kName, checked, g_mismatches);
    }
  }

  // The table's answer for `key`, compiling it here when nobody has.
  HRESULT Serve(const Key& key, LPCVOID source, SIZE_T size, LPCSTR entryPoint, LPCSTR target, UINT flags1, UINT flags2,
                ID3DBlob** code, ID3DBlob** messages) {
    AcquireSRWLockExclusive(&g_lock);
    auto found = g_table.find(key);
    if (found != g_table.end()) {
      while (!found->second.ready) {
        SleepConditionVariableSRW(&g_done, &g_lock, INFINITE, 0);
        found = g_table.find(key);
      }
      const Entry entry = found->second;
      ReleaseSRWLockExclusive(&g_lock);
      if (g_check) Check(entry, source, size, entryPoint, target, flags1, flags2);
      return Answer(entry, code, messages);
    }
    g_table[key];  // pending: other calls for this key wait
    ReleaseSRWLockExclusive(&g_lock);

    if (GetCurrentThreadId() != g_workerId)
      g_host->Log("%s: shader %s (%s) compiled at first use (not prepared or cached)", kName, entryPoint ? entryPoint : "?", target ? target : "?");
    ID3DBlob* compiled = nullptr;
    ID3DBlob* compiledMessages = nullptr;
    Entry entry;
    entry.result = g_compile(source, size, nullptr, nullptr, nullptr, entryPoint, target, flags1, flags2, &compiled, &compiledMessages);
    if (compiled) entry.code.assign(static_cast<const char*>(compiled->GetBufferPointer()), compiled->GetBufferSize());
    if (compiledMessages) entry.messages.assign(static_cast<const char*>(compiledMessages->GetBufferPointer()), compiledMessages->GetBufferSize());
    entry.ready = true;

    AcquireSRWLockExclusive(&g_lock);
    g_table[key] = entry;
    // A failure is not kept on disk: the next start compiles again and reports it as the original would.
    if (SUCCEEDED(entry.result)) Append(key, entry);
    ReleaseSRWLockExclusive(&g_lock);
    WakeAllConditionVariable(&g_done);

    if (code) *code = compiled;
    else if (compiled) compiled->Release();
    if (messages) *messages = compiledMessages;
    else if (compiledMessages) compiledMessages->Release();
    return entry.result;
  }

  HRESULT WINAPI CompileDetour(LPCVOID source, SIZE_T size, LPCSTR sourceName, const D3D_SHADER_MACRO* defines, ID3DInclude* include,
                               LPCSTR entryPoint, LPCSTR target, UINT flags1, UINT flags2, ID3DBlob** code, ID3DBlob** messages) {
    if (!FromSelf(_ReturnAddress()) || sourceName || defines || include || !Enabled())
      return g_compile(source, size, sourceName, defines, include, entryPoint, target, flags1, flags2, code, messages);
    const Key key = MakeKey(source, size, entryPoint, target, flags1, flags2);
    return Serve(key, source, size, entryPoint, target, flags1, flags2, code, messages);
  }

  HRESULT WINAPI DisassembleDetour(LPCVOID data, SIZE_T size, UINT flags, LPCSTR comments, ID3DBlob** output) {
    if (FromSelf(_ReturnAddress()) && Enabled()) {
      if (output) *output = nullptr;
      return E_NOTIMPL;
    }
    return g_disassemble(data, size, flags, comments, output);
  }

  // Generates each prepared program for the device's API and compiles its passes (through CompileDetour).
  DWORD WINAPI Worker(void*) {
    for (;;) {
      WaitForSingleObject(g_wake, INFINITE);
      for (;;) {
        AcquireSRWLockExclusive(&g_lock);
        if (g_prepared.empty()) {
          g_warming = false;
          ReleaseSRWLockExclusive(&g_lock);
          break;
        }
        Prepared item = std::move(g_prepared.back());
        g_prepared.pop_back();
        const device_api api = g_warmApi;
        ReleaseSRWLockExclusive(&g_lock);
        if (!Enabled()) continue;

        const DWORD start = GetTickCount();
        std::string errors;
        const auto codegen = renderlayer::Generate(api, item.source.c_str(), errors);
        if (!codegen) continue;
        const reshadefx::technique* chosen =
          renderlayer::ChooseTechnique(codegen->module(), item.named ? item.technique.c_str() : nullptr);
        if (!chosen) continue;
        unsigned shaders = 0;
        for (const auto& pass : chosen->passes) {
          std::string cso, assembly;
          shaders += codegen->assemble_code_for_entry_point(pass.vs_entry_point, cso, assembly, errors);
          shaders += codegen->assemble_code_for_entry_point(pass.ps_entry_point, cso, assembly, errors);
        }
        g_host->Log("%s: prepared %s (%u shaders) in %lu ms", kName, item.named ? item.technique.c_str() : "program", shaders,
                    GetTickCount() - start);
      }
    }
  }

  // The compiler DLL's build, so a different d3dcompiler_47 never answers from another's bytecode.
  std::uint64_t CompilerId(HMODULE module) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const char*>(module) + dos->e_lfanew);
    return (static_cast<std::uint64_t>(nt->FileHeader.TimeDateStamp) << 32) | nt->OptionalHeader.SizeOfImage;
  }
}

void renderlayer::WarmFor(device_api api) {
  if (!g_wake) return;
  AcquireSRWLockExclusive(&g_lock);
  g_warmApi = api;
  const bool start = !g_prepared.empty() && !g_warming;
  if (start) g_warming = true;
  ReleaseSRWLockExclusive(&g_lock);
  if (start) SetEvent(g_wake);
}

bool renderlayer::InstallShaderCache(const RoHostApi* host) {
  g_host = host;
  HMODULE self = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&InstallShaderCache), &self);
  const HMODULE compiler = GetModuleHandleA("d3dcompiler_47.dll");
  if (!self || !compiler) {
    host->Log("%s: shader cache off (d3dcompiler_47 not loaded)", kName);
    return true;
  }
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(self);
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const char*>(self) + dos->e_lfanew);
  g_selfStart = reinterpret_cast<std::uintptr_t>(self);
  g_selfEnd = g_selfStart + nt->OptionalHeader.SizeOfImage;
  g_compilerId = CompilerId(compiler);

  wchar_t path[MAX_PATH];
  const DWORD length = GetModuleFileNameW(self, path, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) return true;
  g_path.assign(path, length);
  g_path.erase(g_path.find_last_of(L"\\/") + 1);
  g_path += L"RenderLayer.shadercache";

  char check[8];
  g_check = GetEnvironmentVariableA("RENDERLAYER_SHADERCHECK", check, sizeof(check)) && check[0] == '1';

  if (!ro::HookSystem(host, "d3dcompiler_47.dll", "D3DCompile", &CompileDetour, g_compile, kName) ||
      !ro::HookSystem(host, "d3dcompiler_47.dll", "D3DDisassemble", &DisassembleDetour, g_disassemble, kName))
    return false;
  LoadFile();
  g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  HANDLE worker = g_wake ? CreateThread(nullptr, 0, &Worker, nullptr, 0, &g_workerId) : nullptr;
  if (worker) {
    SetThreadPriority(worker, THREAD_PRIORITY_BELOW_NORMAL);
    CloseHandle(worker);
  } else if (g_wake) {
    CloseHandle(g_wake);
    g_wake = nullptr;
  }
  host->Log("%s: shader cache on%s", kName, g_check ? ", check mode (RENDERLAYER_SHADERCHECK)" : "");
  return true;
}

void RenderLayer_PrepareProgram(const char* source, const char* technique) {
  if (!source || !g_wake) return;
  AcquireSRWLockExclusive(&g_lock);
  g_prepared.push_back({source, technique ? technique : "", technique != nullptr, renderlayer::Caller(_ReturnAddress())});
  const bool start = g_warmApi != device_api{} && !g_warming;
  if (start) g_warming = true;
  ReleaseSRWLockExclusive(&g_lock);
  if (start) SetEvent(g_wake);
}

void renderlayer::ForgetPrepared(HMODULE owner) {
  AcquireSRWLockExclusive(&g_lock);
  std::erase_if(g_prepared, [owner](const Prepared& item) { return item.owner == owner; });
  ReleaseSRWLockExclusive(&g_lock);
}
