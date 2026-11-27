#include <doctest/doctest.h>

#include <cstdlib>
#include <vector>

#include "core/game_files.h"
#include "formats/bmp.h"

using namespace omikron;
using namespace omikron::formats;

namespace {

void put32(std::vector<uint8_t>& v, size_t at, uint32_t x) {
  for (int i = 0; i < 4; ++i) v[at + static_cast<size_t>(i)] = static_cast<uint8_t>(x >> (8 * i));
}

// A 3 x 2 8-bit image (256-entry palette), rows padded to 4 bytes, bottom-up.
std::vector<uint8_t> eightBit() {
  std::vector<uint8_t> f(14 + 40 + 1024 + 8, 0);
  f[0] = 'B';
  f[1] = 'M';
  put32(f, 10, 14 + 40 + 1024);
  put32(f, 14, 40);
  put32(f, 18, 3);
  put32(f, 22, 2);
  f[26] = 1;
  f[28] = 8;
  put32(f, 46, 256);
  const size_t pal = 14 + 40;
  f[pal + 4 * 1] = 30;      // B
  f[pal + 4 * 1 + 1] = 20;  // G
  f[pal + 4 * 1 + 2] = 10;  // R
  f[pal + 4 * 2 + 2] = 200;
  const size_t px = 14 + 40 + 1024;
  f[px + 0] = 1, f[px + 1] = 2, f[px + 2] = 0;  // bottom row
  f[px + 4] = 2, f[px + 5] = 2, f[px + 6] = 1;  // top row
  return f;
}

}  // namespace

TEST_CASE("BMP: 8-bit palettized image is stored bottom-up") {
  const auto bmp = parseBmp(eightBit());
  REQUIRE(bmp.ok());
  CHECK(bmp.value().width == 3);
  CHECK(bmp.value().height == 2);
  // The file's last row is the top one: (2, 2, 1); the bottom row is (1, 2, 0).
  CHECK(bmp.value().pixels[0] == (0xFF000000u | 200u));
  CHECK(bmp.value().pixels[2] == (0xFF000000u | 30u << 16 | 20u << 8 | 10u));
  CHECK(bmp.value().pixels[3] == (0xFF000000u | 30u << 16 | 20u << 8 | 10u));
  CHECK(bmp.value().pixels[5] == 0xFF000000u);
}

TEST_CASE("BMP: rejects truncated or unsupported files") {
  CHECK_FALSE(parseBmp(std::vector<uint8_t>(10, 0)).ok());
  auto f = eightBit();
  f[28] = 4;
  CHECK_FALSE(parseBmp(f).ok());
  f = eightBit();
  put32(f, 30, 1);
  CHECK_FALSE(parseBmp(f).ok());
  f = eightBit();
  f.resize(f.size() - 4);
  CHECK_FALSE(parseBmp(f).ok());
}

TEST_CASE("BMP: color key is black at 5 bits per channel") {
  CHECK((colorKeyed(0xFF000000u) >> 24) == 0);
  CHECK((colorKeyed(0xFF040404u) >> 24) == 0);   // gfxint.BMP background (4, 4, 4)
  CHECK((colorKeyed(0xFF070707u) >> 24) == 0);   // every channel < 8
  CHECK((colorKeyed(0xFF000800u) >> 24) == 255);  // G = 8
  CHECK((colorKeyed(0x00FFFFFFu) >> 24) == 255);
}

TEST_CASE("Corpus: interface bitmaps decode") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  for (const char* name : {"gfxint.BMP", "sneak.bmp", "Ecran36.bmp", "boutiq.BMP", "shooting.bmp", "Meca.bmp"}) {
    const auto bytes = files.read(std::string("I2D/bitmaps/") + name);
    REQUIRE_MESSAGE(bytes.ok(), name);
    const auto bmp = parseBmp(bytes.value());
    REQUIRE_MESSAGE(bmp.ok(), name);
    CHECK(bmp.value().width == 640);
    CHECK(bmp.value().height == 480);
  }
}
