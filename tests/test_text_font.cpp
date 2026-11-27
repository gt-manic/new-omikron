#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/fnt.h"
#include "game/text_font.h"
#include "game/text_layout.h"

using namespace omikron;
using namespace omikron::formats;
using namespace omikron::game;

namespace {

struct GlyphSpec {
  uint8_t code;
  int16_t bearing;
  int16_t width, height;
  std::vector<uint8_t> pixels;
};

// A `.FNT`: the 256-record table, then each glyph's pixels, 8-byte aligned.
std::vector<uint8_t> makeFnt(const std::vector<GlyphSpec>& glyphs) {
  std::vector<uint8_t> b(0x800, 0);
  for (const GlyphSpec& g : glyphs) {
    while (b.size() % 8 != 0) b.push_back(0);
    const uint16_t offset = static_cast<uint16_t>(b.size() / 8);
    std::memcpy(&b[g.code * 8], &offset, 2);
    std::memcpy(&b[g.code * 8 + 2], &g.bearing, 2);
    std::memcpy(&b[g.code * 8 + 4], &g.width, 2);
    std::memcpy(&b[g.code * 8 + 6], &g.height, 2);
    b.insert(b.end(), g.pixels.begin(), g.pixels.end());
  }
  return b;
}

Fnt parsed(const std::vector<GlyphSpec>& glyphs) {
  auto r = parseFnt(makeFnt(glyphs));
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error()));
  return std::move(r.value());
}

// Two fonts: 'D' (line 10, spacing 1, space 4) and 'L' (line 6, no spacing, space 2), each with an 'A' glyph.
FontSet makeFonts() {
  std::vector<FontSet::Entry> entries;
  entries.push_back({FontMetrics{'D', "TEST", 1, 4, 10}, parsed({{'A', -1, 3, 2, {31, 0, 16, 0, 31, 0}}, {'B', 0, 1, 1, {8}}})});
  entries.push_back({FontMetrics{'L', "LOW", 0, 2, 6}, parsed({{'A', 0, 2, 1, {31, 31}}})});
  return FontSet(std::move(entries));
}

uint32_t px(const TextSurface& s, int x, int y) { return s.pixels[static_cast<size_t>(y) * static_cast<size_t>(s.width) + static_cast<size_t>(x)]; }
uint32_t rgba(uint8_t r, uint8_t g, uint8_t b) { return TextSurface::pack(r, g, b, 255); }

}  // namespace

TEST_CASE("FNT: glyph table, pixels and rejections") {
  const Fnt fnt = parsed({{'A', -1, 3, 2, {1, 2, 3, 4, 5, 6}}, {'z', 4, 2, 2, {7, 8, 9, 10}}});
  CHECK(fnt.glyphs['A'].defined());
  CHECK(fnt.glyphs['A'].width == 3);
  CHECK(fnt.glyphs['A'].height == 2);
  CHECK(fnt.glyphs['A'].bearingY == -1);
  CHECK(fnt.glyphs['A'].pixelOffset == 0x800);
  CHECK_FALSE(fnt.glyphs['B'].defined());
  CHECK(fnt.pixels('B').empty());
  const auto a = fnt.pixels('A');
  REQUIRE(a.size() == 6);
  CHECK(a[5] == 6);
  CHECK(fnt.pixels('z')[0] == 7);

  SUBCASE("file shorter than the table") { CHECK_FALSE(parseFnt(std::vector<uint8_t>(0x7FF, 0)).ok()); }
  SUBCASE("pixels outside the file") {
    auto b = makeFnt({{'A', 0, 3, 2, {1, 2, 3, 4, 5, 6}}});
    b.resize(b.size() - 1);
    CHECK_FALSE(parseFnt(b).ok());
  }
  SUBCASE("non-positive size") {
    auto b = makeFnt({{'A', 0, 3, 2, {1, 2, 3, 4, 5, 6}}});
    const int16_t zero = 0;
    std::memcpy(&b['A' * 8 + 6], &zero, 2);
    CHECK_FALSE(parseFnt(b).ok());
  }
  SUBCASE("pixels inside the table") {
    auto b = makeFnt({{'A', 0, 3, 2, {1, 2, 3, 4, 5, 6}}});
    const uint16_t inside = 0x10;
    std::memcpy(&b['A' * 8], &inside, 2);
    CHECK_FALSE(parseFnt(b).ok());
  }
}

