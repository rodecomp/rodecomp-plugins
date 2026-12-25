// CMsgEffect::Render preserves native movement. Recovery numbers (heal, SP) are stacked by age, newest lowest, one
// row apart, so a number never covers another.
// Recovery depth follows the actor's spawn order so overlapping heals never sort by command address.
// Prism uses native indexed sprites. The impact skins bake the font, gradient, bevel and extrusion when a setting
// they use changes (Rebuild); size, spacing and the optional impact pulse affect only the submitted quad.
// TextureCache::Clear releases our unnamed RGBA atlases before the renderer is destroyed.
// Every setting applies live in the preview (PreviewSettingV1), so there the hooks are installed even when the
// settings start with the game's digits.
#include "RoPlugin.h"
#include "DigitShader.h"
#include "ImpactShader.h"
#include "Client/Mode/GameModeEnums.h"
#include "Client/Session/Session.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Effects/Core/MsgEffect.h"
#include "Render/Primitives/RenderPrimitive.h"
#include "Render/Primitives/SpriteQuad.h"
#include "Render/Primitives/TextureQuad.h"
#include "Render/Renderer.h"
#include "Render/Textures/SpritePixels.h"
#include "Render/Textures/Texture.h"
#include "Render/Textures/TextureCache.h"
#include "../../System/GameControl/GameControlApi.h"
#include "../../System/PreviewScene/ProviderApi.h"
#include <charconv>
#include <cstdio>
#include <iterator>
#include <string>
#include <vector>

extern "C" IMAGE_DOS_HEADER __ImageBase;
namespace {
  using namespace impact;
  constexpr const char* kName = "DamageDigits";
  decltype(&CMsgEffect::Render) g_render;
  decltype(&TextureCache::Clear) g_clear;
  const RoHostApi* g_host;
  digits::Glyph g_glyphs[12];
  SpriteRleImage g_images[12];
  float g_glyphFinish[4];  // weight, outline, gloss, slant g_glyphs were baked with
  bool g_glyphsBaked;
  bool g_custom = true;   // panel: false draws the game's digits
  bool g_installed;
  enum Kind { Hit, Critical, Total, Red, Blue, Heal, Sp, Count };
  constexpr const char* keys[] = {"Hit", "Critical", "Total", "Red", "Blue", "Heal", "Sp"};
  constexpr int kCustom = 5;  // Style = "Custom": a style per hit type
  constexpr const char* kStyles[] = {"Original", "Prism", "Inferno", "Candy", "Storm", "Custom"};
  constexpr unsigned kInk = 0x160F32, kHighlight = 0xFFFFEF;
  constexpr unsigned kPrism[] = {0x23BCF8,0xFF511C,0xFFAB00,0xF01754,0x4343FF,0x00FF00,0x0000FF};

  // The settings as read: styles are indices into kStyles, colours 0xRRGGBB or -1 for the default, and a gradient
  // replaces the preset only with exactly five colours (an invalid one keeps that stop's preset colour).
  struct Config {
    int mode;
    int styles[Sp];  // HitStyle .. HealStyle; SP recovery follows HealStyle
    float size, spacing, weight, slant, outline, gloss, impact;
    int depth;
    bool gleam, burst;
    int ink, highlight, colours[Count];
    int gradientCount[Count];
    int gradients[Count][5];
  };
  Config g_config, g_startup;
  constexpr unsigned gradients[][5] = {
    {0xFFFFFF,0xAEFBFF,0x39DBFF,0x1885ED,0x6F49FF},
    {0xFFFBD9,0xFFF483,0xFFB31B,0xFF8120,0xFF3A22},
    {0xFFFFEE,0xFFF7A1,0xFFDF22,0xFFB000,0xF57908},
    {0xFFF5CE,0xFFAF99,0xFF5040,0xFA2442,0xB70039},
    {0xFBFFFF,0xDACBFF,0xA97BFF,0x7550F4,0x4030BE},
    {0xDCFFCD,0x79FF68,0x38FF25,0x00EA12,0x00900C},
    {0xE0F2FF,0x7ABEFF,0x3991FF,0x175AFF,0x0025CB}
  };
  constexpr unsigned candy[] = {0xFFFFFF,0xFFFAFF,0xFFC9F1,0xFF71B0,0xDF3697};
  struct Skin {
    Style style;
    digits::Palette palette;
    std::vector<std::uint32_t> pixels;
    Finish finish;  // what `pixels` were baked from
    bool burst;
    CTexture* texture;
    bool failed;
  } skins[Count];

