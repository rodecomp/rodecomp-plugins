#include "ColorLut.h"

#include "LutMath.h"
#include "Settings.h"

#include <algorithm>
#include <cmath>

namespace enhanced {
  namespace {
    using namespace lut;

    Color Gamma(const Color& c, float gamma) {
      return {std::pow(std::max(c.r, 0.0f), gamma), std::pow(std::max(c.g, 0.0f), gamma), std::pow(std::max(c.b, 0.0f), gamma)};
    }

    Color WeatherLook(Color c, Weather weather) {
      switch (weather) {
        case Weather::Sunny:
          c = Scale(c, {1.06f, 1.02f, 0.94f});
          c = Saturation(c, 1.15f);
          c = Contrast(c, 0.15f);
          return Gamma(c, 0.95f);
        case Weather::Sunrise:
          return Contrast(Gamma(SplitTone(c, {0.40f, 0.42f, 0.58f}, {0.74f, 0.58f, 0.46f}, 0.45f), 1.04f), 0.18f);
        case Weather::Sunset:
          return Contrast(SplitTone(c, {0.44f, 0.35f, 0.55f}, {0.86f, 0.53f, 0.31f}, 0.65f), 0.16f);
        case Weather::Snow:
          return Lift(Scale(Saturation(c, 0.77f), {0.91f, 0.98f, 1.06f}), 0.05f);
        case Weather::Overcast:
          c = Saturation(c, 0.7f);
          c = Scale(c, {0.94f, 0.96f, 1.0f});
          return Lift(Contrast(c, -0.1f), 0.04f);
        case Weather::Fog:
          c = Saturation(c, 0.6f);
          return Lift(Contrast(c, -0.25f), 0.12f);
        case Weather::Rain:
          c = Saturation(c, 0.65f);
          c = Scale(c, {0.82f, 0.88f, 0.95f});
          return Contrast(c, 0.1f);
        case Weather::Night:
          c = Saturation(c, 0.45f);
          c = Scale(c, {0.45f, 0.55f, 0.85f});
          return Gamma(c, 1.25f);
        case Weather::Moonlight:
          c = Saturation(c, 0.35f);
          c = Scale(c, {0.6f, 0.72f, 1.0f});
          c = Gamma(c, 1.12f);
          return Contrast(c, 0.12f);
        default:
          return c;
      }
    }
  }

  void BuildLut(Lut which, const Settings& settings, std::uint32_t* texels) {
    if (which == Lut::Weather) {
      lut::Fill(texels, settings.weatherStrength, [weather = settings.weather](lut::Color c) { return WeatherLook(c, weather); });
    } else if (const GradeLutBuilder build = g_buildGrade) {
      build(settings.grade, settings.gradeStrength, texels);
    } else {
      // The provider has left (GraphicsCore_RemoveAll) while the grade fades out.
      lut::Fill(texels, 0.0f, [](lut::Color c) { return c; });
    }
  }
}
