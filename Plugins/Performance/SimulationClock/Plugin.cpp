// WorldRate: CGameMode::Update calls CWorld::OnProcess for each elapsed 60 Hz tick (GetSkipFrameCount) and once even
// when no tick elapsed. Limit only the latter, leaving every tick, input, camera, network and rendering untouched.
// Depend on ActorLookup so this hook runs before its replacement of the per-object traversal.
//
// ReuseWorldFrames (needs WorldRate): on a frame of CGameMode::Update where nothing the world pass reads changed, the
// renderer re-queues the world it captured from the last CView::Render instead of the game rebuilding it; the UI,
// cursor and minimap are still drawn by the game that frame. A world snapshot is reused only when:
// - no simulation tick elapsed this frame, the atlas hasn't expired pages since capture, no packet arrived
//   (CSession::m_lastReceiveTick) and no surface restore is pending;
// - the camera's view matrix and eye, the viewport, the mouse, the ground cursor and the homunculus target are
//   bit-identical to the captured frame's;
// - the next refresh is not due. Expensive passes back off optional refreshes to the simulation cadence;
//   input, camera changes, packets and real ticks still invalidate the picture immediately;
// - the renderer accepted the capture (RendererCore_BeginWorldCapture), is still able to replay it, and the
//   optimization switch is on and unchanged.
// Hooks: GetSkipFrameCount (this frame's tick count), CGameMode::Update (scope, pending atlas clear / surface
// restore), CActorPickNode::Clear (the decision: Update clears the pick tree right before CView::Render; a reused
// frame keeps last frame's click areas, which match the reused picture, instead of losing them), CView::Render
// (capture or replay), CWorld::OnExitFrame, CGameMode::Initialize and CGameMode::End (the world's models, ground and
// textures are destroyed or replaced: the snapshot is dropped first). RendererCore's API is optional (resolved from
// its DLL when present): without it, or on DirectX 9/7, every frame is rendered by the game.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Client/Application/Timer.h"
#include "Client/Input/Mouse.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/CLoginMode.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Session/Session.h"
#include "Contents/Actors/ActorPickNode.h"
#include "Contents/Actors/GroundScope.h"
#include "Contents/Camera/Camera.h"
#include "Contents/World/World.h"
#include "Contents/World/WorldModelView.h"
#include "Render/Renderer.h"
#include "Render/Textures/SpriteAtlas.h"
#include "../../System/GameControl/GameControlApi.h"

#include <windows.h>

#include <cstring>
#include <cwchar>
#include <iterator>

namespace {
  constexpr const char* kName = "SimulationClock";

  const RoHostApi* g_host;
  void (CWorld::*g_onProcess)();
  int (*g_skipFrames)();
  void (CGameMode::*g_update)();
  void (CGameMode::*g_initialize)(const char*);
  void (CGameMode::*g_end)();
  void (CActorPickNode::*g_clear)();
  void (CView::*g_render)();
  void (CWorld::*g_exitFrame)();

  LONGLONG g_frequency;
  int g_rate, g_startupRate;  // extra world passes per second (panel)
  bool g_hooked;
  LONGLONG g_interval;  // QPC ticks between two extra passes
  LONGLONG g_due;       // QPC time of the next allowed extra pass
  LONGLONG g_tickInterval, g_passStart;
  bool g_busy;
  const CWorld* g_world;
  unsigned g_worldRevision;