  struct CacheHook : TextureCache {
    void Clear() {
      for (auto& skin : skins) {
        delete skin.texture;
        skin.texture = nullptr;
        skin.failed = false;
      }
      (this->*g_clear)();
    }
  };

  int ParseColour(const char* text) {
    if (*text == '#') ++text;
    return std::strlen(text) == 6 && std::strspn(text, "0123456789abcdefABCDEF") == 6
               ? static_cast<int>(std::strtoul(text, nullptr, 16)) : -1;
  }

  int ParseStyle(const char* name, int count) {
    for (int i = 0; i < count; ++i)
      if (!std::strcmp(name, kStyles[i])) return i;
    return Original;
  }

  Config Read(const RoHostApi* host) {
    Config c{};
    c.mode = ParseStyle(host->SettingString(kName, "Style"), kCustom + 1);
    for (int i = 0; i < Sp; ++i) c.styles[i] = ParseStyle(host->SettingString(kName, (std::string(keys[i]) + "Style").c_str()), kCustom);
    const auto number = [host](const char* key) { return static_cast<float>(host->SettingFloat(kName, key)); };
    c.size = number("Size");
    c.spacing = number("Spacing");
    c.weight = number("Weight");
    c.slant = number("Slant");
    c.outline = number("Outline");
    c.gloss = number("Gloss");
    c.impact = number("Impact");
    c.depth = static_cast<int>(host->SettingInt(kName, "Depth"));
    c.gleam = host->SettingBool(kName, "Gleam");
    c.burst = host->SettingBool(kName, "Burst");
    const auto colour = [host](const char* key) {
      const int value = ParseColour(host->SettingString(kName, key));
      if (value < 0) host->Log("%s: %s needs RRGGBB, using the default", kName, key);
      return value;
    };
    c.ink = colour("Ink");
    c.highlight = colour("Highlight");
    for (int i = 0; i < Count; ++i) {
      c.colours[i] = colour(keys[i]);
      const std::string key = std::string(keys[i]) + "Gradient";
      const int count = host->SettingCount(kName, key.c_str());
      c.gradientCount[i] = count;
      if (count && count != 5) host->Log("%s: %s needs five colours, using preset", kName, key.c_str());
      for (int j = 0; j < 5; ++j) {
        c.gradients[i][j] = j < count ? ParseColour(host->SettingItem(kName, key.c_str(), j)) : -1;
        if (count == 5 && c.gradients[i][j] < 0) host->Log("%s: invalid %s stop %d, using preset colour", kName, key.c_str(), j + 1);
      }
    }
    return c;
  }

