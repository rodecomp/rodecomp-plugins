// The manager supplies a dedicated STATIC and sizes the child from then on. Replace only the launcher window
// setup: the client still initializes its renderer, creates the login UI and presents to its own HWND.
// Restart-only: it replaces InitApp at startup and is the preview worker that calls SetPlugins, so it must never be unloaded by that call.
#include "RoPlugin.h"
#include "ProviderApi.h"
#include "Combat.h"
#include "CameraDemo.h"
#include "CharacterDemo.h"
#include "ChatDemo.h"
#include "FpsCounter.h"
#include "GraphicsDemo.h"
#include "InterfaceDemo.h"
#include "LocalPlay.h"
#include "LoginDemo.h"
#include "Overlay.h"
#include "PerformanceDemo.h"
#include "ScreenshotDemo.h"
#include "Startup.h"
#include "WindowDemo.h"
#include "Archive/GPakUpdate.h"
#include "UI/GameSettings/TalkType.h"
#include "UI/GameSettings/GameSettingsUI.h"
#include <cstdio>

#include "Client/Application/Timer.h"
#include "UI/Window/UIRegisterMgr.h"
#include "UI/Chat/UINewChatWnd.h"
#include "Contents/Hotkeys/UserHotkeyMgr.h"
#include "Client/Application/ApplicationWindow.h"
#include "Client/Application/ApplicationMessages.h"
#include "Client/Mode/ModeMgr.h"
#include "Contents/Camera/Camera.h"
#include "Contents/World/World.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Actors/Skill.h"
#include "Contents/Skills/ClientSkills.h"
#include "Contents/Sound/SoundConfiguration.h"
#include "Contents/Sound/SoundMgr.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "Contents/Items/ItemDescription.h"
#include "Contents/Items/ItemId.h"
#include "Contents/Items/ItemInfoMgr.h"
#include "Contents/Items/EnchantMgr.h"
#include "Contents/Items/ItemDBToIDMgr.h"
#include "Contents/Items/ItemReformMgr.h"
#include "Contents/Items/NeoPackageItemMgr.h"
#include "Contents/Items/SelectPackageItemMgr.h"
#include "Contents/Messenger/EquipmentPropertiesMgr.h"
#include "Contents/Actors/RenderObject.h"
#include "Render/Primitives/SpriteQuad.h"
#include "Contents/World/WorldModelLoading.h"
#include "LiveInfo.h"
#include "Resource/ResourceMgr.h"
#include "Client/Application/Launcher.h"
#include "Client/Application/Registry.h"
#include <intrin.h>
#include "Client/Input/Mouse.h"
#include "Client/Mode/CLoginMode.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Replay/Replay.h"
#include "Client/Session/Session.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Contents/Configuration/ServiceOptions.h"
#include "Contents/Navigation/NavigationManager.h"
#include "Contents/UserData/AccountLinkedUserDataMgr.h"
#include "Render/Device/DisplayMode.h"
#include "Render/DeviceContext/DCSurface.h"
#include "Render/DX7/RenderSystemDX7.h"
#include "UI/Window/UIWindowMgr.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <vector>
#include <windows.h>
#include <dwmapi.h>

extern char s_hourlyBannerState;
extern int s_hourlyBannerAlpha;

// Launcher.cpp exports this function but Launcher.h does not declare it.
int InitApp(HINSTANCE instance, int showCommand);
std::pair<bool, std::string> InitializeManagers();
int RemovePath(std::string path, int depth, bool file);

namespace preview {
  bool MountRoom(const RoHostApi* host, const char* name);
  void ReportArchive(const char* stage);
}

namespace {
  constexpr const char* kName = "PreviewScene";
  const RoHostApi* g_host;
  char g_provider[96], g_category[32];
  ULONGLONG g_started;
  decltype(&CSession::InitClientData) g_clientData;
  void Stage(const char* label) {
    IO_COUNTERS io{};
    GetProcessIoCounters(GetCurrentProcess(), &io);
    g_host->Log("%s: %s +%llu ms, %llu read operations, %llu KiB", kName, label, GetTickCount64() - g_started,
                io.ReadOperationCount, io.ReadTransferCount / 1024);
    if (g_replayMode) preview::ReportArchive(label);
  }
  decltype(&InitializeManagers) g_managers;
  decltype(&RenderSystemHolder::CreateRenderer) g_rendererStart;
  int g_activeBackend;
  std::pair<bool, std::string> InitializeProfiled() {
    auto result = g_managers();
    Stage("managers");
    return result;
  }
  struct RenderProfile : RenderSystemHolder {
    CRenderer* CreateRendererDetour() {
      Stage("device");
      auto* renderer = (this->*g_rendererStart)();
      Stage("renderer");
      if (renderer) {
        g_activeBackend = Backend();
        g_host->Log("%s: active renderer %d", kName, g_activeBackend);
      }
      return renderer;
    }
  };
  // The game sizes the world by the window's height but sprites, damage digits and their spacing by its width
  // (CRenderer::SetSize: uiScaleX = width / 640, uiScaleY = height / 480), so their relative size depends on the
  // window's shape. The preview's panel rarely has the shape of the player's game window: give sprites the ratio to
  // the world they have in the player's configured resolution, so the preview shows them as the game will.
  decltype(&CRenderer::SetSize) g_setSize;
  struct ViewportShape : CRenderer {
    void SetSizeDetour(int columns, int rows) {
      (this->*g_setSize)(columns, rows);
      if (g_configuredScreenWidth > 0 && g_configuredScreenHeight > 0)
        this->viewport.uiScaleX = this->viewport.uiScaleY * (g_configuredScreenWidth * 480.0f) / (g_configuredScreenHeight * 640.0f);
    }
  };
  // The game leans a sprite's upper edge toward the camera by its height in pixels (1 / ((top - y) * g_tangent + depth)).
  // At the game's own distances the two edges are almost as near. The preview's camera comes closer: there the upper edge
  // of a tall sprite is several times nearer than the lower one, and the perspective squeezes the picture flat (a torch's
  // flame looks as if it lay on its side). The edges are kept close to each other.
  decltype(&CRenderObject::DrawQuad) g_drawQuad;
  struct NearSprite : CRenderObject {
    void DrawQuadDetour(const SpriteQuad& quad, const std::uint32_t* palette, int blend, float offsetX, float offsetY, int depthOffset) {
      constexpr float kMostLean = 1.2f;
      if (quad.bottomRhw <= 0.0f || (quad.topRhw > 0.0f && quad.topRhw <= quad.bottomRhw * kMostLean))
        return (this->*g_drawQuad)(quad, palette, blend, offsetX, offsetY, depthOffset);
      SpriteQuad kept = quad;
      kept.topRhw = quad.bottomRhw * kMostLean;
      (this->*g_drawQuad)(kept, palette, blend, offsetX, offsetY, depthOffset);
    }
  };
  bool g_itemTables = true;  // see ShowsItems
  struct SessionProfile : CSession {
    void InitClientDataDetour() {
      Stage("client data start");
      preview::WarmDevice(g_provider);
      if (g_replayMode) preview::WarmFonts();
      (this->*g_clientData)();
      // Without the item tables: the looks of the items the rooms' characters hold, as those tables give them.
      if (!g_itemTables) {
        constexpr struct { int item, look; } kHeld[] = {{ITEMID_SWORD, 2}, {2105, 3}, {28901, 1}};
        for (const auto& held : kHeld) EnsureItemDescription(held.item, g_itemDescriptions).viewId = held.look;
      }
      // The indoor lab room uses the game's own indoor camera: add it to indoorRswTable.txt's sorted list so
      // CSession::IsIndoorMapName (and FreeIndoorCamera's hook on it) treat it like prt_in.
      static char indoorRoom[] = "ro_lab_indoor.rsw";
      auto& names = this->m_indoorRswNames;
      const auto at = std::lower_bound(names.begin(), names.end(), indoorRoom,
                                       [](const char* l, const char* r) { return std::strcmp(l, r) < 0; });
      // LoadTokens reserves 4096 entries in the exe's heap; never let this plugin's CRT reallocate the buffer.
      if (at == names.end() || std::strcmp(*at, indoorRoom)) {
        if (names.size() < names.capacity()) names.insert(at, indoorRoom);
        else g_host->Log("%s: indoor map list is full, ro_lab_indoor keeps the outdoor camera", kName);
      }
      Stage("client data end");
    }
  };
  // RO_PREVIEW_ITEMS: this worker's scenes show items (fixed for its life, see kind() in preview.rs). The other generated
  // landscapes have an empty inventory and no item events, and no plugin's login scene names an item. Recordings and the
  // plain login screen keep every table.
  bool ShowsItems(bool replay) {
    if (GetEnvironmentVariableA("RO_PREVIEW_ITEMS", nullptr, 0) || GetEnvironmentVariableA("RO_BENCH_PROFILE", nullptr, 0) ||
        (replay ? !GetEnvironmentVariableA("RO_PREVIEW_MAP", nullptr, 0) : !*g_provider)) return true;
    g_itemTables = false;
    g_host->Log("%s: no scene of this worker shows an item: item tables skipped", kName);
    return false;
  }
  template<class T>
  struct LandscapeItems : T {
    bool EmptyInventory() { return true; }
  };
  template<class T>
  bool SkipInventory(bool (T::*load)()) {
    return g_host->Replace(ro::Address(load), ro::Address(&LandscapeItems<T>::EmptyInventory), kName);
  }
  // No black fades between scenes. Hooked, not replaced: ScreenFade's own detours, hooked later, still run first.
  decltype(&CMode::FadeOutMode) g_fadeOut;
  decltype(&CMode::DrawFadeIn) g_fadeIn;
  struct InstantTransition : CMode {
    std::uint32_t LeaveHiddenMode(int) { return 0; }
    // Without a request the game's own draws nothing; plugins that draw after it (MapDebug) are in the same chain.
    void Reveal() {
      fadeInRequested = 0;
      (this->*g_fadeIn)();
    }
  };
  HWND g_container;
  DWORD g_managerPid;
  bool g_ready;
  decltype(&CLoginMode::Initialize) g_initialize;
  decltype(&CGameMode::Initialize) g_gameInitialize;
  char g_recording[85];
  ULONGLONG g_demoStart;
  bool IsDemo(const char* name) { return std::strcmp(g_provider, name) == 0; }
  bool InCategory(const char* name) { return std::strcmp(g_category, name) == 0; }
  using Scenario = void (*)(CGameMode*, const char*, unsigned);
  Scenario g_demo;
  bool g_muted;
  int g_volume = 100;  // the manager's volume for previews, in percent
  int MasterVolume() { return g_volume * 127 / 100; }
  // Miles' master volume scales all it plays, what is already playing too, and the game's own volumes stay as they are.
  void ApplyVolume(void* driver) {
    const int volume = g_muted ? 0 : g_volume;
    preview::SilenceBeeps(volume == 0);
    using SetMaster = void(WINAPI*)(void*, int);
    static const auto setMaster =
        reinterpret_cast<SetMaster>(GetProcAddress(GetModuleHandleA("mss32.dll"), "_AIL_set_digital_master_volume@8"));
    if (driver && setMaster) setMaster(driver, volume ? MasterVolume() : 0);
  }
  decltype(&CSoundMgr::PlayWave) g_playWave;
  struct QuietGame : CSoundMgr {
    // Miles rounds effect volume * master / 127 down, so a player's low effect volume would be silent well before the
    // slider's end. For the call, raise it to the least that is still heard.
    void PlayWaveDetour(const char* name, float x, float y, float z, int maximumDistance, int minimumDistance, float scale,
                        int unused) {
      const int own = this->sampleVolume;
      if (own > 0 && MasterVolume() > 0) this->sampleVolume = (std::max)(own, (126 + MasterVolume()) / MasterVolume());
      (this->*g_playWave)(name, x, y, z, maximumDistance, minimumDistance, scale, unused);
      this->sampleVolume = own;
    }
  };
  // Silent while hidden, and while the other client of a before/after pair is on screen and plays the same sounds.
  void Mute(bool on) {
    if (!g_soundMgr || on == g_muted) return;
    g_muted = on;
    ApplyVolume(g_soundMgr->driver);
  }
  decltype(&PumpApplicationMessages) g_pump;
  bool g_sceneReady;
  // Pumps since the scene became ready, up to 2: then a whole frame of it was drawn between two of them. The manager
  // is told "ready" only then, so that it never reveals the game's loading screen.
  int g_scenePumps;
  bool g_loadingWorld;
  ULONGLONG g_nextFrame;
  bool g_connected;
  DWORD g_sequence;
  HANDLE g_input, g_output;

