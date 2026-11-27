#include "game/text_font.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <span>
#include <string>

#include "core/orig_addr.h"

namespace omikron::game {

// `g_abFontDescriptorTable` (0x4c7090); each entry's data pointer is filled by `LoadFonts`.
const std::array<FontMetrics, kFontCount> kFontTable = {{
    {'I', "MENUINTR", 2, 15, 36},
    {'M', "MENUSAVE", 1, 8, 17},
    {'D', "DIALOGUE", 1, 6, 17},
    {'R', "DIALSELE", -1, 6, 17},
    {'P', "PARCHEMI", 1, 6, 17},
    {'C', "COMPUTER", 0, 6, 14},
    {'S', "SNEAK", 1, 6, 20},
    {'J', "JOURNAL", 1, 6, 17},
    {'V', "VOIXOFF", 1, 6, 23},
    {'1', "GENERIC1", 2, 6, 12},
    {'2', "GENERIC2", 3, 6, 18},
    {'3', "GENERIC3", 3, 6, 24},
    {'L', "SMALL", 0, 6, 12},
}};

// `sprintf("fonts\%s.FNT", name)` for each of the 13 entries; in the original a descriptor left without data (never, while the 13
// files exist) would take the last file read.
Result<FontSet> FontSet::load(const GameFiles& files) {
  ORIG_ADDR(0x0043ffc0);  // LoadFonts
  std::vector<Entry> entries;
  for (const FontMetrics& metrics : kFontTable) {
    const auto bytes = files.read(std::string("FONTS/") + metrics.name + ".FNT");
    if (!bytes.ok()) return fail(bytes.error());
    auto parsed = formats::parseFnt(bytes.value());
    if (!parsed.ok()) return fail(std::string("Fonts: ") + metrics.name + ": " + parsed.error());
    entries.push_back({metrics, std::move(parsed.value())});
  }
  return FontSet(std::move(entries));
}

// Engine "Font Scaling" setting; no original counterpart.
double fontScaleForScreen(int width, int height) {
  if (width <= 0 || height <= 0) return 1.0;
  const double scale = std::min(static_cast<double>(width) / 640.0, static_cast<double>(height) / 480.0);
  return std::max(1.0, std::round(scale * 8.0) / 8.0);
}

namespace {

int scaled(int value, double scale) { return static_cast<int>(std::lround(value * scale)); }

// Bilinear resampling of 0..31 intensities (pixel centers mapped back to the source, edges extended) so edges stay soft.
std::vector<uint8_t> resampleGlyph(std::span<const uint8_t> src, int width, int height, int newWidth, int newHeight) {
  std::vector<uint8_t> out(static_cast<size_t>(newWidth) * static_cast<size_t>(newHeight));
  const auto at = [&](int x, int y) { return static_cast<double>(std::min<uint8_t>(src[static_cast<size_t>(std::clamp(y, 0, height - 1)) * static_cast<size_t>(width) + static_cast<size_t>(std::clamp(x, 0, width - 1))], 31)); };
  for (int y = 0; y < newHeight; ++y) {
    const double sy = (y + 0.5) * height / newHeight - 0.5;
    const int y0 = static_cast<int>(std::floor(sy));
    const double fy = sy - y0;
    for (int x = 0; x < newWidth; ++x) {
      const double sx = (x + 0.5) * width / newWidth - 0.5;
      const int x0 = static_cast<int>(std::floor(sx));
      const double fx = sx - x0;
      const double top = at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx;
      const double bottom = at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx;
      out[static_cast<size_t>(y) * static_cast<size_t>(newWidth) + static_cast<size_t>(x)] = static_cast<uint8_t>(std::lround(top * (1 - fy) + bottom * fy));
    }
  }
  return out;
}

// `vector`: outlines replacing the pixels of the glyphs they cover (null: resampling only).
FontSet::Entry scaleEntry(const FontSet::Entry& base, double scale, const VectorFont* vector, double unitsToPixels) {
  FontSet::Entry e;
  e.metrics = base.metrics;
  e.metrics.advance = static_cast<int16_t>(scaled(base.metrics.advance, scale));
  e.metrics.spaceWidth = static_cast<int16_t>(scaled(base.metrics.spaceWidth, scale));
  e.metrics.lineHeight = static_cast<int16_t>(scaled(base.metrics.lineHeight, scale));
  e.fnt.data.assign(256 * 8, 0);  // glyph table, then each glyph's pixels (a defined glyph's offset is never zero)
  for (size_t code = 0; code < 256; ++code) {
    const formats::FntGlyph& g = base.fnt.glyphs[code];
    if (!g.defined()) continue;
    formats::FntGlyph& out = e.fnt.glyphs[code];
    out.width = static_cast<int16_t>(std::max(1, scaled(g.width, scale)));
    out.height = static_cast<int16_t>(std::max(1, scaled(g.height, scale)));
    out.bearingY = static_cast<int16_t>(scaled(g.bearingY, scale));  // glyph BOTTOM relative to the (also scaled) baseline
    out.pixelOffset = static_cast<uint32_t>(e.fnt.data.size());
    std::vector<uint8_t> pixels;
    if (vector == nullptr || !vector->rasterize(static_cast<uint8_t>(code), unitsToPixels * scale, out.width, out.height, pixels))
      pixels = resampleGlyph(base.fnt.pixels(static_cast<uint8_t>(code)), g.width, g.height, out.width, out.height);
    e.fnt.data.insert(e.fnt.data.end(), pixels.begin(), pixels.end());
  }
  return e;
}

}  // namespace

void FontSet::setScale(double scale) {
  if (scale < 1.0) scale = 1.0;
  if (scale == scale_) return;
  scale_ = scale;
  rebuild();
}

void FontSet::setVectorFont(int code, std::shared_ptr<const VectorFont> font) {
  std::erase_if(vectors_, [&](const Vector& v) { return v.code == code; });
  if (font) {
    // Least squares of `.FNT` box size against outline ink size, widths and heights together: size = scale x ink + margin
    // (the bitmap's antialiased edge).
    double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (const Entry& e : base_) {
      if (static_cast<int>(static_cast<signed char>(e.metrics.code)) != code) continue;
      for (size_t c = 0; c < 256; ++c) {
        const formats::FntGlyph& g = e.fnt.glyphs[c];
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (!g.defined() || !font->inkBox(static_cast<uint8_t>(c), x0, y0, x1, y1)) continue;
        for (const auto& [ink, box] : {std::pair<double, double>{x1 - x0, g.width}, std::pair<double, double>{y1 - y0, g.height}}) {
          n += 1;
          sx += ink;
          sy += box;
          sxx += ink * ink;
          sxy += ink * box;
        }
      }
    }
    const double denominator = n * sxx - sx * sx;
    const double unitsToPixels = n >= 2 && denominator > 0 ? (n * sxy - sx * sy) / denominator : 0;
    if (unitsToPixels > 0) vectors_.push_back({code, std::move(font), unitsToPixels});
  }
  if (vectorOn_) rebuild();
}

double FontSet::vectorUnitsToPixels(int code) const {
  for (const Vector& v : vectors_) {
    if (v.code == code) return v.unitsToPixels;
  }
  return 0;
}

void FontSet::setVectorGlyphs(bool on) {
  if (on == vectorOn_) return;
  vectorOn_ = on;
  rebuild();
}

void FontSet::rebuild() {
  entries_.clear();
  for (const Entry& e : base_) {
    const Vector* vector = nullptr;
    if (vectorOn_) {
      for (const Vector& v : vectors_) {
        if (v.code == static_cast<int>(static_cast<signed char>(e.metrics.code))) vector = &v;
      }
    }
    entries_.push_back(scale_ == 1.0 && vector == nullptr ? e : scaleEntry(e, scale_, vector ? vector->font.get() : nullptr, vector ? vector->unitsToPixels : 0));
  }
}

// The `g_pCurrentFontDescriptor` cache has no visible effect (the search returns the same entry). Unknown code: table entry 0.
const FontSet::Entry& FontSet::find(int code) const {
  ORIG_ADDR(0x00440080);  // FindGlyphEntry
  for (const Entry& e : entries_) {
    if (static_cast<int>(static_cast<signed char>(e.metrics.code)) == code) return e;
  }
  return entries_.front();
}

int FontSet::glyphWidth(uint8_t character, int fontCode) const {
  ORIG_ADDR(0x0043e990);  // MeasureFontGlyphWidth
  const Entry& e = find(fontCode);
  const formats::FntGlyph& g = e.fnt.glyphs[character];
  return g.defined() ? g.width : e.metrics.spaceWidth;
}

// The original does not mask the character index (sane callers pass a byte).
int FontSet::glyphAdvance(int character, int fontCode) const {
  ORIG_ADDR(0x0043eef0);  // GetGlyphWidth
  const Entry& e = find(fontCode);
  const formats::FntGlyph& g = e.fnt.glyphs[static_cast<size_t>(character) & 0xFF];
  return (g.defined() ? g.width : e.metrics.spaceWidth) + e.metrics.advance;
}

int FontSet::stringWidth(std::string_view text, int fontCode) const {
  ORIG_ADDR(0x0043e9c0);  // MeasureStringPixelWidth
  const Entry& e = find(fontCode);
  int total = 0;
  for (const char c : text) {
    if (c == '\0') break;
    const formats::FntGlyph& g = e.fnt.glyphs[static_cast<uint8_t>(c)];
    total += (g.defined() ? g.width : e.metrics.spaceWidth) + e.metrics.advance;
  }
  return total;
}

// The shade table `g_wTextColorLut` has 32 entries (0x52f5b8 to 0x52f5f8). Not reproduced: surface locking, 16-bit conversion and
// blit queueing (`QueueTextBlitCommand`).
DrawTextResult drawTextString(const FontSet& fonts, const TextScreen& screen, TextSurface& surface, int x, int y, std::string_view text, uint8_t r, uint8_t g, uint8_t b, int fontCode,
                              const TextClip* clip) {
  ORIG_ADDR(0x0043ea10);  // DrawTextString
  DrawTextResult result;
  result.nextX = x;
  if (text.empty() || text.front() == '\0') return result;

  int clipLeft, clipTop, clipRight, clipBottom;
  if (!clip) {
    clipLeft = 0;
    clipTop = 0;
    clipRight = screen.width;
    clipBottom = screen.height;
  } else {
    clipLeft = clip->left;
    clipTop = clip->top;
    clipRight = clip->right;
    clipBottom = clip->bottom;
    if (screen.windowed) clipBottom += 2;
    if (screen.width <= clip->left || clip->right < 0 || screen.height <= clip->top || clipBottom < 0) return result;
    if (clip->left < 0) clipLeft = 0;
    if (screen.width <= clip->right) clipRight = screen.width - 1;
    if (clip->top < 0) clipTop = 0;
    if (screen.height <= clipBottom) clipBottom = screen.height - 1;
  }

  // Shade table: glyph intensity i (0..31) gives floor(i x channel / 31).
  std::array<uint32_t, 32> lut{};
  for (uint32_t i = 0; i < 32; ++i) lut[i] = TextSurface::pack(static_cast<uint8_t>(i * r / 31), static_cast<uint8_t>(i * g / 31), static_cast<uint8_t>(i * b / 31), 255);

  // Below 640 x 480: font 'L' and a baseline raised by 2.
  const FontSet::Entry& font = screen.lowResolution() ? fonts.find('L') : fonts.find(fontCode);
  const int baseline = screen.lowResolution() ? font.metrics.lineHeight - 2 : font.metrics.lineHeight;

  const auto glyphTop = [&](const formats::FntGlyph& glyph) { return glyph.bearingY + y + baseline - glyph.height; };

  // First pass: bounding box of the defined glyphs.
  int xMin = INT_MAX, yMin = INT_MAX, xMax = INT_MIN, yMax = INT_MIN;
  const std::string_view bytes = text.substr(0, text.find('\0'));
  {
    int cursor = x;
    for (const char c : bytes) {
      const formats::FntGlyph& glyph = font.fnt.glyphs[static_cast<uint8_t>(c)];
      int end;
      if (!glyph.defined()) {
        end = cursor + font.metrics.spaceWidth;
      } else {
        const int top = glyphTop(glyph);
        xMin = std::min(xMin, cursor);
        end = cursor + glyph.width;
        xMax = std::max(xMax, end);
        yMin = std::min(yMin, top);
        yMax = std::max(yMax, top + glyph.height);
      }
      cursor = end + font.metrics.advance;
    }
  }
  xMax = std::min(xMax, clipRight);
  yMax = std::min(yMax, clipBottom);
  xMin = std::max(xMin, clipLeft);
  yMin = std::max(yMin, clipTop);
  if (!(xMin < xMax && yMin < yMax)) return result;  // nothing to draw: `DrawTextString` then returns the original x

  // Clear the box (the surface is shared by all texts of the frame).
  const auto inSurface = [&](int px, int py) { return px >= 0 && px < surface.width && py >= 0 && py < surface.height; };
  for (int row = yMin; row < yMax; ++row) {
    for (int col = xMin; col < xMax; ++col) {
      if (inSurface(col, row)) surface.pixels[static_cast<size_t>(row) * static_cast<size_t>(surface.width) + static_cast<size_t>(col)] = 0;
    }
  }

  // Second pass: non-zero pixels, clipped per row and per pixel.
  int cursor = x;
  for (const char c : bytes) {
    const uint8_t code = static_cast<uint8_t>(c);
    const formats::FntGlyph& glyph = font.fnt.glyphs[code];
    int step;
    if (!glyph.defined()) {
      step = font.metrics.spaceWidth;
    } else {
      step = glyph.width;
      const std::span<const uint8_t> pixels = font.fnt.pixels(code);
      int row = glyphTop(glyph);
      for (int line = 0; line < glyph.height; ++line, ++row) {
        if (row < clipTop || row >= clipBottom) continue;
        for (int col = 0; col < glyph.width; ++col) {
          const int px = cursor + col;
          const uint8_t intensity = pixels[static_cast<size_t>(line) * static_cast<size_t>(glyph.width) + static_cast<size_t>(col)];
          if (px < clipLeft || px >= clipRight || intensity == 0 || !inSurface(px, row)) continue;
          // Deviation: an intensity past the 32 table entries (two bytes of SMALL's `!`, 125 and 133) reads beyond the table in
          // the original (meaningless value); clamped to 31 here.
          surface.pixels[static_cast<size_t>(row) * static_cast<size_t>(surface.width) + static_cast<size_t>(px)] = lut[std::min<uint8_t>(intensity, 31)];
        }
      }
    }
    cursor += step + font.metrics.advance;
  }
  result.nextX = cursor;
  result.blit = TextRect{xMin, yMin, xMax, yMax};
  return result;
}

}  // namespace omikron::game