  // One live change, in the manager's units: choice indices, x100 for the float settings, 0xRRGGBB or -1 for
  // colours, a gradient's item count under its key and its colours under "<key>.<index>".
  bool Set(Config& c, const char* key, int value) {
    const auto in = [value](int low, int high) { return value >= low && value <= high; };
    const bool colour = in(-1, 0xFFFFFF);
    struct Amount { const char* key; float Config::*field; int low, high; };
    static constexpr Amount amounts[] = {
      {"Size", &Config::size, 50, 300}, {"Spacing", &Config::spacing, 100, 160}, {"Weight", &Config::weight, 300, 500},
      {"Slant", &Config::slant, 0, 16}, {"Outline", &Config::outline, 0, 350}, {"Gloss", &Config::gloss, 0, 100},
      {"Impact", &Config::impact, 0, 100},
    };
    for (const Amount& amount : amounts) {
      if (std::strcmp(key, amount.key)) continue;
      if (!in(amount.low, amount.high)) return false;
      c.*amount.field = value / 100.f;
      return true;
    }
    if (!std::strcmp(key, "Style")) return in(0, kCustom) && (c.mode = value, true);
    if (!std::strcmp(key, "Depth")) return in(0, 12) && (c.depth = value, true);
    if (!std::strcmp(key, "Gleam")) return in(0, 1) && (c.gleam = value != 0, true);
    if (!std::strcmp(key, "Burst")) return in(0, 1) && (c.burst = value != 0, true);
    if (!std::strcmp(key, "Ink")) return colour && (c.ink = value, true);
    if (!std::strcmp(key, "Highlight")) return colour && (c.highlight = value, true);
    for (int i = 0; i < Count; ++i) {
      const std::size_t length = std::strlen(keys[i]);
      if (std::strncmp(key, keys[i], length)) continue;
      const char* rest = key + length;
      if (!*rest) return colour && (c.colours[i] = value, true);
      if (i < Sp && !std::strcmp(rest, "Style")) return in(0, Storm) && (c.styles[i] = value, true);
      if (std::strncmp(rest, "Gradient", 8)) continue;
      rest += 8;
      if (!*rest) return value >= 0 && (c.gradientCount[i] = value, true);
      unsigned index;
      const char* end = rest + std::strlen(rest);
      if (*rest != '.' || std::from_chars(rest + 1, end, index).ptr != end || !colour) return false;
      if (index < 5) c.gradients[i][index] = value;  // a list of another length uses the preset anyway
      return true;
    }
    return false;
  }

  unsigned Or(int colour, unsigned fallback) { return colour < 0 ? fallback : static_cast<unsigned>(colour); }

  Style StyleOf(const Config& c, int kind) {
    const int key = kind == Sp ? Heal : kind;
    return static_cast<Style>(c.mode == kCustom ? c.styles[key] : key == Heal ? Original : c.mode);
  }

  Finish FinishOf(const Config& c, int kind, Style style) {
    Finish finish{};
    finish.style = style;
    finish.ink = Or(c.ink, kInk);
    finish.weight = c.weight;
    finish.slant = c.slant;
    finish.outline = c.outline;
    finish.gloss = c.gloss;
    finish.extrusion = c.depth;
    const int palette = kind == Hit && style == Inferno ? Critical : kind;
    std::copy_n(kind == Hit && style == Candy ? candy : gradients[palette], 5, finish.stops);
    if (c.gradientCount[kind] == 5) {
      for (int j = 0; j < 5; ++j)
        if (c.gradients[kind][j] >= 0) finish.stops[j] = static_cast<unsigned>(c.gradients[kind][j]);
    }
    return finish;
  }

  bool BakeSkin(Skin& skin, const Finish& finish, bool burst) {
    const auto module = reinterpret_cast<HMODULE>(&__ImageBase);
    const auto resource = FindResourceW(module, MAKEINTRESOURCEW(101 + finish.style - Inferno), MAKEINTRESOURCEW(10));
    if (!resource || SizeofResource(module, resource) != 12*Width*Height) return false;
    auto* fields = static_cast<const std::uint8_t*>(LockResource(LoadResource(module, resource)));
    if (!fields) return false;
    skin.pixels.resize(Atlas*Atlas);
    Bake(finish,fields,skin.pixels.data());
    if (burst) BakeBurst(skin.pixels.data());
    skin.finish = finish;
    skin.burst = burst;
    return true;
  }

