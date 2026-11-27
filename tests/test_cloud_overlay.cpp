#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/cloud_overlay.h"

using namespace omikron;
using namespace omikron::game;

namespace {

uint64_t fnv(const std::vector<uint8_t>& data) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (uint8_t b : data) h = (h ^ b) * 0x100000001B3ull;
  return h;
}

std::vector<uint8_t> bytes16(const uint16_t* p, size_t n) {
  std::vector<uint8_t> out;
  out.reserve(n * 2);
  for (size_t i = 0; i < n; ++i) {
    out.push_back(static_cast<uint8_t>(p[i]));
    out.push_back(static_cast<uint8_t>(p[i] >> 8));
  }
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

}  // namespace

// `LoadCloudBitmap` and `RenderCloudOverlay`: the original machine code over four frames, against the port: the returned bitmap,
// the palette, then on each frame the light center, the offset tables, the 256 x 256 texture and the 640 x 480 surface.
TEST_CASE("Corpus: cloud overlay matches the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto bmp = files.read("IMAGES/cloud.bmp");
  REQUIRE(bmp.ok());
  auto loaded = CloudOverlay::load(bmp.value());
  REQUIRE(loaded.ok());
  CloudOverlay& clouds = loaded.value();

  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/cloud_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  size_t frames = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    if (line[0] == 'L') {
      CHECK(fnv(clouds.bitmap()) == std::stoull(f[0].substr(2), nullptr, 16));
      CHECK(fnv(bytes16(clouds.palette().data(), 64)) == std::stoull(f[1], nullptr, 16));
      continue;
    }
    REQUIRE(f.size() == 7);
    clouds.render();
    std::vector<uint8_t> tables(clouds.columns().begin(), clouds.columns().end());
    tables.insert(tables.end(), clouds.rows().begin(), clouds.rows().end());
    CHECK_MESSAGE(clouds.lightX() == std::stoi(f[4]), "frame " << f[0] << ": center x");
    CHECK_MESSAGE(clouds.lightY() == std::stoi(f[5]), "frame " << f[0] << ": center y");
    CHECK_MESSAGE(fnv(tables) == std::stoull(f[3], nullptr, 16), "frame " << f[0] << ": offset tables");
    CHECK_MESSAGE(fnv(bytes16(clouds.texture().data(), clouds.texture().size())) == std::stoull(f[2], nullptr, 16), "frame " << f[0] << ": texture");
    CHECK_MESSAGE(fnv(bytes16(clouds.surface().data(), clouds.surface().size())) == std::stoull(f[1], nullptr, 16), "frame " << f[0] << ": surface");
    ++frames;
  }
  CHECK(frames == 4);
}

// Deviation (widescreen): widened by `margin` columns on each side, the surface keeps the original 640 columns (and the same
// offset tables) in the middle; `setMargin(0)` returns to the original.
TEST_CASE("Corpus: widened cloud overlay keeps the original in the middle") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto bmp = files.read("IMAGES/cloud.bmp");
  REQUIRE(bmp.ok());
  auto narrow = CloudOverlay::load(bmp.value());
  auto wide = CloudOverlay::load(bmp.value());
  REQUIRE(narrow.ok());
  REQUIRE(wide.ok());
  constexpr int kMargin = 160;
  wide.value().setMargin(kMargin);
  REQUIRE(wide.value().width() == CloudOverlay::kWidth + 2 * kMargin);
  for (int frame = 0; frame < 3; ++frame) {
    narrow.value().render();
    wide.value().render();
    const auto& n = narrow.value().surface();
    const auto& w = wide.value().surface();
    REQUIRE(w.size() == static_cast<size_t>(wide.value().width()) * CloudOverlay::kHeight);
    bool same = true;
    for (int y = 0; y < CloudOverlay::kHeight && same; ++y)
      for (int x = 0; x < CloudOverlay::kWidth && same; ++x)
        same = n[static_cast<size_t>(y) * CloudOverlay::kWidth + static_cast<size_t>(x)] == w[static_cast<size_t>(y) * static_cast<size_t>(wide.value().width()) + static_cast<size_t>(x + kMargin)];
    CHECK_MESSAGE(same, "frame " << frame << ": the middle differs from the original");
    CHECK(narrow.value().columns() == wide.value().columns());
  }
  wide.value().setMargin(0);
  CHECK(wide.value().width() == CloudOverlay::kWidth);
  CHECK(wide.value().surface().size() == static_cast<size_t>(CloudOverlay::kWidth) * CloudOverlay::kHeight);
}