TEST_CASE("Fonts: the 13-descriptor table read from Runtime.exe") {
  CHECK(kFontTable.size() == 13);
  const char codes[] = "IMDRPCSJV123L";
  for (size_t i = 0; i < kFontTable.size(); ++i) CHECK(kFontTable[i].code == static_cast<uint8_t>(codes[i]));
  CHECK(std::string(kFontTable[0].name) == "MENUINTR");
  CHECK(kFontTable[3].advance == -1);  // DIALSELE: 0xFFFF read as a signed word
  CHECK(kFontTable[0].lineHeight == 36);
  CHECK(kFontTable[12].lineHeight == 12);
}

TEST_CASE("Fonts: FindGlyphEntry and width measurements") {
  const FontSet fonts = makeFonts();
  CHECK(fonts.find('D').metrics.code == 'D');
  CHECK(fonts.find('L').metrics.code == 'L');
  CHECK(fonts.find('Z').metrics.code == 'D');  // unknown: the first entry, no error

  CHECK(fonts.glyphWidth('A', 'D') == 3);
  CHECK(fonts.glyphWidth(' ', 'D') == 4);  // undefined: the space width
  CHECK(fonts.glyphAdvance('A', 'D') == 3 + 1);
  CHECK(fonts.glyphAdvance(' ', 'D') == 4 + 1);
  CHECK(fonts.glyphAdvance('A', 'L') == 2 + 0);
  // 'A' (3 + 1), ' ' (4 + 1), 'B' (1 + 1), then the null byte stops.
  CHECK(fonts.stringWidth(std::string_view("A B\0A", 5), 'D') == 4 + 5 + 2);
  CHECK(fonts.stringWidth("", 'D') == 0);
}

TEST_CASE("DrawTextString: geometry, color and returned rectangle") {
  const FontSet fonts = makeFonts();
  const TextScreen screen;  // 1280 x 720
  TextSurface surface(screen.width, screen.height);

  // 'A': baseline at y + 10, bottom = baseline - 1, height 2 -> rows 27 and 28 for y = 20.
  const auto r = drawTextString(fonts, screen, surface, 10, 20, "A", 255, 0, 0, 'D');
  CHECK(r.nextX == 10 + 3 + 1);
  REQUIRE(r.blit.has_value());
  CHECK(r.blit->left == 10);
  CHECK(r.blit->top == 27);
  CHECK(r.blit->right == 13);
  CHECK(r.blit->bottom == 29);
  CHECK(px(surface, 10, 27) == rgba(255, 0, 0));
  CHECK(px(surface, 11, 27) == 0);                     // intensity 0: transparent
  CHECK(px(surface, 12, 27) == rgba(255 * 16 / 31, 0, 0));  // 131
  CHECK(px(surface, 11, 28) == rgba(255, 0, 0));
  CHECK(px(surface, 10, 26) == 0);

  SUBCASE("color is floor(i x channel / 31) per channel") {
    TextSurface s(screen.width, screen.height);
    drawTextString(fonts, screen, s, 0, 0, "B", 100, 200, 30, 'D');
    CHECK(px(s, 0, 9) == rgba(100 * 8 / 31, 200 * 8 / 31, 30 * 8 / 31));  // 'B': bottom = 10 + 0 -> one row at y = 9
  }
  SUBCASE("a space advances without drawing, a second glyph follows") {
    TextSurface s(screen.width, screen.height);
    const auto two = drawTextString(fonts, screen, s, 10, 20, "A A", 255, 255, 255, 'D');
    CHECK(two.nextX == 10 + 4 + 5 + 4);
    CHECK(two.blit->left == 10);
    CHECK(two.blit->right == 19 + 3);
    CHECK(px(s, 19, 27) == rgba(255, 255, 255));
    CHECK(px(s, 15, 27) == 0);
  }
  SUBCASE("the bounding rectangle is cleared, the rest of the surface is not") {
    TextSurface s(screen.width, screen.height);
    s.pixels.assign(s.pixels.size(), 0x01020304u);
    drawTextString(fonts, screen, s, 10, 20, "A", 255, 0, 0, 'D');
    CHECK(px(s, 11, 27) == 0);           // inside the rectangle, intensity 0: cleared
    CHECK(px(s, 9, 27) == 0x01020304u);  // outside
    CHECK(px(s, 10, 29) == 0x01020304u);
    CHECK(px(s, 13, 28) == 0x01020304u);
  }
  SUBCASE("nothing to draw: the starting x is returned") {
    TextSurface s(screen.width, screen.height);
    const auto blank = drawTextString(fonts, screen, s, 10, 20, "   ", 255, 0, 0, 'D');
    CHECK(blank.nextX == 10);
    CHECK_FALSE(blank.blit.has_value());
    CHECK(drawTextString(fonts, screen, s, 10, 20, "", 255, 0, 0, 'D').nextX == 10);
    const TextClip beyond{2000, 0, 2100, 100};  // left >= screen width
    CHECK_FALSE(drawTextString(fonts, screen, s, 10, 20, "A", 255, 0, 0, 'D', &beyond).blit.has_value());
  }
}