  // The skins g_config asks for. A skin is baked again only when what it is baked from changed, and its texture is
  // dropped so the next digit uploads the new one. Runs from RoPlugin_Init or between frames (PreviewSettingV1),
  // never while a frame's primitives can still reference an old texture.
  void Rebuild() {
    const Config& c = g_config;
    bool prism = false;
    for (int i = 0; i < Count; ++i) {
      Skin& skin = skins[i];
      Style style = StyleOf(c, i);
      if (style >= Inferno) {
        const Finish finish = FinishOf(c, i, style);
        const bool burst = i == Critical && c.burst;
        if (skin.pixels.empty() || skin.finish != finish || skin.burst != burst) {
          delete skin.texture;
          skin.texture = nullptr;
          skin.failed = false;
          if (!BakeSkin(skin, finish, burst)) {
            g_host->Log("%s: missing glyph resource for %s, using game digits", kName, keys[i]);
            style = Original;
          }
        }
      }
      if (style < Inferno && !skin.pixels.empty()) {
        delete skin.texture;
        skin.texture = nullptr;
        std::vector<std::uint32_t>().swap(skin.pixels);
      }
      if (style == Prism) skin.palette.Bake(Or(c.highlight, kHighlight), Or(c.colours[i], kPrism[i]), Or(c.ink, kInk));
      prism |= style == Prism;
      skin.style = style;
    }
    const float glyph[] = {c.weight, c.outline, c.gloss, c.slant};
    if (prism && (!g_glyphsBaked || std::memcmp(glyph, g_glyphFinish, sizeof(glyph)))) {
      for (int i = 0; i < 12; ++i) {
        g_glyphs[i].Bake(i, c.weight, c.outline, c.gloss, c.slant);
        g_images[i].width = digits::Width;
        g_images[i].height = digits::Height;
        g_images[i].runs = g_glyphs[i].runs;
      }
      std::memcpy(g_glyphFinish, glyph, sizeof(glyph));
      g_glyphsBaked = true;
    }
  }

  // The game's sprite atlas caches Prism digits by the addresses of their image and palette, which Rebuild bakes in
  // place: without this it would go on drawing the previous ones. Only between frames, as for Rebuild; the game
  // refills the atlas as sprites are drawn.
  void DropCachedDigits() {
    if (g_glyphsBaked && g_renderer) g_renderer->atlas.Clear();
  }

  // Same strip order and blend as DrawQuad, with UVs into a shared 4x3 sheet rather than a texture per digit.
  void Submit(CTexture* texture, int index, float x, float y, float unit, float rhw, unsigned color, bool flip, int flags,
              float start = 0.f, float end = 1.f) {
    const bool burst = index == 12;
    auto* p = g_renderer->AcquirePrimitive();
    p->texture = texture;
    p->sourceBlend = 5;
    p->destinationBlend = (start > 0 || end < 1) ? 2 : 6;
    p->depthTest = g_renderer->twoPass != 1;
    const float z = RhwToDepth(rhw);
    const float halfW = unit * (Width/2), halfH = unit * (Height/2);
    for (int j = 0; j < 4; ++j) {
      auto& v = p->vertices[j];
      v.x = x + .5f + ((j&1) ? halfW : -halfW);
      const float t = (j&2) ? end : start;
      v.y = y + .5f + (2*t-1)*halfH;
      v.rhw = rhw;
      v.z = z;
      v.diffuse = color;
      const int corner = flip ? 3-j : j;
      v.u = (index%4 + (corner&1)) * (float(Width)/Atlas);
      const float row = flip ? 1-t : t;
      v.v = burst ? (480 + 32*row)/Atlas : (index/4 + row) * (float(Height)/Atlas);
    }
    g_renderer->Submit(p,RSF_ALPHA | flags);
  }

  // The client uses the same effect for both recoveries and several unrelated coloured messages.
  constexpr Kind Recovery(unsigned color) {
    switch (color & 0xFFFFFF) {
      case 0x00FF00: return Heal;
      case 0x0000FF: return Sp;
      default: return Count;
    }
  }
  static_assert(Recovery(0xFF00FF00) == Heal && Recovery(0x800000FF) == Sp && Recovery(0xFFFF00FF) == Count);

  // The follow camera interpolates its target, so even the player's gauge can wobble.
  // Use the viewport axis for self, but keep other actors' numbers over their own gauges.
  constexpr float RecoveryAnchor(bool self, int centre, int actorX) {
    return static_cast<float>(self ? centre : actorX);
  }

  constexpr unsigned RecoveryAlpha(unsigned alpha) {
    return alpha <= 10 ? 0 : alpha >= 90 ? 255 : (alpha-10)*255/80;
  }

