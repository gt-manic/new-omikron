#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "core/result.h"

namespace omikron::formats {

// `FONTS\<name>.FNT` font: 256 glyph records of 8 bytes indexed by the CP1252 byte, then the pixels. `LoadFonts`
// (0x43ffc0) keeps the whole file; records are read on use by `DrawTextString` (0x43ea10), `MeasureFontGlyphWidth`
// (0x43e990), `MeasureStringPixelWidth` (0x43e9c0) and `GetGlyphWidth` (0x43eef0).
//
// A glyph is defined when the first word of its record is non-zero (the only field the engine tests); otherwise the
// character is a space of width `FontMetrics::spaceWidth`. In the game fonts, codes 0 to 32 are the only empty ones.
struct FntGlyph {
  uint32_t pixelOffset = 0;  // +0x00 u16 x 8: pixel offset in the file (0: undefined glyph)
  int16_t bearingY = 0;      // +0x02: glyph BOTTOM relative to baseline y + `FontMetrics::lineHeight`, downwards (negative = above;
                             // DIALOGUE: `A` -2, `g` -1, `-` -7); top = bottom - height
  int16_t width = 0;         // +0x04: pixels, also the pixel row stride
  int16_t height = 0;        // +0x06: pixels
  bool defined() const { return pixelOffset != 0; }
};

struct Fnt {
  std::array<FntGlyph, 256> glyphs = {};
  std::vector<uint8_t> data;  // the whole file

  // width x height bytes, top-down: intensities 0 (transparent) to 31; empty if undefined.
  std::span<const uint8_t> pixels(uint8_t code) const;
};

// Deviation: the original checks nothing; a file shorter than its table, or a defined glyph with a non-positive size
// or pixels outside the file, fails here.
Result<Fnt> parseFnt(std::span<const uint8_t> file);

}  // namespace omikron::formats
