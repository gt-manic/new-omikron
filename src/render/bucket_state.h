#pragma once

#include <cstdint>

namespace omikron::render {

// Direct3D states of a render bucket, as set by `SubmitGeometryBatch` (0x460b80).
enum class BlendMode : uint8_t {
  Opaque,       // ONE / ZERO
  Alpha,        // SRCALPHA / INVSRCALPHA
  Additive,     // ONE / ONE
  Subtractive,  // ZERO / INVSRCCOLOR
};

struct BucketState {
  BlendMode blend = BlendMode::Opaque;
  bool depthWrite = true;      // ZWRITEENABLE
  bool alphaTest = false;      // color-keyed texture: texels with alpha 0 are rejected (ALPHAFUNC NOTEQUAL 0)
  bool textureAlpha = false;   // ALPHAOP = MODULATE (alpha = texture x diffuse); otherwise SELECTARG2 (alpha = diffuse)
  bool fog = false;            // FOGENABLE (linear table fog, in W)
  float fogScale = 1.0f;       // fog distances are doubled for bucket 0x800
  bool secondTexture = false;  // bit 0x40: environment texture (the sky), FVF 0x2C4
};

// `textures16Bit`: textures are 16-bit ARGB (global 0x0053ADE4 != 0; the usual case, devices offer no 8-bit paletted format).
constexpr BucketState bucketState(uint32_t flags, bool textures16Bit = true, bool tableFog = true) {
  BucketState s;
  const bool transparent = (flags & 0x2000) != 0;
  const bool keyed = (flags & 0x400) != 0 && textures16Bit;
  s.alphaTest = keyed;
  s.textureAlpha = keyed;
  if (transparent) {
    s.depthWrite = false;
    s.blend = (flags & 0x100) ? BlendMode::Additive : (flags & 0x200) ? BlendMode::Subtractive : BlendMode::Alpha;
  } else if ((flags & 0x1800) != 0 && (flags & 0x80) == 0) {
    s.blend = BlendMode::Alpha;  // distance fade ("half-tone"), Z written
  }
  s.fog = tableFog && (flags & 0x2080) == 0;
  s.fogScale = (flags & 0x800) ? 2.0f : 1.0f;
  s.secondTexture = (flags & 0x40) != 0;
  return s;
}

}  // namespace omikron::render