  struct EffectHook : CMsgEffect {
    // SpawnDamageDigits appends every digit in order. Count from the newest end so the newest
    // number stays in front even when two casts share a timestamp. At rhw ~0.1 one float step
    // is 2^-27; reserve the intervening step for the digit's glint.
    float RecoveryDepth() const {
      unsigned newer = 0;
      if (m_owner) {
        const auto& effects = m_owner->msgEffectList;
        for (auto it = effects.rbegin(); it != effects.rend() && *it != this; ++it) ++newer;
      }
      return .1f - 22.f*g_cameraScaleY - newer*0x1p-26f;
    }

    // Recovery numbers (heal and SP) all rise at the same speed from the owner, so a newer one is below an older one
    // by how far that one has risen: two that start close together overlap. Lay them out newest first, each at least
    // one row above the next newer one: the newest stays lowest and nothing overlaps, whatever the heal/SP order.
    // SpawnDamageDigits appends one number's digits together, with offsets that decrease from its first digit.
    float RecoveryLift(const float* matrix, float row) const {
      if (!m_owner) return 0.f;
      const CMsgEffect* mine = nullptr;
      float above = 0.f, lift = 0.f;
      bool placed = false;
      const auto& effects = m_owner->msgEffectList;
      for (auto it = effects.rbegin(); it != effects.rend();) {
        const auto* first = static_cast<const CMsgEffect*>(*it);
        if (first->m_type != MET_NUMBER_HEAL || Recovery(first->render.color) == Count) { ++it; continue; }
        // Walk back to this number's first digit; the list runs oldest to newest.
        bool contains = first == this;
        for (++it; it != effects.rend(); ++it) {
          const auto* digit = static_cast<const CMsgEffect*>(*it);
          if (digit->m_type != MET_NUMBER_HEAL || digit->render.color != first->render.color ||
              digit->m_digit <= first->m_digit) break;
          first = digit;
          contains = contains || digit == this;
        }
        float x, natural, depth;
        auto start = first->placement.position;
        g_renderer->ProjectViewport(&start.x,matrix,&x,&natural,&depth);
        const float y = placed ? std::min(natural, above - row) : natural;
        if (contains) { lift = natural - y; mine = first; break; }
        above = y;
        placed = true;
      }
      return mine ? lift : 0.f;
    }

    Kind Category() const {
      if (m_type == MET_NUMBER_HEAL) return Recovery(render.color);
      if (m_type != MET_NUMBER && m_type != MET_NUMBER_HALF && m_type != MET_NUMBER_CRITICAL && m_type != MET_NUMBER_TOTAL) return Count;
      const unsigned tint = render.color & 0xFFFFFF;
      if (tint == 0x1E90FF) return Blue;
      if (tint == 0xFF0000) return Red;
      if (m_type == MET_NUMBER_CRITICAL) return Critical;
      return m_type == MET_NUMBER_TOTAL ? Total : Hit;
    }