  LONGLONG Now() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
  }

  struct WorldHook : CWorld {
    void OnProcessDetour() {
      if (!OptimizeSwitch_Enabled()) return (this->*g_onProcess)();
      const LONGLONG now = Now();
      if (g_updateTick == 0 && g_world == this && now < g_due) {
        return;  // between steps, already refreshed within the interval
      }
      g_world = this;
      // Do not catch up extra passes after a pause or a slow frame.
      g_passStart = now;
      g_due = now + (g_busy ? g_tickInterval : g_interval);
      ++g_worldRevision;
      (this->*g_onProcess)();
    }

    void OnExitFrameDetour();
  };

  // ---- World frame reuse ----------------------------------------------------------------------------------------

  // RendererCore's snapshot API (game thread only).
  bool (*g_beginCapture)();
  void (*g_finishGeometry)();
  void (*g_endCapture)();
  bool (*g_replay)();
  bool (*g_hasSnapshot)();
  void (*g_drop)();
  bool g_apiResolved;

  // What CView::Render reads besides the world's objects, at the captured frame.
  struct ViewKey {
    float view[12];
    float eye[3];
    RendererViewport viewport;
    int mouse[2];
    int overlay[4];
    int homun[3];
    unsigned received;
  };

  bool g_inUpdate;      // inside CGameMode::Update
  int g_frames = -1;    // GetSkipFrameCount of this Update, -1 before it
  void (SpriteAtlas::*g_expire)();
  bool g_reuse;         // this frame's CView::Render replays the snapshot (decided at CActorPickNode::Clear)
  bool g_snapshot;      // the renderer holds a world captured by the last CView::Render
  const CView* g_snapshotView;
  ViewKey g_snapshotKey;
  unsigned g_snapshotRevision;
  std::uint32_t g_generation;

  void ResolveApi() {
    g_apiResolved = true;
    const HMODULE core = GetModuleHandleA("RendererCore.dll");
    if (!core) {
      g_host->Log("%s: RendererCore is not loaded, world frames are always rebuilt", kName);
      return;
    }
    if (const auto circles = GetModuleHandleA("BatchedCastingCircles.dll")) {
      g_finishGeometry = reinterpret_cast<void (*)()>(GetProcAddress(circles, "BatchedCastingCircles_FinishGeometry"));
      if (!g_finishGeometry) {
        g_host->Log("%s: world reuse needs BatchedCastingCircles 1.4 or newer when installed", kName);
        return;
      }
    }
    g_beginCapture = reinterpret_cast<bool (*)()>(GetProcAddress(core, "RendererCore_BeginWorldCapture"));
    g_endCapture = reinterpret_cast<void (*)()>(GetProcAddress(core, "RendererCore_EndWorldCapture"));
    g_replay = reinterpret_cast<bool (*)()>(GetProcAddress(core, "RendererCore_ReplayWorld"));
    g_drop = reinterpret_cast<void (*)()>(GetProcAddress(core, "RendererCore_DropWorldSnapshot"));
    g_hasSnapshot = reinterpret_cast<bool (*)()>(GetProcAddress(core, "RendererCore_HasWorldSnapshot"));
    if (!g_beginCapture || !g_endCapture || !g_replay || !g_drop || !g_hasSnapshot) {
      g_beginCapture = nullptr;
      g_host->Log("%s: this RendererCore has no world snapshots, world frames are always rebuilt", kName);
      return;
    }
    g_host->Log("%s: world geometry reuse available between updates", kName);
  }

  void Drop() {
    g_reuse = false;
    if (g_snapshot) {
      g_snapshot = false;
      g_snapshotView = nullptr;
      g_drop();
    }
  }

  void ReadKey(const CView& view, ViewKey& key) {
    static_assert(sizeof(key.view) == sizeof(view.frame.view));
    std::memcpy(key.view, view.frame.view.values, sizeof(key.view));
    std::memcpy(key.eye, &view.frame.eye, sizeof(key.eye));
    key.viewport = g_renderer->viewport;
    key.mouse[0] = g_mouse.x;
    key.mouse[1] = g_mouse.y;
    key.overlay[0] = g_groundOverlaySkip;
    key.overlay[1] = g_groundOverlayA;
    key.overlay[2] = g_groundOverlayB;
    key.overlay[3] = g_groundOverlayC;
    key.homun[0] = g_session.homunAlive;
    key.homun[1] = g_session.homunEnemyX;
    key.homun[2] = g_session.homunEnemyY;
    key.received = g_session.m_lastReceiveTick;
  }

  // Whether this frame's world pass would draw what the snapshot holds. Called from CActorPickNode::Clear in
  // CGameMode::Update, after the ticks, input and camera of this frame, right before CView::Render.
  bool CanReuse() {
    if (!g_snapshot || g_frames != 0 || g_restoreSurfaces != 0) return false;
    if (!OptimizeSwitch_Enabled() || OptimizeSwitch_Generation() != g_generation) return false;
    // A real pass can run earlier than the snapshot's age limit (input, a tick or a map change).
    if (g_snapshotRevision != g_worldRevision || Now() >= g_due) return false;
    CGameMode* const mode = g_modeMgr.GetGameMode();
    if (!mode || mode->camera != g_snapshotView) return false;
    ViewKey key;
    ReadKey(*mode->camera, key);
    return std::memcmp(&key, &g_snapshotKey, sizeof(key)) == 0;
  }

  int SkipFramesDetour() {
    const int frames = g_skipFrames();
    if (g_inUpdate) g_frames = frames;
    return frames;
  }

  // Only an actual expiry pass can recycle atlas pages. It runs before the world draw,
  // so the completed tick's new geometry is safe to retain for the next frame.
  struct AtlasHook : SpriteAtlas {
    void ExpireDetour() {
      Drop();
      (this->*g_expire)();
    }
  };

  struct ModeHook : CGameMode {
    void UpdateDetour() {
      if (!g_apiResolved) ResolveApi();
      if (g_restoreSurfaces != 0 || OptimizeSwitch_Generation() != g_generation) Drop();
      g_passStart = 0;
      g_inUpdate = true;
      g_frames = -1;
      g_reuse = false;
      (this->*g_update)();
      g_inUpdate = false;
      g_reuse = false;
    }

    void InitializeDetour(const char* name) {
      Drop();
      g_world = nullptr;
      g_busy = false;
      g_passStart = 0;
      (this->*g_initialize)(name);
    }

    void EndDetour() {
      Drop();
      (this->*g_end)();
    }
  };

  void WorldHook::OnExitFrameDetour() {
    Drop();
    (this->*g_exitFrame)();
  }

  struct PickHook : CActorPickNode {
    void ClearDetour() {
      if (this == &g_actorPickNode && g_inUpdate && g_beginCapture) {
        g_reuse = CanReuse();
        if (g_reuse) return;  // keep the click areas of the picture shown again
      }
      (this->*g_clear)();
    }
  };

  struct ViewHook : CView {
    void RenderDetour() {
      if (!g_inUpdate || !g_beginCapture) return (this->*g_render)();
      if (g_reuse) {
        g_reuse = false;
        if (g_replay()) {
          g_worldViewDrawn = 1;  // as CView::Render: the camera shake steps once per drawn world
          return;
        }
        // The renderer could not replay: build the frame as the game does, from a cleared pick tree.
        Drop();
        (g_actorPickNode.*g_clear)();
      }
      const bool capturing = OptimizeSwitch_Enabled() && g_frames >= 0 && g_beginCapture();
      (this->*g_render)();
      if (!capturing) {
        Drop();
        return;
      }
      const auto now = Now();
      if (g_passStart && g_tickInterval > g_interval) {
        // Measure only frames which actually processed the world, not the age of a
        // retained picture invalidated by a mouse move. Hysteresis prevents flapping.
        const auto cost = now - g_passStart;
        g_busy = cost > g_interval / (g_busy ? 4 : 2);
        g_due = g_passStart + (g_busy ? g_tickInterval : g_interval);
      }
      if (now >= g_due) {
        g_drop();
        g_snapshot = false;
        return;
      }
      // Workers write command counts and geometry after CView::Render. The capture
      // sizes its storage in a separate pass, so both passes must see identical data.
      if (g_finishGeometry) g_finishGeometry();
      g_endCapture();
      g_snapshot = g_hasSnapshot();
      if (!g_snapshot) return;
      g_snapshotView = this;
      g_snapshotRevision = g_worldRevision;
      g_generation = OptimizeSwitch_Generation();
      ReadKey(*this, g_snapshotKey);
    }
  };

  void SetRate(int rate) {
    g_rate = rate;
    g_interval = g_frequency / rate;
    g_due = 0;  // the next pass picks up the new interval
    g_busy = false;
  }

  using gamecontrol::ControlKind;
  const gamecontrol::PanelControl controls[] = {
    {L"World refresh rate (per second)", ControlKind::Range, nullptr, 1, 1000, [](CGameMode&) { return g_rate; },
     [](CGameMode&, int v) { SetRate(v); }},
    {L"Restore startup values", ControlKind::Action, nullptr, 0, 0, nullptr,
     [](CGameMode&, int) { SetRate(g_startupRate); }},
  };
  const gamecontrol::ExtensionPanel panel = {
    L"Sim clock", L"Extra world refreshes between the game's 60 Hz ticks; lower is choppier.", controls,
    unsigned(std::size(controls)), [](CGameMode&, wchar_t* text, unsigned size) {
      swprintf_s(text, size, L"At most %d refreshes/s%ls%ls", g_rate,
                 OptimizeSwitch_Enabled() ? L"" : L"  |  /optimize off: every frame", g_busy ? L"  |  busy: 60/s" : L"");
    }};

  bool InstallReuse(const RoHostApi* host) {
    return ro::Hook(host, &GetSkipFrameCount, &SkipFramesDetour, g_skipFrames, kName) &&
           ro::Hook(host, &SpriteAtlas::ClearExpired, &AtlasHook::ExpireDetour, g_expire, kName) &&
           ro::HookVirtual<&CGameMode::Update>(host, &ModeHook::UpdateDetour, g_update, kName) &&
           ro::HookVirtual<&CGameMode::Initialize>(host, &ModeHook::InitializeDetour, g_initialize, kName) &&
           ro::HookVirtual<&CGameMode::End>(host, &ModeHook::EndDetour, g_end, kName) &&
           ro::Hook(host, &CWorld::OnExitFrame, &WorldHook::OnExitFrameDetour, g_exitFrame, kName) &&
           ro::Hook(host, &CActorPickNode::Clear, &PickHook::ClearDetour, g_clear, kName) &&
           ro::HookVirtual<&CView::Render>(host, &ViewHook::RenderDetour, g_render, kName);
  }
}

