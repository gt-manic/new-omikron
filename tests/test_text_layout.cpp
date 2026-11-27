#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/fnt.h"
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

// Solid `width` x 2 glyphs for the letters a to z; braces are undefined.
Fnt letters(int width) {
  std::vector<GlyphSpec> glyphs;
  for (uint8_t c = 'a'; c <= 'z'; ++c) glyphs.push_back({c, 0, static_cast<int16_t>(width), 2, std::vector<uint8_t>(static_cast<size_t>(width) * 2, 31)});
  auto r = parseFnt(makeFnt(glyphs));
  REQUIRE(r.ok());
  return std::move(r.value());
}

// 'J': line 10, spacing 0, space 4; 'K': line 20, spacing 1, space 2; 'L': line 6.
FontSet makeFonts() {
  std::vector<FontSet::Entry> entries;
  entries.push_back({FontMetrics{'J', "J", 0, 4, 10}, letters(3)});
  entries.push_back({FontMetrics{'K', "K", 1, 2, 20}, letters(5)});
  entries.push_back({FontMetrics{'L', "L", 0, 2, 6}, letters(2)});
  return FontSet(std::move(entries));
}

struct Laid {
  int height;
  std::vector<TextCall> calls;
};

Laid run(const FontSet& fonts, std::string_view text, int right, const TextRenderParams* params = nullptr, int bottom = 50, bool blink = false, TextScreen screen = {}, int left = 0, int top = 0) {
  Laid r;
  TextLayoutHost host;
  host.fonts = &fonts;
  host.screen = screen;
  host.blinkOn = blink;
  host.calls = &r.calls;
  TextRenderState state;
  r.height = configureTextRenderer(state, host, left, top, right, bottom, text, params);
  return r;
}

}  // namespace

TEST_CASE("Text: ParseTextSection") {
  CHECK(parseTextSection(0, "[abc][def]") == "abc");
  CHECK(parseTextSection(1, "[abc][def]") == "def");
  CHECK(parseTextSection(0, "xx[abc]") == "abc");  // text outside brackets is not counted before the first opening bracket
  CHECK(parseTextSection(0, nullptr) == "{TEXT ERROR !}");
  CHECK(parseTextSection(0, "abc") == "{TEXT ERROR!}abc");  // no bracket: error, plus everything counted
  CHECK(parseTextSection(2, "[a][b]") == "{TEXT ERROR!}[a");  // missing section: error, plus the first `count` (2) raw characters
  CHECK(parseTextSection(0, "[a[b]]") == "{TEXT ERROR!}a[");  // nesting: error, raw copy of `count` characters from the start
  CHECK(parseTextSection(0, "[]") == "");
}

TEST_CASE("Text: single line, wrapping on spaces and line breaks") {
  const FontSet fonts = makeFonts();

  SUBCASE("a line that fits") {
    const auto r = run(fonts, "aaa bbb", 100);
    REQUIRE(r.calls.size() == 1);
    CHECK(r.calls[0].text == "aaa bbb");
    CHECK(r.calls[0].x == 0);
    CHECK(r.calls[0].y == 0);
    CHECK(r.calls[0].font == 'J');
    CHECK(r.calls[0].priority == 0xB);
    CHECK(r.calls[0].r == 255);
    CHECK(r.height == 12);  // line height 10 x 120 / 100
  }
  SUBCASE("three lines: wraps at the last space, which is dropped") {
    // 'aaa' = 9, ' ' = 4: "aaa bbb" = 22 > 20
    const auto r = run(fonts, "aaa bbb ccc", 20);
    REQUIRE(r.calls.size() == 3);
    CHECK(r.calls[0].text == "aaa");
    CHECK(r.calls[1].text == "bbb");
    CHECK(r.calls[2].text == "ccc");
    CHECK(r.calls[0].y == 0);
    CHECK(r.calls[1].y == 12);
    CHECK(r.calls[2].y == 24);
    CHECK(r.height == 36);
  }
  SUBCASE("a line break") {
    const auto r = run(fonts, "aaa\nbbb", 100);
    REQUIRE(r.calls.size() == 2);
    CHECK(r.calls[0].text == "aaa");
    CHECK(r.calls[1].text == "bbb");
    CHECK(r.calls[1].y == 12);
  }
  SUBCASE("carriage return is ignored") {
    const auto r = run(fonts, "aaa\r\nbbb", 100);
    REQUIRE(r.calls.size() == 2);
    CHECK(r.calls[0].text == "aaa");
  }
  SUBCASE("a word longer than the line is not split") {
    const auto r = run(fonts, "aaaaaaa", 10);
    REQUIRE(r.calls.size() == 1);
    CHECK(r.calls[0].text == "aaaaaaa");
  }
  SUBCASE("empty string: top of the rectangle") {
    const auto r = run(fonts, "", 100, nullptr, 50, false, {}, 0, 7);
    CHECK(r.height == 7);
    CHECK(r.calls.empty());
  }
  SUBCASE("measure only: no drawing, same height") {
    TextRenderParams p;
    p.flags = 0x40;
    const auto r = run(fonts, "aaa bbb ccc", 20, &p);
    CHECK(r.calls.empty());
    CHECK(r.height == 36);
  }
}

