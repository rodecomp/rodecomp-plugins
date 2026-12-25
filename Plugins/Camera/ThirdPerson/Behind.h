// The behind camera's geometry and rules, free of game state: placement, pull-in at the ground and the map's models,
// the look's turn, smoothing and Shift orbit, the own sprite's hiding, facing, aiming and the HP bars' sight test.
// World units are the game's (a cell is 5); world y points down.
#ifndef RAGEXE_PLUGIN_THIRDPERSON_BEHIND_H
#define RAGEXE_PLUGIN_THIRDPERSON_BEHIND_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace behind {
  constexpr float kRad = 3.14159265358979f / 180.0f;
  constexpr float kWorldUp[3] = {0.0f, -1.0f, 0.0f};

  constexpr float kGameFov = 15.0f;         // the game's own vertical field of view
  constexpr float kHeadHeight = 14.0f;      // the point the camera keeps in front of it, over the feet
  constexpr float kBehindDistance = 45.0f;  // back from the head at the start
  constexpr float kBehindNearest = 22.0f, kBehindFarthest = 100.0f;
  constexpr float kWheelStep = kBehindDistance * 24.3f / 300.0f;  // the game's notch (24.3 of its 300) in that scale
  constexpr float kShoulder = 9.0f;         // over the shoulder: to the right of the head
  constexpr float kCentreRise = 6.0f;       // centred: this much higher instead
  constexpr float kPitchMost = 80.0f;
  constexpr float kStartPitch = -12.0f;
  constexpr float kPullStep = 2.0f, kPullMargin = 2.0f, kPullNearest = 5.0f;
  constexpr float kOutEase = 0.12f;         // a frame's share of the way back out
  constexpr unsigned kOutAfterMs = 500;     // out again only this long after the last pull in
  constexpr float kOwnNear = 12.0f, kOwnShownAgain = 16.0f;
  constexpr float kSpriteNearer = 0.04f, kSpriteNearerMost = 8.0f, kNear = 10.0f;
  constexpr float kLookFollow = 0.016f;     // mouse smoothing time constant (seconds)
  constexpr unsigned kOrbitBackMs = 250;
  constexpr float kFaceKeep = 30.0f;
  constexpr float kCatch = 0.064f;          // the catch zone round the crosshair, a share of the screen's height
  constexpr float kPullReach = 0.1f, kLockReach = 0.14f;  // AimPull's, wider than kCatch
  constexpr unsigned kLockLostMs = 5000;
  constexpr float kSightStep = 3.0f, kSightEnds = 4.0f, kSightMargin = 0.5f;
  constexpr float kHideShare = 0.8f, kThinWallHalf = 3.0f, kThinWallLeastHalfHigh = 8.0f;

  inline void Cross(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
  }

  inline bool Normalize(float v[3]) {
    const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(len > 1e-6f)) return false;
    for (int i = 0; i < 3; ++i) v[i] /= len;
    return true;
  }

  inline float ShortWay(float from, float to) {
    float d = std::fmod(to - from, 360.0f);
    if (d > 180.0f) d -= 360.0f;
    if (d < -180.0f) d += 360.0f;
    return d;
  }

  inline float Wrap(float yaw) {
    yaw = std::fmod(yaw, 360.0f);
    return yaw < 0.0f ? yaw + 360.0f : yaw;
  }

  struct Look {
    float yaw = 0.0f;    // degrees, the game's (CameraState::yaw)
    float pitch = 0.0f;  // degrees, up positive
  };

  // The mouse's move: dx turns (sign: which way the yaw grows on the screen), dy up looks up.
  inline void Turn(Look& l, float dx, float dy, float degreesPerPixel, float sign) {
    l.yaw = Wrap(l.yaw + dx * degreesPerPixel * (sign < 0.0f ? -1.0f : 1.0f));
    l.pitch = std::clamp(l.pitch - dy * degreesPerPixel, -kPitchMost, kPitchMost);
  }

  // +1 when the yaw growing turns the view to the screen's right (the view matrix's right column), else -1.
  inline float TurnSign(const float view[12], float yaw) {
    const float y = yaw * kRad;
    const float right = std::cos(y) * view[0] - std::sin(y) * view[6];
    return right >= 0.0f ? 1.0f : -1.0f;
  }

  // The view's forward for the flat way (sin yaw, 0, cos yaw) tilted by pitch.
  inline void Forward(float yaw, float pitch, float f[3]) {
    const float p = pitch * kRad;
    f[0] = std::sin(yaw * kRad) * std::cos(p);
    f[1] = kWorldUp[1] * std::sin(p);
    f[2] = std::cos(yaw * kRad) * std::cos(p);
    Normalize(f);
  }

  // The eye `distance` back from the head along the view, over the shoulder or centred; target 10 ahead of the eye.
  inline void Place(const float feet[3], const float f[3], const float up[3], float distance, bool shoulder, float eye[3],
                    float target[3]) {
    float right[3];
    Cross(up, f, right);
    if (!Normalize(right)) right[0] = right[1] = right[2] = 0.0f;
    const float over = kHeadHeight + (shoulder ? 0.0f : kCentreRise), aside = shoulder ? kShoulder : 0.0f;
    for (int i = 0; i < 3; ++i) {
      eye[i] = feet[i] + kWorldUp[i] * over - f[i] * distance + right[i] * aside;
      target[i] = eye[i] + f[i] * 10.0f;
    }
  }

  // How far back from the head the eye can be: the first point of the way back closer than kPullMargin over the ground
  // (groundY(x, z), y down, NaN unknown) stops it a step before, kPullNearest at least.
  template <class Ground>
  float FreeDistance(const float eye[3], const float target[3], float distance, const Ground& groundY) {
    if (!(distance > kPullNearest)) return distance;
    float dir[3] = {target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]};
    if (!Normalize(dir)) return distance;
    const float head[3] = {eye[0] + dir[0] * distance, eye[1] + dir[1] * distance, eye[2] + dir[2] * distance};
    for (float s = kPullStep;; s += kPullStep) {
      const float at = std::min(s, distance);
      const float p[3] = {head[0] - dir[0] * at, head[1] - dir[1] * at, head[2] - dir[2] * at};
      const float h = groundY(p[0], p[2]);
      if (std::isfinite(h) && p[1] > h - kPullMargin) return std::max(kPullNearest, at - kPullStep);
      if (at >= distance) return distance;
    }
  }

  // A model's oriented box (C3dActor::oriented): half sizes along three axes that may carry a scale.
  struct Box {
    float centre[3];
    float axis[3][3];
    float half[3];
  };

  // The way's span in the box, [t0, t1] of its share; false: it misses.
  inline bool SpanIn(const Box& b, const float from[3], const float to[3], float& t0, float& t1) {
    const float d[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
    const float o[3] = {from[0] - b.centre[0], from[1] - b.centre[1], from[2] - b.centre[2]};
    t0 = -1e30f;
    t1 = 1e30f;
    for (int i = 0; i < 3; ++i) {
      const float* a = b.axis[i];
      const float len = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
      if (!(len > 1e-6f) || !std::isfinite(b.half[i])) return false;
      const float half = std::fabs(b.half[i]) * len;
      const float at = (o[0] * a[0] + o[1] * a[1] + o[2] * a[2]) / len;
      const float v = (d[0] * a[0] + d[1] * a[1] + d[2] * a[2]) / len;
      if (std::fabs(v) < 1e-9f) {
        if (std::fabs(at) > half) return false;
        continue;
      }
      float e0 = (-half - at) / v, e1 = (half - at) / v;
      if (e0 > e1) std::swap(e0, e1);
      t0 = std::max(t0, e0);
      t1 = std::min(t1, e1);
      if (t0 > t1) return false;
    }
    return t1 >= 0.0f && t0 <= 1.0f;
  }

  // The free distance back from the head before the first box the way back enters (a step before it, kPullNearest at
  // least); a box the head stands in is left out.
  inline float FreeOfBoxes(const float eye[3], const float target[3], float distance, const std::vector<Box>& boxes) {
    if (!(distance > kPullNearest) || boxes.empty()) return distance;
    float dir[3] = {target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]};
    if (!Normalize(dir)) return distance;
    const float head[3] = {eye[0] + dir[0] * distance, eye[1] + dir[1] * distance, eye[2] + dir[2] * distance};
    float free = distance;
    for (const Box& b : boxes) {
      float t0 = 0.0f, t1 = 0.0f;
      if (SpanIn(b, head, eye, t0, t1) && t0 > 0.0f) free = std::min(free, t0 * distance);
    }
    return free < distance ? std::max(kPullNearest, free - kPullStep) : distance;
  }

  // Whether a model's box stands between the eye and `to`: the way through its core and out before `to`; the eye in a
  // thin tall wall's box hides what is past it.
  inline bool BoxHides(const Box& b, const float eye[3], const float to[3]) {
    float t0 = 0.0f, t1 = 0.0f;
    if (!SpanIn(b, eye, to, t0, t1)) return false;
    if (t0 <= 0.0f) return t1 < 1.0f && std::min(b.half[0], b.half[2]) <= kThinWallHalf && b.half[1] >= kThinWallLeastHalfHigh;
    Box core = b;
    for (float& h : core.half) h *= kHideShare;
    float c0 = 0.0f, c1 = 0.0f;
    return SpanIn(core, eye, to, c0, c1) && c0 > 0.0f && c1 < 1.0f;
  }

  // Whether the ground lets the eye see `to`: sampled every kSightStep, kSightEnds off each end.
  template <class Ground>
  bool GroundLetsSee(const float eye[3], const float to[3], const Ground& groundY) {
    const float d[3] = {to[0] - eye[0], to[1] - eye[1], to[2] - eye[2]};
    const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(len > 2.0f * kSightEnds)) return true;
    for (float t = kSightEnds; t <= len - kSightEnds; t += kSightStep) {
      const float k = t / len;
      const float g = groundY(eye[0] + d[0] * k, eye[2] + d[2] * k);
      if (std::isfinite(g) && g < eye[1] + d[1] * k - kSightMargin) return false;
    }
    return true;
  }

  // A drawn ground cell's top face height at (x, z) from its four corners (triangles 0 1 2 and 1 3 2); false off it.
  inline bool HeightOnFace(const float corners[4][3], float x, float z, float& y) {
    static const int kTriangles[2][3] = {{0, 1, 2}, {1, 3, 2}};
    for (const auto& t : kTriangles) {
      const float *a = corners[t[0]], *b = corners[t[1]], *c = corners[t[2]];
      const float det = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2]);
      if (std::fabs(det) < 1e-6f) continue;
      const float w0 = ((b[2] - c[2]) * (x - c[0]) + (c[0] - b[0]) * (z - c[2])) / det;
      const float w1 = ((c[2] - a[2]) * (x - c[0]) + (a[0] - c[0]) * (z - c[2])) / det;
      const float w2 = 1.0f - w0 - w1;
      constexpr float kEdge = -1e-4f;
      if (w0 < kEdge || w1 < kEdge || w2 < kEdge) continue;
      y = w0 * a[1] + w1 * b[1] + w2 * c[1];
      return std::isfinite(y);
    }
    return false;
  }

  // Shift held: the camera turns round the character and its facing waits; let go: the look back where it was before
  // Shift, the shorter way round, over kOrbitBackMs. True while the facing waits.
  struct Orbit {
    bool on = false, back = false;
    Look home{}, leftAt{};
    unsigned backSince = 0;
  };

  inline bool OrbitStep(Orbit& o, Look& look, bool shift, unsigned now) {
    if (shift && !o.on) {
      if (!o.back) o.home = look;
      o.on = true;
      o.back = false;
    } else if (!shift && o.on) {
      o.on = false;
      o.back = true;
      o.leftAt = look;
      o.backSince = now;
    }
    if (!o.back) return o.on;
    const float t = static_cast<float>(now - o.backSince) / static_cast<float>(kOrbitBackMs);
    if (t >= 1.0f) {
      look = o.home;
      o.back = false;
      return false;
    }
    const float k = t <= 0.0f ? 0.0f : t * t * (3.0f - 2.0f * t);
    look.yaw = Wrap(o.leftAt.yaw + ShortWay(o.leftAt.yaw, o.home.yaw) * k);
    look.pitch = o.leftAt.pitch + (o.home.pitch - o.leftAt.pitch) * k;
    return true;
  }

  // The look shown follows the mouse's over kLookFollow seconds (yaw the short way).
  inline void FollowLook(Look& shown, const Look& wanted, float seconds) {
    const float k = 1.0f - std::exp(-std::max(seconds, 0.0f) / kLookFollow);
    shown.yaw = Wrap(shown.yaw + ShortWay(shown.yaw, wanted.yaw) * k);
    shown.pitch += (wanted.pitch - shown.pitch) * k;
  }

  // The own sprite left out under kOwnNear behind the head, shown again only past kOwnShownAgain.
  inline bool OwnOut(float behind, bool outBefore) {
    return behind > 0.0f && behind < (outBefore ? kOwnShownAgain : kOwnNear);
  }

  // A sprite's rhw moved kSpriteNearer of its distance nearer (kSpriteNearerMost at most), never past the near plane.
  inline float SpriteRhw(float rhw) {
    if (!(rhw > 0.0f)) return rhw;
    const float viewZ = 1.0f / rhw;
    if (viewZ <= kNear) return rhw;
    return 1.0f / std::max(viewZ - std::min(kSpriteNearer * viewZ, kSpriteNearerMost), kNear);
  }

  // The facing (0 south, 90 east, 180 north) nearest the flat way (east, north) among the 8, unless within kFaceKeep of
  // `current`; dir the server's (CPlayer::AngleToDirection).
  inline bool FaceToward(float east, float north, float current, float& angle, int& dir) {
    if (!(std::hypot(east, north) > 1e-3f) || !std::isfinite(current)) return false;
    float a = std::atan2(east, -north) / kRad;
    if (a < 0.0f) a += 360.0f;
    if (std::fabs(ShortWay(current, a)) <= kFaceKeep) return false;
    float step = std::round(a / 45.0f) * 45.0f;
    if (step >= 360.0f) step -= 360.0f;
    float from = std::fmod(step - current, 360.0f);
    if (from < 0.0f) from += 360.0f;
    if (from < 0.5f || from > 359.5f) return false;
    angle = step;
    dir = ((static_cast<int>(step) + 180) / 45) & 7;
    return true;
  }

  // Monsters' boxes on the screen (the game's pick list) and the point the game's cursor is put at.
  struct AimBox {
    std::uint32_t id;
    float x0, y0, x1, y1;
  };
  struct Aim {
    float x, y;
    std::uint32_t id;
  };

  inline float GapTo(const AimBox& b, float x, float y) {
    return std::hypot(std::max({b.x0 - x, 0.0f, x - b.x1}), std::max({b.y0 - y, 0.0f, y - b.y1}));
  }

  // Under the crosshair first (the locked one of those), then the locked one, then the nearest within reach: pulled
  // into it (its nearest point, a fifth of its size inside).
  inline Aim AimAt(const std::vector<AimBox>& boxes, float cx, float cy, float reach, std::uint32_t locked, float lockedReach) {
    Aim a{cx, cy, 0};
    const AimBox* best = nullptr;
    float bestRank = 0.0f, bestGap = 0.0f;
    for (const AimBox& b : boxes) {
      if (!b.id || !(b.x1 > b.x0) || !(b.y1 > b.y0)) continue;
      const bool lock = locked && b.id == locked;
      const float gap = GapTo(b, cx, cy);
      if (gap > (lock ? std::max(reach, lockedReach) : reach)) continue;
      const float rank = gap <= 0.0f ? (lock ? -3.0f : -2.0f) : lock ? -1.0f : gap;
      if (!best || rank < bestRank) best = &b, bestRank = rank, bestGap = gap;
    }
    if (!best) return a;
    a.id = best->id;
    if (bestGap <= 0.0f) return a;
    const float ix = (best->x1 - best->x0) * 0.2f, iy = (best->y1 - best->y0) * 0.2f;
    a.x = std::clamp(cx, best->x0 + ix, best->x1 - ix);
    a.y = std::clamp(cy, best->y0 + iy, best->y1 - iy);
    return a;
  }

  // Tab: the next monster to lock after `current`, by how near the crosshair, round; none on the screen: 0.
  inline std::uint32_t NextLock(const std::vector<AimBox>& boxes, float cx, float cy, std::uint32_t current) {
    struct Entry {
      float gap, centre;
      std::uint32_t id;
    };
    std::vector<Entry> order;
    for (const AimBox& b : boxes) {
      if (b.id && b.x1 > b.x0 && b.y1 > b.y0)
        order.push_back({GapTo(b, cx, cy), std::hypot((b.x0 + b.x1) / 2 - cx, (b.y0 + b.y1) / 2 - cy), b.id});
    }
    if (order.empty()) return 0;
    std::sort(order.begin(), order.end(), [](const Entry& l, const Entry& r) {
      return l.gap != r.gap ? l.gap < r.gap : l.centre != r.centre ? l.centre < r.centre : l.id < r.id;
    });
    for (std::size_t i = 0; i < order.size(); ++i) {
      if (order[i].id == current) return order[(i + 1) % order.size()].id;
    }
    return order[0].id;
  }

  inline bool MonsterJob(int job) {
    return job >= 1001 && job <= 3999;
  }

  // A left press on the world while looking: a monster aimed - it is locked and the game's click attacks it; none and
  // the lock kept - the locked one attacked, the press not the game's; else the game's own click (a walk).
  enum class Press { Game, LockAndGame, AttackLocked };
  inline Press LeftPressOf(std::uint32_t aimed, std::uint32_t locked, bool lockKept) {
    if (aimed) return Press::LockAndGame;
    return locked && lockKept ? Press::AttackLocked : Press::Game;
  }

  // Whom a skill waiting for a target goes to at a left press (`wait` the game's skillUseType: 2 an enemy's, 4 any
  // target's): an enemy skill - a monster or another player under the crosshair, else the aimed one; a friend's - a
  // player under it, a monster with Shift, else the character itself. 0: the press stays the game's.
  inline std::uint32_t SkillTargetOf(int wait, std::uint32_t pointed, int pointedJob, std::uint32_t aimed, std::uint32_t own, bool shift) {
    const bool monster = pointed && MonsterJob(pointedJob);
    const bool fixed = pointed && pointedJob >= 45 && pointedJob < 1000;
    const bool person = pointed && !monster && !fixed && pointedJob >= 0;
    if (wait == 2) return monster || (person && pointed != own) ? pointed : aimed;
    if (wait != 4) return 0;
    if (monster && shift) return pointed;
    return person ? pointed : own;
  }
}

#endif
