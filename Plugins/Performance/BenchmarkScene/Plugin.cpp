// CView::Update holds the test camera before smoothing. Only suppress game windows and the
// minimap in a hidden-HUD benchmark; login, loading and the simulation remain interactive.
//
// RO_BENCH_ACTORS=N (with RO_BENCH_JOB, default 1159): CView::Render (hooked) draws N extra copies of a monster the
// server already shows with that job, after the original draw. The source is the matching mob with the lowest
// account id; each copy borrows its sprite and action only. Copies stand on a fixed spiral of cells around the
// player (one cell apart, on the terrain height), stand action, facing down, RO_BENCH_FRAME (default 0), no tint, no
// pick box (trackBounds 0), so the scene is the same each frame whatever the server moves. The source's render state
// and position are saved before the copies and restored after, inside the same call: nothing is kept across frames
// and nothing is sent to the server.
//
// In the manager's preview, scenes whose plugin does not own the camera get a free one, driven by the game's own mouse
// state after its windows took their share: left-drag orbits, right-drag moves the look-at point over the terrain, the
// wheel zooms. Camera plugins keep the game's camera and its native mouse handling, untouched.
#include "RoPlugin.h"
#include "Client/Input/Mouse.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMgr.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Camera/Camera.h"
#include "Contents/Map/MapInfoMgr.h"
#include "Contents/World/World.h"
#include "Network/Packets/NoticeEnums.h"
#include "Render/Renderer.h"
#include "Resource/Sprites/ActionResource.h"
#include "Resource/World/TerrainResource.h"
#include "UI/Gauges/UIPcGage.h"
#include "UI/Window/UIWindowMgr.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace {
  constexpr char kName[] = "BenchmarkScene";
  float yaw, distance, pitch, pan;
  bool fixYaw, fixDistance, fixPitch;
  bool interactive, hideHud, freeCamera, scripted;
  bool showBars;  // HealthBars' preview: its bars are game windows, drawn even without the HUD
  // The manager's last View: only what it changes is applied, so its HUD switch keeps the view the user dragged.
  struct Commanded { unsigned rotation, zoom, tilt; } commanded;
  constexpr Commanded kNothing = {~0u, ~0u, ~0u};
  float moveX, moveZ;  // the look-at point's distance from the player
  int dragged = -1;    // the button of a drag that began on the world
  char sceneId[160];
  decltype(&CMapInfoMgr::DrawMapName) mapName;
  void (CView::*update)();
  void (CView::*smooth)();
  void (CView::*render)();
  constexpr unsigned kMaxCrowd = 1024;
  const RoHostApi* host;
  unsigned crowd, crowdJob = 1159, pose;
  struct Offset { int x, z; } offsets[kMaxCrowd];
  bool crowdReady;
  void (CGameMode::*minimap)();
  void (CGameMode::*rightDrag)();
  void (CGameMode::*wheel)(int);
  int (UIWindowMgr::*mouse)();
  void (UIWindowMgr::*windows)();
  void (UIWindowMgr::*background)();

  bool ReadCount(const char* key, unsigned& value) {
    char text[16];
    const DWORD n = GetEnvironmentVariableA(key, text, sizeof(text));
    if (!n || n >= sizeof(text)) return false;
    for (DWORD i = 0; i < n; ++i) if (text[i] < '0' || text[i] > '9') return false;
    const unsigned long parsed = std::strtoul(text, nullptr, 10);
    value = static_cast<unsigned>(parsed);
    return true;
  }

  // One linear pass at startup, not a walk from the origin for each sprite every frame.
  void BuildSpiral() {
    int x = 0, z = 0, leg = 1, step = 0, dir = 0;
    static constexpr int kDx[] = {1, 0, -1, 0}, kDz[] = {0, 1, 0, -1};
    for (unsigned i = 0; i < crowd; ++i) {
      x += kDx[dir];
      z += kDz[dir];
      offsets[i] = {x, z};
      if (++step == leg) {
        step = 0;
        dir = (dir + 1) & 3;
        if (!(dir & 1)) ++leg;
      }
    }
  }

  void Status(bool ready) {
    if (ready && !crowdReady) host->Log("%s: deterministic crowd ready: %u actors, job %u", kName, crowd, crowdJob);
    else if (!ready && crowdReady) host->Log("%s: deterministic crowd lost", kName);
    crowdReady = ready;
  }

  bool Read(const char* key, float& value) {
    char text[48];
    const DWORD n = GetEnvironmentVariableA(key, text, sizeof(text));
    if (!n || n >= sizeof(text)) return false;
    char* end;
    const float parsed = std::strtof(text, &end);
    if (*end || !std::isfinite(parsed)) return false;
    value = parsed;
    return true;
  }

  // What a preview scene decides. A worker switches scenes in place, so this is read again for each world. The same
  // scene starting over (Restart, Loop) keeps the user's view.
  void ReadScene() {
    char id[sizeof(sceneId)]{};
    const DWORD length = GetEnvironmentVariableA("RO_PREVIEW_PROVIDER", id, 80);
    showBars = !std::strcmp(id, "HealthBars");
    if (length < 80) GetEnvironmentVariableA("RO_PREVIEW_REPLAY", id + length, sizeof(id) - length);
    scripted = GetEnvironmentVariableA("RO_PREVIEW_STEPS", nullptr, 0) > 1;
    dragged = -1;
    if (!std::strcmp(id, sceneId)) return;
    std::memcpy(sceneId, id, sizeof(id));
    commanded = kNothing;
    moveX = moveZ = 0;
    pan = 0;
    Read("RO_BENCH_PAN", pan);
  }

  struct View : CView {
    // Raise the look-at point for attack scripts. The native camera targets the player's feet and would
    // otherwise crop rising damage digits on the short, wide settings viewport.
    void SmoothDetour() {
      if (!freeCamera && (moveX || moveZ) && scene->terrain) {
        camera.desiredTarget.x += moveX;
        camera.desiredTarget.z += moveZ;
        camera.desiredTarget.y = scene->terrain->Height(camera.desiredTarget.x, camera.desiredTarget.z);
      }
      if (scripted && !freeCamera) camera.desiredTarget.y -= 16.0f;
      (this->*smooth)();
    }
    void Orbit(int dx, int dy) {
      // Take over from the automatic turn where it is.
      if (pan) {
        pan = 0;
        yaw = camera.yaw;
      }
      // The game's own drag steps and directions (ProcessRightButtonDrag).
      yaw = static_cast<float>(std::fmod(yaw + dx + 360.0f, 360.0f));
      pitch = std::clamp(pitch - dy * 0.5f, -89.0f, -10.0f);
    }
    // The ground under the cursor follows the drag.
    void Move(int dx, int dy) {
      const CWorld* world = scene;
      if (!world || !world->player || !world->terrain || g_renderer->viewport.scaleY <= 0) return;
      const float* view = frame.view.values;  // columns: right, up, forward
      const float forward = std::hypot(view[2], view[8]);
      if (forward <= 0) return;
      const float unit = camera.distance / g_renderer->viewport.scaleY;
      const float across = -dx * unit;
      const float away = dy * unit / std::max(0.25f, std::fabs(view[5]));
      const auto& player = world->player->placement.position;
      const float cell = static_cast<float>(world->terrain->cellSize);
      const float edgeX = world->terrain->width * cell * 0.5f - cell, edgeZ = world->terrain->height * cell * 0.5f - cell;
      moveX = std::clamp(player.x + moveX + view[0] * across + view[2] / forward * away, -edgeX, edgeX) - player.x;
      moveZ = std::clamp(player.z + moveZ + view[6] * across + view[8] / forward * away, -edgeZ, edgeZ) - player.z;
    }
    void UpdateDetour() {
      if (freeCamera) return (this->*update)();
      if (fixYaw || pan) {
        static const auto start = GetTickCount64();
        float angle = static_cast<float>(std::fmod(yaw + pan * ((GetTickCount64() - start) * 0.001), 360.0));
        if (angle < 0) angle += 360;
        camera.yaw = camera.desiredYaw = angle;
      }
      if (fixDistance) camera.distance = camera.desiredDistance = distance;
      if (fixPitch) camera.pitch = camera.desiredPitch = pitch;
      (this->*update)();
    }
    void RenderDetour() {
      (this->*render)();
      CWorld* world = scene;
      if (!world || !world->player || !world->terrain) {
        Status(false);
        return;
      }
      CGameActor* source = nullptr;
      for (CGameActor* actor : world->actors) {
        if (actor->job != static_cast<int>(crowdJob) || actor->objectType != NPC_MOB_TYPE) continue;
        if (!actor->render.sprite || !actor->render.action) continue;
        const auto& animations = actor->render.action->animations;
        if (animations.empty() || pose >= animations.front().frames.size() ||
            animations.front().frames[pose].cells.empty()) continue;
        if (!source || actor->render.accountId < source->render.accountId) source = actor;
      }
      Status(source != nullptr);
      if (!source) return;

      const int matrix = reinterpret_cast<int>(frame.view.values);
      const RenderObjectState savedRender = source->render;
      const RenderPlacement savedPlacement = source->placement;
      const float cell = static_cast<float>(world->terrain->cellSize);
      const vector3d center = world->player->placement.position;

      RenderObjectState& state = source->render;
      state.previousAnimation = state.animation = SPRITE_ACTION_STAND + SPRITE_DIR_DOWN;
      state.curMotion = static_cast<int>(pose);
      state.angle = 0;
      state.color = 0xFFFFFFFF;
      state.flags = 0;
      state.effectPhase = 0;
      state.trackBounds = 0;
      state.visible = state.enabled = 1;
      for (unsigned i = 0; i < crowd; ++i) {
        vector3d& position = source->placement.position;
        position.x = center.x + offsets[i].x * cell;
        position.z = center.z + offsets[i].z * cell;
        position.y = world->terrain->Height(position.x, position.z);
        source->DrawShadow(matrix, state.scale);
        source->DrawSprite(matrix, false, 0.0f);
      }
      source->render = savedRender;
      source->placement = savedPlacement;
    }
  };
  struct Mode : CGameMode {
    void MiniMapDetour() { if (!hideHud || g_modeMgr.GetGameMode() != this) (this->*minimap)(); }
    void RightDragDetour() { if (freeCamera) (this->*rightDrag)(); }
    // Right after the game's windows handled the mouse in the same ProcessInput.
    void WheelDetour(int handled) {
      if (freeCamera) return (this->*wheel)(handled);
      auto* view = static_cast<View*>(camera);
      if (!view || !fixDistance) return;
      const bool world = handled != MOUSE_INPUT_HANDLED;
      for (int button = 0; button < 2; ++button) {
        const int state = g_mouse.buttons[button];
        if (dragged < 0 && world && (state == MOUSE_BUTTON_PRESSED || state == MOUSE_BUTTON_DOUBLE_CLICKED)) dragged = button;
        else if (dragged == button && state != MOUSE_BUTTON_HELD) dragged = -1;
      }
      if (dragged >= 0 && g_mouse.buttons[dragged] == MOUSE_BUTTON_HELD && (g_mouse.deltaX || g_mouse.deltaY)) {
        if (dragged == 0) view->Orbit(g_mouse.deltaX, g_mouse.deltaY);
        else view->Move(g_mouse.deltaX, g_mouse.deltaY);
      }
      if (world && g_mouse.wheel) {
        distance = std::clamp(distance * std::pow(0.9f, g_mouse.wheel / static_cast<float>(WHEEL_DELTA)), 50.0f, 800.0f);
      }
    }
  };
  struct MapInfoHook : CMapInfoMgr {
    void DrawMapNameDetour() { if (!hideHud) (this->*mapName)(); }
  };
  // As UIWindowMgr::DrawWindows draws a gauge.
  void DrawBar(UIWindow* bar) {
    if (!bar || !bar->geometry.visible) return;
    bar->Update(0);
    bar->geometry.surface->Draw(bar->geometry.x, bar->geometry.y, bar->geometry.width, bar->geometry.height, bar->Color());
  }
  struct Windows : UIWindowMgr {
    void WindowsDetour() {
      auto* game = g_modeMgr.GetGameMode();
      if (!hideHud || !game) return (this->*::windows)();
      if (!showBars || !game->scene) return;
      for (CGameActor* actor : game->scene->actors) DrawBar(actor->hpGaugeWindow);
      DrawBar(game->playerGaugeWindow);
    }
    void BackgroundDetour() { if (!hideHud || !g_modeMgr.GetGameMode()) (this->*background)(); }
    // Windows hidden with the HUD are not drawn but still there: they must not take the mouse from the world. The
    // original still runs, for its window bookkeeping.
    int MouseDetour() {
      if (!hideHud || !g_modeMgr.GetGameMode()) return (this->*mouse)();
      const int x = g_mouse.x, y = g_mouse.y;
      g_mouse.x = g_mouse.y = -10000;
      (this->*mouse)();
      g_mouse.x = x;
      g_mouse.y = y;
      return MOUSE_INPUT_UNHANDLED;
    }
  };
}

