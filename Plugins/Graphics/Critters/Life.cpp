#include "Life.h"

#include <algorithm>
#include <cmath>

namespace critters {
  namespace {
    constexpr float kPi = 3.14159265f;

    float DistXz(const Point& a, const Point& b) { return std::hypot(a.x - b.x, a.z - b.z); }

    Sprite Make(Kind k, const Point& at, float size, float alpha) {
      Sprite s;
      s.kind = k;
      s.at = at;
      s.size = size;
      s.alpha = alpha;
      return s;
    }

    float Ramp(float x, float a, float b) {
      const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
      return t * t * (3.0f - 2.0f * t);
    }
  }

  bool Wades(float stepY, float waterLevel) { return stepY >= waterLevel - 0.2f && stepY <= waterLevel + 20.0f; }

  float Daytime(int minute) {
    const float h = float(minute) / 60.0f;
    return Ramp(h, 6.5f, 7.5f) * (1.0f - Ramp(h, 18.5f, 19.5f));
  }

  float World::Random() {
    seed_ ^= seed_ << 13;
    seed_ ^= seed_ >> 17;
    seed_ ^= seed_ << 5;
    return float(seed_ & 0xffffff) / float(0x1000000);
  }

  Point World::Around(const Point& c, float nearest, float farthest) {
    const float a = Random() * 2.0f * kPi, r = nearest + (farthest - nearest) * Random();
    return Point{c.x + std::cos(a) * r, c.y, c.z + std::sin(a) * r};
  }

  void World::SetPlace(const Place& p) {
    place_ = p;
    flies_.clear();
    motes_.clear();
    drips_.clear();
    vents_.clear();
    glows_.clear();
  }

  void World::Update(const Switches& on, const Frame& f) {
    out_.clear();
    Flies(on, f);
    Motes(on, f);
    Drips(on, f);
    Fireflies(on, f);
    if (out_.size() > kMaxSprites) out_.resize(kMaxSprites);
  }

  // Where the butterflies fly by day, fireflies drift low over the grass from dusk to dawn (daylight under 0.3), each
  // lit a while and dark a while; they come out as the light goes. None in winter (no insects).
  void World::Fireflies(const Switches& on, const Frame& f) {
    if (!on.nightFireflies || !place_.insects || f.day >= 0.3f) {
      glows_.clear();
      return;
    }
    const float dusk = std::clamp((0.3f - f.day) / 0.3f, 0.0f, 1.0f);
    while (glows_.size() < 14) {
      Glow g;
      g.at = Around(f.centre, 4.0f, 38.0f);
      g.heading = Random() * 2.0f * kPi;
      g.phase = Random();
      g.period = 2.5f + 3.0f * Random();
      g.altitude = 0.4f + 1.8f * Random();
      glows_.push_back(g);
    }
    for (Glow& g : glows_) {
      if (DistXz(g.at, f.centre) > 50.0f) g.at = Around(f.centre, 10.0f, 38.0f);  // left behind: elsewhere
      g.heading += std::sin(float(f.now) * 0.7f + g.phase * 6.0f) * 0.9f * f.dt;
      g.at.x += std::cos(g.heading) * 0.5f * f.dt;
      g.at.z += std::sin(g.heading) * 0.5f * f.dt;
      const float cycle = std::fmod(float(f.now) / g.period + g.phase, 1.0f);
      const float lit = std::pow(std::max(0.0f, std::sin(cycle * 2.0f * kPi)), 3.0f);  // dark half the time
      Point p = g.at;
      p.y = f.centre.y - g.altitude - 0.25f * std::sin(float(f.now) * 1.3f + g.phase * 6.0f);
      Sprite s = Make(Firefly, p, 0.5f, dusk);
      s.p1 = lit;
      out_.push_back(s);
    }
  }

  // A spot over the grass `nearest`-`farthest` from `centre`, from a few tries (false: none found this frame).
  bool World::InMeadow(const Frame& f, const Point& centre, float nearest, float farthest, Point& out) {
    if (!f.meadow) return false;
    for (int k = 0; k < 8; ++k) {
      const Point p = Around(centre, nearest, farthest);
      if (f.meadow->Grassy(p.x, p.z)) {
        out = p;
        return true;
      }
    }
    return false;
  }