    void RenderDetour(int argument) {
      const Kind kind = Category();
      const unsigned index = render.curMotion;
      if (!g_custom || kind == Count || index >= 12 || skins[kind].style == Original) {
        (this->*g_render)(argument);
        return;
      }
      if (!g_msgEffectShowSpecial || !m_visible || !render.visible) return;
      auto& skin = skins[kind];
      float x, y, depth;
      const bool recovery = kind == Heal || kind == Sp;
      const auto* matrix = reinterpret_cast<const float*>(argument);
      g_renderer->ProjectViewport(&placement.position.x,matrix,&x,&y,&depth);
      if (recovery && m_owner) {
        x = RecoveryAnchor(static_cast<unsigned>(m_value) == g_session.m_aid,
                           g_renderer->viewport.clipCenterX,m_owner->render.screenX);
      }
      const float distance = g_renderer->ScaleDistance(depth);
      if (recovery) {
        // One row: the drawn height of a digit at its largest (the impact pulse), plus a gap.
        const bool prism = skin.style == Prism;
        const float height = prism ? digits::Height*.2f*distance*g_config.size : Height*.078125f*1.35f*std::max(distance,1.65f)*g_config.size;
        y -= RecoveryLift(matrix, height*(prism ? 1.f : 1.f+g_config.impact) + 4.f);
      }
      const unsigned alpha = render.colorChannels.alpha;
      const float offset = static_cast<int>(render.spriteOffsetX) * g_config.spacing;
      if (skin.style == Prism) {
        const float scale = distance*g_config.size;
        if (recovery) {
          y = std::round(y);
          x += offset*scale*render.scale;
        }
        DrawPrism(skin,x,y,scale,recovery ? 0.f : offset,index,recovery);
      } else {
        if (!skin.texture && !skin.failed) {
          skin.texture = g_texMgr.Upload(Atlas,Atlas,skin.pixels.data(),A8R8G8B8,0,true,false,false);
          if (!skin.texture) {
            skin.failed = true;
            g_host->Log("%s: cannot upload %s, using game digits",kName,keys[kind]);
          }
        }
        if (!skin.texture) { (this->*g_render)(argument); return; }
        const float age = GetElapsedFrames();
        const float rest = kind == Total ? 2.15f : kind == Critical ? 1.65f : 1.35f;
        // The face spans 112 texels. Limit zoom shrinkage before applying the player's size preference.
        const float scale = std::max(distance, 1.65f) * g_config.size;
        const float pulse = age < 12.f ? std::cos(age*.53f)*std::exp(-age*.32f) : 0.f;
        const float size = scale * rest * (1.f + g_config.impact*pulse);
        const bool flip = g_session.IsScreenShakeActive();
        const float shift = (flip ? -offset : offset)*size;
        const float unit = size * .078125f;
        // Keep fractional spacing: rounding each digit separately makes the outer
        // digits jump a pixel as the projected scale changes during the rise.
        x += shift;
        if (recovery) y = std::round(y);
        if (x + Width/2*unit < 0 || x - Width/2*unit > g_renderer->viewport.width ||
            y + Height/2*unit < 0 || y - Height/2*unit > g_renderer->viewport.height) return;
        const float rhw = recovery ? RecoveryDepth() : .1f - 20*g_cameraScaleY + static_cast<int>(render.depthLayer)*g_cameraScaleY;
        const unsigned color = ((recovery ? RecoveryAlpha(alpha) : alpha) << 24) | 0xFFFFFF;
        // The middle digit (right of centre for even lengths) owns the burst, not every digit.
        if (skin.burst && age < 8 && (m_digit == 0 || m_digit == 4)) {
          const float centre = x - (flip ? -offset : offset)*size;
          const auto alpha = static_cast<unsigned>(215*(1-age/8));
          Submit(skin.texture,12,centre,y,unit*(2.2f+.18f*age),rhw,0xFFFFFF | (alpha<<24),flip,blendFlags);
        }
        Submit(skin.texture,index,x,y,unit,rhw,color,flip,blendFlags);
        if (g_config.gleam && age < 12.f) {
          const float line = .05f + age*.073f;
          Submit(skin.texture,index,x,y,unit,recovery ? rhw + 0x1p-27f : rhw,0x55FFFFFF,flip,blendFlags,line,line+.07f);
        }
      }
      render.flagsResetPending = 1;
    }

    void DrawPrism(const Skin& skin,float x,float y,float scale,float offset,unsigned index,bool recovery) {
      const auto* image = &g_images[index];
      SpriteFrameCell cell{};
      cell.x = -digits::Width / 2;
      cell.y = -digits::Height / 2;
      cell.scaleX = cell.scaleY = 0.2f;
      cell.color = 0xFFFFFFFF;
      SpriteQuad quad{};
      RECT bounds;
      float bottom, top;
      std::uint32_t color;
      if (PrepareSprite(0,0,scale,cell,x+offset*scale*render.scale,y,&placement.position.x,0,&bottom,&top,image,
                        &quad,&bounds,&color,0,0,false)) {
        quad.image = image;
        quad.color = ((recovery ? RecoveryAlpha(color >> 24) : color >> 24) << 24) | 0xFFFFFF;
        if (recovery) quad.topRhw = quad.bottomRhw = RecoveryDepth();
        const int blend = RSF_ALPHA | (!recovery && quad.colorChannels.alpha == 255 ? RSF_DEPTH_SORTED : 0);
        if (g_session.IsScreenShakeActive()) DrawFlippedQuad(quad,skin.palette.colors,blend,x,y,0);
        else DrawQuad(quad,skin.palette.colors,blend,0,0,0);
      }
    }
  };