TEST_CASE("DrawTextString: clipping, windowed mode and low resolution") {
  const FontSet fonts = makeFonts();
  TextScreen screen;

  SUBCASE("clip rectangle: pixels and rows outside it are not written") {
    TextSurface s(screen.width, screen.height);
    const TextClip clip{12, 0, 100, 100};
    const auto r = drawTextString(fonts, screen, s, 10, 20, "A", 255, 0, 0, 'D', &clip);
    REQUIRE(r.blit.has_value());
    CHECK(r.blit->left == 12);
    CHECK(px(s, 10, 27) == 0);
    CHECK(px(s, 11, 28) == 0);
    CHECK(px(s, 12, 27) == rgba(255 * 16 / 31, 0, 0));
    CHECK(r.nextX == 14);  // the advance does not depend on clipping
  }
  SUBCASE("the rectangle bottom is exclusive, +2 in windowed mode") {
    const TextClip clip{0, 0, 100, 28};  // rows < 28: only row 27
    TextSurface s(screen.width, screen.height);
    const auto r = drawTextString(fonts, screen, s, 10, 20, "A", 255, 0, 0, 'D', &clip);
    CHECK(r.blit->bottom == 28);
    CHECK(px(s, 11, 28) == 0);
    screen.windowed = true;
    TextSurface w(screen.width, screen.height);
    const auto r2 = drawTextString(fonts, screen, w, 10, 20, "A", 255, 0, 0, 'D', &clip);
    CHECK(r2.blit->bottom == 29);
    CHECK(px(w, 11, 28) == rgba(255, 0, 0));
  }
  SUBCASE("an off-screen rectangle draws nothing") {
    TextSurface s(screen.width, screen.height);
    const TextClip left{0, 0, -1, 100};   // right < 0
    const TextClip below{0, 800, 100, 900};  // top >= screen height
    CHECK_FALSE(drawTextString(fonts, screen, s, 10, 20, "A", 255, 0, 0, 'D', &left).blit.has_value());
    CHECK_FALSE(drawTextString(fonts, screen, s, 10, 20, "A", 255, 0, 0, 'D', &below).blit.has_value());
  }
  SUBCASE("without a rectangle the whole screen bounds drawing: x = width is not written") {
    TextSurface s(screen.width, screen.height);
    const auto r = drawTextString(fonts, screen, s, 1279, 20, "A", 255, 0, 0, 'D');
    REQUIRE(r.blit.has_value());
    CHECK(r.blit->right == 1280);
    CHECK(px(s, 1279, 27) == rgba(255, 0, 0));
  }
  SUBCASE("below 640 x 480: font 'L' replaces any font, the baseline moves up by 2") {
    screen.width = 320;
    screen.height = 240;
    TextSurface s(screen.width, screen.height);
    const auto r = drawTextString(fonts, screen, s, 5, 5, "A", 0, 255, 0, 'D');
    CHECK(r.nextX == 5 + 2);  // 'L': width 2, no spacing
    // baseline = 5 + (6 - 2) = 9, bottom = 9 + 0, height 1 -> row 8
    CHECK(px(s, 5, 8) == rgba(0, 255, 0));
    CHECK(px(s, 6, 8) == rgba(0, 255, 0));
    CHECK(px(s, 5, 7) == 0);
  }
}

