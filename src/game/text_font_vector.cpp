#include "game/text_font_vector.h"

#include <algorithm>
#include <cmath>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <imstb_truetype.h>

namespace omikron::game {

struct VectorFont::Impl {
  stbtt_fontinfo info{};
};

uint32_t cp1252ToUnicode(uint8_t c) {
  static constexpr uint16_t kHigh[32] = {0x20AC, 0,      0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0,      0x017D, 0,
                                         0,      0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0,      0x017E, 0x0178};
  if (c >= 0x80 && c < 0xA0) return kHigh[c - 0x80];
  return c;
}

VectorFont::~VectorFont() = default;

std::shared_ptr<const VectorFont> VectorFont::parse(std::span<const uint8_t> ttf) {
  std::shared_ptr<VectorFont> font(new VectorFont());
  font->data_.assign(ttf.begin(), ttf.end());
  font->impl_ = std::make_unique<Impl>();
  if (font->data_.size() < 12) return nullptr;
  const int offset = stbtt_GetFontOffsetForIndex(font->data_.data(), 0);
  if (offset < 0 || !stbtt_InitFont(&font->impl_->info, font->data_.data(), offset)) return nullptr;
  return font;
}

bool VectorFont::covers(uint8_t character) const {
  const uint32_t codepoint = cp1252ToUnicode(character);
  if (codepoint == 0) return false;
  const int glyph = stbtt_FindGlyphIndex(&impl_->info, static_cast<int>(codepoint));
  if (glyph == 0 || stbtt_IsGlyphEmpty(&impl_->info, glyph)) return false;
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  return stbtt_GetGlyphBox(&impl_->info, glyph, &x0, &y0, &x1, &y1) && x1 > x0 && y1 > y0;
}

bool VectorFont::inkBox(uint8_t character, int& x0, int& y0, int& x1, int& y1) const {
  if (!covers(character)) return false;
  const int glyph = stbtt_FindGlyphIndex(&impl_->info, static_cast<int>(cp1252ToUnicode(character)));
  return stbtt_GetGlyphBox(&impl_->info, glyph, &x0, &y0, &x1, &y1) != 0;
}

bool VectorFont::rasterize(uint8_t character, double unitsToPixels, int width, int height, std::vector<uint8_t>& out) const {
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  if (width <= 0 || height <= 0 || unitsToPixels <= 0 || !inkBox(character, x0, y0, x1, y1)) return false;
  const int glyph = stbtt_FindGlyphIndex(&impl_->info, static_cast<int>(cp1252ToUnicode(character)));
  const float s = static_cast<float>(unitsToPixels);
  // Centered ink edges at `left` / `top` (fractional box pixels). stb places the image at floor(x0 * s + shift): the
  // subpixel shift puts the ink edge at the same fraction, then the image is copied at a whole column / row.
  const float left = (static_cast<float>(width) - static_cast<float>(x1 - x0) * s) * 0.5f;
  const float top = (static_cast<float>(height) - static_cast<float>(y1 - y0) * s) * 0.5f;
  const auto fraction = [](float v) { return v - std::floor(v); };
  const float shiftX = fraction(left) - fraction(static_cast<float>(x0) * s), shiftY = fraction(top) - fraction(-static_cast<float>(y1) * s);
  int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
  stbtt_GetGlyphBitmapBoxSubpixel(&impl_->info, glyph, s, s, shiftX, shiftY, &ix0, &iy0, &ix1, &iy1);
  const int bw = ix1 - ix0, bh = iy1 - iy0;
  out.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0);
  if (bw <= 0 || bh <= 0) return true;
  std::vector<uint8_t> image(static_cast<size_t>(bw) * static_cast<size_t>(bh), 0);
  stbtt_MakeGlyphBitmapSubpixel(&impl_->info, image.data(), bw, bh, bw, s, s, shiftX, shiftY, glyph);
  // Ink starts in the image at (x0 * s + shift - ix0, -y1 * s + shift - iy0), within a pixel depending on stb's rounding.
  const int col = static_cast<int>(std::floor(left)) - static_cast<int>(std::floor(static_cast<float>(x0) * s + shiftX) - static_cast<float>(ix0));
  const int row = static_cast<int>(std::floor(top)) - static_cast<int>(std::floor(-static_cast<float>(y1) * s + shiftY) - static_cast<float>(iy0));
  for (int y = 0; y < bh; ++y) {
    const int ty = row + y;
    if (ty < 0 || ty >= height) continue;
    for (int x = 0; x < bw; ++x) {
      const int tx = col + x;
      if (tx < 0 || tx >= width) continue;
      out[static_cast<size_t>(ty) * static_cast<size_t>(width) + static_cast<size_t>(tx)] =
          static_cast<uint8_t>((image[static_cast<size_t>(y) * static_cast<size_t>(bw) + static_cast<size_t>(x)] * 31 + 127) / 255);  // coverage 0..255 -> intensity 0..31
    }
  }
  return true;
}

}  // namespace omikron::game