TEST_CASE("Text: alignment, vertical anchors and position") {
  const FontSet fonts = makeFonts();
  SUBCASE("D: right") {
    const auto r = run(fonts, "{D}aaa", 100);
    REQUIRE(r.calls.size() == 1);
    CHECK(r.calls[0].x == 100 - 9);
  }
  SUBCASE("C: centered, division rounds toward zero") {
    const auto r = run(fonts, "{C}aaa", 100);
    REQUIRE(r.calls.size() == 1);
    CHECK(r.calls[0].x == (100 - 9) / 2);
    const auto odd = run(fonts, "{C}aaa", 101, nullptr, 50, false, {}, 0, 0);
    CHECK(odd.calls[0].x == (101 - 9) / 2);
  }
  SUBCASE("rectangle starting at x = 20: centering accounts for it") {
    const auto r = run(fonts, "{C}aaa", 120, nullptr, 50, false, {}, 20, 0);
    CHECK(r.calls[0].x == (120 - 9 - 20) / 2 + 20);
  }
  SUBCASE("G and F: left") {
    CHECK(run(fonts, "{D}{G}aaa", 100).calls[0].x == 0);
    CHECK(run(fonts, "{F}aaa", 100).calls[0].x == 0);
  }
  SUBCASE("L: block ends at the rectangle bottom; M: vertically centered") {
    CHECK(run(fonts, "{L}aaa", 100, nullptr, 50).calls[0].y == 50 - 10);
    CHECK(run(fonts, "{M}aaa", 100, nullptr, 50).calls[0].y == (50 - 10) / 2);
  }
  SUBCASE("H: back to the top of the screen") {
    const auto r = run(fonts, "{H}aaa", 100, nullptr, 50, false, {}, 0, 30);
    CHECK(r.calls[0].y == 0);
  }
  SUBCASE("X: position in percent of the screen") {
    const auto r = run(fonts, "{X050010}aaa", 2000, nullptr, 1000);
    REQUIRE(r.calls.size() == 1);
    CHECK(r.calls[0].x == 50 * 1280 / 100);
    CHECK(r.calls[0].y == 10 * 720 / 100);
  }
  SUBCASE("parameter block flags: alignment, anchor") {
    TextRenderParams p;
    p.flags = 0x4 | 0x800;
    const auto r = run(fonts, "aaa", 100, &p, 50);
    CHECK(r.calls[0].x == 91);
    CHECK(r.calls[0].y == 40);
  }
  SUBCASE("parameter block offset") {
    TextRenderParams p;
    p.flags = 0x80;
    p.offsetX = 3;
    p.offsetY = 2;
    const auto r = run(fonts, "aaa", 100, &p, 50, false, {}, 10, 20);
    CHECK(r.calls[0].x == 10 - 3);
    CHECK(r.calls[0].y == 20 - 2);
  }
}

