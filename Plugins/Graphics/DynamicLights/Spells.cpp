#include "Lighting.h"

#include "SpellApi.h"
#include "Contents/Effects/Core/EffectTypes.h"

namespace lighting {
  namespace {
    struct Glow {
      float radius, red, green, blue;
    };

    // Only effects backed by animated STR layers: CRagEffect's, and CEZ2STREffect's for the last two spells of the reduced effects option.
    Glow SpellGlow(int type) {
      switch (type) {
        case EF_FIREHIT:
        case EF_FIREHIT2:
          return {13.0f, 1.0f, 0.30f, 0.07f};
        case EF_FIREWALL:
        case EF_FIREWALL2:
          return {28.0f, 1.0f, 0.39f, 0.08f};  // well past the flames, which cover their own cell
        case EF_FIREPILLAR:
          return {16.0f, 1.0f, 0.39f, 0.08f};
        case EF_FIREPILLARBOMB:
        case EF_METEORSTORM:
        case EF_METEOR_STORM_VISUAL:
          return {30.0f, 1.0f, 0.48f, 0.14f};
        case EF_ICECRASH:
        case EF_FREEZE:
          return {15.0f, 0.22f, 0.72f, 1.0f};
        case EF_STORMGUST:
        case EF_STORM_MIN:
          return {32.0f, 0.32f, 0.75f, 1.0f};
        case EF_LIGHTBOLT:
          return {20.0f, 0.62f, 0.69f, 1.0f};
        case EF_THUNDERSTORM:
        case EF_LORD:
        case EF_LORD_OF_VERMILLION_VISUAL:
          return {32.0f, 0.58f, 0.52f, 1.0f};
        case EF_WINDHIT:
          return {13.0f, 0.35f, 1.0f, 0.78f};
        case EF_HOLYHIT:
          return {15.0f, 1.0f, 0.85f, 0.39f};
        default:
          return {};
      }
    }

    void Illuminate(int type, float x, float y, float z, float opacity) {
      const Glow glow = SpellGlow(type);
      if (!glow.radius) return;
      AddLight(x, y - 4.f, z, glow.radius, glow.red * opacity, glow.green * opacity, glow.blue * opacity);
      enhanced::GraphicsCore_AddLocalLight({x, y - 4.f, z, glow.radius, opacity});
    }
  }

  bool InstallSpells(const RoHostApi*) {
    return enhanced::GraphicsCore_RegisterSpell(Illuminate);
  }
}