// Corpus: the 13 fonts against an independent Python decoder, then drawing with the real fonts.
TEST_CASE("Corpus: the 13 .FNT fonts match the reference decoder") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  struct Row {
    size_t size, defined;
    uint64_t hash;
  };
  std::map<std::string, Row> golden;
  {
    std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/fnt_golden.tsv");
    REQUIRE(in.good());
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      std::istringstream ls(line);
      std::string name, size, defined, hash;
      std::getline(ls, name, '\t');
      std::getline(ls, size, '\t');
      std::getline(ls, defined, '\t');
      std::getline(ls, hash, '\t');
      golden[name] = {std::stoull(size), std::stoull(defined), std::stoull(hash, nullptr, 16)};
    }
  }
  REQUIRE(golden.size() == 13);

  const GameFiles files(gameDir);
  const auto loaded = FontSet::load(files);
  REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error()));
  const FontSet& fonts = loaded.value();
  REQUIRE(fonts.entries().size() == 13);

  for (const FontSet::Entry& e : fonts.entries()) {
    const Row& row = golden.at(e.metrics.name);
    CHECK_MESSAGE(e.fnt.data.size() == row.size, e.metrics.name);
    uint64_t h = 0xCBF29CE484222325ULL;
    const auto feed = [&](const void* p, size_t n) {
      for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 0x100000001B3ULL;
    };
    size_t defined = 0;
    for (size_t code = 0; code < 256; ++code) {
      const FntGlyph& g = e.fnt.glyphs[code];
      const uint32_t words[4] = {g.pixelOffset / 8, static_cast<uint32_t>(static_cast<int32_t>(g.bearingY)), static_cast<uint32_t>(static_cast<int32_t>(g.width)),
                                 static_cast<uint32_t>(static_cast<int32_t>(g.height))};
      feed(words, sizeof(words));
      if (g.defined()) {
        ++defined;
        const auto pixels = e.fnt.pixels(static_cast<uint8_t>(code));
        feed(pixels.data(), pixels.size());
      }
    }
    CHECK_MESSAGE(defined == row.defined, e.metrics.name);
    CHECK_MESSAGE(h == row.hash, e.metrics.name << ": hash differs");
    for (size_t code = 0; code <= 32; ++code) CHECK_MESSAGE(!e.fnt.glyphs[code].defined(), e.metrics.name << " " << code);
    for (size_t code = 33; code < 256; ++code) CHECK_MESSAGE(e.fnt.glyphs[code].defined(), e.metrics.name << " " << code);
  }

  // A few measurements taken by hand on DIALOGUE.
  CHECK(fonts.glyphWidth('A', 'D') == 13);
  CHECK(fonts.glyphWidth('H', 'D') == 11);
  CHECK(fonts.glyphWidth('.', 'D') == 3);
  CHECK(fonts.glyphWidth(' ', 'D') == 6);
  CHECK(fonts.find('D').fnt.glyphs['g'].bearingY == -1);
  CHECK(fonts.stringWidth("A.", 'D') == (13 + 1) + (3 + 1));
  CHECK(fonts.find('?').metrics.code == 'I');  // unknown font: MENUINTR
}

TEST_CASE("Corpus: drawing a string with the real fonts") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto loaded = FontSet::load(files);
  REQUIRE(loaded.ok());
  const FontSet& fonts = loaded.value();
  const TextScreen screen;
  const std::string text = "Omikron: The Nomad Soul 0123456789 \xE9\xE0\xE7";

  size_t checked = 0;
  for (const FontMetrics& m : kFontTable) {
    TextSurface s(screen.width, screen.height);
    const int x = 40, y = 100;
    const auto r = drawTextString(fonts, screen, s, x, y, text, 255, 128, 64, m.code);
    REQUIRE_MESSAGE(r.blit.has_value(), m.name);
    CHECK_MESSAGE(r.nextX == x + fonts.stringWidth(text, m.code), m.name);  // `nextX` follows `MeasureStringPixelWidth`

    // Each non-transparent pixel comes from a non-zero glyph intensity, and there are as many as non-zero pixels in the drawn glyphs.
    // Glyphs may overlap when spacing is negative (DIALSELE has -1): then only an upper bound holds.
    size_t written = 0;
    for (const uint32_t p : s.pixels) written += (p != 0);
    size_t expected = 0;
    for (const char c : text) {
      const auto pixels = fonts.find(m.code).fnt.pixels(static_cast<uint8_t>(c));
      expected += static_cast<size_t>(std::count_if(pixels.begin(), pixels.end(), [](uint8_t v) { return v != 0; }));
    }
    if (m.advance >= 0) CHECK_MESSAGE(written == expected, m.name);
    else CHECK_MESSAGE(written <= expected, m.name);
    CHECK(written > 100);
    // Nothing outside the returned rectangle.
    for (int row = 0; row < s.height; ++row) {
      for (int col = 0; col < s.width; ++col) {
        if (px(s, col, row) != 0) {
          CHECK(col >= r.blit->left);
          CHECK(col < r.blit->right);
          CHECK(row >= r.blit->top);
          CHECK(row < r.blit->bottom);
          ++checked;
        }
      }
    }
  }
  MESSAGE("pixels checked: " << checked);
}