namespace {
  // Everything a load starts from, RendererCore's API resolved again at the first Update.
  void ResetState() {
    g_hooked = false;
    g_due = g_passStart = 0;
    g_busy = false;
    g_world = nullptr;
    g_worldRevision = 0;
    g_beginCapture = nullptr;
    g_finishGeometry = nullptr;
    g_endCapture = nullptr;
    g_replay = nullptr;
    g_hasSnapshot = nullptr;
    g_drop = nullptr;
    g_apiResolved = false;
    g_inUpdate = false;
    g_frames = -1;
    g_reuse = false;
    g_snapshot = false;
    g_snapshotView = nullptr;
    g_snapshotRevision = 0;
    g_generation = 0;
  }
}

// Hooks are removed by the host; the world snapshot RendererCore keeps for this plugin is dropped.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  Drop();
  ResetState();
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  ResetState();
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_host = host;
  const long long rate = host->SettingInt(kName, "WorldRate");
  const bool reuse = host->SettingBool(kName, "ReuseWorldFrames");
  if (rate <= 0) {
    if (reuse) host->Log("%s: ReuseWorldFrames needs a WorldRate above 0, off", kName);
    host->Log("%s: WorldRate 0, the world refreshes every frame as the game does; nothing to do", kName);
    return true;
  }
  LARGE_INTEGER frequency;
  QueryPerformanceFrequency(&frequency);
  g_frequency = frequency.QuadPart;
  g_startupRate = static_cast<int>(rate);
  SetRate(g_startupRate);
  g_tickInterval = frequency.QuadPart / 60;
  host->Log("%s: between the game's 60 Hz steps, the world refreshes at most %lld times per second", kName, rate);
  if (!ro::Hook(host, &CWorld::OnProcess, &WorldHook::OnProcessDetour, g_onProcess, kName)) return false;
  g_hooked = !reuse || InstallReuse(host);
  return g_hooked;
}

RO_PLUGIN_EXPORT const gamecontrol::ExtensionPanel* GameControl_GetPanelV1() { return g_hooked ? &panel : nullptr; }
