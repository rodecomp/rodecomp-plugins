// A third-person camera behind the character, as in most 3D online games (Behind.h holds its geometry and rules).
// Ctrl+Shift+V switches between it and the game's own camera; each map starts with it on.
// - CView::Update (hooked, virtual): the game's camera keeps following the player (CView::Smooth), with its yaw ours
//   and its pitch held at -45 so the game's sprite scales stay its own; after it the eye is placed FovBehind's
//   camera: KHeadHeight over the feet, the look's distance back along the view (over the shoulder or centred:
//   Shoulder), pulled in before the ground (C3dAttr::Height and the drawn ground's cell faces) and the map's models
//   (C3dActor::oriented boxes in the world's spatial tree), out again slowly after kOutAfterMs. frame.eye, frame.view
//   (matrix::LookAt) and frame.inverse are written, the renderer's projection (viewport scale and culling slopes, as
//   CRenderer::SetSize makes them) widened to FovBehind, and g_tangent zeroed so sprites stand upright. Leaving the
//   camera calls CRenderer::SetSize again and gives the game its yaw and pitch back as they were.
// - WorldViewSpatial::Collect (hooked): the far culling plane at Sight instead of the game's 1500.
// - CMouse::Update (hooked): while the camera is on and Alt is not held, the mouse turns the view (the Windows cursor
//   parked in the window's middle when the game has the focus, else the game cursor's own move), smoothed over 16 ms
//   (MouseSmooth); Shift turns the camera round the character and brings it back when let go. The game's cursor is
//   held at the crosshair, pulled onto a monster in the catch zone (AimPull reaches further and the Tab lock farther).
//   A left press on the world with a skill waiting for its target casts it on the crosshair's target (or the
//   character for a friend's skill); else a monster in the catch zone is locked and the game's own click attacks it,
//   or with nothing aimed and a lock kept the locked one is attacked instead of walking.
// - UIWindowMgr::ProcessKeyDown (hooked): Ctrl+Shift+V, and Tab (no text field focused) locks the monster nearest the
//   crosshair, then the next.
// - CGameMode::ProcessMouseWheel (hooked): the wheel moves the camera 22 to 100 units behind the head (45 at the
//   start, a notch the game's 24.3 of its 300); with Ctrl or a skill being aimed, the game's own wheel runs.
// - CGameMode::ProcessRightButtonDrag (hooked): skipped while the camera is on (the mouse already turns it).
// - CGameMode::ProcessInput (hooked): free walking with the W A S D key positions (scan codes: Z Q S D on AZERTY)
//   relative to the camera, MM_REQUEST_MOVE for each new cell; standing still, the character turns where the camera
//   looks (Face: MM_CHANGE_DIRECTION, as /bangbang) 2 s after its last fight, unless Shift orbits.
// - CGameActor::ProcessState (hooked, virtual): the server's route is dropped while walking freely.
// - CPc::Render (hooked, virtual): the character's own sprite is left out with the eye under 12 units from its head
//   (shown again past 16).
// - CRenderObject::PrepareSprite (hooked, virtual): characters', monsters' and NPCs' sprites drawn 4 % of their
//   distance nearer (8 at most), so the ground in front of their feet does not cover them.
// - CGameActor::UpdateHpGauge (hooked): a monster's HP bar is hidden when the ground or a model stands between the eye
//   and its head.
// - CGameMode::InitializeCamera (hooked): each map starts with the camera behind the player.
#include "RoPlugin.h"
#include "../../System/GameControl/GameControlApi.h"
#include "../../System/PreviewScene/ProviderApi.h"

