#include "WorldFrame.h"

#include "FrameState.h"
#include "Contents/World/World.h"
#include "Settings.h"
#include "Sun.h"
#include "WindowIntegration.h"

#include "RenderLayerApi.h"

#include "RoPlugin.h"

#include "Contents/Camera/Camera.h"
#include "Render/DeviceContext/DCSurface.h"

namespace enhanced {
  namespace {
    // The plugin renderers' render systems (RendererCoreApi.h): 3 DirectX 12, 4 OpenGL, 5 Vulkan.
    constexpr int kFirstPluginBackend = 3, kLastPluginBackend = 5;

    RenderSystemHolder* (*g_holder)();
    void (CView::*g_render)();
    bool g_inWorld;
    void (*g_weather)(const CView&);
    HMODULE g_weatherOwner, g_shadowsOwner;
    LocalLight g_lights[64];
    unsigned g_lightCount;
    void (CWorld::*g_exit)();
    struct Cleanup {
      void (*forget)();
      HMODULE owner;
    } g_cleanup[32];
    int g_cleanupCount;

    struct WorldHook : CWorld {
      void OnExitFrameDetour() {
        if (g_shadows.forget) g_shadows.forget();
        g_lightCount = 0;
        ForgetWindows();
        for (int i = 0; i < g_cleanupCount; ++i) g_cleanup[i].forget();
        (this->*g_exit)();
      }
    };

    int Backend() {
      return g_holder()->Backend();
    }

    struct ViewHook;
    ViewHook* capturedView;
    const CWorld* capturedScene;
    const CView* weatherView;
    bool capturedEffects;

    void FinishWeather() {
      if (!weatherView) return;
      g_inWorld = true;
      g_weather(*weatherView);
      weatherView = nullptr;
      g_inWorld = false;
    }

    struct ViewHook : CView {
      void RenderDetour() {
        // A different view rendered outside the capture supersedes the producer's source data.
        capturedView = nullptr;
        Prepare(false);
      }
      void Prepare(bool replay) {
        const int backend = Backend();
        g_inWorld = backend == RENDER_BACKEND_DX9 || (backend >= kFirstPluginBackend && backend <= kLastPluginBackend);
        // First: every feature below reads this frame's time of day.
        UpdateSky(g_inWorld);
        if (g_inWorld) {
          auto& s=g_settings;
          const auto now=GetTickCount64();
          const bool weather=s.weatherMix.Step(s.weather,s.weatherStrength,now);
          const bool grade=s.gradeMix.Step(s.grade,s.gradeStrength,now);
          if(grade) {
            if(s.gradeMix.progress==0) s.previousNightFade=s.visibleNightFade;
            s.visibleNightFade=s.previousNightFade+(s.gradeNightFade-s.previousNightFade)*s.gradeMix.progress;
          }
          if(weather || grade) ++g_settingsRevision;
        }
        // Read each frame: the panel turns effects on and off while the game runs.
        const bool post = g_inWorld && g_settings.PostProcessing();
        // The frame state describes this frame only: an unmeasured frame has no grey, whatever the last one had.
        if (post || (g_inWorld && HasGrayProvider())) MeasureFrame(*this);
        else g_frame.gray = 0.0f;
        const bool effects = g_inWorld && RenderLayer_Active();
        if (!replay) {
          g_lightCount = 0;
          if (effects && g_shadows.begin) g_shadows.begin();
          (this->*g_render)();
          if (RenderLayer_CapturingWorld()) {
            capturedView = this;
            capturedScene = scene;
            capturedEffects = effects;
          }
        }
        if (effects && g_shadows.finish) {
          float towards[3];
          GraphicsCore_SunTowards(towards, SkyActive() ? -0.55f : -0.34f);
          g_shadows.finish(*this, towards, SunShadowScale());
        }
        if (effects) PrepareWindows(*this);
        // Precipitation appends transient primitives: never bake them into the retained queues.
        if (g_inWorld && g_weather) {
          if (RenderLayer_CapturingWorld()) weatherView = this;
          else g_weather(*this);
        }
        g_frame.pending = post || (g_inWorld && g_frame.gray > 0.0f);
        // The tilt-shift reads the world's depth in the post-processing pass (PostEffect).
        if (post && g_settings.tiltShift > 0.0f) RenderLayer_RequestDepth();
        g_inWorld = false;
      }
    };
  }

