#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace omikron::render {

// An area's colors at the current game time (`UpdateAreaSlotObjectColors`, called every frame by `RenderGameFrame`).
struct AreaColors {
  uint32_t fog = 0;         // scene+0x150: clear and fog color, 0x00BBGGRR (red in the low byte; `FOGCOLOR` gets it byte-swapped)
  uint32_t colorMin = 0;    // scene+0x1A0: gray v as 0x00vvvvvv (`renderByte` 1 areas only)
  uint32_t colorMax = 0;    // scene+0x1A4: gray v + 127
  bool hasColorBounds = false;
};

// Game time (`g_dwGameTimeMilliseconds`) splits into "hours" of 3,600,000 units and quarters of 900,000. The fog color is lerped
// byte by byte (`lo + ftol((hi - lo) x fraction)`) from `dayColors[quarter]` to `dayColors[(quarter + 1) & 3]`. For `renderByte` 1
// areas, gray v follows a wave: 64 + f, 128 - f, 64 - f, f per quarter (f = elapsed x 64 / quarter, integer); the max is v - 129 as a byte.
AreaColors areaColors(const std::array<uint32_t, 4>& dayColors, int renderByte, uint32_t gameTimeMs);

// Index of the loaded scene whose color (+0x150) clears the frame (`g_dwCurrentClearColor`): the one whose area follows the day
// cycle (`renderByte` 1), or the active scene when none or both do. So an interior opening on the street clears to the street's
// fog, which its distant buildings fade into. `dayCycle` has one entry per loaded scene.
size_t clearColorScene(std::span<const bool> dayCycle, size_t activeScene);

// Camera underwater (`g_nCameraAudioSwitchState == 1`): every scene's clear color becomes `g_dwUnderwaterClearColor` (0x4c2c30) and
// its far distance `g_flUnderwaterClipDistance` (0x4c2c34, 15 m). The `renderByte` 1 grays still follow the time.
constexpr uint32_t kUnderwaterClearColor = 0x00405028;  // 0x00BBGGRR: R = 0x28, G = 0x50, B = 0x40
constexpr float kUnderwaterClipDistance = 590.55121f;

constexpr uint32_t kGameTimeUnitsPerHour = 3600000, kAreaColorCycleQuarter = 900000, kDayCycleAmplitude = 128;

}  // namespace omikron::render
