#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "core/game_files.h"
#include "core/result.h"
#include "formats/fnt.h"
#include "game/text_font_vector.h"

namespace omikron::game {

// Game fonts (`g_abFontDescriptorTable` 0x4c7090, 13 entries of 0x14 bytes): the letter code (the byte texts and render parameters
// call "font"), the `FONTS\<name>.FNT` file name and the three metrics the file has no room for.
struct FontMetrics {
  uint8_t code;          // +0x00: 'I', 'M', 'D', 'R', 'P', 'C', 'S', 'J', 'V', '1', '2', '3', 'L'
  const char* name;      // +0x04
  int16_t advance;       // +0x08: spacing added after each character (-1 for DIALSELE)
  int16_t spaceWidth;    // +0x0A: width of a character without glyph (space)
  int16_t lineHeight;    // +0x0C: line height; baseline at y + lineHeight (-2 below 640 x 480)
};

inline constexpr size_t kFontCount = 13;
extern const std::array<FontMetrics, kFontCount> kFontTable;

// The screen `DrawTextString` and `FormatTextString` depend on: its resolution (`g_dwScreenResolution` 0x90e18c, width in the low
// word, height in the high word) and the display mode (`GetDisplayMode`: the windowed setting).
struct TextScreen {
  int width = 1280;
  int height = 720;
  bool windowed = false;
  // Below 640 x 480 the engine replaces every font with 'L' (SMALL) and raises the baseline by 2.
  bool lowResolution() const { return width < 0x280 || height < 0x1E0; }
};

// Loaded fonts (`LoadFonts` 0x43ffc0) and their metrics.
class FontSet {
 public:
  struct Entry {
    FontMetrics metrics;
    formats::Fnt fnt;
  };

  // Loads the 13 `FONTS\<name>.FNT` files.
  static Result<FontSet> load(const GameFiles& files);
  // For tests: ready-made entries (the first is the default font).
  explicit FontSet(std::vector<Entry> entries) : base_(entries), entries_(std::move(entries)) {}

  // Font enlargement (engine "Font Scaling" setting, not in the original): every entry served by `find` (metrics, glyph records,
  // pixels) is the original's multiplied by `scale` and resampled (nearest rounding, at least 1 pixel per glyph); 1 or less gives
  // the original fonts exactly. Callers keep their `const FontSet*`: entries are rebuilt in place, only when the factor changes.
  void setScale(double scale);
  double scale() const { return scale_; }
  // TrueType outlines for a font (engine "Vector Rune Font" setting: `OMIKRON.TTF` for code 'I'): `setVectorFont` binds them to the
  // code, `setVectorGlyphs` turns them on or off. When on, each glyph the font covers is rasterized from its outlines, centered in
  // the (scaled) box the `.FNT` gives it, instead of a bilinear enlargement; metrics are unchanged. Characters missing from the TTF
  // keep the `.FNT` glyph. The outline scale is ONE for the whole font so strokes keep their thickness: `setVectorFont` derives it
  // from the `.FNT` glyphs (least-squares line box size = scale x ink size + margin, over widths and heights of covered glyphs).
  void setVectorFont(int code, std::shared_ptr<const VectorFont> font);
  // Scale (pixels per font unit, at scale 1) derived for the outlines of `code`; 0 without outlines.
  double vectorUnitsToPixels(int code) const;
  void setVectorGlyphs(bool on);
  bool vectorGlyphs() const { return vectorOn_; }

  // `FindGlyphEntry` (0x440080): the entry for `code`; an unknown font gives the FIRST table entry (MENUINTR), no error.
  const Entry& find(int code) const;

  // `MeasureFontGlyphWidth` (0x43e990): glyph width (or `spaceWidth` if undefined), without spacing.
  int glyphWidth(uint8_t character, int fontCode) const;
  // `GetGlyphWidth` (0x43eef0): layout step of the character: glyph width (or `spaceWidth`) + `advance`.
  int glyphAdvance(int character, int fontCode) const;
  // `MeasureStringPixelWidth` (0x43e9c0): sum of steps up to the null byte (or the end of the view).
  int stringWidth(std::string_view text, int fontCode) const;

  const std::vector<Entry>& entries() const { return entries_; }

 private:
  std::vector<Entry> base_;     // original fonts, never modified
  std::vector<Entry> entries_;  // served fonts: `base_` at `scale_`, vector glyphs if `vectorOn_`
  double scale_ = 1.0;
  struct Vector {
    int code;
    std::shared_ptr<const VectorFont> font;
    double unitsToPixels;
  };
  std::vector<Vector> vectors_;  // outlines per font code
  bool vectorOn_ = false;
  void rebuild();
};

// Font scale for a screen: fonts are drawn for 640 x 480 (UI boxes use that space), so `min(width / 640, height / 480)` to keep
// glyph proportions, at least 1 (below 640 x 480 the engine switches to font `'L'`, see `TextScreen::lowResolution`). Rounded to
// the nearest eighth so a freely sized window does not rebuild the fonts at every pixel.
double fontScaleForScreen(int width, int height);

// Text surface (`g_pTextSurface`: a screen-sized layer, cleared where `DrawTextString` writes). Each pixel is 8-bit RGBA, alpha 0 =
// transparent (the original stores 16-bit colors with 0 as color key; `ConvertRgbToSurfaceColor` is the renderer's job).
struct TextSurface {
  int width = 0, height = 0;
  std::vector<uint32_t> pixels;  // 0xAABBGGRR
  TextSurface() = default;
  TextSurface(int w, int h) : width(w), height(h), pixels(static_cast<size_t>(w) * static_cast<size_t>(h), 0) {}
  static uint32_t pack(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { return uint32_t{r} | uint32_t{g} << 8 | uint32_t{b} << 16 | uint32_t{a} << 24; }
};

// Clip rectangle of `ConfigureTextRenderer` (0x43f180; `g_nTextRenderX`, `g_nTextCursorY`, `g_pTextRenderFont`, `g_nTextOriginY`):
// left, top, right and bottom.
struct TextClip {
  int left = 0, top = 0, right = 0, bottom = 0;
};

struct TextRect {
  int left = 0, top = 0, right = 0, bottom = 0;  // [left, right) x [top, bottom)
};

struct DrawTextResult {
  int nextX = 0;                 // `DrawTextString`'s return value: x after the last character (x unchanged for an empty string)
  std::optional<TextRect> blit;  // area cleared then written, which the original passes to `QueueTextBlitCommand`; absent if nothing is drawn
};

// `DrawTextString` (0x43ea10): draws `text` (CP1252 bytes) at (x, y) in color (r, g, b). Without `clip`, clipping is the whole
// screen (right = width, bottom = height); with one (called by `FormatTextString`), it is bounded to the screen (right <= width - 1,
// bottom <= height - 1, +2 at the bottom in windowed mode) and a string entirely off screen is not drawn. Glyph intensity goes
// from 0 (transparent) to 31; intensity i gives floor(i x channel / 31). The (clipped) glyph bounding box is cleared first, then
// non-zero pixels are written.
DrawTextResult drawTextString(const FontSet& fonts, const TextScreen& screen, TextSurface& surface, int x, int y, std::string_view text, uint8_t r, uint8_t g, uint8_t b, int fontCode,
                              const TextClip* clip = nullptr);

}  // namespace omikron::game