TEST_CASE("Text: colors, font, effects and blinking") {
  const FontSet fonts = makeFonts();
  SUBCASE("I: three 3-digit numbers; a new style splits the run") {
    const auto r = run(fonts, "{I255000128}a{I001002003}b", 100);
    REQUIRE(r.calls.size() == 2);
    CHECK(r.calls[0].text == "a");
    CHECK(r.calls[0].r == 255);
    CHECK(r.calls[0].g == 0);
    CHECK(r.calls[0].b == 128);
    CHECK(r.calls[1].text == "b");
    CHECK(r.calls[1].r == 1);
    CHECK(r.calls[1].g == 2);
    CHECK(r.calls[1].b == 3);
    CHECK(r.calls[1].x == 3);  // the x returned by the previous run
  }
  SUBCASE("parameter block color") {
    TextRenderParams p;
    p.flags = 0x1;
    p.color[0] = 10;
    p.color[1] = 20;
    p.color[2] = 30;
    const auto r = run(fonts, "a", 100, &p);
    CHECK(r.calls[0].r == 10);
    CHECK(r.calls[0].g == 20);
    CHECK(r.calls[0].b == 30);
  }
  SUBCASE("f: another font, whose width and spacing feed the layout") {
    const auto r = run(fonts, "a{fK}a", 100);
    REQUIRE(r.calls.size() == 2);
    CHECK(r.calls[0].font == 'J');
    CHECK(r.calls[1].font == 'K');
    CHECK(r.calls[1].x == 3);
  }
  SUBCASE("below 640 x 480, f is skipped and the font is 'L'") {
    TextScreen low;
    low.width = 320;
    low.height = 240;
    const auto r = run(fonts, "a{fK}a", 100, nullptr, 50, false, low);
    REQUIRE(r.calls.size() == 1);  // a single style: "f" no longer splits
    CHECK(r.calls[0].font == 'L');
    CHECK(r.calls[0].text == "aa");
  }
  SUBCASE("B: bright red while the timer runs") {
    const auto blinking = run(fonts, "{B}a", 100, nullptr, 50, true);
    CHECK(blinking.calls[0].r == 255);
    CHECK(blinking.calls[0].g == 0);
    CHECK(blinking.calls[0].b == 0);
    TextRenderParams p;
    p.flags = 0x1;
    p.color[1] = 90;
    const auto still = run(fonts, "{B}a", 100, &p, 50, false);
    CHECK(still.calls[0].g == 90);
    const auto viaParams = [&] {
      TextRenderParams q;
      q.flags = 0x4000 | 0x1;
      q.color[1] = 90;
      return run(fonts, "a", 100, &q, 50, true);
    }();
    CHECK(viaParams.calls[0].g == 0);  // block bit 0x4000: blinking from the start
  }
  SUBCASE("E: one effect parameter byte is skipped") {
    const auto r = run(fonts, "{E1}a", 100);
    REQUIRE(r.calls.size() == 1);
    CHECK(r.calls[0].text == "a");
  }
}

TEST_CASE("Text: bracketed sections") {
  const FontSet fonts = makeFonts();
  TextRenderParams p;
  p.flags = 0x200;
  p.sectionIndex = 1;
  p.sectionColor[0] = 10;
  p.sectionColor[1] = 20;
  p.sectionColor[2] = 30;
  p.sectionFont = 'K';
  p.sectionMode = 4;  // right

  SUBCASE("chosen section takes its colors and font; text before it is drawn with the section flags") {
    const auto r = run(fonts, "[abc][def]", 100, &p);
    REQUIRE(r.calls.size() == 2);
    // `[` changes `g.flags` but not the local flags: the next flush draws "abc" with the section alignment (right: 100 - 9),
    // then the local flags come back.
    CHECK(r.calls[0].text == "abc");
    CHECK(r.calls[0].x == 100 - 9);
    CHECK(r.calls[0].r == 255);
    CHECK(r.calls[1].text == "def");
    CHECK(r.calls[1].x == 0);
    CHECK(r.calls[1].r == 10);
    CHECK(r.calls[1].g == 20);
    CHECK(r.calls[1].b == 30);
    CHECK(r.calls[1].font == 'K');
  }
  SUBCASE("a section with another index changes nothing") {
    TextRenderParams q = p;
    q.sectionIndex = 5;
    const auto r = run(fonts, "[abc][def]", 100, &q);
    REQUIRE(r.calls.size() == 1);
    CHECK(r.calls[0].text == "abcdef");
    CHECK(r.calls[0].r == 255);
  }
  SUBCASE("raw text: brackets and braces are characters") {
    TextRenderParams q;
    q.flags = 0x10000;
    const auto r = run(fonts, "{a}", 100, &q);
    REQUIRE(r.calls.size() == 1);
    CHECK(r.calls[0].text == "{a}");
  }
}

TEST_CASE("Text: layout with the game's DIALOGUE font") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game-data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto loaded = FontSet::load(files);
  REQUIRE(loaded.ok());
  const FontSet& fonts = loaded.value();
  const std::vector<std::string> samples = {
      "Welcome to Omikron, stranger. This city never sleeps and neither do the people who live in it.",
      "Kay'l, I have been waiting for you for a long time. Please sit down and listen carefully.",
      "One two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen"};
  size_t lines = 0;
  for (const int width : {120, 200, 300, 450}) {
    for (const std::string& text : samples) {
      TextRenderParams p;
      p.flags = 0x20;
      p.font = 'D';
      const auto r = run(fonts, text, width, &p, 1000);
      REQUIRE_FALSE(r.calls.empty());
      std::string joined;
      for (const TextCall& c : r.calls) {
        if (!joined.empty()) joined += ' ';
        joined += c.text;
        // A line exceeds the width only if it is a single word.
        if (c.text.find(' ') != std::string::npos) CHECK_MESSAGE(fonts.stringWidth(c.text, 'D') <= width, c.text);
        ++lines;
      }
      CHECK_MESSAGE(joined == text, "width " << width);
      for (size_t i = 1; i < r.calls.size(); ++i) CHECK(r.calls[i].y == static_cast<int>(i) * 20);  // 17 x 120 / 100 = 20 per line
    }
  }
  CHECK(lines > 20);
}

