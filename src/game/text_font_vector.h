#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace omikron::game {

// TrueType font that redraws the glyphs of a `.FNT` font (engine setting "Vector Rune Font", not in the original).
// `FONTS\OMIKRON.TTF`, unused by the game, is the source of `MENUINTR.FNT` (code 'I'): the bitmap is the TTF rasterized
// at about 41 pixels per em. `SNEAK.FNT` (code 'S') is the same alphabet, smaller and partly redrawn. Only the outlines
// are used: each glyph is rasterized at one scale for the whole font (see `FontSet::setVectorFont`) and centered in the
// `.FNT` glyph box, so metrics and layout stay the original's. Rasterized with `stb_truetype` (imgui's `imstb_truetype.h`),
// antialiased, no hinting.
class VectorFont {
 public:
  // Keeps a copy of the bytes; null if the data is not a readable TrueType font.
  static std::shared_ptr<const VectorFont> parse(std::span<const uint8_t> ttf);
  ~VectorFont();

  // Ink box of the glyph for CP1252 byte `character`, in font units, y up; false if missing or empty.
  bool inkBox(uint8_t character, int& x0, int& y0, int& x1, int& y1) const;
  // Glyph rasterized at `unitsToPixels`, ink centered in a `width` x `height` box (overflow clipped), intensities 0..31
  // as in a `.FNT`. False if the font lacks the character: the caller keeps the `.FNT` glyph.
  bool rasterize(uint8_t character, double unitsToPixels, int width, int height, std::vector<uint8_t>& out) const;
  // True if the character has a non-empty glyph.
  bool covers(uint8_t character) const;

 private:
  VectorFont() = default;
  struct Impl;
  std::vector<uint8_t> data_;
  std::unique_ptr<Impl> impl_;
};

// CP1252 byte to Unicode code point; the five unassigned codes in 0x80..0x9F give 0.
uint32_t cp1252ToUnicode(uint8_t character);

}  // namespace omikron::game