TEST_CASE("Fonts: Font Scaling multiplies metrics and resamples glyphs") {
  FontSet fonts = makeFonts();
  CHECK(fonts.scale() == 1.0);
  fonts.setScale(2.0);
  CHECK(fonts.scale() == 2.0);
  const FontSet::Entry& d = fonts.find('D');
  CHECK(d.metrics.advance == 2);
  CHECK(d.metrics.spaceWidth == 8);
  CHECK(d.metrics.lineHeight == 20);
  // 'A': 3 x 2 -> 6 x 4, the bottom (-1 below the baseline) becomes -2; intensities stay in 0..31 and the corner keeps full
  // intensity (edges extended).
  const formats::FntGlyph& a = d.fnt.glyphs['A'];
  REQUIRE(a.defined());
  CHECK(a.width == 6);
  CHECK(a.height == 4);
  CHECK(a.bearingY == -2);
  const auto pixels = d.fnt.pixels('A');
  REQUIRE(pixels.size() == 24);
  CHECK(pixels[0] == 31);
  CHECK(*std::max_element(pixels.begin(), pixels.end()) <= 31);
  // 'B': one pixel of intensity 8 -> 2 x 2 pixels of 8; a character without a glyph does not gain one.
  CHECK(d.fnt.glyphs['B'].width == 2);
  for (const uint8_t p : d.fnt.pixels('B')) CHECK(p == 8);
  CHECK_FALSE(d.fnt.glyphs['C'].defined());
  CHECK(fonts.glyphAdvance('A', 'D') == 6 + 2);
  CHECK(fonts.glyphAdvance(' ', 'D') == 8 + 2);
  CHECK(fonts.stringWidth("AB", 'D') == (6 + 2) + (2 + 2));

  // Drawing: baseline at y + 20, the glyph is 6 x 4 and ends 2 pixels below it.
  const TextScreen screen;
  TextSurface surface(screen.width, screen.height);
  const auto r = drawTextString(fonts, screen, surface, 10, 20, "A", 255, 0, 0, 'D');
  CHECK(r.nextX == 10 + 6 + 2);
  REQUIRE(r.blit.has_value());
  CHECK(r.blit->left == 10);
  CHECK(r.blit->right == 16);
  CHECK(r.blit->bottom - r.blit->top == 4);
  CHECK(r.blit->bottom == 20 + 20 + (-2));

  // Layout: the line height (120% of the font line height) doubles.
  TextLayoutHost host;
  host.fonts = &fonts;
  TextRenderState state;
  CHECK(configureTextRenderer(state, host, 0, 0, 200, 100, "A", nullptr) == 20 * 120 / 100);
  fonts.setScale(1.0);  // back to the original fonts, byte for byte
  CHECK(fonts.find('D').metrics.lineHeight == 10);
  CHECK(fonts.find('D').fnt.glyphs['A'].width == 3);
  CHECK(fonts.find('D').fnt.pixels('A')[2] == 16);
  TextRenderState again;
  CHECK(configureTextRenderer(again, host, 0, 0, 200, 100, "A", nullptr) == 10 * 120 / 100);
  fonts.setScale(0.5);  // never shrinks
  CHECK(fonts.scale() == 1.0);
}

TEST_CASE("Fonts: screen scale factor is relative to 640 x 480") {
  CHECK(fontScaleForScreen(640, 480) == 1.0);
  CHECK(fontScaleForScreen(800, 600) == 1.25);
  CHECK(fontScaleForScreen(1280, 960) == 2.0);
  CHECK(fontScaleForScreen(1280, 720) == 1.5);    // the smaller of the two ratios: 2 x 1.5
  CHECK(fontScaleForScreen(1920, 1080) == 2.25);  // 3 x 2.25
  CHECK(fontScaleForScreen(1000, 700) == 1.5);    // 1.5625 and 1.4583: rounded to an eighth (1.5)
  CHECK(fontScaleForScreen(320, 240) == 1.0);     // never shrinks
  CHECK(fontScaleForScreen(0, 0) == 1.0);
}