  bool GraphicsCore_RegisterCleanup(void (*forget)()) {
    if (!forget || g_cleanupCount == _countof(g_cleanup)) return false;
    g_cleanup[g_cleanupCount++] = {forget, Caller(_ReturnAddress())};
    return true;
  }

  bool GraphicsCore_RegisterWeather(void (*draw)(const CView&)) {
    if (g_weather || !draw) return false;
    g_weather = draw;
    g_weatherOwner = Caller(_ReturnAddress());
    return true;
  }

  bool GraphicsCore_InWorldRender() {
    return g_inWorld;
  }

  void GraphicsCore_AddLocalLight(const LocalLight& light) {
    if (!g_inWorld || !(light.radius > 0.0f) || !(light.strength > 0.0f)) return;
    for (unsigned i = 0; i < g_lightCount; ++i) {
      LocalLight& old = g_lights[i];
      const float dx = old.x - light.x, dy = old.y - light.y, dz = old.z - light.z;
      if (dx * dx + dy * dy + dz * dz >= 9.0f) continue;
      if (light.radius * light.strength > old.radius * old.strength) old = light;
      return;
    }
    if (g_lightCount < _countof(g_lights)) g_lights[g_lightCount++] = light;
  }

  unsigned GraphicsCore_LocalLights(const LocalLight** lights) {
    *lights = g_lights;
    return g_lightCount;
  }

  ShadowCallbacks g_shadows;

  extern "C" GRAPHICSCORE_API bool GraphicsCore_RegisterShadows(const ShadowCallbacks& callbacks) {
    if (g_shadows.begin || !callbacks.begin || !callbacks.submit || !callbacks.finish || !callbacks.forget) return false;
    g_shadows = callbacks;
    g_shadowsOwner = Caller(_ReturnAddress());
    return true;
  }

  void RemoveWorldFrame(HMODULE owner) {
    int kept = 0;
    for (int i = 0; i < g_cleanupCount; ++i) {
      if (g_cleanup[i].owner != owner) g_cleanup[kept++] = g_cleanup[i];
    }
    g_cleanupCount = kept;
    if (g_weatherOwner == owner) {
      g_weather = nullptr;
      g_weatherOwner = nullptr;
      weatherView = nullptr;
    }
    if (g_shadowsOwner == owner) {
      g_shadows = {};
      g_shadowsOwner = nullptr;
    }
  }

  bool InstallWorldFrame(const RoHostApi* host) {
    // The exe's GetRenderSystemHolder: the header's inline copy would have its own empty static in this DLL.
    g_holder = reinterpret_cast<RenderSystemHolder* (*)()>(host->Resolve("?GetRenderSystemHolder@@YAPAURenderSystemHolder@@XZ"));
    if (!g_holder) {
      host->Log("%s: GetRenderSystemHolder not found", kName);
      return false;
    }
    return RenderLayer_AddSnapshot({
               [](auto) { return capturedView && capturedScene; },
               [] { return capturedView && capturedView->scene == capturedScene && capturedEffects == RenderLayer_Active(); },
               [] { capturedView->Prepare(true); },
               [] { capturedView = nullptr; capturedScene = nullptr; },
               FinishWeather, nullptr}) &&
           ro::Hook(host, &CWorld::OnExitFrame, &WorldHook::OnExitFrameDetour, g_exit, kName) &&
           ro::HookVirtual<&CView::Render>(host, &ViewHook::RenderDetour, g_render, kName);
  }
}