// PreviewScene calls this only from the game thread. No second camera hook or dependency on GameControl.
RO_PLUGIN_EXPORT bool BenchmarkScene_ViewV1(unsigned rotation, unsigned zoom, unsigned tilt, bool hud) {
  if (!interactive || rotation >= 360 || zoom < 50 || zoom > 800 || tilt < 10 || tilt > 89) return false;
  hideHud = !hud;
  // Camera plugins own the camera in their preview; only the HUD toggle applies.
  if (freeCamera) return true;
  if (rotation != commanded.rotation) yaw = static_cast<float>(rotation);
  if (zoom != commanded.zoom) distance = static_cast<float>(zoom);
  if (tilt != commanded.tilt) pitch = -static_cast<float>(tilt);
  commanded = {rotation, zoom, tilt};
  fixYaw = fixDistance = fixPitch = true;
  return true;
}

// The next View applies in full, whatever the user dragged since the last one. A camera plugin's scene gets the camera
// its map starts with.
RO_PLUGIN_EXPORT void BenchmarkScene_ResetViewV1() {
  if (!interactive) return;
  commanded = kNothing;
  moveX = moveZ = 0;
  auto* game = g_modeMgr.GetGameMode();
  if (!freeCamera || !game || !game->camera || !game->scene || !game->scene->player) return;
  game->camera->camera.yaw = game->camera->camera.desiredYaw = 0;
  game->InitializeCamera();
}