  // Butterflies over the grass and flowers by day (none where nothing grows, gone at night), a dragonfly or two darting
  // over the water by day.
  void World::Flies(const Switches& on, const Frame& f) {
    const bool meadow = f.meadow && f.meadow->Any();
    if (!on.butterflies || !place_.insects || (!meadow && !(on.dragonflies && f.waterKnown))) {
      flies_.clear();
      return;
    }
    const bool night = f.night > 0.5f;
    const size_t butterflies = meadow && !night ? 5 : 0, dragonflies = on.dragonflies && f.waterKnown && !night ? 3 : 0;
    // At dusk they fly off (fading as the light goes); at dawn others come in.
    for (Fly& x : flies_)
      if (!x.dragonfly && night) x.leaving = true;
    if (dragonflies == 0)
      flies_.erase(std::remove_if(flies_.begin(), flies_.end(), [](const Fly& x) { return x.dragonfly; }), flies_.end());
    size_t haveB = 0, haveD = 0;
    for (const Fly& x : flies_)
      if (x.dragonfly)
        ++haveD;
      else if (!x.leaving)
        ++haveB;
    while (haveB < butterflies || haveD < dragonflies) {
      Fly x;
      x.dragonfly = haveB >= butterflies;
      if (x.dragonfly) {
        x.at = Around(f.centre, 12.0f, 40.0f);
      } else if (!InMeadow(f, f.centre, 6.0f, 40.0f, x.at)) {
        if (haveD >= dragonflies) break;  // no grass found this time: try again next frame
        haveB = butterflies;
        continue;
      }
      x.home = x.at;
      x.altitude = x.dragonfly ? 2.0f + Random() : 1.5f + 2.5f * Random();
      x.heading = Random() * 2.0f * kPi;
      x.phase = Random() * 10.0f;
      // By day the common white, the swallowtail, the admiral and the blue (the white and the blue the likeliest).
      const float pick = Random();
      x.colour = float(pick < 0.35f ? 0 : pick < 0.55f ? 1 : pick < 0.75f ? 2 : 3);
      x.target = Around(x.at, 3.0f, 9.0f);
      x.cruise = x.altitude;
      x.rate = 7.0f + 3.0f * Random();  // wingbeats a second
      x.timer = 1.0f + 3.0f * Random();
      x.beat = Random();
      flies_.push_back(x);
      ++(x.dragonfly ? haveD : haveB);
    }
    for (Fly& x : flies_) {
      if (!x.dragonfly) {
        Flutter(x, f);
        continue;
      }
      if (DistXz(x.at, f.centre) > 55.0f) {  // left behind: comes in again elsewhere
        x.at = Around(f.centre, 15.0f, 40.0f);
        x.target = Around(x.at, 3.0f, 9.0f);
      }
      if (x.dragonfly) {
        x.phase += f.dt * 60.0f;
        if (x.hover > 0.0f) {
          x.hover -= f.dt;
        } else {
          const float k = std::min(1.0f, f.dt * 5.0f);
          x.at.x += (x.target.x - x.at.x) * k;
          x.at.z += (x.target.z - x.at.z) * k;
          x.heading = std::atan2(x.target.z - x.at.z, x.target.x - x.at.x);
          if (DistXz(x.at, x.target) < 0.3f) {
            x.hover = 0.6f + 1.6f * Random();
            x.target = Around(x.at, 3.0f, 8.0f);
          }
        }
        Point p = x.at;
        p.y = f.waterLevel - x.altitude - 0.15f * std::sin(float(f.now) * 7.0f + x.phase * 0.01f);
        Sprite s = Make(Dragonfly, p, 1.5f, 1.0f);
        s.p1 = x.phase;
        s.headingX = std::cos(x.heading);
        s.headingZ = std::sin(x.heading);
        out_.push_back(s);
      }
    }
    flies_.erase(std::remove_if(flies_.begin(), flies_.end(), [](const Fly& x) { return x.leaving && x.fade <= 0.0f; }),
                 flies_.end());
  }

