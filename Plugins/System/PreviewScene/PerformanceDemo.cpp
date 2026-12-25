// Performance previews.
//
// Live scenes, for the three plugins whose effect is visible, drive the game's own paths:
// - FixCameraShakeFps: CGameMode::SendMsg(MM_QUAKE), the earthquake message, which honours the game's shake option.
// - AdaptiveCorpses: a burst of 40 CGameMode::SpawnCorpse bodies (the call CGameActor::MakeCorpse makes) using the
//   sprite of a Poring spawned in the room, which is the plugin's 32-per-second trigger.
// - ParticleRenderer: EffectActor::LaunchEffect on the player (Blessing and Detoxify).
//
// Benchmark authoring (scripts/performance_previews.py) sets RO_PREVIEW_BENCH_OUT to an absolute JSON path. Then
// PerformanceTiming removes the preview frame cap and PerformanceDemo alternates "/optimize off" and "/optimize on"
// through the chat command path (CSession::GetTalkType, MM_PROCESS_TALK_TYPE) in paired windows of the same scene,
// recording main-thread CPU cycles and wall time per frame. Cycles exclude sleeps, so the frame sleep that
// "/optimize off" gives back does not count. The file is written once every window completed; nothing otherwise.
#include "PerformanceDemo.h"
#include "CameraDemo.h"
#include "Combat.h"
#include "RoPlugin.h"

#include "Client/Input/Mouse.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Session/Session.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/EffectActors.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Camera/Camera.h"
#include "Contents/Effects/Core/EffectActor.h"
#include "Contents/Effects/Core/EffectTypes.h"
#include "Contents/World/World.h"
#include "Contents/World/WorldModelView.h"
#include "Resource/Sprites/ActionResource.h"
#include "Resource/Sprites/SpriteResource.h"
#include "Resource/World/TerrainResource.h"
#include "Utility/Math/Vector3d.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <windows.h>

namespace {
  constexpr unsigned kMonsterGid = 0x7f000001;  // Combat.cpp's room monster
  constexpr unsigned kWarmupMs = 4000, kWindowMs = 2000, kSettleMs = 300, kPairs = 6;
  constexpr unsigned kWindows = kPairs * 2;

  bool Is(const char* plugin, const char* name) { return std::strcmp(plugin, name) == 0; }

  // ---- Benchmark authoring ----
  wchar_t g_output[MAX_PATH];
  bool g_bench;
  LARGE_INTEGER g_frequency;

  struct Window {
    bool optimized;
    unsigned frames;
    unsigned long long cycles, ticks;
  } g_windows[kWindows];
  unsigned g_window;
  bool g_done, g_sampling;
  unsigned long long g_lastCycles;
  LONGLONG g_lastTick;

  // Pairs alternate their order (off/on, on/off, ...) so a slow drift weighs on both arms alike.
  bool Optimized(unsigned window) { return ((window / 2) & 1) ? !(window & 1) : (window & 1) != 0; }

  void Optimize(CGameMode* mode, bool on) {
    char off[] = "/optimize off", onText[] = "/optimize on";
    char* text = on ? onText : off;
    std::string parts[3];
    int talkType = 0;
    g_session.GetTalkType(text, &talkType, parts);
    mode->SendMsg(MM_PROCESS_TALK_TYPE, talkType, reinterpret_cast<int>(parts), 0, 0);
  }

  void Write(const char* plugin, const RoHostApi* host) {
    std::string json = "{\"plugin\":\"";
    json += plugin;
    char line[192];
    std::snprintf(line, sizeof(line), "\",\"frequency\":%lld,\"window_ms\":%u,\"settle_ms\":%u,\"windows\":[",
                  g_frequency.QuadPart, kWindowMs, kSettleMs);
    json += line;
    for (unsigned i = 0; i < kWindows; ++i) {
      const Window& w = g_windows[i];
      std::snprintf(line, sizeof(line), "%s{\"optimized\":%s,\"frames\":%u,\"cycles\":%llu,\"ticks\":%llu}",
                    i ? "," : "", w.optimized ? "true" : "false", w.frames, w.cycles, w.ticks);
      json += line;
    }
    json += "]}\n";
    // Write beside the target, then rename: the authoring script only ever sees a complete file.
    std::wstring temporary = std::wstring(g_output) + L".part";
    const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    const bool ok = file != INVALID_HANDLE_VALUE &&
                    WriteFile(file, json.data(), static_cast<DWORD>(json.size()), &written, nullptr) &&
                    written == json.size();
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (ok && MoveFileExW(temporary.c_str(), g_output, 0)) {
      host->Log("PreviewScene: %s benchmark, %u paired windows written", plugin, kWindows);
    } else {
      DeleteFileW(temporary.c_str());
      host->Log("PreviewScene: %s benchmark could not be written (error %lu)", plugin, GetLastError());
    }
  }