  // One outstanding request: six little-endian words plus a fixed key; six words and the live info rows back. Anonymous
  // pipes are inherited exclusively by the preview child. Never wait for input in the game loop.
  constexpr DWORD kProtocol = 0x52500003;
  struct Reply {
    DWORD words[6];
    char info[488];
  };
  enum Command : DWORD { Hello = 1, Status, Play, Pause, Restart, Shutdown, View, Setting, Restore, Switch, Pair, Focus, Volume };
  // Before/after: the manager shows a second client, without the plugin, at the same place, and cuts both at a divider.
  // Pair gives each the other's window (0: alone again) and the tick both start their demo from. The one the user acts
  // on sends its input to the other as kMirror + the message, and its view as kMirrorView + the value's index.
  constexpr UINT kMirror = WM_APP, kMirrorView = WM_APP + 0x400, kMirrorControl = kMirrorView + 5, kMirrorStart = kMirrorControl + 1;
  HWND g_peer;
  bool g_without;  // this is the client without the plugin
  bool g_leads;    // the user's last input came to this client's own window
  float g_sentView[5];
  vector3d g_startPosition;  // the player's place and facing when the scene opened
  float g_startAngle;
  using ViewState = bool (*)(float (&)[5], bool);
  ViewState g_viewState;
  // A Switch arrives with the new environment in RO_PREVIEW_SWITCH (a file the manager wrote in the state directory):
  // lines KEY=VALUE for the RO_PREVIEW_* / RO_BENCH_* variables, then PLUGINS=<names>. It is applied while the game
  // is between modes (the replay restart path), so no plugin detour is on the stack when the host unloads it.
  bool g_switchPending;
  bool g_switchLeaving;  // the mode still has to be left (LeaveForSwitch)
  char g_previousSetting[96];  // the focused setting before the switch
  bool g_skipView;  // the manager's first View after a switch would undo the view the user keeps
  char g_switchPlugins[8192];
  ULONGLONG g_switchStarted;  // when the manager's Switch arrived, until the next scene is ready
  bool ReadSwitch();
  preview::Setting g_setting;
  using GraphicsSetting = bool (*)(const char*, const char*, int, bool);
  GraphicsSetting g_graphicsSetting;
  bool g_generated;
  decltype(&RegCreateKeyExA) g_createKey;