  // One butterfly's flight, after what slow-motion films of them show: bouts of flapping with a biased stroke (the
  // downstroke quicker, a dwell with the wings up), the body bobbing with each beat and the path wandering and banking;
  // short glides between bouts with the wings held in a shallow V, sinking; now and then a landing, and a rest on the
  // ground with the wings closed over the back, opened slowly to bask and closed again, before it takes off.
  // Sprite: p1 the wings' angle up from flat (radians), p2 the species, p3 the bank (radians), p4 the hindwings' lag.
  void World::Flutter(Fly& x, const Frame& f) {
    const float dt = f.dt, t = float(f.now);
    x.fade = std::clamp(x.fade + (x.leaving ? -dt : dt) * 0.5f, 0.0f, 1.0f);
    const float away = DistXz(x.at, f.centre);
    if (away > 55.0f) {  // left behind: comes in again over other grass, in the air, or goes
      Point p;
      if (InMeadow(f, f.centre, 10.0f, 40.0f, p)) {
        x.at = x.home = p;
        x.flight = Flight::Flapping;
        x.altitude = x.cruise;
        x.fade = 0.0f;
      } else {
        x.leaving = true;
        x.fade = 0.0f;
        return;
      }
    }
    const bool grassy = f.meadow && f.meadow->Grassy(x.at.x, x.at.z);
    if (grassy) x.home = x.at;
    x.timer -= dt;
    float speed = 0.0f, wings = 0.0f, lag = 0.0f;
    float bob = 0.0f;
    switch (x.flight) {
      case Flight::Flapping: {
        x.beat += x.rate * dt;
        const float s = x.beat - std::floor(x.beat);
        // Up 1.25 rad, down -0.4: the downstroke 42 % of the cycle, then the upstroke, a short dwell at the top.
        const float k = s < 0.42f ? Ramp(s, 0.0f, 0.42f) : 1.0f - Ramp(s, 0.42f, 0.95f);
        wings = 1.25f - 1.65f * k;
        lag = 0.18f * std::sin((s - 0.08f) * 2.0f * kPi);
        bob = 0.12f * std::sin(s * 2.0f * kPi);  // up through the downstroke
        speed = 1.5f;
        x.altitude += (x.cruise - x.altitude) * std::min(1.0f, dt * 0.8f);
        if (x.timer <= 0.0f) {
          const float r = Random();
          if (r < 0.12f && !x.leaving && grassy && away < 40.0f) {
            x.flight = Flight::Landing;
            x.timer = 4.0f;
          } else {
            x.flight = Flight::Gliding;
            x.timer = 0.4f + 0.9f * Random();
          }
        }
        break;
      }
      case Flight::Gliding:
        wings = 0.3f + 0.04f * std::sin(t * 9.0f + x.phase);
        speed = 1.9f;
        x.altitude = std::max(0.6f, x.altitude - 0.5f * dt);
        if (x.timer <= 0.0f) {
          x.flight = Flight::Flapping;
          x.timer = 1.2f + 2.5f * Random();
          x.cruise = 1.2f + 2.6f * Random();
        }
        break;
      case Flight::Landing: {  // flutters down, slower
        x.beat += x.rate * 0.85f * dt;
        const float s = x.beat - std::floor(x.beat);
        wings = 1.25f - 1.5f * (s < 0.45f ? Ramp(s, 0.0f, 0.45f) : 1.0f - Ramp(s, 0.45f, 0.95f));
        lag = 0.15f * std::sin((s - 0.08f) * 2.0f * kPi);
        speed = grassy ? 0.7f : 0.0f;  // it comes down on the grass only
        x.altitude -= 0.9f * dt;
        if (x.altitude <= 0.08f || x.timer <= 0.0f) {
          x.altitude = 0.08f;
          x.flight = Flight::Resting;
          x.timer = 5.0f + 8.0f * Random();
          x.wings = 1.5f;
        }
        break;
      }
      case Flight::Resting: {
        // Closed upright, opening slowly to bask and closing again, with a quick flick now and then.
        const float bask = 0.5f + 0.5f * std::sin(t * 0.7f + x.phase);
        const float flick = std::pow(std::max(0.0f, std::sin(t * 2.3f + x.phase * 3.0f)), 24.0f);
        const float want = 1.5f - 1.25f * bask * bask + 0.4f * flick;
        x.wings += (want - x.wings) * std::min(1.0f, dt * 3.0f);
        wings = std::min(x.wings, 1.55f);
        if (x.timer <= 0.0f || x.leaving || away > 45.0f) {
          x.flight = Flight::Flapping;
          x.timer = 1.5f + 2.0f * Random();
          x.cruise = 1.5f + 2.5f * Random();
        }
        break;
      }
    }
    // The path: a wander of three slow waves of its own, steered back when it strays too far from the player.
    float turn = (std::sin(t * 0.9f + x.phase) * 1.1f + std::sin(t * 2.3f + x.phase * 1.7f) * 0.7f +
                  std::sin(t * 5.1f + x.phase * 2.9f) * 0.5f);
    if (away > 30.0f) {
      const float back = std::atan2(f.centre.z - x.at.z, f.centre.x - x.at.x);
      turn += std::remainder(back - x.heading, 2.0f * kPi) * 1.2f;
    }
    // The grass's edge: no grass a little ahead, it turns back towards where it last flew over grass, hard.
    if (f.meadow && speed > 0.0f) {
      const float aheadX = x.at.x + std::cos(x.heading) * 2.5f, aheadZ = x.at.z + std::sin(x.heading) * 2.5f;
      if (!grassy || !f.meadow->Grassy(aheadX, aheadZ)) {
        const float dx = x.home.x - x.at.x, dz = x.home.z - x.at.z;
        const float back = dx * dx + dz * dz > 0.01f ? std::atan2(dz, dx) : x.heading + kPi;
        turn = std::remainder(back - x.heading, 2.0f * kPi) * 4.0f;
      }
    }
    if (speed > 0.0f) {
      x.heading += turn * dt;
      x.at.x += std::cos(x.heading) * speed * dt;
      x.at.z += std::sin(x.heading) * speed * dt;
    }
    x.bank += (std::clamp(turn * 0.25f, -0.5f, 0.5f) * (speed > 0.0f ? 1.0f : 0.0f) - x.bank) * std::min(1.0f, dt * 4.0f);
    // Fading with the light at dusk and back at dawn (DayNightCycle's sky; always day without it).
    const float alpha = x.fade * (1.0f - Ramp(f.night, 0.1f, 0.5f));
    if (alpha <= 0.0f) return;
    Point p = x.at;
    p.y = f.centre.y - x.altitude - bob;
    Sprite s = Make(Butterfly, p, x.colour == 1 ? 0.85f : x.colour == 3 ? 0.6f : 0.7f, alpha);
    s.p1 = wings;
    s.p2 = x.colour;
    s.p3 = x.bank;
    s.p4 = lag;
    s.headingX = std::cos(x.heading);
    s.headingZ = std::sin(x.heading);
    out_.push_back(s);
    // Its shadow: smaller and fainter the higher it flies, narrower with the wings up.
    const float high = std::clamp(x.altitude / 4.0f, 0.0f, 1.0f);
    out_.push_back(Make(Shadow, Point{x.at.x, f.centre.y, x.at.z}, s.size * (0.35f + 0.45f * std::cos(std::min(wings, 1.5f))) * (1.0f + 0.3f * high),
                        0.22f * (1.0f - 0.55f * high) * alpha));
  }

