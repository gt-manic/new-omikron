#include "formats/effects.h"

#include <cstring>

namespace omikron::formats {

namespace {

constexpr uint32_t kMagic = 0x56302e35;
constexpr size_t kDescriptorSize = 0x28;

}  // namespace

// `ParseEffectFile` (0x44edf0). Layout: magic, byte n (descriptor count), n x 0x28 bytes, then the animation bank
// count (0x2C bytes each) and the effect table (0x50 bytes each).
Result<EffectFile> parseEffectFile(std::span<const uint8_t> file) {
  if (file.size() < 8) return fail("SFX: file too short");
  uint32_t magic = 0;
  std::memcpy(&magic, file.data(), 4);
  if (magic != kMagic) return fail("SFX: unexpected magic");
  const size_t count = file[4];
  if (8 + count * kDescriptorSize > file.size()) return fail("SFX: descriptors outside the file");
  EffectFile out;
  out.descriptors.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    const uint8_t* d = file.data() + 8 + i * kDescriptorSize;
    EffectDescriptor e;
    std::memcpy(&e.spawnId, d, 4);
    std::memcpy(&e.trailId, d + 4, 4);
    std::memcpy(&e.impactId, d + 8, 4);
    std::memcpy(&e.name, d + 0xC, 4);
    std::memcpy(&e.growthDuration, d + 0x14, 4);
    std::memcpy(&e.armingDelay, d + 0x18, 4);
    std::memcpy(e.scaleRate.data(), d + 0x1C, 12);
    out.descriptors.push_back(e);
  }
  return out;
}

}  // namespace omikron::formats