  // CGameMode::End saves POS under the server's NameBaloon key even on a replay. Do not create the key.
  LSTATUS WINAPI CreateKey(HKEY root, LPCSTR path, DWORD reserved, LPSTR cls, DWORD options, REGSAM access,
                           LPSECURITY_ATTRIBUTES security, PHKEY result, LPDWORD disposition) {
    if (root == HKEY_LOCAL_MACHINE && path && g_subKey && std::strstr(path, "\\NameBaloon\\")) {
      HMODULE caller = nullptr;
      if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             static_cast<const char*>(_ReturnAddress()), &caller) && caller == GetModuleHandleA(nullptr)) {
        char expected[512];
        std::snprintf(expected, sizeof(expected), "%s\\NameBaloon\\%s", g_subKey, g_session.m_serverName.c_str());
        if (std::strcmp(path, expected) == 0) return ERROR_ACCESS_DENIED;
      }
    }
    return g_createKey(root, path, reserved, cls, options, access, security, result, disposition);
  }
  using SetView = bool (*)(unsigned, unsigned, unsigned, bool);
  SetView g_setView;
  void (*g_resetView)();
  bool g_mouseLeft;  // the cursor left the scene (ParkMouse)
  bool g_engaged;    // the user clicked into the scene and has not left it since
  // ThirdPerson holds the Windows cursor while the game is in front.
  bool HoldsCursor() { return IsDemo("ThirdPerson") && GetModuleHandleW(L"ThirdPerson.dll"); }
  // What these change happens between the game's 15.6 ms clock steps: the usual frame cap would hide it.
  bool NeedsEveryFrame() {
    return preview::FpsCounterShown() || IsDemo("ThirdPerson") || IsDemo("SmoothSprites") || IsDemo("FixCameraShakeFps");
  }
  // The user drags the divider: the manager's window has the mouse (its windows and the games' share one input queue).
  bool DividerDragged() { return g_peer && GetCapture() == GetAncestor(g_container, GA_ROOT); }
  // Ends what the click began: the plugins see the game in the background again (ForegroundWindow). The cursor is
  // freed here as well, since a hidden or closing scene runs no further frame of the plugin that clipped it.
  void ReleaseInput() {
    if (!g_engaged) return;
    g_engaged = false;
    if (!HoldsCursor()) return;
    if (GetCapture() == hWnd) ReleaseCapture();
    ClipCursor(nullptr);
    SetCursor(LoadCursorA(nullptr, IDC_ARROW));
  }
  decltype(&GetForegroundWindow) g_foreground;
  struct Step { unsigned at, action, a, b, c; };
  Step g_steps[32];
  unsigned g_stepCount, g_nextStep;
  int g_cycleStart;
  bool g_repeatSteps;
  bool g_hud;
  unsigned g_clipMs;
  ULONGLONG g_captureAt;
  using RecordClip = bool (*)(bool);
  bool g_recordingClip;  // VideoRecorder's clip started, ended at g_captureAt

  bool ReadTimeline() {
    char text[2048];
    const DWORD size = GetEnvironmentVariableA("RO_PREVIEW_STEPS", text, sizeof(text));
    if (!size) return true;
    if (size >= sizeof(text)) return false;
    const char* p = text;
    const char* end = p + size;
    bool spawned = false;
    while (p < end) {
      if (g_stepCount == 32) return false;
      Step& step = g_steps[g_stepCount];
      for (unsigned* field : {&step.at, &step.action, &step.a, &step.b, &step.c}) {
        const auto result = std::from_chars(p, end, *field);
        if (result.ec != std::errc{} || result.ptr == end || *result.ptr != (field == &step.c ? ';' : ',')) return false;
        p = result.ptr + 1;
      }
      if (step.at > 59000 || (g_stepCount && step.at <= g_steps[g_stepCount - 1].at)) return false;
      switch (step.action) {
      case 1:
        if (spawned || step.a < 1001 || step.a > 3999 || step.b < 2 || step.b > 37 || step.c < 2 || step.c > 37) return false;
        spawned = true;
        break;
      case 2:
        if (!spawned || !step.a || step.a > 99999999 || step.b > 1 || step.c) return false;
        break;
      case 3:
        if (step.a >= 360 || step.b < 100 || step.b > 800 || step.c < 10 || step.c > 89) return false;
        break;
      default: return false;
      }
      ++g_stepCount;
    }
    return true;
  }

  void RunTimeline() {
    if (!g_stepCount) return;
    auto& replay = Replay::Instance();
    if (replay.state != REPLAY_STATE_PLAYING) return;
    if (g_nextStep == g_stepCount) {
      if (!g_repeatSteps || replay.elapsed - g_cycleStart < static_cast<int>(g_steps[g_stepCount - 1].at + 1600)) return;
      // A stationary target survives hits. Reuse it instead of forcing a map switch and two black fades.
      g_nextStep = g_steps[0].action == 1 ? 1 : 0;
      g_cycleStart = replay.elapsed;
      if (g_nextStep == g_stepCount) return;
    }
    auto* game = g_modeMgr.GetGameMode();
    if (!game) return;
    const auto& step = g_steps[g_nextStep];
    if (replay.elapsed - g_cycleStart < static_cast<int>(step.at)) return;
    const bool ok = step.action == 1 ? preview::Spawn(*game, step.a, step.b, step.c) :
                    step.action == 2 ? preview::Attack(*game, step.a, step.b != 0) :
                    g_setView && g_setView(step.a, step.b, step.c, g_hud);
    if (!ok) {
      g_host->Log("%s: scene step %u failed at %u ms", kName, g_nextStep + 1, step.at);
      g_modalImmediate = 1;
      return;
    }
    ++g_nextStep;
    if (!g_cycleStart && g_nextStep == g_stepCount) g_host->Log("%s: %u scene actions completed", kName, g_stepCount);
  }
  bool ValidContainer();
  // Leaves the current mode for the switch. A modal box runs the mode's Update inside its own loop: answer Cancel and
  // come back on a later pump, when that loop has returned.
  void LeaveForSwitch() {
    if (!g_windowMgr.modalWindows.empty()) {
      g_windowMgr.modalResponse = ID_CANCEL;
      return;
    }
    g_switchLeaving = false;
    if (auto* game = g_modeMgr.GetGameMode()) game->SendMsg(MM_RESTART_REPLAY, 0, 0, 0, 0);
    else g_modeMgr.Switch(MT_LOGIN, "login.rsw");
  }
  // Takes the game's drawn cursor away with the real one, once the game has seen the buttons released: a window being
  // dragged follows the cursor until then.
  void ParkMouse() {
    if (!g_mouseLeft || g_mouse.pendingButtons[0] || g_mouse.pendingButtons[1] || g_mouse.previousButtons[0] ||
        g_mouse.previousButtons[1]) return;
    g_mouseLeft = false;
    g_mouse.SetX(-100);
    g_mouse.SetY(-100);
  }

  // GetTickCount's value at a moment of the last 49 days, on GetTickCount64's scale. Every client reads the same clock.
  ULONGLONG SinceTick(DWORD tick) { return GetTickCount64() - (GetTickCount() - tick); }

  // Both clients of a pair begin with the world as the map opened it: one of them has already played part of its scene.
  // The demo then spawns its actors again.
  void ResetWorld(CGameMode& game) {
    CWorld* world = game.scene;
    if (!world || !world->player) return;
    std::vector<CGameActor*> others;
    for (CGameActor* actor : world->actors)
      if (actor && actor != world->player) others.push_back(actor);
    for (CGameActor* actor : others) actor->SendMsg(nullptr, AM_OUTOFSIGHT, 0, 0, 0, 0, 0, 0);
    std::vector<std::uint32_t> units;
    for (CSkill* unit : world->skills)
      if (unit) units.push_back(unit->skillAid);
    for (const std::uint32_t unit : units) world->RemoveSkill(unit);
    CPlayer& player = *world->player;
    player.SetState(ST_STAND, true);
    player.damageDest = {g_startPosition.x, g_startPosition.z};
    player.placement.position = g_startPosition;
    player.render.angle = g_startAngle;
  }

  void MirrorInput(UINT message, WPARAM wParam, LPARAM lParam) {
    if (IsDemo("ThirdPerson")) return;  // it holds the cursor, and its view has nothing in common with the game's
    g_leads = true;
    if (g_peer) PostMessageA(g_peer, kMirror + message, wParam, lParam);
  }

  // A drag can begin one frame later in the other client: the view itself is sent, not only the input that turns it.
  void MirrorView() {
    float view[5];
    if (!g_peer || !g_leads || !g_viewState || !g_viewState(view, false)) return;
    for (int i = 0; i < 5; ++i) {
      if (view[i] == g_sentView[i]) continue;
      g_sentView[i] = view[i];
      LPARAM bits;
      std::memcpy(&bits, &view[i], sizeof(bits));
      PostMessageA(g_peer, kMirrorView + i, 0, bits);
    }
  }

  // A live edit of another setting: the demo starts over with the events that show that one. A graphics demo starts over
  // for each new value too, so that every value shows the same events. List items arrive as "<Key>.<index>". `tick`:
  // when the edit was made, from which both clients of a pair play.
  void FocusSetting(const char* key, DWORD tick) {
    char name[40], current[40] = "";
    std::snprintf(name, sizeof(name), "%.*s", static_cast<int>(std::strcspn(key, ".")), key);
    const bool same = GetEnvironmentVariableA("RO_PREVIEW_SETTING", current, sizeof(current)) < sizeof(current) && !std::strcmp(name, current);
    if (same && !InCategory("Graphics")) return;
    if (!same) SetEnvironmentVariableA("RO_PREVIEW_SETTING", name);
    preview::ClearLiveInfo();
    preview::InstallGraphicsDemo(g_host);
    g_demoStart = SinceTick(tick);
  }

  // The windows every map opens. A scene starts without them and its demo shows the ones its plugin changes. Hidden,
  // not closed: the game uses some of them (the replay controls) without checking that they exist.
  void HideDefaultWindows() {
    g_windowMgr.ShowWindowsWithId(WID_REPLAYCONTROLWND, 0);
    if (IsDemo("CustomUI") || IsDemo("Fonts")) return;  // these change every window
    for (int id : {WID_BASICINFOWND, WID_SHORTCUTWND, WID_QUIKSLOTWND, WID_QUESTDISPLAY, WID_NCASH_CALLWND, WID_MENUICONWND})
      g_windowMgr.ShowWindowsWithId(id, 0);
    if (!InCategory("Chat")) g_windowMgr.ShowWindowsWithId(WID_CHATWND, 0);
  }

  void PumpPreview() {
    if (!g_sceneReady) g_scenePumps = 0;
    else if (g_scenePumps < 2 && ++g_scenePumps == 2) Stage("first frame");
    g_pump();
    ParkMouse();
    MirrorView();
    if (g_switchLeaving) LeaveForSwitch();
    if (g_loadingWorld && (!hObject || WaitForSingleObject(hObject, 0) == WAIT_OBJECT_0)) {
      auto* game = g_modeMgr.GetGameMode();
      if (game && game->scene && game->scene->pending == 0) {
        g_loadingWorld = false;
        g_sceneReady = true;
        HideDefaultWindows();
        if (const CPlayer* player = game->scene->player) {
          g_startPosition = player->placement.position;
          g_startAngle = player->render.angle;
        }
        // Input from here on. Created disabled: that also rejected WinMain's unconditional SetFocus(hWnd).
        EnableWindow(hWnd, TRUE);
        ShowWindow(hWnd, SW_SHOWNOACTIVATE);
        g_demoStart = GetTickCount64();
        if (InCategory("Chat")) preview::ResetChatDemo();
        Stage("scene ready");
        g_host->Log("%s: replay models published", kName);
        if (g_switchStarted) {
          g_host->Log("%s: switch to ready in %llu ms", kName, GetTickCount64() - g_switchStarted);
          g_switchStarted = 0;
        }
        if (g_clipMs && !g_captureAt) g_captureAt = GetTickCount64() + 1200;
      }
    }
    bool parked = false;
    while (g_scenePumps == 2 && g_sceneReady && !g_modalImmediate && !IsWindowVisible(g_container)) {
      parked = true;
      if (!ValidContainer()) { g_modalImmediate = 1; return; }
      Mute(true);
      // No rendering or simulation while parked. Still handle the manager's handshake and shutdown.
      DWORD bytes = 0;
      if (!PeekNamedPipe(g_input, nullptr, 0, nullptr, &bytes, nullptr) || bytes >= 64) break;
      MsgWaitForMultipleObjects(0, nullptr, FALSE, 40, QS_ALLINPUT);
      g_pump();
    }
    // The game would now simulate every step of the time it stood still: seconds, for a crowd that waited half a minute.
    if (parked) ResetTimer();
    // Woken by a request while still hidden, usually the switch to another scene: the scene being left must not play
    // its next events first (a renderer's would load a whole crowd).
    const bool playing = g_sceneReady && !g_modalImmediate && IsWindowVisible(g_container);
    if (playing) {
      Mute(g_without && g_peer && IsWindowVisible(g_peer));
      // Bound preview work. Take window messages as they come, without an early frame for each: the game ignores a
      // wheel notch in a frame that starts within 15 ms of the previous one (CGameMode::ProcessMouseWheel).
      for (ULONGLONG now; !g_modalImmediate && !preview::PerformanceTiming() && (now = GetTickCount64()) < g_nextFrame;) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(g_nextFrame - now), QS_ALLINPUT);
        g_pump();
      }
      const bool minimized = IsIconic(GetAncestor(g_container, GA_ROOT)) != 0;
      // Vertical sync is off in previews. A scene about smooth motion follows the screen; one that compares frame rates
      // runs free.
      // While the divider moves, both clients follow the screen too, so that what it uncovers is as smooth as the divider.
      const bool everyFrame = NeedsEveryFrame() || DividerDragged();
      if (!minimized && everyFrame && !preview::FpsCounterShown()) DwmFlush();
      // On a common grid of the PC's clock, so that both clients of a pair draw the same moments, with the same random
      // numbers from the game's rand().
      const ULONGLONG now = GetTickCount64();
      g_nextFrame = minimized ? now + 200 : everyFrame ? now : (now / 33 + 1) * 33;
      std::srand(static_cast<unsigned>(now / 33));
    }
    if (playing && !g_modalImmediate) {
      // The game's Korean age rating and play time banner appears when the PC's clock reaches a full hour. Only
      // KoreanNotices' scene is about it.
      if (!IsDemo("KoreanNotices")) s_hourlyBannerState = s_hourlyBannerAlpha = 0;
      const unsigned elapsed = static_cast<unsigned>(GetTickCount64() - g_demoStart);
      if (g_recording[0]) {
        RunTimeline();
        if (auto* game = g_modeMgr.GetGameMode()) {
          if (g_demo) g_demo(game, g_provider, elapsed);
          preview::PerformanceDemo(game, g_provider, elapsed, g_host);
        }
      } else if (InCategory("Login")) {
        if (auto* login = g_modeMgr.GetLoginMode()) preview::LoginDemo(login, g_provider, elapsed);
      }
    }
    if (g_sceneReady && g_clipMs && g_captureAt && GetTickCount64() >= g_captureAt) {
      // Looked up on each call, never cached: VideoRecorder can be unloaded and reloaded by a plugin switch.
      const HMODULE recorder = GetModuleHandleA("VideoRecorder.dll");
      const auto record = recorder ? reinterpret_cast<RecordClip>(GetProcAddress(recorder, "PreviewRecordV1")) : nullptr;
      if (!g_recordingClip) {
        if (!record || !record(true)) {
          g_host->Log("%s: video capture failed", kName);
          g_modalImmediate = 1;
        }
        g_recordingClip = true;
        g_captureAt = GetTickCount64() + g_clipMs;
      } else {
        if (record) record(false);
        g_recordingClip = false;
        g_clipMs = 0;
        g_host->Log("%s: clip submitted", kName);
      }
    }
    DWORD request[16], count, available;
    if (!PeekNamedPipe(g_input, request, sizeof(request), &count, &available, nullptr)) {
      g_modalImmediate = 1;
      return;
    }
    if (available < sizeof(request)) return;
    // A Switch sent while the scene restarts stays in the pipe until it is ready again.
    if (count == sizeof(request) && request[2] == Switch && !g_sceneReady) return;
    if (!ReadFile(g_input, request, sizeof(request), &count, nullptr) || count != sizeof(request) ||
        request[0] != kProtocol || request[1] != g_sequence + 1 ||
        (request[2] != View && request[2] != Setting && request[2] != Pair && request[2] != Focus && request[2] != Volume &&
         (request[3] || request[4] || request[5])) ||
        (!g_connected && request[2] != Hello)) {
      g_host->Log("%s: invalid control message", kName);
      g_modalImmediate = 1;
      return;
    }
    g_sequence = request[1];
    const DWORD command = request[2];
    DWORD error = 0;
    if (command == Hello && !g_connected) {
      g_connected = true;
      g_host->Log("%s: control protocol 3 connected", kName);
    } else if (command == Setting || command == Restore) {
      const char* key = reinterpret_cast<const char*>(request + 6);
      CGameMode* game = g_sceneReady && g_recording[0] ? g_modeMgr.GetGameMode() : nullptr;
      if (!game || request[5] || key[39]) error = 1;
      else {
        const bool reset = command == Restore;
        const int value = static_cast<int>(request[3]);
        bool applied = g_setting && g_setting(game, key, value, reset);
        if (g_graphicsSetting && (reset || !applied)) applied = g_graphicsSetting(g_provider, key, value, reset) || applied;
        if (!applied) error = 1;
        else if (!reset) FocusSetting(key, request[4]);
      }
    } else if (command == Pair) {
      // request[5]: this is the client without the plugin. The other one gives it the view it has now.
      g_peer = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(request[3]));
      g_without = request[5] != 0;
      g_leads = !g_without;
      std::fill(std::begin(g_sentView), std::end(g_sentView), NAN);
      if (g_peer && g_leads) PostMessageA(g_peer, kMirrorControl, preview::UserInControl(), preview::UserHasView());
      const bool restarts = InCategory("Graphics") || InCategory("Performance") || InCategory("Character");
      // The other scenes show windows, which starting over would open twice: both go on from the earlier start instead,
      // and the later one catches up.
      if (g_peer && !restarts) PostMessageA(g_peer, kMirrorStart, 0, static_cast<LPARAM>(static_cast<DWORD>(g_demoStart)));
      if (g_peer && restarts) {
        // Explicitly: the shared start can be earlier than this client's own, and its clock then does not go back.
        preview::ClearLiveInfo();
        preview::InstallGraphicsDemo(g_host);
        preview::StartPerformanceDemo();
        preview::StartCharacterDemo(g_provider);
        if (auto* game = g_recording[0] ? g_modeMgr.GetGameMode() : nullptr) ResetWorld(*game);
        g_demoStart = SinceTick(request[4]);
        if (g_recording[0]) {
          g_nextStep = 0;  // the scripted steps too
          g_cycleStart = Replay::Instance().elapsed - static_cast<int>(GetTickCount() - request[4]);
        }
        using TurnFrom = void (*)(ULONGLONG);
        const HMODULE bench = GetModuleHandleW(L"BenchmarkScene.dll");
        if (const auto turn = bench ? reinterpret_cast<TurnFrom>(GetProcAddress(bench, "BenchmarkScene_TurnFromV1")) : nullptr) turn(g_demoStart);
      }
    } else if (command == Focus) {
      const char* key = reinterpret_cast<const char*>(request + 6);
      if (key[39]) error = 1;
      else if (g_sceneReady) FocusSetting(key, request[4]);
    } else if (command == View) {
      // Tilt, with bit 30 for Reset view and bit 31 for the HUD.
      const bool reset = (request[5] & 0x40000000) != 0;
      if (g_sceneReady && g_resetView && reset) g_resetView();
      if (g_sceneReady && std::exchange(g_skipView, false) && !reset) {}
      else if (!g_sceneReady || !g_setView || !g_setView(request[3], request[4], request[5] & 0x3fffffff, (request[5] >> 31) != 0)) error = 1;
      else g_hud = (request[5] >> 31) != 0;
    } else if (command == Volume) {
      if (request[3] > 100) error = 1;
      else {
        g_volume = static_cast<int>(request[3]);
        if (g_soundMgr) ApplyVolume(g_soundMgr->driver);
      }
    } else if (command == Shutdown) {
      ReleaseInput();
      g_modalImmediate = 1;
    } else if (command == Switch) {
      if (GetEnvironmentVariableA("RO_PREVIEW_SETTING", g_previousSetting, sizeof(g_previousSetting)) - 1 >= sizeof(g_previousSetting) - 1)
        g_previousSetting[0] = 0;
      if (g_host->version < 8 || !g_sceneReady || !ReadSwitch()) {
        error = 1;
        g_host->Log("%s: switch rejected, scene ready %d, last error %lu", kName, g_sceneReady, GetLastError());
      } else {
        ReleaseInput();
        g_peer = nullptr;
        Mute(false);
        g_switchPending = g_switchLeaving = true;
        g_switchStarted = GetTickCount64();
        // The window stays: it shows the last frame until the manager has put a picture of it in its place.
        g_sceneReady = false;
        g_scenePumps = 0;
      }
    } else if (command >= Play && command <= Restart && g_recording[0] && g_sceneReady) {
      CGameMode* game = g_modeMgr.GetGameMode();
      if (game) {
        // The native message names refer to the current button state, not the action it performs.
        game->SendMsg(command == Play ? MM_PAUSE_REPLAY : command == Pause ? MM_RESUME_REPLAY : MM_RESTART_REPLAY, 0, 0, 0, 0);
        if (command == Restart) g_sceneReady = false;
      } else {
        error = 1;
      }
    } else if (command != Status) {
      error = 1;
    }
    const DWORD flags = (g_sceneReady && g_scenePumps == 2 ? 1u : 0u) | (g_recording[0] ? 2u : 0u) | (g_setView ? 8u : 0u) |
                        (g_setting || g_graphicsSetting ? 16u : 0u) | (g_setting ? 64u : 0u) | 128u /* takes Volume */ |
                        (static_cast<DWORD>(g_activeBackend) << 8) |
                        (g_recording[0] && g_sceneReady && Replay::Instance().header.duration > 0 &&
                         Replay::Instance().elapsed >= Replay::Instance().header.duration ? 32u : 0u) |
                        (g_recording[0] && Replay::Instance().state == REPLAY_STATE_PLAYING ? 4u : 0u);
    Reply reply{{kProtocol, g_sequence, command, GetCurrentProcessId(), flags, error}};
    preview::WriteLiveInfo(reply.info, sizeof(reply.info));
    if (!WriteFile(g_output, &reply, sizeof(reply), &count, nullptr) || count != sizeof(reply)) g_modalImmediate = 1;
  }

  template <class T>
  bool ReadDecimal(const char* key, T& value) {
    char text[21];
    const DWORD length = GetEnvironmentVariableA(key, text, sizeof(text));
    if (!length || length >= sizeof(text)) {
      return false;
    }
    const auto parsed = std::from_chars(text, text + length, value);
    return parsed.ec == std::errc{} && parsed.ptr == text + length && value != 0;
  }

  bool ValidContainer() {
    DWORD owner = 0;
    char name[16];
    return g_managerPid != GetCurrentProcessId() && GetWindowThreadProcessId(g_container, &owner) &&
           owner == g_managerPid && (GetWindowLongW(g_container, GWL_STYLE) & WS_CHILD) &&
           GetClassNameA(g_container, name, sizeof(name)) && lstrcmpiA(name, "STATIC") == 0;
  }

  // Plugins take keys only while the game is the foreground window. Here that is the manager's, so the game counts as
  // in front when the user clicked into it, still has the keyboard there, and the manager is.
  HWND WINAPI ForegroundWindow() {
    const HWND front = g_foreground();
    if (!g_engaged || !front || front != GetAncestor(g_container, GA_ROOT)) return front;
    const HWND focus = GetFocus();
    return focus && (focus == hWnd || focus == g_peer) ? hWnd : front;
  }

  // The game's mouse, from its own window messages. Not through WindowProc: it ends in DefWindowProc, which hands the
  // wheel to the parent, and the manager gives wheel messages over the preview to this window.
  // `mirrored`: the input of the other client of a pair, whose window has the capture, the focus and the cursor.
  void MouseInput(HWND window, UINT message, WPARAM wParam, LPARAM lParam, bool mirrored) {
    if (message != WM_MOUSEMOVE) preview::TakeCameraControl();
    if (message == WM_MOUSEWHEEL) preview::WheelTurned(GET_WHEEL_DELTA_WPARAM(wParam));
    if (mirrored) {
      if (message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN) g_engaged = true;
    } else if (message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN) {
      if (GetFocus() != window) SetFocus(window);
      // The click that takes the mouse does only that: the crosshair is far ahead, and the character would run there.
      if (!std::exchange(g_engaged, true) && HoldsCursor()) return;
      SetCapture(window);  // the game captures left drags only; a camera drag also leaves this small window
    }
    // Where this event happened, rather than where the cursor is by now, in the game's pixels: the manager shrinks a
    // scene with windows to fit its panel.
    POINT point{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
    if (message == WM_MOUSEWHEEL) ScreenToClient(window, &point);
    RECT client;
    const bool sized = GetClientRect(window, &client) && client.right > 0 && client.bottom > 0;
    if (sized) {
      point.x = MulDiv(point.x, g_renderer->viewport.width, client.right);
      point.y = MulDiv(point.y, g_renderer->viewport.height, client.bottom);
    }
    const bool overlay = sized && preview::OverlayMouse(message, wParam, point.x, point.y);
    // The game draws its cursor over the overlays too: it always gets the moves.
    if (mirrored) {
      // CMouse::Message without its SetCapture and ReleaseCapture: the windows share one input queue.
      if (g_mouse.active != 1) {
        g_mouse.Reset();
        g_mouse.active = 1;
      }
      if (!overlay) {
        if (message == WM_MOUSEWHEEL) g_mouse.pendingWheel = GET_WHEEL_DELTA_WPARAM(wParam);
        else if (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP) g_mouse.pendingButtons[0] = message == WM_LBUTTONDOWN;
        else if (message == WM_RBUTTONDOWN || message == WM_RBUTTONUP) g_mouse.pendingButtons[1] = message == WM_RBUTTONDOWN;
      }
    } else {
      if (!overlay || message == WM_MOUSEMOVE) g_mouse.Message(window, message, wParam, lParam);
      if ((message == WM_RBUTTONUP || (overlay && message == WM_LBUTTONUP)) && GetCapture() == window && !g_mouse.pendingButtons[0]) ReleaseCapture();
    }
    if (message == WM_MOUSEWHEEL) return;
    if (sized) {
      g_mouse.pendingX = point.x;
      g_mouse.pendingY = point.y;
    }
    g_mouseLeft = false;
    if (mirrored) return;
    TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
    TrackMouseEvent(&track);
  }

  // What the other client of the pair received from the user.
  void MirroredInput(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    g_leads = false;
    switch (message) {
    case WM_MOUSELEAVE:
      preview::LeaveOverlays();
      g_mouseLeft = true;
      return;
    case WM_CAPTURECHANGED:
    case WM_KILLFOCUS:
      g_mouse.pendingButtons[0] = g_mouse.pendingButtons[1] = 0;
      preview::CancelOverlayPress();
      if (message == WM_KILLFOCUS) ReleaseInput();
      return;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
      preview::TakeCameraControl();
      [[fallthrough]];
    case WM_KEYUP:
    case WM_CHAR:
      if (message == WM_CHAR || !preview::OverlayKey(message, wParam, static_cast<int>(lParam))) WindowProc(window, message, wParam, lParam);
      return;
    default:
      MouseInput(window, message, wParam, lParam, true);
    }
  }

  // The game's WindowProc assumes a top-level window: activation changes minimize/maximize it and can clip the
  // cursor, and closing it saves account data and opens a browser. The manager owns activation; a replay scene gets
  // the mouse over it, and the keyboard once clicked.
  LRESULT CALLBACK PreviewProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    const bool live = g_sceneReady && (g_recording[0] || *g_provider);
    // Without the click, a plugin that holds the cursor would turn its view with every move over the scene.
    const bool idle = HoldsCursor() && !g_engaged;
    if (message >= kMirror && message <= kMirrorStart) {
      if (!live) return 0;
      if (message == kMirrorStart) {
        g_demoStart = std::min(g_demoStart, SinceTick(static_cast<DWORD>(lParam)));
      } else if (message == kMirrorControl) {
        // It can arrive before this client's own Pair.
        preview::ReleaseCameraControl(lParam != 0);
        if (wParam) preview::TakeCameraControl();
      } else if (!g_peer) {
        return 0;
      } else if (message < kMirrorView) {
        MirroredInput(window, message - kMirror, wParam, lParam);
      } else if (float view[5]; g_viewState && g_viewState(view, false)) {
        g_leads = false;
        std::memcpy(&view[message - kMirrorView], &lParam, sizeof(float));
        g_viewState(view, true);
        std::memcpy(g_sentView, view, sizeof(view));
      }
      return 0;
    }
    switch (message) {
    case WM_MOUSEACTIVATE:
      return live ? MA_ACTIVATE : MA_NOACTIVATEANDEAT;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MOUSEWHEEL:
      if (live && !(idle && (message == WM_MOUSEMOVE || message == WM_LBUTTONUP || message == WM_RBUTTONUP))) {
        MouseInput(window, message, wParam, lParam, false);
        MirrorInput(message, wParam, lParam);
      }
      return 0;
    case WM_MOUSELEAVE:
      if (POINT cursor; g_peer && GetCursorPos(&cursor) && WindowFromPoint(cursor) == g_peer) return 0;  // over the divider
      MirrorInput(message, 0, 0);
      preview::LeaveOverlays();
      g_mouseLeft = live && !HoldsCursor();
      return 0;
    case WM_CAPTURECHANGED:
    case WM_KILLFOCUS:
      // The button's release goes elsewhere.
      if (const auto next = reinterpret_cast<HWND>(message == WM_KILLFOCUS ? wParam : lParam); next != window) {
        if (next && next == g_peer) return 0;  // the user goes on in the other half of the picture
        MirrorInput(message, 0, 0);
        g_mouse.pendingButtons[0] = g_mouse.pendingButtons[1] = 0;
        preview::CancelOverlayPress();
      }
      if (message == WM_KILLFOCUS) ReleaseInput();
      return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
      if (HoldsCursor() && g_engaged && (wParam == VK_ESCAPE || wParam == VK_MENU)) {
        // The way out of the scene; the game never sees the key. The manager takes the keyboard back.
        ReleaseInput();
        SetFocus(GetAncestor(g_container, GA_ROOT));
        return 0;
      }
      if (live && !idle) preview::TakeCameraControl();
      [[fallthrough]];
    case WM_KEYUP:
    case WM_CHAR:
      if (idle) return 0;
      if (live) MirrorInput(message, wParam, lParam);
      if (live && message != WM_CHAR && preview::OverlayKey(message, wParam, static_cast<int>(lParam))) return 0;
      [[fallthrough]];
    case WM_SETCURSOR:
      if (idle && LOWORD(lParam) == HTCLIENT && message == WM_SETCURSOR) {
        SetCursor(LoadCursorA(nullptr, IDC_ARROW));
        return TRUE;
      }
      [[fallthrough]];
    case WM_INPUTLANGCHANGE:
    case WM_IME_SETCONTEXT:
    case WM_IME_STARTCOMPOSITION:
    case WM_IME_COMPOSITION:
    case WM_IME_ENDCOMPOSITION:
    case WM_IME_NOTIFY:
      if (live) return WindowProc(window, message, wParam, lParam);
      break;
    case WM_ERASEBKGND:
      return 1;
    case WM_CLOSE:
    case WM_DESTROY:
      ReleaseInput();
      // Both CLoginMode::Run and CModeMgr::Run observe this flag. Leave the HWND alive through renderer teardown.
      g_modalImmediate = 1;
      return 0;
    }
    return DefWindowProcA(window, message, wParam, lParam);
  }

  int InitPreview(HINSTANCE instance, int) {
    Stage("window");
    if (!g_ready || !ValidContainer()) {
      g_host->Log("%s: preview initialization failed or container disappeared", kName);
      return 0;
    }
    // Physical coordinates, as the manager's, for the whole process: the OpenGL driver sizes the window's image on its
    // own terms. In an unaware process on a scaled display that is the smaller, virtual size, and only the lower left
    // part of the picture is left, enlarged.
    if (!SetProcessDpiAwarenessContext(GetWindowDpiAwarenessContext(g_container)))
      g_host->Log("%s: the process keeps its DPI awareness (%lu)", kName, GetLastError());
    SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(g_container));
    RECT client;
    if (!GetClientRect(g_container, &client) || client.right <= 0 || client.bottom <= 0) {
      g_host->Log("%s: empty preview container", kName);
      return 0;
    }

    g_instance = instance;
    g_configuredFullscreen = 0;
    // The game without the previewed renderer: the one it has itself.
    if (!std::strncmp(g_provider, "Renderer", 8) && !g_host->PluginVersion(g_provider)) g_configuredRenderBackend = 2;
    else if (IsDemo("RendererOpenGL")) g_configuredRenderBackend = 4;
    else if (IsDemo("RendererVulkan")) g_configuredRenderBackend = 5;
    else if (IsDemo("RendererDX12") || IsDemo("RendererCore") || IsDemo("Upscaler") ||
             IsDemo("DX12Diagnostics") || IsDemo("ScreenshotQuality")) g_configuredRenderBackend = 3;
    g_viewportWidth = client.right;
    g_viewportHeight = client.bottom;
    ServiceOptions::Set(ServiceOption::ConfineCursor, false);
    ServiceOptions::Set(TT_MUSIC_ON_OFF, false);
    g_isAppActive = 1;
    g_mouse.active = 0;
    g_mouse.SetX(-100);
    g_mouse.SetY(-100);

    WNDCLASSA windowClass{};
    windowClass.lpfnWndProc = PreviewProc;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = g_windowName;
    const ATOM atom = RegisterClassA(&windowClass);
    if (!atom) {
      g_host->Log("%s: RegisterClass failed (%lu)", kName, GetLastError());
      return 0;
    }
    // WS_DISABLED also rejects WinMain's unconditional SetFocus(hWnd). Replay scenes are enabled once ready; the login
    // screen stays display-only.
    hWnd = CreateWindowExA(WS_EX_NOACTIVATE | WS_EX_NOPARENTNOTIFY, MAKEINTATOM(atom), g_windowName,
                           WS_CHILD | WS_DISABLED | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, client.right,
                           client.bottom, g_container, nullptr, instance, nullptr);
    if (!hWnd) {
      g_host->Log("%s: child creation failed (%lu)", kName, GetLastError());
      return 0;
    }
    GetWindowRect(hWnd, &Rect);
    GetCurrentDirectoryA(sizeof(g_applicationDirectory), g_applicationDirectory);
    return 1;
  }

  struct WorldPreview : CGameMode {
    void InitializeDetour(const char* name) {
      Stage("world");
      preview::CompleteAccount();
      (this->*g_gameInitialize)(name);
      if (!g_modalImmediate && this->scene && this->camera) {
        g_loadingWorld = true;
        g_nextStep = 0;
        g_cycleStart = 0;
        if (*g_provider && g_host->PluginVersion(g_provider)) {
          g_host->Log("%s: settings provider %s", kName, g_provider);
          if (const auto module = GetModuleHandleA(g_provider)) {
            g_setting = reinterpret_cast<preview::Setting>(GetProcAddress(module, preview::kSettingExport));
          }
          if (InCategory("Graphics")) {
            if (const auto core = GetModuleHandleW(L"GraphicsCore.dll"))
              g_graphicsSetting = reinterpret_cast<GraphicsSetting>(GetProcAddress(core, "PreviewGraphicsV1"));
          }
        }
        if (const auto module = GetModuleHandleW(L"BenchmarkScene.dll")) {
          g_setView = reinterpret_cast<SetView>(GetProcAddress(module, "BenchmarkScene_ViewV1"));
          g_resetView = reinterpret_cast<void (*)()>(GetProcAddress(module, "BenchmarkScene_ResetViewV1"));
          g_viewState = reinterpret_cast<ViewState>(GetProcAddress(module, "BenchmarkScene_StateV1"));
          // Camera plugins drive the view themselves; the scene's switch environment says which one runs now.
          using FreeCamera = void (*)(bool);
          if (const auto free = reinterpret_cast<FreeCamera>(GetProcAddress(module, "BenchmarkScene_FreeCameraV1")))
            free(GetEnvironmentVariableA("RO_PREVIEW_FREE_CAMERA", nullptr, 0) != 0);
        }
        g_host->Log("%s: replay world initialized: %s", kName, name);
      }
    }
  };

  // Author a stationary novice using the game's own recorder before any account is logged in. Only the
  // explicitly requested, previously absent fixture may be created; never serialize social or inventory data.
  bool RecordLandscape(ReplayFileList& list, Replay& replay) {
    char map[20]{};
    DWORD size = GetEnvironmentVariableA("RO_PREVIEW_MAP", map, sizeof(map));
    unsigned x, y;
    if (!size || size >= sizeof(map) || !ReadDecimal("RO_PREVIEW_X", x) || !ReadDecimal("RO_PREVIEW_Y", y) ||
        x > 1023 || y > 1023 || std::strspn(map, "abcdefghijklmnopqrstuvwxyz0123456789_") != size) return false;
    char stem[85];
    const size_t length = std::strlen(g_recording);
    if (length <= 4 || std::strcmp(g_recording + length - 4, ".rrf") ||
        std::strspn(g_recording, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != length - 4) return false;
    std::memcpy(stem, g_recording, length - 4);
    stem[length - 4] = 0;
    list.rejectExistingName = true;
    if (!list.SetRecordName(stem)) return false;
    replay.ResetFile();
    char character[64] = "Preview";
    SYSTEMTIME time;
    GetLocalTime(&time);
    DWORD date = time.wYear | (DWORD(time.wMonth) << 16) | (DWORD(time.wDay) << 24);
    DWORD clock = (DWORD(time.wHour) << 8) | (DWORD(time.wMinute) << 16) | (DWORD(time.wSecond) << 24);
    if (!replay.SetHeaderInfo(date, clock, character, map, 0, x, y, 0, g_serviceType, g_serviceMode, 0) ||
        list.Open(REPLAY_FILE_WRITE, 0, 0) != 1) return false;
    g_session.m_worldName.clear();
    std::memset(g_session.m_equipViewName, 0, sizeof(g_session.m_equipViewName));
    g_session.hp = 75;
    g_session.maxHp = 100;
    g_session.m_sp = 25;
    g_session.m_maxSp = 50;
    g_session.m_aid = 1;
    g_session.m_gid = 2;
    g_session.m_job = 0;
    g_session.m_level = g_session.m_jobLevel = 1;
    g_session.m_moveSpeed = 150;
    g_session.m_head = 1;
    // An hour: a scene without steps, or whose steps repeat, has no end the user should see.
    replay.header.duration = g_stepCount && !g_repeatSteps ? static_cast<int>(g_steps[g_stepCount - 1].at + 1600) : 3600000;
    const bool saved = replay.WriteSection(3, g_session.BuildCharacterReplayRecords(), 14) &&
                       replay.WriteSection(4, g_session.BuildStatsReplayRecords(), 14) &&
                       replay.WriteHeader(11) && replay.BeginRecordSection();
    replay.CloseFile();
    if (saved) g_host->Log("%s: recorded neutral scene %s at %u,%u", kName, map, x, y);
    return saved;
  }

  const char* OpenRecording(CLoginMode& login) {
    if (!g_replayMode) return "missing Replay launch argument";
    auto& list = ReplayFileList::Instance();
    auto& replay = Replay::Instance();
    list.SetReplay(&replay);
    // A worker that switches scenes keeps each scene's recording: record only the ones it has not made yet.
    char existing[100];
    std::snprintf(existing, sizeof(existing), "Replay\\%s", g_recording);
    if (!g_generated && GetEnvironmentVariableA("RO_PREVIEW_MAP", nullptr, 0) &&
        GetFileAttributesA(existing) == INVALID_FILE_ATTRIBUTES) {
      if (!RecordLandscape(list, replay)) return "cannot create landscape recording";
      g_generated = true;
    }
    // Use the client's message path to set the connection's replay flag before playback.
    login.SendMsg(LMM_SELECT_REPLAY_DATA, 0, 0, 0, 0);
    list.Refresh();
    for (int i = 0; const char* file = list.FileName(i); ++i) {
      if (std::strcmp(file, g_recording) != 0) continue;
      if (!list.Select(i) || list.Open(REPLAY_FILE_READ, 0, 0) != 1) return "invalid recording";
      if (!replay.MatchesService(g_serviceMode)) {
        replay.CloseFile();
        return "incompatible replay service";
      }
      login.SendMsg(LMM_START_REPLAY, 0, 0, 0, 0);
      return nullptr;
    }
    return "recording not found";
  }

  Scenario SelectDemo() {
    if (InCategory("Camera")) return preview::CameraDemo;
    if (InCategory("Window") || InCategory("System")) return preview::WindowDemo;
    if (InCategory("Character")) return preview::CharacterDemo;
    if (InCategory("Interface")) return preview::InterfaceDemo;
    if (InCategory("Graphics")) return preview::GraphicsDemo;
    if (InCategory("Chat")) return preview::ChatDemo;
    return nullptr;
  }

  // <state>\switch.txt, written by the manager before it sends Switch: KEY=VALUE lines. Only RO_PREVIEW_* and
  // RO_BENCH_* keys are accepted (an empty value removes the variable), plus PLUGINS=<names> for SetPlugins.
  bool ReadSwitch() {
    wchar_t state[32768];
    const DWORD length = GetEnvironmentVariableW(L"RO_PREVIEW_STATE", state, 32768);
    if (!length || length >= 32768 - 16) return false;
    std::wstring path(state, length);
    path += L"\\switch.txt";
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    char text[16384];
    DWORD read = 0;
    const bool ok = ReadFile(file, text, sizeof(text) - 1, &read, nullptr) && read < sizeof(text) - 1;
    CloseHandle(file);
    if (!ok) return false;
    text[read] = 0;
    g_switchPlugins[0] = 0;
    for (char* line = text; *line;) {
      char* end = line + std::strcspn(line, "\r\n");
      const char next = *end;
      *end = 0;
      if (char* equals = std::strchr(line, '=')) {
        *equals = 0;
        const char* value = equals + 1;
        if (!std::strcmp(line, "PLUGINS")) {
          if (std::strlen(value) >= sizeof(g_switchPlugins)) return false;
          std::strcpy(g_switchPlugins, value);
        } else if (!std::strncmp(line, "RO_PREVIEW_", 11) || !std::strncmp(line, "RO_BENCH_", 9)) {
          SetEnvironmentVariableA(line, *value ? value : nullptr);
        } else {
          return false;
        }
      }
      line = next ? end + 1 : end;
    }
    return g_switchPlugins[0] != 0;
  }

  // The game keeps the camera's distance and pitch from map to map. Each scene starts from the ones the worker started
  // with, not from where the previous scene's demo or the user left them.
  struct SavedCamera {
    float outdoorDistance, outdoorPitch, indoorDistance, indoorPitch;
  };
  SavedCamera g_startCamera;
  bool g_startCameraKnown;
  void KeepStartCamera() {
    if (g_startCameraKnown) return;
    g_startCameraKnown = true;
    g_startCamera = {g_outdoorCameraDistance, g_outdoorCameraPitch, g_indoorCameraDistance, g_indoorCameraPitch};
  }
  void RestoreStartCamera() {
    g_outdoorCameraDistance = g_startCamera.outdoorDistance;
    g_outdoorCameraPitch = g_startCamera.outdoorPitch;
    g_indoorCameraDistance = g_startCamera.indoorDistance;
    g_indoorCameraPitch = g_startCamera.indoorPitch;
  }

  // Called from CLoginMode's constructor: the old mode is deleted and only CModeMgr::Run is on the stack, so no leaving
  // plugin's detour is running, not even one of CLoginMode::Initialize.
  int g_bootStartMode;
  void ApplySwitch() {
    g_switchPending = false;
    const ULONGLONG start = GetTickCount64();
    // The replay that was playing is still open; OpenReplayFile would leak it when the next scene is opened.
    if (g_replayMode) Replay::Instance().CloseFile();
    // A restart-only plugin stays loaded: its live edits must not reach the next preview. The others load again, and
    // refuse this without a game mode.
    if (g_setting) g_setting(nullptr, "", 0, true);
    if (!g_host->SetPlugins(g_switchPlugins)) {
      g_host->Log("%s: switch refused by the host, stopping (a new worker is needed)", kName);
      g_modalImmediate = 1;
      return;
    }
    // Re-read what the scene's plugins and this worker take from the environment.
    g_setting = nullptr;
    g_graphicsSetting = nullptr;
    g_setView = nullptr;
    g_resetView = nullptr;
    g_viewState = nullptr;
    // Another value of the same setting in the same scene: the scenario plays again, seen from where the user looks.
    const auto same = [](const char* key, const char* previous) {
      char value[96];
      const DWORD size = GetEnvironmentVariableA(key, value, sizeof(value));
      return size && size < sizeof(value) && !std::strcmp(value, previous);
    };
    g_skipView = preview::UserHasView() && same("RO_PREVIEW_PROVIDER", g_provider) && same("RO_PREVIEW_REPLAY", g_recording) &&
                 same("RO_PREVIEW_SETTING", g_previousSetting);
    preview::ReleaseCameraControl(g_skipView);
    RestoreStartCamera();  // after the leaving plugins put back what they had saved
    g_generated = false;
    g_nextStep = 0;
    g_cycleStart = 0;
    g_stepCount = 0;  // ReadTimeline appends
    const DWORD length = GetEnvironmentVariableA("RO_PREVIEW_REPLAY", g_recording, sizeof(g_recording));
    if ((length != 0) != g_replayMode || length >= sizeof(g_recording) ||
        GetEnvironmentVariableA("RO_PREVIEW_PROVIDER", g_provider, sizeof(g_provider)) >= sizeof(g_provider) ||
        GetEnvironmentVariableA("RO_PREVIEW_CATEGORY", g_category, sizeof(g_category)) >= sizeof(g_category) || !ReadTimeline()) {
      g_host->Log("%s: invalid switch environment", kName);
      g_modalImmediate = 1;
      return;
    }
    g_repeatSteps = GetEnvironmentVariableA("RO_PREVIEW_REPEAT", nullptr, 0) != 0;
    g_demo = SelectDemo();
    // LoginFlow's StartScreen changes the state WinMain chose; CLoginMode::Initialize has consumed it since.
    if (IsDemo("LoginFlow")) g_loginStartMode = g_bootStartMode;
    g_host->Log("%s: switched plugins in %llu ms", kName, GetTickCount64() - start);
  }

  // Every scene (the first, a restart and a switch) begins with a new login mode: apply a pending switch and start the
  // demos from their beginning.
  CLoginMode* (CLoginMode::*g_loginConstructor)();
  struct SceneStart : CLoginMode {
    CLoginMode* ConstructDetour() {
      static bool booted;
      if (!booted) g_bootStartMode = g_loginStartMode;
      booted = true;
      KeepStartCamera();
      if (g_switchPending) ApplySwitch();
      g_mouse.pendingButtons[0] = g_mouse.pendingButtons[1] = 0;
      g_mouse.pendingX = g_mouse.pendingY = -100;
      g_session.m_inventoryItems.clear();
      g_activeSkillEffects.clear();  // the game shows the icons of the last scene's statuses again in the next world
      preview::ClearLiveInfo();
      preview::StartInterfaceDemo(g_provider);
      preview::StartChatDemo(g_provider);
      preview::StartLocalPlay();
      preview::StartPerformanceDemo();
      preview::StartScreenshotDemo();
      preview::StartFpsCounter();
      preview::StartLoginDemo();
      preview::InstallGraphicsDemo(g_host);
      return (this->*g_loginConstructor)();
    }
  };

  struct LoginPreview : CLoginMode {
    void InitializeDetour(const char* name) {
      // Start directly at the login form, not a service-specific warning or an automatic connection.
      g_session.m_launchPassCommandLine = false;
      g_session.m_loginToken[0] = '\0';
      if (!IsDemo("LoginFlow") || (g_loginStartMode != LOGIN_STATE_WARNING && g_loginStartMode != LOGIN_STATE_LICENSE &&
                                   g_loginStartMode != LOGIN_STATE_SELECT_ACCOUNT)) g_loginStartMode = LOGIN_STATE_LOGIN;
      Stage("login");
      (this->*g_initialize)(name);
      if (g_recording[0]) {
        // The native reader resolves Replay/ against cwd. Scope this to the synchronous open, never to rendering.
        wchar_t saved[32768], state[32768];
        const DWORD length = GetEnvironmentVariableW(L"RO_PREVIEW_PRIVATE_REPLAY", state, 32768);
        if (length && (length >= 32768 || !GetCurrentDirectoryW(32768, saved) || !SetCurrentDirectoryW(state))) {
          g_host->Log("%s: cannot enter isolated recording directory", kName);
          g_modalImmediate = 1;
          return;
        }
        const char* error = OpenRecording(*this);
        if (length && !SetCurrentDirectoryW(saved)) error = "cannot restore client directory";
        if (!error) {
          char world[32];
          std::snprintf(world, sizeof(world), "%.19s.rsw", Replay::Instance().header.mapName);
          if (!ResourceMgr::Instance().Exists(world)) error = "map resource not found";
        }
        if (error) {
          g_host->Log("%s: %s: %s", kName, g_recording, error);
          g_modalImmediate = 1;
        }
        return;
      }
      if (!g_modalImmediate) {
        g_sceneReady = true;
        g_demoStart = GetTickCount64();
        if (InCategory("Interface")) preview::InterfaceLoginDemo(g_provider);
        // LoginDemo keeps a plugin's login scene offline, so the user can use its windows.
        if (*g_provider) EnableWindow(hWnd, TRUE);
        ShowWindow(hWnd, SW_SHOWNOACTIVATE);
        if (g_switchStarted) {
          g_host->Log("%s: switch to ready in %llu ms", kName, GetTickCount64() - g_switchStarted);
          g_switchStarted = 0;
        }
        g_host->Log("%s: login initialized in manager %lu (%d x %d)", kName, g_managerPid, g_viewportWidth, g_viewportHeight);
      }
    }
  };

  // WinMain exits when "MutexInit" exists, which every client holds while it starts. A worker's is unnamed: it neither
  // stops at another client's nor makes the player's game, started meanwhile, quit without a word
  // (AllowMultipleInstances explains why this is a system hook).
  decltype(&::CreateMutexA) g_createMutex;
  HANDLE WINAPI CreateInstanceMutex(LPSECURITY_ATTRIBUTES attributes, BOOL owner, LPCSTR name) {
    if (name && std::strcmp(name, "MutexInit") == 0) name = nullptr;
    return g_createMutex(attributes, owner, name);
  }

  // A worker is hidden while it starts and has no window of its own afterwards: a system message box would wait for an
  // answer nobody can give. The log says what the game reported, and the game goes on as after a click on OK or No.
  decltype(&::MessageBoxA) g_messageBox;
  int WINAPI AnswerMessageBox(HWND, LPCSTR text, LPCSTR caption, UINT type) {
    g_host->Log("%s: message box \"%s\": %s", kName, caption ? caption : "", text ? text : "");
    switch (type & MB_TYPEMASK) {
    case MB_OK: return IDOK;
    case MB_YESNO: case MB_YESNOCANCEL: return IDNO;
    case MB_ABORTRETRYIGNORE: return IDIGNORE;
    default: return IDCANCEL;
    }
  }

  // The user can click everything in a world scene: its ways out are closed, as LoginDemo closes the login screens'.
  // The manager ends a preview through g_modalImmediate and restarts one with MM_RESTART_REPLAY.
  decltype(&CGameMode::SendMsg) g_worldEvent;
  struct StayInWorld : CGameMode {
    int SendMsgDetour(int event, int a, int b, int c, int d) {
      if (!g_modalImmediate) {
        switch (event) {
        case MM_QUIT:
        case MM_QUIT_GAME:
        case MM_RESTART:
        case MM_EXIT_REPLAY:
        case MM_QUIT_TO_IDENTRY:
          g_host->Log("%s: the preview stays open (event %d)", kName, event);
          return 0;
        }
      }
      return (this->*g_worldEvent)(event, a, b, c, d);
    }
  };
  decltype(&::ShellExecuteA) g_openPage;
  HINSTANCE WINAPI OpenNoPage(HWND, LPCSTR, LPCSTR file, LPCSTR, LPCSTR, INT) {
    g_host->Log("%s: opened no page: %s", kName, file ? file : "");
    return reinterpret_cast<HINSTANCE>(33);  // above 32: opened
  }

  // Without an audio output (a monitor's speakers go away while it sleeps) WinMain shows "Audio System Init Failed" and
  // exits. A preview then runs silently: in this mode the game opens no device. The setting is never saved from here.
  bool (CSoundMgr::*g_openSound)();
  struct SilentStart : CSoundMgr {
    bool InitializeDetour() {
      if ((this->*g_openSound)()) {
        ApplyVolume(this->driver);
        return true;
      }
      g_host->Log("%s: no audio output, the preview runs without sound", kName);
      g_soundConfiguration.mode = SOUND_MODE_DISABLED;
      return (this->*g_openSound)();
    }
  };

  // WinMain saves these unconditionally after the mode loop. Preview geometry, cursor settings and device
  // selection must never replace a player's saved settings, even when stopping through WM_CLOSE.
  template <class T>
  struct ReadOnly : T {
    void SkipSave() {}
  };

  template <class T>
  bool SuppressSave(void (T::*save)()) {
    return g_host->Replace(ro::Address(save), ro::Address(static_cast<decltype(save)>(&ReadOnly<T>::SkipSave)), kName);
  }

  template <class T>
  bool SuppressSave(void (T::*save)() const) {
    return SuppressSave(reinterpret_cast<void (T::*)()>(save));
  }

  // WinMain normally commits pending GRF updates and recursively removes skin/default before login.
  // Neither operation belongs to a read-only preview. PakRegistry uses CGPakRead for normal loads.
  struct ReadOnlyArchive : myGPack::CGPakUpdate {
    bool SkipUpdate(const char*) { return false; }
  };
  int KeepSkin(std::string, int, bool) { return 0; }

  // Window positions: false is its own answer for nothing to save.
  struct ReadOnlyPositions : CUIRegisterMgr {
    bool SkipSaveTemporary() { return false; }
  };
  void SkipChatSave() {}

  LSTATUS SkipDisplaySave() {
    return ERROR_SUCCESS;
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  std::uintptr_t parent;
  if (!GetEnvironmentVariableA("RO_PREVIEW_PARENT", nullptr, 0)) {
    return true;
  }
  if (!ReadDecimal("RO_PREVIEW_PARENT", parent) || !ReadDecimal("RO_PREVIEW_PID", g_managerPid)) {
    host->Log("%s: expected decimal RO_PREVIEW_PARENT and RO_PREVIEW_PID", kName);
    return false;
  }
  g_container = reinterpret_cast<HWND>(parent);
  if (!ValidContainer()) {
    host->Log("%s: expected a STATIC child owned by the manager", kName);
    return false;
  }

  g_host = host;
  g_started = GetTickCount64();
  const DWORD length = GetEnvironmentVariableA("RO_PREVIEW_REPLAY", g_recording, sizeof(g_recording));
  if (length && ReadDecimal("RO_PREVIEW_CLIP_MS", g_clipMs) && (g_clipMs < 500 || g_clipMs > 10000)) g_clipMs = 0;
  g_repeatSteps = GetEnvironmentVariableA("RO_PREVIEW_REPEAT", nullptr, 0) != 0;
  if (GetEnvironmentVariableA("RO_PREVIEW_PROVIDER", g_provider, sizeof(g_provider)) >= sizeof(g_provider) ||
      GetEnvironmentVariableA("RO_PREVIEW_CATEGORY", g_category, sizeof(g_category)) >= sizeof(g_category)) return false;
  g_demo = SelectDemo();
  char volume[4];
  const DWORD digits = GetEnvironmentVariableA("RO_PREVIEW_VOLUME", volume, sizeof(volume));
  if (digits && digits < sizeof(volume)) g_volume = std::clamp(std::atoi(volume), 0, 100);
  g_input = GetStdHandle(STD_INPUT_HANDLE);
  g_output = GetStdHandle(STD_OUTPUT_HANDLE);
  // Install the window replacement first, so a failed subsequent hook cannot start a standalone client.
  g_ready = host->Replace(ro::Address(&InitApp), ro::Address(&InitPreview), kName) &&
            ro::HookVirtual<&CLoginMode::Initialize>(host, &LoginPreview::InitializeDetour, g_initialize, kName) &&
            length < sizeof(g_recording) &&
            ro::HookSystem(host, "kernel32.dll", "CreateMutexA", &CreateInstanceMutex, g_createMutex, kName) &&
            ro::HookSystem(host, "user32.dll", "MessageBoxA", &AnswerMessageBox, g_messageBox, kName) &&
            ro::Hook(host, &CSoundMgr::Initialize, &SilentStart::InitializeDetour, g_openSound, kName) &&
            ro::Hook(host, &CSoundMgr::PlayWave, &QuietGame::PlayWaveDetour, g_playWave, kName) &&
            preview::InstallOverlay(host) &&
            (length || !*g_provider || preview::InstallLoginDemo(host)) &&
            ro::HookNamed(host, "??0CLoginMode@@QAE@XZ", &SceneStart::ConstructDetour, g_loginConstructor, kName) &&
            preview::InstallInterfaceDemo(host) && preview::InstallChatDemo(host) && preview::InstallLocalPlay(host) &&
            host->Replace(ro::Address(&RemovePath), ro::Address(&KeepSkin), kName) &&
            host->Replace(ro::Address(&myGPack::CGPakUpdate::Open), ro::Address(&ReadOnlyArchive::SkipUpdate), kName) &&
            (!length || (ReadTimeline() && preview::MountRoom(host, kName) && preview::InitPerformanceTiming(host))) &&
            preview::InstallFpsCounter(host, g_provider, g_category) && preview::InstallScreenshotDemo(host) &&
            preview::InstallCompiledCache(host) &&
            // The login demo has its own detour for the first of these two. Either would write into the player's files.
            (!length || SuppressSave(&CAccountLinkedUserDataMgr::Save)) && SuppressSave(&CSession::SaveEmotionHotkeys) &&
            ro::Hook(host, &CMode::FadeOutMode, &InstantTransition::LeaveHiddenMode, g_fadeOut, kName) &&
            ro::Hook(host, &CMode::DrawFadeIn, &InstantTransition::Reveal, g_fadeIn, kName) &&
            (ShowsItems(length != 0) ||
             (SkipInventory(&CItemInfoMgr::Load) && SkipInventory(&CEnchantMgr::Init) &&
              SkipInventory(&CItemDBToIDMgr::Load) && SkipInventory(&CItemReformMgr::Load) &&
              SkipInventory(&CSelectPackageItemMgr::LoadScript) &&
              SkipInventory(&NEO_PACKAGEITEM::CNeoPackageItemMgr::LoadScript) &&
              SkipInventory(&NEO_PACKAGEITEM::CPaidPackageItemMgr::LoadScript) &&
              SkipInventory(&EquipmentProperties::CEquipmentPropertiesMgr::InitializeLua))) &&
            GetFileType(g_input) == FILE_TYPE_PIPE && GetFileType(g_output) == FILE_TYPE_PIPE &&
            ro::Hook(host, &PumpApplicationMessages, &PumpPreview, g_pump, kName) &&
            ro::Hook(host, &CSession::InitClientData, &SessionProfile::InitClientDataDetour, g_clientData, kName) &&
            ro::Hook(host, &InitializeManagers, &InitializeProfiled, g_managers, kName) &&
            ro::Hook(host, &RenderSystemHolder::CreateRenderer, &RenderProfile::CreateRendererDetour, g_rendererStart, kName) &&
            ro::Hook(host, &CRenderer::SetSize, &ViewportShape::SetSizeDetour, g_setSize, kName) &&
            ro::Hook(host, &CRenderObject::DrawQuad, &NearSprite::DrawQuadDetour, g_drawQuad, kName) &&
            ro::HookSystem(host, "advapi32.dll", "RegCreateKeyExA", &CreateKey, g_createKey, kName) &&
            ro::HookSystem(host, "user32.dll", "GetForegroundWindow", &ForegroundWindow, g_foreground, kName) &&
            (!length || (ro::HookVirtual<&CGameMode::Initialize>(host, &WorldPreview::InitializeDetour, g_gameInitialize, kName) &&
                         ro::HookVirtual<&CGameMode::SendMsg>(host, &StayInWorld::SendMsgDetour, g_worldEvent, kName) &&
                         ro::HookSystem(host, "shell32.dll", "ShellExecuteA", &OpenNoPage, g_openPage, kName))) &&
            SuppressSave(&CSession::SaveMiniPartyInfo) && SuppressSave(&UIWindowMgr::SaveShortcutItems) &&
            SuppressSave(&CSession::SaveOptionInfo) && SuppressSave(&UIWindowMgr::SaveUIRectInfo) &&
            SuppressSave(&CNavigationManager::SaveSettings) && SuppressSave(&CUserHotkeyMgr::SaveUserHotkeys) &&
            host->Replace(ro::Address(&UINewChatWnd::SaveChatWndInfo), ro::Address(&SkipChatSave), kName) &&
            host->Replace(ro::Address(&CUIRegisterMgr::SaveTemporary), ro::Address(&ReadOnlyPositions::SkipSaveTemporary), kName) &&
            host->Replace(ro::Address(&SaveDisplayDeviceSettings), ro::Address(&SkipDisplaySave), kName);
  return g_ready;
}