#include "Behind.h"
#include "Sky.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Input/Mouse.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/GameModeEnums.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Session/Session.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/ActorPickNode.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Camera/Camera.h"
#include "Contents/Effects/Particles/Particle.h"
#include "Contents/Ground/GroundGeometry.h"
#include "Contents/Models/ModelActor.h"
#include "Contents/World/World.h"
#include "Contents/World/WorldModelView.h"
#include "Contents/World/WorldSpatialTree.h"
#include "Render/Drawing/SpriteGeometry.h"
#include "Render/Primitives/SpriteQuad.h"
#include "Render/Renderer.h"
#include "Resource/World/TerrainResource.h"
#include "UI/Chat/UINewChatWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Gauges/UIPcGage.h"
#include "UI/Window/UIWindow.h"
#include "UI/Window/UIWindowMgr.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <iterator>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
  constexpr const char* kName = "ThirdPerson";
  constexpr float kPi = 3.14159265f;
  constexpr float kDegreesPerPixel = 0.1f;  // at Mouse 100 %
  constexpr long kMostPixels = 1000;        // a frame's move past this is a jump (the window back in front)
  constexpr float kHeldPitch = -45.0f;      // the game's own pitch while the camera is on
  constexpr unsigned kFaceEveryMs = 250, kFaceAfterMs = 2000;
  constexpr unsigned kSightEveryMs = 200, kSightForgetMs = 5000;
  // Free walking.
  constexpr float kMaxLead = 1.5f;
  constexpr DWORD kRequestInterval = 120;
  constexpr UINT kForward = 0x11, kLeft = 0x1E, kBack = 0x1F, kRight = 0x20;

  void (*g_hostLog)(const char*, ...);

  // Settings.
  float g_fov;
  float g_mouseSpeed;
  float g_sight;
  bool g_shoulder;
  bool g_face;
  bool g_aimPull;
  bool g_mouseSmooth;
  struct Settings {
    float fov, mouseSpeed, sight;
    bool shoulder, face, aimPull, mouseSmooth;
  } g_initial;

  struct State {
    bool on = true;            // wanted: behind (Ctrl+Shift+V)
    bool active = false;       // placed this frame
    bool widened = false;      // the renderer has our projection
    behind::Look look, shown;
    float keptYaw = 0.0f, keptPitch = kHeldPitch;  // the game camera's turn after our last write and its update
    bool shownKnown = false;
    LARGE_INTEGER lookAt{};
    float sign = 1.0f;
    float distance = behind::kBehindDistance;  // the wheel's
    float behindNow = 0.0f;                    // after pull-in
    DWORD pulledAt = 0;
    bool ownOut = false;
    float eye[3] = {};
    bool eyeKnown = false;
    float viewForward[2] = {0.0f, 1.0f};       // the view laid flat (x, z)
    behind::Orbit orbit;
    bool orbitHolds = false;
    // The game's camera as it was when ours took over, given back when it ends.
    float yawBefore = 0.0f, pitchBefore = -45.0f;
    bool before = false;
    // Switched off and on again on the same map: the same look back.
    bool held = false;
    std::string heldMap;
    behind::Look heldLook;
    float heldDistance = behind::kBehindDistance;
    // Mouse.
    bool looking = false, parked = false, clipped = false;
    POINT parkedAt{};
    int putX = 0, putY = 0;
    std::uint32_t aimed = 0, locked = 0;
    DWORD lockSeen = 0;
    bool wantLock = false;
    // Facing.
    float stoodAt[3] = {};
    DWORD foughtAt = 0, facedAt = 0;
    // HP bars.
    struct Sight {
      DWORD at = 0;
      bool seen = true;
    };
    std::unordered_map<std::uint32_t, Sight> sights;
    DWORD sightsSwept = 0;
    std::vector<behind::Box> boxes;
    std::vector<C3dActor*> seenModels;
    bool told = false;
  };
  State g;

  // Free walking state.
  bool g_walking;
  int g_requestedColumn = -1;
  int g_requestedRow = -1;
  DWORD g_lastRequest;
  LARGE_INTEGER g_lastFrame;

  void (CView::*g_viewUpdate)();
  void (WorldViewSpatial::*g_collect)(float, float, const float*, WorldSpatialTree&);
  void (CMouse::*g_mouseUpdate)();
  bool (UIWindowMgr::*g_processKeyDown)(int, int, int);
  void (CGameMode::*g_processInput)();
  void (CGameMode::*g_processRightButtonDrag)();
  void (CGameMode::*g_processMouseWheel)(int);
  void (CGameMode::*g_initializeCamera)();
  bool (CGameActor::*g_processState)();
  void (CPc::*g_pcRender)(int);
  bool (CRenderObject::*g_prepareSprite)(int, int, float, const SpriteFrameCell&, float, float, const float*, float, float*, float*,
                                         const SpriteRleImage*, SpriteQuad*, tagRECT*, std::uint32_t*, int, int, bool);
  void (CGameActor::*g_updateHpGauge)();

  bool KeyDown(int key) {
    return (GetAsyncKeyState(key) & 0x8000) != 0;
  }

  bool PositionDown(UINT scanCode) {
    const UINT key = MapVirtualKeyA(scanCode, MAPVK_VSC_TO_VK_EX);
    return key != 0 && KeyDown(static_cast<int>(key));
  }

  bool GameHasFocus() {
    return GetForegroundWindow() == hWnd && !IsIconic(hWnd);
  }

  // Keys go to a text field when the window with the keyboard can be typed in. The game gives the chat box the keyboard
  // on entering a map even when the chat input is closed (moved off screen): typing into it is not typing.
  bool Typing() {
    UIWindow* focus = g_windowMgr.GetHoverWindow();
    if (!focus || !focus->IsEditable()) {
      return false;
    }
    const UINewChatWnd* chat = g_windowMgr.chatWnd;
    const bool chatBox = chat && (focus == chat->m_chatEdit || focus == chat->m_whisperEdit);
    return !(chatBox && g_windowMgr.chatModeChanged && !g_windowMgr.inputSuggestionsEnabled);
  }

  float Seconds(LARGE_INTEGER& last) {
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    const float seconds = last.QuadPart ? static_cast<float>(now.QuadPart - last.QuadPart) / static_cast<float>(frequency.QuadPart) : 1.0f;
    last = now;
    return seconds;
  }

  CWorld* Scene() {
    CGameMode* mode = g_modeMgr.GetGameMode();
    return mode ? mode->scene : nullptr;
  }

  // GroundGeometry builds the top faces relative to integer half extents. At a shared edge or corner
  // the faces can have different heights; keep the eye above the higher one (world y grows down).
  float DrawnHeight(const GroundGeometry* ground, float x, float z) {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    if (!ground || ground->width <= 0 || ground->height <= 0 || !(ground->cellSize > 0.0f) ||
        ground->cells.size() < static_cast<std::size_t>(ground->width) * static_cast<std::size_t>(ground->height)) {
      return nan;
    }
    const float gx = x / ground->cellSize, gz = z / ground->cellSize;
    const int column = static_cast<int>(std::floor(gx)) + ground->width / 2;
    const int row = static_cast<int>(std::floor(gz)) + ground->height / 2;
    const int firstColumn = column - (gx == std::floor(gx));
    const int firstRow = row - (gz == std::floor(gz));
    float highest = nan;
    for (int r = std::max(firstRow, 0); r <= row && r < ground->height; ++r) {
      for (int c = std::max(firstColumn, 0); c <= column && c < ground->width; ++c) {
        const GroundQuad* top = ground->cells[static_cast<std::size_t>(r) * ground->width + c].top;
        if (!top) continue;
        float corners[4][3];
        for (int k = 0; k < 4; ++k) std::copy_n(top->vertices[k].position, 3, corners[k]);
        float y;
        if (behind::HeightOnFace(corners, x, z, y) && (!std::isfinite(highest) || y < highest)) highest = y;
      }
    }
    return highest;
  }

  // The ground's height (y down) at (x, z): the higher of the walk map's (a bridge's deck) and the drawn ground's (a
  // cave's rock wall); NaN where neither is known.
  float GroundY(const CWorld* scene, float x, float z) {
    const float walk = scene->terrain ? scene->terrain->Height(x, z) : std::numeric_limits<float>::quiet_NaN();
    const float drawn = DrawnHeight(scene->ground, x, z);
    return std::isfinite(drawn) && std::isfinite(walk) ? std::min(drawn, walk) : std::isfinite(drawn) ? drawn : walk;
  }

  bool ModelBox(const C3dActor& model, behind::Box& b) {
    const OrientedBounds& o = model.oriented;
    const vector3d* axes[3] = {&o.u, &o.v, &o.w};
    float most = 0.0f;
    for (int i = 0; i < 3; ++i) {
      b.half[i] = o.halfSize[i];
      b.centre[i] = o.center[i];
      b.axis[i][0] = axes[i]->x;
      b.axis[i][1] = axes[i]->y;
      b.axis[i][2] = axes[i]->z;
      const float len = std::sqrt(axes[i]->x * axes[i]->x + axes[i]->y * axes[i]->y + axes[i]->z * axes[i]->z);
      if (!std::isfinite(len) || !std::isfinite(o.halfSize[i]) || !std::isfinite(o.center[i])) return false;
      most = std::max(most, std::fabs(o.halfSize[i]) * len);
    }
    // Small things (a barrel, a sign) are no walls.
    return most >= 3.0f && most < 5000.0f;
  }

  // The models whose spatial leaf the way from `from` to `to` crosses (node boxes widened: tall models stand out of the
  // ground's own box), each once.
  void BoxesOnTheWay(const WorldSpatialTree* node, int depth, const float from[3], const float to[3], std::vector<behind::Box>& out,
                     std::vector<C3dActor*>& seen, int& budget) {
    if (!node || --budget < 0) return;
    const vector3d& centre = node->center;
    const vector3d& half = node->halfSize;
    const behind::Box nb{{centre.x, centre.y, centre.z},
                         {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}},
                         {std::fabs(half.x) + 20.0f, std::fabs(half.y) + 200.0f, std::fabs(half.z) + 20.0f}};
    float t0 = 0.0f, t1 = 0.0f;
    if (!behind::SpanIn(nb, from, to, t0, t1)) return;
    if (depth >= 5) {
      for (C3dActor* model : node->objects) {
        if (!model || std::find(seen.begin(), seen.end(), model) != seen.end()) continue;
        seen.push_back(model);
        behind::Box mb;
        if (ModelBox(*model, mb)) out.push_back(mb);
      }
      return;
    }
    for (const WorldSpatialTree* child : node->children) BoxesOnTheWay(child, depth + 1, from, to, out, seen, budget);
  }

  // The renderer's projection for a vertical field of view, as CRenderer::SetSize makes it for 15 degrees.
  void ApplyFov(float fov) {
    RendererViewport& v = g_renderer->viewport;
    if (v.width <= 0 || v.height <= 0) return;
    const float t = static_cast<float>(std::tan(static_cast<double>(fov) * kPi / 360.0));
    const float wide = static_cast<float>(std::tan((90.0 - fov * 0.5) * kPi / 180.0));
    v.scaleY = static_cast<float>(v.height / 2) / t;
    v.scaleX = (static_cast<float>(v.width / 2) / t) * v.aspect;
    v.vertical = wide;
    v.horizontal = wide * v.aspect;
    g.widened = true;
  }

  // The game's own projection. The renderer outlives the map and its camera, so this needs neither.
  void RestoreProjection() {
    if (!g.widened) return;
    g.widened = false;
    if (g_renderer) g_renderer->SetSize(g_renderer->viewport.width, g_renderer->viewport.height);
  }

  // The game's own turn, as it was.
  void RestoreTurn(CView& view) {
    if (g.before) {
      view.camera.yaw = view.camera.desiredYaw = g.yawBefore;
      view.camera.pitch = view.camera.desiredPitch = g.pitchBefore;
    }
    g.before = false;
  }

  // The game's own camera back on the same map.
  void GiveBack(CView& view) {
    RestoreProjection();
    RestoreTurn(view);
    g.active = false;
    g.eyeKnown = false;
    g.ownOut = false;
    g.locked = g.aimed = 0;
    if (g.clipped) {
      ClipCursor(nullptr);
      g.clipped = false;
    }
    g.parked = false;
  }

  // The camera begins: the look from the game's turn (or the one held on this map), the turn to give back.
  void Begin(CGameMode& mode, CView& view) {
    g.yawBefore = view.camera.desiredYaw;
    g.pitchBefore = view.camera.desiredPitch;
    g.before = true;
    if (g.held && g.heldMap == mode.MapName()) {
      g.look = g.heldLook;
      g.distance = g.heldDistance;
    } else {
      g.look.yaw = view.camera.desiredYaw;
      g.look.pitch = behind::kStartPitch;
      g.distance = behind::kBehindDistance;
    }
    g.held = false;
    g.shown = g.look;
    g.shownKnown = false;
    g.behindNow = 0.0f;
    g.orbit = behind::Orbit{};
    g.active = true;
  }

  // ---- placement ------------------------------------------------------------------------------------------------
  void Place(CView& view, CWorld& scene) {
    float m[12];
    std::copy(view.frame.view.values, view.frame.view.values + 12, m);
    float flat[3] = {m[2], 0.0f, m[8]};
    if (!behind::Normalize(flat)) return;  // the game's own this frame
    g.sign = behind::TurnSign(m, g.shown.yaw);
    const vector3d& p = scene.player->placement.position;
    const float feet[3] = {p.x, p.y, p.z};
    const float up[3] = {view.frame.up.x, view.frame.up.y, view.frame.up.z};
    const float pr = g.shown.pitch * behind::kRad;
    float f[3] = {flat[0] * std::cos(pr), -std::sin(pr), flat[2] * std::cos(pr)};
    behind::Normalize(f);
    float eye[3], target[3];
    behind::Place(feet, f, up, g.distance, g_shoulder, eye, target);

    // Pulled in before the ground (a wall, a cliff behind, the ground when looking up) and the map's models.
    const auto ground = [&scene](float x, float z) { return GroundY(&scene, x, z); };
    float free = behind::FreeDistance(eye, target, g.distance, ground);
    const float head[3] = {eye[0] + f[0] * g.distance, eye[1] + f[1] * g.distance, eye[2] + f[2] * g.distance};
    g.boxes.clear();
    g.seenModels.clear();
    int budget = 2000;
    BoxesOnTheWay(&scene.spatial, 0, head, eye, g.boxes, g.seenModels, budget);
    free = std::min(free, behind::FreeOfBoxes(eye, target, g.distance, g.boxes));
    const DWORD tick = GetTickCount();
    if (g.behindNow <= 0.0f || free < g.behindNow) {
      if (g.behindNow > 0.0f && free < g.behindNow - 0.5f) g.pulledAt = tick;
      g.behindNow = free;
    } else if (tick - g.pulledAt >= behind::kOutAfterMs) {
      g.behindNow += (free - g.behindNow) * behind::kOutEase;
    }
    if (g.behindNow < g.distance - 0.01f) behind::Place(feet, f, up, g.behindNow, g_shoulder, eye, target);
    // The eased position need not be one of FreeDistance's samples. Lift the whole view, not just
    // its origin: leaving the target behind would pitch the camera back down into the slope.
    const float h = ground(eye[0], eye[2]);
    if (std::isfinite(h) && eye[1] > h - behind::kPullMargin) {
      eye[1] = h - behind::kPullMargin;
      target[1] = eye[1] + f[1] * 10.0f;
    }

    view.frame.eye = vector3d{eye[0], eye[1], eye[2]};
    const vector3d at{target[0], target[1], target[2]};
    view.frame.view.LookAt(view.frame.eye, at, view.frame.up);
    view.frame.inverse.MakeInverse(view.frame.view);
    g_renderer->SetCamera(&view.frame.eye.x, &at.x, &view.frame.up.x);
    std::copy(eye, eye + 3, g.eye);
    g.eyeKnown = true;
    g.viewForward[0] = flat[0];
    g.viewForward[1] = flat[2];
    // Sprites upright at their feet: the game leans their depth for its 45-degree look (g_tangent per screen row).
    g_tangent = 0.0f;
    ApplyFov(g_fov);
    if (!g.told) {
      g.told = true;
      g_hostLog("%s: behind - field of view %.0f, sight %.0f, eye %.1f %.1f %.1f over the feet %.1f %.1f %.1f", kName, g_fov,
                g_sight, eye[0], eye[1], eye[2], feet[0], feet[1], feet[2]);
    }
  }

  // ---- mouse ----------------------------------------------------------------------------------------------------
  void CollectPicks(const CActorPickNode& node, std::vector<behind::AimBox>& monsters) {
    for (const ActorPickInfo* info : node.pickInfos) {
      if (info && behind::MonsterJob(info->job) && info->pkMode == 0) {
        monsters.push_back({info->accountId, info->corners[0].x, info->corners[0].y, info->corners[1].x, info->corners[1].y});
      }
    }
    for (const CActorPickNode* child : node.children) {
      if (child) CollectPicks(*child, monsters);
    }
  }

  POINT ClientOf(int gx, int gy) {
    RECT r{};
    const RendererViewport& v = g_renderer->viewport;
    if (!GetClientRect(hWnd, &r) || r.right <= 0 || r.bottom <= 0 || v.width <= 0 || v.height <= 0) return POINT{gx, gy};
    return POINT{static_cast<LONG>(std::lround(static_cast<double>(gx) * r.right / v.width)),
                 static_cast<LONG>(std::lround(static_cast<double>(gy) * r.bottom / v.height))};
  }

  // A left press on the world while looking. True: the press is ours, not the game's.
  bool LeftPress(CGameMode& mode, int x, int y, bool shift) {
    if (g_windowMgr.HitTestWindows(x, y)) return false;  // a window's own press
    CPlayer* player = mode.scene ? mode.scene->player : nullptr;
    if (!player) return false;
    const int wait = mode.skillUseType;
    if (wait != SUT_NOSKILL) {
      vector2d at;
      at.x = static_cast<float>(x);
      at.y = static_cast<float>(y);
      const ActorPickInfo* pointed = g_actorPickNode.Pick(at);
      const std::uint32_t target = behind::SkillTargetOf(wait, pointed ? pointed->accountId : 0, pointed ? pointed->job : -1, g.aimed,
                                                         g_session.m_aid, shift);
      if (!target) return false;
      player->SendMsg(nullptr, AM_PROCEEDSKILL, target, mode.skillId, mode.skillAttackRange, 0, 0, 0);
      player->SendMsg(nullptr, AM_SET_SKILL_USE_LEVEL, mode.skillUseLevel, 0, 0, 0, 0, 0);
      mode.SendMsg(MM_CANCEL_USE_SKILL, 0, 0, 0, 0);
      return true;
    }
    if (shift) return false;  // the game's (follow)
    const bool kept = g.locked && FindRenderObject(g.locked) != nullptr;
    switch (behind::LeftPressOf(g.aimed, g.locked, kept)) {
    case behind::Press::LockAndGame:
      g.locked = g.aimed;
      g.lockSeen = GetTickCount();
      return false;
    case behind::Press::AttackLocked:
      if (mode.IsOverWeight(true)) return true;
      mode.SendMsg(MM_SETLOCKONMOUSE, 1, 0, 0, 0);
      mode.RequestPlayerAction(g.locked, 2);
      return true;
    case behind::Press::Game:
      break;
    }
    return false;
  }

  // After CMouse::Update: the look turned by the mouse, the game's cursor held at the crosshair (or the monster aimed).
  void Look(CMouse& mouse) {
    CGameMode* mode = g_modeMgr.GetGameMode();
    const RendererViewport& v = g_renderer->viewport;
    g.looking = g.active && mode && GetKeyState(VK_MENU) >= 0 && v.width > 0 && v.height > 0;
    const bool focus = GameHasFocus();
    if (!g.looking) {
      if (g.clipped) {
        ClipCursor(nullptr);
        g.clipped = false;
      }
      if (g.parked && focus) {
        POINT back = ClientOf(g.putX, g.putY);
        ClientToScreen(hWnd, &back);
        SetCursorPos(back.x, back.y);
      }
      g.parked = false;
      return;
    }
    const int cx = v.width / 2, cy = v.height / 2;
    long dx = 0, dy = 0;
    if (focus) {
      // The Windows cursor's own move since it was parked in the middle.
      POINT now{};
      if (g.parked && GetCursorPos(&now)) {
        dx = now.x - g.parkedAt.x;
        dy = now.y - g.parkedAt.y;
      }
    } else if (g.parked) {
      // Without the focus (a tool driving the game): the game cursor's own move from where it was held.
      dx = mouse.x - g.putX;
      dy = mouse.y - g.putY;
    }
    if (std::labs(dx) > kMostPixels || std::labs(dy) > kMostPixels) dx = dy = 0;
    if (dx || dy) behind::Turn(g.look, static_cast<float>(dx), static_cast<float>(dy), kDegreesPerPixel * g_mouseSpeed, g.sign);
    // Shift: round the character (not with Ctrl, not while a skill waits for its target: the game's Shift then).
    const bool shift = GetKeyState(VK_SHIFT) < 0 && GetKeyState(VK_CONTROL) >= 0 && mode->skillUseType == SUT_NOSKILL;
    g.orbitHolds = behind::OrbitStep(g.orbit, g.look, shift, GetTickCount());

    // Aim: the monster in the catch zone; Tab locks.
    std::vector<behind::AimBox> monsters;
    CollectPicks(g_actorPickNode, monsters);
    const DWORD tick = GetTickCount();
    if (g.wantLock) {
      g.wantLock = false;
      g.locked = behind::NextLock(monsters, static_cast<float>(cx), static_cast<float>(cy), g.locked);
      g.lockSeen = tick;
    } else if (g.locked) {
      if (std::any_of(monsters.begin(), monsters.end(), [](const behind::AimBox& b) { return b.id == g.locked; })) g.lockSeen = tick;
      if (tick - g.lockSeen > behind::kLockLostMs || !FindRenderObject(g.locked)) g.locked = 0;
    }
    const float h = static_cast<float>(v.height);
    const float zone = behind::kCatch * h;
    const behind::Aim aim = behind::AimAt(monsters, static_cast<float>(cx), static_cast<float>(cy),
                                          g_aimPull ? std::max(zone, behind::kPullReach * h) : zone, g.locked,
                                          g_aimPull ? behind::kLockReach * h : zone);
    g.aimed = aim.id;
    g.putX = static_cast<int>(std::lround(aim.x));
    g.putY = static_cast<int>(std::lround(aim.y));
    mouse.x = mouse.pendingX = g.putX;
    mouse.y = mouse.pendingY = g.putY;
    mouse.deltaX = mouse.deltaY = 0;

    if (mouse.buttons[0] == MOUSE_BUTTON_PRESSED && LeftPress(*mode, g.putX, g.putY, GetKeyState(VK_SHIFT) < 0)) {
      mouse.buttons[0] = MOUSE_BUTTON_IDLE;
    }

    if (focus) {
      POINT middle = ClientOf(cx, cy);
      ClientToScreen(hWnd, &middle);
      POINT now{};
      if (GetCursorPos(&now) && (std::labs(now.x - middle.x) > 1 || std::labs(now.y - middle.y) > 1)) {
        SetCursorPos(middle.x, middle.y);
        // Where it truly stands: a scaled screen puts it a pixel off the point asked.
        if (!GetCursorPos(&now)) now = middle;
      }
      g.parkedAt = now;
      RECT r;
      if (GetClientRect(hWnd, &r)) {
        POINT a{r.left, r.top}, b{r.right, r.bottom};
        ClientToScreen(hWnd, &a);
        ClientToScreen(hWnd, &b);
        const RECT clip{a.x, a.y, b.x, b.y};
        ClipCursor(&clip);
        g.clipped = true;
      }
    } else if (g.clipped) {
      ClipCursor(nullptr);
      g.clipped = false;
    }
    g.parked = true;
  }

  // ---- facing ---------------------------------------------------------------------------------------------------
  // Standing still, the character turns where the camera looks (as /bangbang), not after a fight nor while orbiting.
  void FaceTheView(CGameMode& mode) {
    CPlayer* player = mode.scene ? mode.scene->player : nullptr;
    if (!g_face || !g.active || !player || g.orbitHolds || g_walking) return;
    const DWORD now = GetTickCount();
    const int state = player->render.state;
    if (state == ST_ATTACK || state == ST_DAMAGE || state == ST_SKILL || state == ST_BEGIN_SKILL || state == ST_ATTACK2 ||
        state == ST_ATTACKWAIT) {
      g.foughtAt = now;
    }
    const vector3d& p = player->placement.position;
    const bool still = p.x == g.stoodAt[0] && p.y == g.stoodAt[1] && p.z == g.stoodAt[2];
    g.stoodAt[0] = p.x;
    g.stoodAt[1] = p.y;
    g.stoodAt[2] = p.z;
    if (!still || state != ST_STAND || now - g.foughtAt < kFaceAfterMs || now - g.facedAt < kFaceEveryMs) return;
    float angle = 0.0f;
    int dir = 0;
    if (!behind::FaceToward(g.viewForward[0], g.viewForward[1], player->render.angle, angle, dir)) return;
    g.facedAt = now;
    player->render.angle = angle;
    mode.SendMsg(MM_CHANGE_DIRECTION, dir, 0, 0, 0);
  }

  // ---- free walking ---------------------------------------------------------------------------------------------
  void Cell(const C3dAttr* terrain, float x, float z, int& column, int& row) {
    column = static_cast<int>(x) / terrain->cellSize + terrain->width / 2;
    row = static_cast<int>(z) / terrain->cellSize + terrain->height / 2;
  }

  void StopWalking(CGameMode* mode, CPlayer* player, C3dAttr* terrain) {
    if (!g_walking) return;
    g_walking = false;
    if (player && terrain) {
      int column = 0;
      int row = 0;
      Cell(terrain, player->placement.position.x, player->placement.position.z, column, row);
      if (column != g_requestedColumn || row != g_requestedRow) mode->SendMsg(MM_REQUEST_MOVE, column, row, 0, 0);
      player->SetState(ST_STAND, 1);
    }
    g_requestedColumn = g_requestedRow = -1;
  }

  void Walk(CGameMode* mode) {
    CPlayer* player = mode->scene ? mode->scene->player : nullptr;
    C3dAttr* terrain = mode->scene ? mode->scene->terrain : nullptr;
    const float elapsed = std::min(Seconds(g_lastFrame) * 1000.0f, 100.0f);
    const DWORD now = GetTickCount();
    if (!player || !terrain || terrain->cellSize <= 0) return;
    float forward = 0.0f;
    float side = 0.0f;
    if (!Typing() && GameHasFocus()) {
      forward += PositionDown(kForward) ? 1.0f : 0.0f;
      forward -= PositionDown(kBack) ? 1.0f : 0.0f;
      side += PositionDown(kRight) ? 1.0f : 0.0f;
      side -= PositionDown(kLeft) ? 1.0f : 0.0f;
    }
    const int state = player->render.state;
    if ((forward == 0.0f && side == 0.0f) || (state != ST_STAND && state != ST_MOVE)) {
      StopWalking(mode, player, terrain);
      return;
    }
    const float yaw = mode->camera->camera.yaw / 180.0f * kPi;
    const float fx = std::sin(yaw);
    const float fz = std::cos(yaw);
    float dx = fx * forward + fz * side;
    float dz = fz * forward - fx * side;
    const float length = std::sqrt(dx * dx + dz * dz);
    dx /= length;
    dz /= length;

    const float cell = static_cast<float>(terrain->cellSize);
    const float speed = cell / static_cast<float>(std::max(g_session.m_moveSpeed, 50));
    float x = player->placement.position.x + dx * speed * elapsed;
    float z = player->placement.position.z + dz * speed * elapsed;
    if (g_walking && g_requestedColumn >= 0) {
      float centreX = 0.0f;
      float centreZ = 0.0f;
      mode->CellCenter(g_requestedColumn, g_requestedRow, centreX, centreZ);
      const float limit = kMaxLead * cell;
      x = std::clamp(x, centreX - limit, centreX + limit);
      z = std::clamp(z, centreZ - limit, centreZ + limit);
    }
    const float moved = std::hypot(x - player->placement.position.x, z - player->placement.position.z);
    if (!g_walking) {
      g_walking = true;
      player->SetState(ST_MOVE, 0);
    }
    player->route.points.clear();
    player->placement.position.x = x;
    player->placement.position.z = z;
    player->placement.position.y = terrain->Height(x, z);
    float angle = std::atan2(dx, -dz) / kPi * 180.0f;
    if (angle < 0.0f) angle += 360.0f;
    player->render.angle = angle;
    player->render.previousAnimation = player->Get8Dir(angle) + player->render.animation;
    player->dist += moved;
    player->ProcessMotionWithDist();

    int column = 0;
    int row = 0;
    Cell(terrain, x, z, column, row);
    if ((column != g_requestedColumn || row != g_requestedRow) && now - g_lastRequest >= kRequestInterval) {
      g_requestedColumn = column;
      g_requestedRow = row;
      g_lastRequest = now;
      mode->SendMsg(MM_REQUEST_MOVE, column, row, 0, 0);
    }
  }

  // ---- hooks ----------------------------------------------------------------------------------------------------
  struct ViewHook : CView {
    void UpdateDetour() {
      CGameMode* mode = g_modeMgr.GetGameMode();
      CWorld* scene = this->scene;
      const bool can = mode && mode->camera == this && scene && scene->player;
      if (!can || !g.on) {
        if (g.active) GiveBack(*this);
        (this->*g_viewUpdate)();
        return;
      }
      if (!g.active) {
        Begin(*mode, *this);
      } else {
        // Anything else that turned the game's camera since our last write (GameControl's camera tools; the game's
        // own right-drag turn is skipped while the camera is on) turns ours by the same amount.
        // Compared with what the game kept of our last write (its update may clamp it), so only outside changes count.
        const float turned = behind::ShortWay(g.keptYaw, this->camera.desiredYaw);
        const float tilted = this->camera.desiredPitch - g.keptPitch;
        if (turned != 0.0f || tilted != 0.0f) {
          g.look.yaw = behind::Wrap(g.look.yaw + turned);
          g.look.pitch = std::clamp(g.look.pitch + tilted, -behind::kPitchMost, behind::kPitchMost);
          g.shown = g.look;
        }
      }
      // The look shown, eased toward the mouse's.
      const float seconds = std::min(Seconds(g.lookAt), 0.1f);
      if (g_mouseSmooth && g.shownKnown) {
        behind::FollowLook(g.shown, g.look, seconds);
      } else {
        g.shown = g.look;
      }
      g.shownKnown = true;
      g.ownOut = behind::OwnOut(g.behindNow, g.ownOut);
      this->camera.yaw = this->camera.desiredYaw = g.shown.yaw;
      this->camera.pitch = this->camera.desiredPitch = kHeldPitch;
      (this->*g_viewUpdate)();
      g.keptYaw = this->camera.desiredYaw;
      g.keptPitch = this->camera.desiredPitch;
      Place(*this, *scene);
    }
  };

  struct SpatialHook : WorldViewSpatial {
    // As the original, with the far plane at Sight.
    void CollectDetour(float horizontal, float vertical, const float* matrix, WorldSpatialTree& root) {
      if (!g.active) {
        (this->*g_collect)(horizontal, vertical, matrix, root);
        return;
      }
      const float planes[6][4] = {{-horizontal, 0.0f, 1.0f, 0.0f}, {horizontal, 0.0f, 1.0f, 0.0f}, {0.0f, -vertical, 1.0f, 0.0f},
                                  {0.0f, vertical, 1.0f, 0.0f},    {0.0f, 0.0f, 1.0f, -10.0f},     {0.0f, 0.0f, -1.0f, g_sight}};
      for (int i = 0; i < 6; ++i) {
        const float* p = planes[i];
        float* out = this->planes.planes[i];
        out[0] = p[0] * matrix[0] + p[1] * matrix[1] + p[2] * matrix[2];
        out[1] = p[0] * matrix[3] + p[1] * matrix[4] + p[2] * matrix[5];
        out[2] = p[0] * matrix[6] + p[1] * matrix[7] + p[2] * matrix[8];
        out[3] = p[0] * matrix[9] + p[1] * matrix[10] + p[2] * matrix[11] + p[3];
        this->planes.normals[i].x = out[0];
        this->planes.normals[i].y = out[1];
        this->planes.normals[i].z = out[2];
      }
      sky::Prepare(matrix, g_renderer->viewport);
      this->CollectNode(&root, 0, false);
    }
  };

  struct MouseHook : CMouse {
    void UpdateDetour() {
      (this->*g_mouseUpdate)();
      if (this == &g_mouse) Look(*this);
    }
  };

  // Ctrl+Shift+V and the panel: switched off, the look is kept for this map.
  void SetOn(CGameMode& mode, bool on) {
    if (g.on == on) return;
    g.on = on;
    if (!on) {
      g.held = true;
      g.heldMap = mode.MapName();
      g.heldLook = g.look;
      g.heldDistance = g.distance;
    }
  }

  struct KeyHook : UIWindowMgr {
    bool ProcessKeyDownDetour(int key, int keyData, int pressed) {
      if (g_modeMgr.GetGameMode() && pressed) {
        if (key == 'V' && KeyDown(VK_CONTROL) && KeyDown(VK_SHIFT) && !KeyDown(VK_MENU)) {
          SetOn(*g_modeMgr.GetGameMode(), !g.on);
          return true;
        }
        if (key == VK_TAB && g.active && g.looking && !KeyDown(VK_CONTROL) && !KeyDown(VK_SHIFT) && !KeyDown(VK_MENU) && !Typing()) {
          g.wantLock = true;
          return true;
        }
      }
      return (this->*g_processKeyDown)(key, keyData, pressed);
    }
  };

  struct ActorHook : CGameActor {
    bool ProcessStateDetour() {
      CWorld* scene = Scene();
      CPlayer* player = scene ? scene->player : nullptr;
      if (g_walking && static_cast<CGameActor*>(player) == this) {
        this->route.points.clear();
        if (this->render.state != ST_MOVE && this->render.state != ST_STAND) {
          g_walking = false;
          g_requestedColumn = g_requestedRow = -1;
          return (this->*g_processState)();
        }
        return true;
      }
      return (this->*g_processState)();
    }

    // A monster's HP bar hidden when the ground or a model stands between the eye and its head.
    void UpdateHpGaugeDetour() {
      (this->*g_updateHpGauge)();
      if (!g.active || !g.eyeKnown || !this->hpGaugeWindow || this->hpGaugeWindow->geometry.visible == WINDOW_HIDDEN) return;
      CWorld* scene = Scene();
      if (!scene) return;
      const DWORD now = GetTickCount();
      if (now - g.sightsSwept > kSightForgetMs) {
        g.sightsSwept = now;
        for (auto it = g.sights.begin(); it != g.sights.end();) it = now - it->second.at > kSightForgetMs ? g.sights.erase(it) : std::next(it);
      }
      State::Sight& sight = g.sights[this->render.accountId];
      if (sight.at == 0 || now - sight.at >= kSightEveryMs) {
        sight.at = now;
        const vector3d& p = this->placement.position;
        const float head[3] = {p.x, p.y - 12.0f, p.z};
        sight.seen = behind::GroundLetsSee(g.eye, head, [scene](float x, float z) { return GroundY(scene, x, z); });
        if (sight.seen) {
          std::vector<behind::Box> boxes;
          std::vector<C3dActor*> looked;
          int budget = 800;
          BoxesOnTheWay(&scene->spatial, 0, head, g.eye, boxes, looked, budget);
          sight.seen = std::none_of(boxes.begin(), boxes.end(), [&](const behind::Box& b) { return behind::BoxHides(b, g.eye, head); });
        }
      }
      if (!sight.seen) this->hpGaugeWindow->Show(WINDOW_HIDDEN);
    }
  };

  struct PcHook : CPc {
    void RenderDetour(int argument) {
      CWorld* scene = Scene();
      if (g.active && g.ownOut && scene && static_cast<CPc*>(scene->player) == this) return;
      (this->*g_pcRender)(argument);
    }
  };

  struct SpriteHook : CRenderObject {
    bool PrepareSpriteDetour(int layer, int index, float distanceScale, const SpriteFrameCell& cell, float x, float y, const float* position,
                             float scale, float* bottomRhw, float* topRhw, const SpriteRleImage* image, SpriteQuad* quad, tagRECT* box,
                             std::uint32_t* color, int offsetX, int offsetY, bool behindFlag) {
      const bool drawn = (this->*g_prepareSprite)(layer, index, distanceScale, cell, x, y, position, scale, bottomRhw, topRhw, image, quad,
                                                  box, color, offsetX, offsetY, behindFlag);
      if (drawn && g.active && !this->render.flatDepth) {
        *bottomRhw = behind::SpriteRhw(*bottomRhw);
        *topRhw = behind::SpriteRhw(*topRhw);
        if (quad) {
          quad->bottomRhw = behind::SpriteRhw(quad->bottomRhw);
          quad->topRhw = behind::SpriteRhw(quad->topRhw);
        }
      }
      return drawn;
    }
  };

  struct GameModeHook : CGameMode {
    void ProcessInputDetour() {
      if (this->scene && this->camera) {
        Walk(this);
        FaceTheView(*this);
      }
      (this->*g_processInput)();
    }

    void ProcessRightButtonDragDetour() {
      if (!g.active) (this->*g_processRightButtonDrag)();
    }

    void ProcessMouseWheelDetour(int requireControl) {
      if (!g.active || g_mouse.wheel == 0 || KeyDown(VK_CONTROL) || this->skillUseType != SUT_NOSKILL) {
        (this->*g_processMouseWheel)(requireControl);
        return;
      }
      g.distance = std::clamp(g.distance + (g_mouse.wheel > 0 ? -behind::kWheelStep : behind::kWheelStep), behind::kBehindNearest,
                              behind::kBehindFarthest);
    }

    void InitializeCameraDetour() {
      (this->*g_initializeCamera)();
      // A new map: the camera begins again from the turn its start puts.
      RestoreProjection();
      g.active = false;
      g.before = false;
      g.held = false;
      g.on = true;
      g.sights.clear();
    }
  };

  // ---- GameControl panel ----------------------------------------------------------------------------------------
  using gamecontrol::ControlKind;
  const gamecontrol::PanelControl controls[] = {
    {L"Camera behind the character", ControlKind::Toggle, nullptr, 0, 1, [](CGameMode&) { return int(g.on); },
     [](CGameMode& game, int v) { SetOn(game, v != 0); }},
    {L"Field of view (degrees)", ControlKind::Range, nullptr, 40, 90, [](CGameMode&) { return int(std::lround(g_fov)); },
     [](CGameMode&, int v) { g_fov = float(v); }},
    {L"Mouse speed (%)", ControlKind::Range, nullptr, 25, 300,
     [](CGameMode&) { return int(std::lround(g_mouseSpeed * 100.0f)); }, [](CGameMode&, int v) { g_mouseSpeed = v / 100.0f; }},
    {L"View distance", ControlKind::Range, nullptr, 800, 1500, [](CGameMode&) { return int(std::lround(g_sight)); },
     [](CGameMode&, int v) { g_sight = float(v); }},
    {L"Over the shoulder", ControlKind::Toggle, nullptr, 0, 1, [](CGameMode&) { return int(g_shoulder); },
     [](CGameMode&, int v) { g_shoulder = v != 0; }},
    {L"Turn to where you look", ControlKind::Toggle, nullptr, 0, 1, [](CGameMode&) { return int(g_face); },
     [](CGameMode&, int v) { g_face = v != 0; }},
    {L"Pull the aim onto monsters", ControlKind::Toggle, nullptr, 0, 1, [](CGameMode&) { return int(g_aimPull); },
     [](CGameMode&, int v) { g_aimPull = v != 0; }},
    {L"Smooth mouse turning", ControlKind::Toggle, nullptr, 0, 1, [](CGameMode&) { return int(g_mouseSmooth); },
     [](CGameMode&, int v) { g_mouseSmooth = v != 0; }},
    {L"Restore startup values", ControlKind::Action, nullptr, 0, 0, nullptr, [](CGameMode&, int) {
       g_fov = g_initial.fov;
       g_mouseSpeed = g_initial.mouseSpeed;
       g_sight = g_initial.sight;
       g_shoulder = g_initial.shoulder;
       g_face = g_initial.face;
       g_aimPull = g_initial.aimPull;
       g_mouseSmooth = g_initial.mouseSmooth;
     }},
  };
  const gamecontrol::ExtensionPanel panel = {L"Third person", L"Ctrl+Shift+V also switches the camera.", controls,
    unsigned(std::size(controls)), [](CGameMode&, wchar_t* text, unsigned size) {
      swprintf_s(text, size, L"%ls  |  Distance %.0f%ls", g.active ? L"Behind" : g.on ? L"Starting" : L"Game camera",
                 g.distance, g.locked ? L"  |  Locked on" : L"");
    }};
}

