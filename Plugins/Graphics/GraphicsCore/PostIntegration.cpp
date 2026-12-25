#include "ColorLut.h"
#include "Settings.h"

namespace enhanced {
  GradeLutBuilder g_buildGrade;

  namespace {
    HMODULE g_buildGradeOwner;
  }

  bool GraphicsCore_RegisterPost(GradeLutBuilder build) {
    if (!build || g_buildGrade) return false;
    g_buildGrade = build;
    g_buildGradeOwner = Caller(_ReturnAddress());
    return true;
  }

  // The controls the provider published go with it: the picture fades back to neutral.
  void RemovePost(HMODULE owner) {
    if (g_buildGradeOwner != owner) return;
    static_cast<PostControls&>(g_settings) = {};
    ++g_settingsRevision;
    g_buildGrade = nullptr;
    g_buildGradeOwner = nullptr;
  }

  void GraphicsCore_SetPost(const PostControls& controls) {
    if (!g_buildGrade) return;
    PostControls& post = g_settings;
    if (post.sharpen == controls.sharpen && post.diffusion == controls.diffusion && post.vignette == controls.vignette &&
        post.tiltShift == controls.tiltShift && post.grade == controls.grade && post.gradeStrength == controls.gradeStrength &&
        post.gradeNightFade == controls.gradeNightFade) return;
    post = controls;
    ++g_settingsRevision;
  }
}
