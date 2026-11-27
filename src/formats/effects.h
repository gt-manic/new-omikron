#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "core/result.h"

namespace omikron::formats {

// Projectile effect descriptor (0x28 bytes, `g_pEffectSlotDescriptors`) from `SCPTDATA\shoot2.sfx` (magic `5.0V`).
// A projectile finds its own by the first four characters of its weapon's object name (`FindEffectDescriptor`, 0x44eeb0).
struct EffectDescriptor {
  int32_t spawnId = 0;                 // +0x00: spawn effect (`SpawnEffectByDescriptorPointer`)
  int32_t trailId = 0;                 // +0x04: trail effect (`EmitProjectileTrailEffect`)
  int32_t impactId = 0;                // +0x08: impact effect (`TriggerProjectileImpactEffect`)
  uint32_t name = 0;                   // +0x0C: first four characters of the weapon name
  float growthDuration = 0;            // +0x14: `GetEffectGrowthDuration`
  float armingDelay = 0;               // +0x18: `GetEffectArmingDelay`
  std::array<float, 3> scaleRate = {};  // +0x1C: `GetEffectScaleGrowthRate`
};

struct EffectFile {
  std::vector<EffectDescriptor> descriptors;
};

// Descriptors only; the animation bank table and the effect table (visuals and sounds) are not read.
Result<EffectFile> parseEffectFile(std::span<const uint8_t> file);

}  // namespace omikron::formats
