#include <doctest/doctest.h>

#include <cstdint>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "core/game_random.h"
#include "render/screen_noise.h"

using namespace omikron;
using namespace omikron::render;

namespace {

constexpr int kWidth = 160, kHeight = 120;

uint64_t fnv(const std::vector<uint8_t>& data) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (uint8_t b : data) h = (h ^ b) * 0x100000001B3ull;
  return h;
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

std::vector<uint16_t> initialSurface(uint32_t seed) {  // same sequence as `tools/gen_screen_noise_golden.py`
  std::vector<uint16_t> out;
  out.reserve(static_cast<size_t>(kWidth) * kHeight);
  uint32_t s = seed;
  for (int i = 0; i < kWidth * kHeight; ++i) {
    s = s * 1664525u + 1013904223u;
    out.push_back(static_cast<uint16_t>((s >> 16) & 0xFFFF));
  }
  return out;
}

// Applies the effect to a 16-bit surface through the real 0xAABBGGRR path (5-6-5 -> 8 bits -> effect -> 5-6-5 is lossless).
void applyTo565(const NoiseEffect& effect, std::vector<uint16_t>& surface) {
  std::vector<uint32_t> rgba(surface.size());
  for (size_t i = 0; i < surface.size(); ++i) rgba[i] = expand565(surface[i]);
  applyNoise(effect, rgba, kWidth, kHeight);
  for (size_t i = 0; i < surface.size(); ++i) surface[i] = quantize565(rgba[i]);
}

std::vector<uint8_t> bytesOf(const std::vector<uint16_t>& surface) {
  std::vector<uint8_t> out;
  out.reserve(surface.size() * 2);
  for (uint16_t v : surface) {
    out.push_back(static_cast<uint8_t>(v));
    out.push_back(static_cast<uint8_t>(v >> 8));
  }
  return out;
}

}  // namespace

// Golden from executing the machine code of `RenderScreenNoiseOverlay` (`tools/gen_screen_noise_golden.py`): 24 scenarios (edge,
// thin, taller than 16 and arbitrary rectangles) of 250 calls each on a 160 x 120 random surface. Each call checks the three
// globals, the count and hash of `rand()` callers in order, and the surface hash.
TEST_CASE("Screen noise: scenarios match the RenderScreenNoiseOverlay machine code") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/screen_noise_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  ScreenNoise noise;
  MsvcrtRandom rng;
  std::vector<uint16_t> surface;
  int x = 0, y = 0, w = 0, h = 0, scenario = 0;
  size_t calls = 0, shifted = 0, banded = 0, sown = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    if (f[0] == "S") {
      scenario = std::stoi(f[1]);
      rng.seed(static_cast<uint32_t>(std::stoul(f[2])));
      x = std::stoi(f[3]);
      y = std::stoi(f[4]);
      w = std::stoi(f[5]);
      h = std::stoi(f[6]);
      noise = ScreenNoise{};
      surface = initialSurface(static_cast<uint32_t>(scenario));
      continue;
    }
    INFO("scenario " << scenario << " call " << f[1]);
    std::vector<uint32_t> callers;
    const auto effect = noise.render(x, y, w, h, kWidth, kHeight, [&](uint32_t caller) {
      callers.push_back(caller);
      return rng.next();
    });
    const std::vector<uint16_t> before = surface;
    applyTo565(*effect, surface);
    std::vector<uint8_t> packed;
    for (uint32_t c : callers)
      for (int b = 0; b < 4; ++b) packed.push_back(static_cast<uint8_t>(c >> (8 * b)));
    const std::vector<std::string> st = split(f[2], ',');
    CHECK(noise.offset == std::stoi(st[0]));
    CHECK(noise.bands == std::stoi(st[1]));
    CHECK(noise.density == std::stoi(st[2]));
    CHECK(static_cast<int>(callers.size()) == std::stoi(f[3]));
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(fnv(packed)));
    CHECK(std::string(buf) == f[4]);
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(fnv(bytesOf(surface))));
    CHECK(std::string(buf) == f[5]);
    ++calls;
    for (uint32_t c : callers) {
      if (c == 0x432AD3) ++shifted;
      if (c == 0x432BEB) ++banded;
      if (c == 0x432B62) ++sown;
    }
  }
  CHECK(calls == 24u * 250u);
  CHECK(shifted > 50);  // all three effects happened
  CHECK(banded > 500);
  CHECK(sown > 500);
}

// With `rand()` always 1 and no state, a call only counts: no line shift (1 % 25 != 0), no dots (density 0), no bands; the row
// advances by 4 and density does not restart (1 % 30 != 0). The effect is empty.
TEST_CASE("Screen noise: a quiet call changes nothing and advances the row") {
  ScreenNoise noise;
  int draws = 0;
  const auto effect = noise.render(10, 10, 100, 50, kWidth, kHeight, [&](uint32_t) {
    ++draws;
    return 1;
  });
  CHECK(effect->entries.empty());
  CHECK(draws == 2);  // line shift draw and density draw
  CHECK(noise.offset == 4);
  CHECK(noise.density == 0);
  CHECK(noise.bands == 0);
}

