#pragma once

#include <cstddef>
#include <cstring>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

class CGameMode;

namespace preview {
  // Optional C export, resolved only on an initialized plugin. Call on the game thread with a ready
  // scene and camera. Keys are case-sensitive, borrowed for this call. reset ignores key and value
  // and restores the plugin's entire initial snapshot. False means not applied (restart if needed).
  // No persistence, DLL imports or GameControl process required.
  using Setting = bool (*)(CGameMode* game, const char* key, int value, bool reset);
  inline constexpr char kSettingExport[] = "PreviewSettingV1";

  // V1 carries only integers (including booleans 0/1). Inclusive ranges, in panel units:
  // Grass: Grass, Flowers, Thin (bool); GrassAmount 0..100; Distance 16..96.
  // EnhancedWater: Foam, Ripples, Refraction, Reflections, Caustics, Glints, Wakes, Floating,
  //                SeaPlants 0..200.
  // TorchFire: Flame (bool), FlameBrightness, Glow 0..200, Flicker 0..100. Light needs a reload.
  // Zoom: Distance 100..2400 (whole camera units).
  // HealthBars: PlayerWidth 4..255; PlayerHeight, NormalWidth, NormalHeight, MiniBossWidth,
  //             MiniBossHeight, BossWidth, BossHeight 3..255.
  // RealTimeShadows: Shadows 0..100, ShadowSoftness 0..200, NormalRadius 0..150 (integer
  //                  percentages of the manifest floats); Verify (bool). Requires shadows at startup.
  // Atmosphere: VolumetricLighting, DistanceHaze, HeightHaze, Mist 0..100.
  // StableModelDepth: SeparateModels (bool); Spacing 1..20000 (hundred-thousandths).
  // DamageDigits: Style, HitStyle..HealStyle (choice index); Size, Spacing, Weight, Slant, Outline, Gloss, Impact
  //               (x100); Depth 0..12; Gleam, Burst (bool); colours 0xRRGGBB or -1 for the default;
  //               <Kind>Gradient its item count, then <Kind>Gradient.<i> each colour.

  // In a preview even an initially disabled setting may need its hooks later.
  inline bool Interactive() {
    return GetEnvironmentVariableA("RO_PREVIEW_PARENT", nullptr, 0) &&
           GetEnvironmentVariableA("RO_PREVIEW_REPLAY", nullptr, 0);
  }

  // Providers reuse their own panel's ranges, setters and trailing restore action. The panel
  // descriptors stay private to the DLL; no C++ types cross the ABI.
  template<class Control, std::size_t N>
  bool Apply(const char* const (&keys)[N], const Control (&controls)[N + 1], CGameMode* game,
             const char* key, int value, bool reset) {
    if (!game) return false;
    if (reset) {
      controls[N].apply(*game, 0);
      return true;
    }
    if (!key) return false;
    for (std::size_t i = 0; i < N; ++i) {
      if (std::strcmp(keys[i], key) != 0) continue;
      const auto& control = controls[i];
      if (value < control.minimum || value > control.maximum) return false;
      control.apply(*game, value);
      return true;
    }
    return false;
  }
}