// PreviewScene calls this for each world, before its first frame. `on`: the scene's plugin owns the camera.
RO_PLUGIN_EXPORT void BenchmarkScene_FreeCameraV1(bool on) {
  if (!interactive) return;
  freeCamera = on;
  ReadScene();
}

// Only the hooks, which the host removes: the crowd's borrowed monster is restored within each CView::Render, and
// PreviewScene drops its BenchmarkScene_ViewV1 pointer after every plugin switch.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* api) {
  host = api;
  float hide = 0;
  ReadCount("RO_BENCH_ACTORS", crowd);
  if (crowd > kMaxCrowd) {
    host->Log("%s: RO_BENCH_ACTORS %u capped to %u", kName, crowd, kMaxCrowd);
    crowd = kMaxCrowd;
  }
  if (crowd && (!ReadCount("RO_BENCH_JOB", crowdJob) || !crowdJob)) crowdJob = 1159;
  if (crowd) {
    ReadCount("RO_BENCH_FRAME", pose);
    BuildSpiral();
  }
  Read("RO_BENCH_HIDE_HUD", hide);
  fixYaw = Read("RO_BENCH_ROTATION", yaw);
  fixDistance = Read("RO_BENCH_ZOOM", distance) && distance > 0;
  fixPitch = Read("RO_BENCH_PITCH", pitch) && pitch > -90 && pitch < 0;
  Read("RO_BENCH_PAN", pan);
  interactive = GetEnvironmentVariableA("RO_PREVIEW_PARENT", nullptr, 0) && GetEnvironmentVariableA("RO_PREVIEW_REPLAY", nullptr, 0);
  if (interactive) ReadScene();
  // The manager sends the scene's HUD choice as soon as the world is ready; start hidden until then.
  hideHud = hide != 0 || interactive;
  freeCamera = interactive && GetEnvironmentVariableA("RO_PREVIEW_FREE_CAMERA", nullptr, 0);
  const bool camera = interactive || fixYaw || fixDistance || fixPitch || pan;
  if (!camera && !hide && !crowd) {
    host->Log("%s: benchmark controls off, nothing to do", kName);
    return true;
  }
  host->Log("%s: camera %d, hide HUD %d, pan %.1f degrees/s, crowd %u of job %u", kName, camera, hide != 0, pan, crowd,
            crowd ? crowdJob : 0);
  if (crowd) host->Log("%s: deterministic crowd waiting for a monster of job %u", kName, crowdJob);
  return (!interactive || ro::Hook(host, &CView::Smooth, &View::SmoothDetour, smooth, kName)) &&
         (!camera || ro::HookVirtual<&CView::Update>(host, &View::UpdateDetour, update, kName)) &&
         (!crowd || ro::HookVirtual<&CView::Render>(host, &View::RenderDetour, render, kName)) &&
         (!interactive || (ro::Hook(host, &CMapInfoMgr::DrawMapName, &MapInfoHook::DrawMapNameDetour, mapName, kName) &&
                    ro::Hook(host, &CGameMode::ProcessRightButtonDrag, &Mode::RightDragDetour, rightDrag, kName) &&
                    ro::Hook(host, &CGameMode::ProcessMouseWheel, &Mode::WheelDetour, wheel, kName) &&
                    ro::Hook(host, &UIWindowMgr::ProcessMouse, &Windows::MouseDetour, mouse, kName))) &&
         (!(hide || interactive) || (ro::Hook(host, &CGameMode::DrawMiniMap, &Mode::MiniMapDetour, minimap, kName) &&
                    ro::Hook(host, &UIWindowMgr::DrawWindows, &Windows::WindowsDetour, windows, kName) &&
                    ro::Hook(host, &UIWindowMgr::DrawCenteredBackground, &Windows::BackgroundDetour, background, kName)));
}