RO_PLUGIN_EXPORT const gamecontrol::ExtensionPanel* GameControl_GetPanelV1() { return &panel; }

RO_PLUGIN_EXPORT bool PreviewSettingV1(CGameMode* game, const char* key, int value, bool reset) {
  static constexpr const char* keys[] = {"FovBehind", "Mouse", "Sight", "Shoulder", "Face", "AimPull", "MouseSmooth"};
  // controls[0] is the on/off toggle, not a setting; the rest follow the manifest order, then the restore action.
  const gamecontrol::PanelControl (&settings)[std::size(keys) + 1] =
      *reinterpret_cast<const gamecontrol::PanelControl (*)[std::size(keys) + 1]>(&controls[1]);
  return preview::Apply(keys, settings, game, key, value, reset);
}

// The game's camera back as it was (projection, yaw, pitch, cursor clip), free walking ended on the cell reached, the
// sky's RenderLayer callbacks dropped; the state is reset for a later load. Between maps there is no game mode: the
// turn and the walk ended with the map, the projection did not.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  RestoreProjection();
  if (CGameMode* mode = g_modeMgr.GetGameMode()) {
    if (mode->camera) RestoreTurn(*mode->camera);
    StopWalking(mode, mode->scene ? mode->scene->player : nullptr, mode->scene ? mode->scene->terrain : nullptr);
  }
  if (g.clipped) ClipCursor(nullptr);
  sky::Uninstall();
  g = State{};
  g_walking = false;
  g_requestedColumn = g_requestedRow = -1;
  g_lastRequest = 0;
  g_lastFrame = {};
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_hostLog = host->Log;
  sky::Install(host->Log);
  g_fov = static_cast<float>(host->SettingInt(kName, "FovBehind"));
  g_mouseSpeed = static_cast<float>(host->SettingInt(kName, "Mouse")) / 100.0f;
  g_sight = static_cast<float>(host->SettingInt(kName, "Sight"));
  g_shoulder = host->SettingBool(kName, "Shoulder");
  g_face = host->SettingBool(kName, "Face");
  g_aimPull = host->SettingBool(kName, "AimPull");
  g_mouseSmooth = host->SettingBool(kName, "MouseSmooth");
  g_initial = {g_fov, g_mouseSpeed, g_sight, g_shoulder, g_face, g_aimPull, g_mouseSmooth};
  host->Log("%s: field of view %.0f, mouse %.0f %%, sight %.0f, %s, face %d, aim pull %d, mouse smoothing %d", kName, g_fov,
            g_mouseSpeed * 100.0f, g_sight, g_shoulder ? "over the shoulder" : "centred", g_face, g_aimPull, g_mouseSmooth);
  return ro::HookVirtual<&CView::Update>(host, &ViewHook::UpdateDetour, g_viewUpdate, kName) &&
         ro::Hook(host, &WorldViewSpatial::Collect, &SpatialHook::CollectDetour, g_collect, kName) &&
         ro::Hook(host, &CMouse::Update, &MouseHook::UpdateDetour, g_mouseUpdate, kName) &&
         ro::Hook(host, &UIWindowMgr::ProcessKeyDown, &KeyHook::ProcessKeyDownDetour, g_processKeyDown, kName) &&
         ro::HookVirtual<&CGameActor::ProcessState>(host, &ActorHook::ProcessStateDetour, g_processState, kName) &&
         ro::Hook(host, &CGameActor::UpdateHpGauge, &ActorHook::UpdateHpGaugeDetour, g_updateHpGauge, kName) &&
         ro::HookVirtual<&CPc::Render>(host, &PcHook::RenderDetour, g_pcRender, kName) &&
         ro::HookVirtual<&CRenderObject::PrepareSprite>(host, &SpriteHook::PrepareSpriteDetour, g_prepareSprite, kName) &&
         ro::Hook(host, &CGameMode::ProcessInput, &GameModeHook::ProcessInputDetour, g_processInput, kName) &&
         ro::Hook(host, &CGameMode::ProcessRightButtonDrag, &GameModeHook::ProcessRightButtonDragDetour, g_processRightButtonDrag, kName) &&
         ro::Hook(host, &CGameMode::ProcessMouseWheel, &GameModeHook::ProcessMouseWheelDetour, g_processMouseWheel, kName) &&
         ro::Hook(host, &CGameMode::InitializeCamera, &GameModeHook::InitializeCameraDetour, g_initializeCamera, kName);
}