// Golden cases: the machine code of `ConfigureTextRenderer`, `FormatTextString`, `GetGlyphWidth` and `FindGlyphEntry`, run in
// an x86 interpreter with the real fonts (`DrawTextString` is a hook that records the call and returns its x), against the port.
namespace {

std::vector<uint8_t> unhex(const std::string& s) {
  std::vector<uint8_t> out;
  if (s == "-") return out;
  for (size_t i = 0; i + 1 < s.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoi(s.substr(i, 2), nullptr, 16)));
  return out;
}

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == sep) {
      out.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  out.push_back(cur);
  return out;
}

uint32_t le32(const std::vector<uint8_t>& b, size_t at) { return uint32_t{b[at]} | uint32_t{b[at + 1]} << 8 | uint32_t{b[at + 2]} << 16 | uint32_t{b[at + 3]} << 24; }

}  // namespace

TEST_CASE("Corpus: text layout against the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game-data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto loaded = FontSet::load(files);
  REQUIRE(loaded.ok());
  const FontSet& fonts = loaded.value();

  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/text_layout_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  size_t cases = 0, callsChecked = 0, wrapped = 0, withParams = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto f = split(line, '\t');
    REQUIRE(f.size() == 12);
    const int id = std::stoi(f[0]);
    TextScreen screen;
    screen.width = std::stoi(f[1]);
    screen.height = std::stoi(f[2]);
    const bool blink = f[3] == "1";
    const int x = std::stoi(f[4]), y = std::stoi(f[5]), right = std::stoi(f[6]), bottom = std::stoi(f[7]);
    const auto paramBytes = unhex(f[8]);
    const auto textBytes = unhex(f[9]);
    const std::string text(textBytes.begin(), textBytes.end());
    const int expectedHeight = std::stoi(f[10]);

    TextRenderParams params;
    const TextRenderParams* pointer = nullptr;
    if (!paramBytes.empty()) {
      REQUIRE(paramBytes.size() == 0x40);
      params.flags = le32(paramBytes, 0);
      for (int k = 0; k < 3; ++k) params.color[k] = paramBytes[4 + static_cast<size_t>(k)];
      params.font = le32(paramBytes, 8);
      params.offsetX = le32(paramBytes, 0xC);
      params.offsetY = le32(paramBytes, 0x10);
      params.effectParam = le32(paramBytes, 0x14);
      params.priority = le32(paramBytes, 0x28);
      params.sectionIndex = le32(paramBytes, 0x2C);
      for (int k = 0; k < 3; ++k) params.sectionColor[k] = paramBytes[0x30 + static_cast<size_t>(k)];
      params.sectionFont = le32(paramBytes, 0x34);
      params.sectionMode = le32(paramBytes, 0x38);
      params.sectionEffect = le32(paramBytes, 0x3C);
      pointer = &params;
      ++withParams;
    }

    const auto r = run(fonts, text, right, pointer, bottom, blink, screen, x, y);
    ++cases;
    CHECK_MESSAGE(r.height == expectedHeight, "case " << id);

    std::vector<std::string> expected;
    if (f[11] != "-") expected = split(f[11], ';');
    REQUIRE_MESSAGE(r.calls.size() == expected.size(), "case " << id << ": call count");
    for (size_t i = 0; i < expected.size(); ++i) {
      const auto e = split(expected[i], ',');
      REQUIRE(e.size() == 8);
      const TextCall& c = r.calls[i];
      const auto t = unhex(e[7]);
      const bool same = c.x == std::stoi(e[0]) && c.y == std::stoi(e[1]) && c.r == std::stoi(e[2]) && c.g == std::stoi(e[3]) && c.b == std::stoi(e[4]) && c.font == std::stoi(e[5]) &&
                        c.priority == static_cast<uint32_t>(std::stoul(e[6])) && c.text == std::string(t.begin(), t.end());
      CHECK_MESSAGE(same, "case " << id << " call " << i << ": (" << c.x << "," << c.y << ") '" << c.text << "' expected " << expected[i]);
      ++callsChecked;
    }
    if (r.calls.size() > 1) ++wrapped;
  }
  CHECK(cases > 1700);
  CHECK(callsChecked > 3000);
  MESSAGE("cases " << cases << ", calls compared " << callsChecked << ", multi-call cases " << wrapped
          << ", with parameters " << withParams);
}