  void Bench(CGameMode* mode, const char* plugin, unsigned elapsed, const RoHostApi* host) {
    if (g_done || !mode->scene || !mode->scene->player) return;
    static unsigned nextEffect;
    // The same workload in every window: the BenchmarkScene crowd copies this monster, and an effect every second.
    if (!mode->scene->GetGameActorByAID(kMonsterGid)) preview::Spawn(*mode, 1002, 22, 20);
    if (elapsed >= nextEffect) {
      static_cast<EffectActor*>(mode->scene->player)->LaunchEffect(EF_MAGNUMBREAK, vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
      nextEffect = elapsed + 1000;
    }
    ULONG64 cycles = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles);
    LARGE_INTEGER tick;
    QueryPerformanceCounter(&tick);
    if (elapsed < kWarmupMs) {
      if (!g_window && !g_sampling) {
        Optimize(mode, Optimized(0));
        g_windows[0].optimized = Optimized(0);
        g_sampling = true;
      }
      g_lastCycles = cycles;
      g_lastTick = tick.QuadPart;
      return;
    }
    const unsigned at = elapsed - kWarmupMs;
    const unsigned window = at / kWindowMs;
    if (window != g_window) {
      if (window >= kWindows) {
        g_done = true;
        Optimize(mode, true);
        Write(plugin, host);
        return;
      }
      g_window = window;
      g_windows[window].optimized = Optimized(window);
      Optimize(mode, g_windows[window].optimized);
    } else if (at % kWindowMs >= kSettleMs) {
      Window& w = g_windows[window];
      ++w.frames;
      w.cycles += cycles - g_lastCycles;
      w.ticks += static_cast<unsigned long long>(tick.QuadPart - g_lastTick);
    }
    g_lastCycles = cycles;
    g_lastTick = tick.QuadPart;
  }

  // ---- Live scenes ----
  unsigned next, effect;

  // Called on every frame: the manager sends the scene's own view around the time the demo starts.
  void Frame(unsigned rotation, unsigned distance, unsigned tilt) {
    if (preview::UserInControl()) return;
    using SetView = bool (*)(unsigned, unsigned, unsigned, bool);
    const HMODULE scene = GetModuleHandleA("BenchmarkScene.dll");
    const auto view = scene ? reinterpret_cast<SetView>(GetProcAddress(scene, "BenchmarkScene_ViewV1")) : nullptr;
    if (view) view(rotation, distance, tilt, false);
  }

  void Shake(CGameMode* mode, unsigned elapsed) {
    Frame(45, 130, 25);
    if (elapsed < next) return;
    preview::Quake(*mode, 3000);
    next = elapsed + 3000;
  }

  void Corpses(CGameMode* mode, unsigned elapsed) {
    CWorld* world = mode->scene;
    if (!world->terrain) return;
    CGameActor* source = world->GetGameActorByAID(kMonsterGid);
    if (!source) {
      preview::Spawn(*mode, 1002, 22, 20);
      return;
    }
    if (elapsed < 800 || elapsed < next || !source->render.sprite || !source->render.action) return;
    Frame(45, 220, 40);
    next = elapsed + 1500;
    const char* sprite = source->render.sprite->GetName();
    const char* action = source->render.action->GetName();
    const vector3d& centre = world->player->placement.position;
    const float cell = static_cast<float>(world->terrain->cellSize);
    // 40 bodies on a 8 x 5 grid in front of the player: above the 32-per-second burst threshold.
    for (int i = 0; i < 40; ++i) {
      const float x = centre.x + (static_cast<float>(i % 8) - 3.5f) * cell * 1.8f;
      const float z = centre.z + (static_cast<float>(i / 8) - 2.0f) * cell * 1.8f;
      mode->SpawnCorpse(x, world->terrain->Height(x, z), z, action, sprite, MONSTER_SPRITE_ACTION_DEAD, 0,
                        static_cast<float>((i * 45) % 360));
    }
  }

  void Effects(CGameMode* mode, unsigned elapsed) {
    Frame(45, 150, 24);
    if (elapsed < next) return;
    auto* player = static_cast<EffectActor*>(mode->scene->player);
    // Effects made of the sprite particles ParticleDensity thins out, in turn and overlapping.
    player->LaunchEffect(effect++ & 1 ? EF_DETOXICATION : EF_BLESSING, vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
    next = elapsed + 400;
  }
}

namespace preview {
  bool InitPerformanceTiming(const RoHostApi* host) {
    QueryPerformanceFrequency(&g_frequency);
    const DWORD length = GetEnvironmentVariableW(L"RO_PREVIEW_BENCH_OUT", g_output, MAX_PATH);
    if (!length) return true;
    const bool absolute = length < MAX_PATH - 5 && g_output[1] == L':' && (g_output[2] == L'\\' || g_output[2] == L'/');
    g_bench = absolute && GetFileAttributesW(g_output) == INVALID_FILE_ATTRIBUTES;
    host->Log(g_bench ? "PreviewScene: benchmark authoring, uncapped frames" :
                        "PreviewScene: RO_PREVIEW_BENCH_OUT must be a new absolute path; benchmark off");
    return true;
  }

  void Quake(CGameMode& game, int duration) {
    game.SendMsg(MM_QUAKE, duration, 0, 0, 0);
    float horizontal = 4.0f, distance = 1.0f, pitch = 0.8f;
    game.SendMsg(MM_SETQUAKEINFO, reinterpret_cast<int>(&horizontal), reinterpret_cast<int>(&distance), reinterpret_cast<int>(&pitch), 0);
  }

  bool PerformanceTiming() { return g_bench && !g_done; }

  void PerformanceDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs, const RoHostApi* host) {
    if (!*plugin) return;
    if (g_bench) {
      Bench(mode, plugin, elapsedMs, host);
      return;
    }
    static unsigned last;
    if (elapsedMs < last) next = effect = 0;  // the scene restarted
    last = elapsedMs;
    if (!mode->scene || !mode->scene->player) return;
    if (g_mouse.x < 0) g_groundOverlaySkip = 1;  // the game leaves its cell cursor where the mouse last was
    if (Is(plugin, "FixCameraShakeFps")) Shake(mode, elapsedMs);
    else if (Is(plugin, "AdaptiveCorpses")) Corpses(mode, elapsedMs);
    else if (Is(plugin, "ParticleRenderer")) Effects(mode, elapsedMs);
  }
}