  // What rises or flies off and goes: embers from the fires, drops, bubbles.
  void World::Motes(const Switches& on, const Frame& f) {
    // Embers: a few a second from each flame.
    if (on.embers && !f.fires.empty()) {
      fireCarry_ += f.dt * 2.5f * float(std::min<size_t>(f.fires.size(), 16));
      while (fireCarry_ >= 1.0f) {
        fireCarry_ -= 1.0f;
        const Point& c = f.fires[size_t(Random() * float(f.fires.size())) % f.fires.size()];
        Mote m;
        m.kind = Ember;
        m.at = Point{c.x + (Random() - 0.5f) * 0.6f, c.y, c.z + (Random() - 0.5f) * 0.6f};
        m.v = Point{(Random() - 0.5f) * 0.8f, -(2.0f + 2.0f * Random()), (Random() - 0.5f) * 0.8f};
        m.life = 1.2f + 1.4f * Random();
        m.size = 0.16f;
        m.spin = Random() * 6.0f;
        if (motes_.size() < 400) motes_.push_back(m);
      }
    }
    // A step into the water: drops fly up.
    if (on.splashes && f.waterKnown) {
      for (const Point& s : f.steps) {
        if (!Wades(s.y, f.waterLevel)) continue;
        for (int k = 0; k < 9; ++k) {
          const float a = Random() * 2.0f * kPi, sp = 1.5f + 2.0f * Random();
          Mote m;
          m.kind = Droplet;
          m.at = Point{s.x + std::cos(a) * 0.3f, f.waterLevel, s.z + std::sin(a) * 0.3f};
          m.v = Point{std::cos(a) * sp, -(3.0f + 2.5f * Random()), std::sin(a) * sp};
          m.life = 1.5f;
          m.size = 0.13f;
          m.ground = f.waterLevel;
          if (motes_.size() < 400) motes_.push_back(m);
        }
      }
    }
    // Under the sea: bubbles from a few vents about the player.
    if (on.underwater && place_.underwater) {
      vents_.erase(std::remove_if(vents_.begin(), vents_.end(), [&](const Vent& v) { return DistXz(v.at, f.centre) > 50.0f; }),
                   vents_.end());
      while (vents_.size() < 6) {
        Vent v;
        v.at = Around(f.centre, 6.0f, 35.0f);
        v.next = float(f.now) + Random();
        vents_.push_back(v);
      }
      for (Vent& v : vents_) {
        if (float(f.now) < v.next) continue;
        v.next = float(f.now) + 0.25f + 0.5f * Random();
        Mote m;
        m.kind = Bubble;
        m.at = Point{v.at.x + (Random() - 0.5f) * 0.4f, f.centre.y, v.at.z + (Random() - 0.5f) * 0.4f};
        m.v = Point{0.0f, -(2.0f + 1.5f * Random()), 0.0f};
        m.life = 6.0f;
        m.size = 0.12f + 0.18f * Random();
        m.spin = Random() * 6.0f;
        if (motes_.size() < 400) motes_.push_back(m);
      }
    } else {
      vents_.clear();
    }
    for (Mote& m : motes_) {
      m.age += f.dt;
      switch (m.kind) {
        case Ember:
          m.at.x += (m.v.x + std::sin(float(f.now) * 3.0f + m.spin) * 0.7f) * f.dt;
          m.at.z += m.v.z * f.dt;
          m.at.y += m.v.y * f.dt;
          m.v.y *= 1.0f - 0.3f * f.dt;
          break;
        case Droplet:
          m.v.y += 22.0f * f.dt;  // falls (up is -y)
          m.at.x += m.v.x * f.dt;
          m.at.y += m.v.y * f.dt;
          m.at.z += m.v.z * f.dt;
          if (m.at.y > m.ground) m.age = m.life;
          break;
        case Bubble:
          m.at.x += std::sin(float(f.now) * 4.0f + m.spin) * 0.4f * f.dt;
          m.at.y += m.v.y * f.dt;
          break;
        default: break;
      }
    }
    motes_.erase(std::remove_if(motes_.begin(), motes_.end(),
                                [&](const Mote& m) { return m.age >= m.life || DistXz(m.at, f.centre) > 90.0f; }),
                 motes_.end());
    for (const Mote& m : motes_) {
      const float k = std::clamp(m.age / m.life, 0.0f, 1.0f);
      Sprite s;
      switch (m.kind) {
        case Ember: s = Make(Ember, m.at, m.size, (1.0f - k) * (0.7f + 0.3f * std::sin(m.age * 20.0f + m.spin))); break;
        case Droplet: s = Make(Droplet, m.at, m.size, 0.9f); break;
        case Bubble: s = Make(Bubble, m.at, m.size * (1.0f + 0.5f * k), std::min(1.0f, (1.0f - k) * 3.0f)); break;
        default: continue;
      }
      out_.push_back(s);
    }
  }