TEST_CASE("Vector Rune Font: CP1252 table and rejections") {
  CHECK(cp1252ToUnicode('A') == 'A');
  CHECK(cp1252ToUnicode(0xE9) == 0xE9);    // é
  CHECK(cp1252ToUnicode(0x80) == 0x20AC);  // €
  CHECK(cp1252ToUnicode(0x85) == 0x2026);  // …
  CHECK(cp1252ToUnicode(0x92) == 0x2019);  // ’
  CHECK(cp1252ToUnicode(0x81) == 0);       // unassigned
  CHECK(VectorFont::parse(std::vector<uint8_t>(64, 0)) == nullptr);
  // Without outlines the option changes nothing: entries stay the original ones.
  FontSet fonts = makeFonts();
  fonts.setVectorGlyphs(true);
  CHECK(fonts.find('D').fnt.glyphs['A'].width == 3);
  CHECK(fonts.find('D').fnt.pixels('A')[2] == 16);
}

// `OMIKRON.TTF` against `MENUINTR.FNT` (code 'I'): at scale 1, glyphs redrawn from the outlines (one scale for the whole font,
// ink centered) must look like the bitmap ones (derived from them), box by box; scaled up, they keep the resampled glyph
// metrics (layout does not move).
TEST_CASE("Vector Rune Font: OMIKRON.TTF outlines match the MENUINTR.FNT glyphs") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  auto loaded = FontSet::load(files);
  REQUIRE(loaded.ok());
  FontSet fonts = std::move(loaded.value());
  const auto ttf = files.read("FONTS/OMIKRON.TTF");
  REQUIRE(ttf.ok());
  const auto vector = VectorFont::parse(ttf.value());
  REQUIRE(vector != nullptr);
  const FontSet::Entry original = fonts.find('I');
  const FontSet::Entry journal = fonts.find('J');
  fonts.setVectorFont('I', vector);
  fonts.setVectorGlyphs(true);
  // The single outline scale (pixels per unit) given by the bitmap boxes: about 0.039 (the antialiased edge gives the margin).
  CHECK(fonts.vectorUnitsToPixels('I') > 0.035);
  CHECK(fonts.vectorUnitsToPixels('I') < 0.043);
  CHECK(fonts.vectorUnitsToPixels('J') == 0.0);
  const FontSet::Entry& redrawn = fonts.find('I');
  int covered = 0, defined = 0, worst = 0;
  double total = 0;
  for (int code = 0; code < 256; ++code) {
    const formats::FntGlyph& g = original.fnt.glyphs[static_cast<size_t>(code)];
    if (!g.defined()) continue;
    ++defined;
    const formats::FntGlyph& r = redrawn.fnt.glyphs[static_cast<size_t>(code)];
    CHECK(r.width == g.width);  // metrics unchanged
    CHECK(r.height == g.height);
    CHECK(r.bearingY == g.bearingY);
    if (!vector->covers(static_cast<uint8_t>(code))) continue;
    ++covered;
    const auto a = original.fnt.pixels(static_cast<uint8_t>(code)), b = redrawn.fnt.pixels(static_cast<uint8_t>(code));
    REQUIRE(a.size() == b.size());
    double diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff += std::abs(static_cast<int>(std::min<uint8_t>(a[i], 31)) - static_cast<int>(b[i]));
    const double mean = diff / static_cast<double>(a.size());  // mean gap per pixel, in 0..31 intensities
    total += mean;
    worst = std::max(worst, static_cast<int>(std::lround(mean)));
  }
  MESSAGE("MENUINTR: " << covered << " of " << defined << " glyphs redrawn, mean gap " << total / covered << " (worst " << worst
                       << ") out of 31");
  CHECK(covered >= 160);
  CHECK(total / covered < 3.0);  // about 2.16; largest gaps: `Ž` / `ž` (an empty box in the bitmap) and `Ÿ`
  // Other fonts are unchanged.
  CHECK(fonts.find('J').fnt.data == journal.fnt.data);
  fonts.setScale(2.0);
  CHECK(fonts.find('I').fnt.glyphs['H'].width == static_cast<int16_t>(std::lround(original.fnt.glyphs['H'].width * 2.0)));
  fonts.setVectorGlyphs(false);
  CHECK(fonts.find('I').fnt.glyphs['H'].width == static_cast<int16_t>(std::lround(original.fnt.glyphs['H'].width * 2.0)));
}