// A draw of 0 triggers everything gated by a modulo: shifted lines (-2: `0 & 3` - 2), density restarting at 8, bands turned on.
// Shifted lines copy the pixel TWO columns to the left: `memmove(dst, dst - 2, width)`.
TEST_CASE("Screen noise: zero draws shift lines by -2 pixels, set density 8 and turn bands on") {
  ScreenNoise noise;
  std::vector<uint16_t> surface(static_cast<size_t>(kWidth) * kHeight);
  for (size_t i = 0; i < surface.size(); ++i) surface[i] = static_cast<uint16_t>(i * 7 + 1);
  const std::vector<uint16_t> before = surface;
  const auto effect = noise.render(20, 5, 30, 4, kWidth, kHeight, [](uint32_t) { return 0; });
  applyTo565(*effect, surface);
  CHECK(noise.density == 8);  // 0 % 30 == 0
  CHECK(noise.offset == 0);   // 4 + 16 > 4: reset
  CHECK(noise.bands == 1);    // 0 % 3 == 0
  // Four lines (y = 5 to 8), each shifted by -2: pixel (x, y) gets the old (x - 2, y), x from 20 to 49.
  for (int row = 5; row < 9; ++row)
    for (int col = 20; col < 50; ++col) CHECK(surface[static_cast<size_t>(row * kWidth + col)] == before[static_cast<size_t>(row * kWidth + col - 2)]);
  CHECK(surface[static_cast<size_t>(4 * kWidth + 30)] == before[static_cast<size_t>(4 * kWidth + 30)]);  // the line above is untouched
  CHECK(surface[static_cast<size_t>(9 * kWidth + 30)] == before[static_cast<size_t>(9 * kWidth + 30)]);
}

// Grey dots are stored as is (the 5-6-5 value of grey `rand() & 3`) from the rectangle corner, stepping `rand() % (density + 0x50)`
// in x and `rand() % (density + 0x28)` in y.
TEST_CASE("Screen noise: dots overwrite pixels") {
  ScreenNoise noise;
  noise.density = 8;
  std::vector<uint16_t> surface(static_cast<size_t>(kWidth) * kHeight, 0x1234);
  // Every draw is 3: no line shift (3 % 25), color 3 (grey 0x60), steps of 3 columns and 3 lines.
  const auto effect = noise.render(10, 20, 20, 10, kWidth, kHeight, [](uint32_t) { return 3; });
  applyTo565(*effect, surface);
  for (int row = 20; row < 30; ++row)
    for (int col = 10; col < 30; ++col) {
      const bool dot = (row - 20) % 3 == 0 && (col - 10) % 3 == 0;
      CHECK(surface[static_cast<size_t>(row * kWidth + col)] == (dot ? noiseGrey565(0x60) : 0x1234));
    }
  CHECK(noise.density == 7);
}

// Eight bands on every other line from y + row. With draws of 4 (no shift, one-pixel step) each band pixel is ORed with its grey,
// so on black the band equals that grey.
TEST_CASE("Screen noise: the eight bands are ORs two lines apart") {
  ScreenNoise noise;
  noise.bands = 1;
  std::vector<uint16_t> surface(static_cast<size_t>(kWidth) * kHeight, 0);
  const auto effect = noise.render(5, 10, 40, 60, kWidth, kHeight, [](uint32_t) { return 4; });
  applyTo565(*effect, surface);
  const uint8_t greys[8] = {0x08, 0x08, 0x10, 0x10, 0x20, 0x20, 0x40, 0x80};
  for (int row = 0; row < kHeight; ++row)
    for (int col = 0; col < kWidth; ++col) {
      uint16_t expected = 0;
      const int band = (row - 10) / 2;
      if (row >= 10 && (row - 10) % 2 == 0 && band < 8 && col >= 5 && col < 45) expected = noiseGrey565(greys[band]);
      CHECK(surface[static_cast<size_t>(row * kWidth + col)] == expected);
    }
  CHECK(noise.offset == 4);
}

// `quantize565` and `expand565`: expanding then quantizing 5-6-5 is lossless; the source grey is not.
TEST_CASE("Screen noise: 5-6-5 conversions") {
  for (uint32_t v = 0; v < 0x10000; v += 7) CHECK(quantize565(expand565(static_cast<uint16_t>(v))) == v);
  CHECK(noiseGrey565(0x80) == 0x8410);
  CHECK(noiseGrey565(0x04) == 0x0020);
  CHECK(expand565(0xFFFF) == 0xFFFFFFFFu);
  CHECK(expand565(0) == 0xFF000000u);
}
