#include "SpellApi.h"
#include "Settings.h"
#include "RoPlugin.h"
#include "Contents/Effects/Core/RagEffect.h"
#include "Contents/Effects/Particles/EZ2STREffect.h"

namespace enhanced {
  namespace {
    SpellCallback g_callbacks[8];
    HMODULE g_owners[8];
    unsigned g_count;
    decltype(&CRagEffect::RenderAniClip) g_clip;
    decltype(&CEZ2STREffect::Render) g_strRender;
    void Notify(int effect, const vector3d& p, float alpha) {
      if (alpha < 1.f) return;
      const float opacity = alpha >= 255.f ? 1.f : alpha / 255.f;
      for (unsigned i = 0; i < g_count; ++i) g_callbacks[i](effect, p.x, p.y, p.z, opacity);
    }
    struct SpellHook : CRagEffect {
      void Clip(EZeffectClip* clip, const EZeffectTransform* transform, int index, const matrix& view) {
        (this->*g_clip)(clip, transform, index, view);
        // Render checks global and party visibility. Once per effect: at its first drawn layer. The game ignores the
        // number it passes for that, so a compiler may drop it; the layers themselves tell.
        for (int i = 1; i < transform - this->transforms; ++i) {
          if (this->layerDrawn[i]) return;
        }
        if (this->stateCnt < 0 || this->stateCnt >= this->duration || !GraphicsCore_InWorldRender()) return;
        // Animation duration is often a sentinel. Follow the brightest active layer instead.
        float alpha = transform->crA;
        for (int i = 1; i < this->resourceData->clipCount && alpha < 255.f; ++i) {
          if (this->layerDrawn[i] && this->transforms[i].crA > alpha) alpha = this->transforms[i].crA;
        }
        Notify(this->type, this->parent->placement.position, alpha);
      }
    };
    // The effect manager's own STR effects, such as the simpler spells of the reduced effects option.
    struct StrHook : CEZ2STREffect {
      void RenderDetour() {
        (this->*g_strRender)();
        const auto* p = this->particle;
        if (!g_count || !p || !p->m_data || !p->m_visible || !GraphicsCore_InWorldRender()) return;
        float alpha = 0.f;
        for (int i = 1; i < p->m_data->clipCount && alpha < 255.f; ++i) {
          if (p->m_active[i] && p->m_transforms[i].crA > alpha) alpha = p->m_transforms[i].crA;
        }
        Notify(this->id, this->positionVector, alpha * p->m_alpha);
      }
    };
  }
  bool GraphicsCore_RegisterSpell(SpellCallback callback) {
    if (!callback || g_count == _countof(g_callbacks)) return false;
    // Installed once, by the first subscriber ever: it stays when the subscribers leave.
    if (!g_clip && !ro::Hook(g_host, &CRagEffect::RenderAniClip, &SpellHook::Clip, g_clip, kName)) return false;
    if (!g_strRender && !ro::HookVirtual<&CEZ2STREffect::Render>(g_host, &StrHook::RenderDetour, g_strRender, kName)) return false;
    g_owners[g_count] = Caller(_ReturnAddress());
    g_callbacks[g_count++] = callback;
    return true;
  }

  void RemoveSpells(HMODULE owner) {
    unsigned kept = 0;
    for (unsigned i = 0; i < g_count; ++i) {
      if (g_owners[i] == owner) continue;
      g_owners[kept] = g_owners[i];
      g_callbacks[kept++] = g_callbacks[i];
    }
    g_count = kept;
  }
}