  // The caves' drips: a few spots about the player where a drop falls every few seconds into a ring.
  void World::Drips(const Switches& on, const Frame& f) {
    if (!on.drips || !place_.cave) {
      drips_.clear();
      return;
    }
    drips_.erase(std::remove_if(drips_.begin(), drips_.end(), [&](const DripSpot& d) { return DistXz(d.at, f.centre) > 45.0f; }),
                 drips_.end());
    while (drips_.size() < 5) {
      DripSpot d;
      d.at = Around(f.centre, 5.0f, 30.0f);
      d.period = 2.2f + 2.0f * Random();
      d.offset = Random() * d.period;
      drips_.push_back(d);
    }
    constexpr float kFall = 0.9f, kHeight = 22.0f, kRing = 1.5f;
    for (const DripSpot& d : drips_) {
      const float t = float(std::fmod(f.now + double(d.offset), double(d.period)));
      if (t < kFall) {
        const float k = t / kFall;
        Sprite s = Make(Drip, Point{d.at.x, f.centre.y - kHeight * (1.0f - k * k), d.at.z}, 0.12f, 0.85f);
        s.p1 = 0.5f + 2.5f * k;  // longer as it speeds
        out_.push_back(s);
      } else if (t < kFall + kRing) {
        const float k = (t - kFall) / kRing;
        Sprite s = Make(Ring, Point{d.at.x, f.centre.y, d.at.z}, 0.25f + 1.3f * k, 1.0f - k);
        s.p1 = k;
        out_.push_back(s);
      }
    }
  }
}