  using gamecontrol::ControlKind;
  template<float Config::*field>
  constexpr gamecontrol::PanelControl Percent(const wchar_t* label, int minimum, int maximum) {
    return {label,ControlKind::Range,nullptr,minimum,maximum,
            [](CGameMode&){return int(std::lround(g_config.*field*100));},[](CGameMode&,int v){g_config.*field=v/100.f;}};
  }
  void Restore(CGameMode&, int) {
    g_custom = true;
    g_config = g_startup;
    Rebuild();
    DropCachedDigits();
  }
  const gamecontrol::PanelControl controls[] = {
    {L"Custom digits",ControlKind::Toggle,nullptr,0,1,[](CGameMode&){return int(g_custom);},[](CGameMode&,int v){g_custom=v!=0;}},
    Percent<&Config::size>(L"Size (%)",50,300),
    Percent<&Config::spacing>(L"Spacing (%)",100,160),
    Percent<&Config::impact>(L"Impact bounce (%)",0,100),
    {L"Moving glint",ControlKind::Toggle,nullptr,0,1,[](CGameMode&){return int(g_config.gleam);},[](CGameMode&,int v){g_config.gleam=v!=0;}},
    {L"Restore startup values",ControlKind::Action,nullptr,0,0,nullptr,Restore},
  };
  const gamecontrol::ExtensionPanel panel={L"Digits",L"Applies to new and rising numbers. Bounce and glint: impact skins.",controls,unsigned(std::size(controls)),
    [](CGameMode&,wchar_t* text,unsigned size){
      static constexpr const wchar_t* names[]={L"Original",L"Prism",L"Inferno",L"Candy",L"Storm"};
      const auto name=[](Kind kind){const unsigned s=skins[kind].style;return s<std::size(names)?names[s]:L"?";};
      swprintf_s(text,size,L"Hit %ls, critical %ls, total %ls, heal %ls",name(Hit),name(Critical),name(Total),name(Heal));
    }};
}

RO_PLUGIN_EXPORT const gamecontrol::ExtensionPanel* GameControl_GetPanelV1() { return g_installed ? &panel : nullptr; }

// Every plugin.toml setting, in the manager's units (see Set). The skins are rebuilt before the next frame.
RO_PLUGIN_EXPORT bool PreviewSettingV1(CGameMode* game, const char* key, int value, bool reset) {
  if (!game || !g_installed) return false;
  if (reset) {
    Restore(*game, 0);
    return true;
  }
  if (!key || !Set(g_config, key, value)) return false;
  Rebuild();
  DropCachedDigits();
  return true;
}

// Frees the uploaded digit atlases (as the TextureCache::Clear detour does) and resets the skins and panel state.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  DropCachedDigits();  // the plugin loaded again can get the same addresses
  for (auto& skin : skins) {
    delete skin.texture;
    skin = {};
  }
  g_glyphsBaked = false;
  g_custom = true;
  g_installed = false;
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) return false;
  g_host = host;
  g_startup = g_config = Read(host);
  Rebuild();
  bool custom = false, impactSkin = false;
  for (const Skin& skin : skins) {
    custom |= skin.style != Original;
    impactSkin |= skin.style >= Inferno;
  }
  const bool interactive = preview::Interactive();
  if (!custom && !interactive) {
    host->Log("%s: custom digits off, nothing to do", kName);
    return true;
  }
  if ((impactSkin || interactive) && !ro::Hook(host,&TextureCache::Clear,&CacheHook::Clear,g_clear,kName)) return false;
  host->Log("%s: %s, size %.2f, spacing %.2f", kName,kStyles[g_config.mode],g_config.size,g_config.spacing);
  g_installed = ro::HookVirtual<&CMsgEffect::Render>(host,&EffectHook::RenderDetour,g_render,kName);
  return g_installed;
}
