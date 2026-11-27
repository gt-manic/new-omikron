#include <doctest/doctest.h>

#include <cstdlib>
#include <cstring>
#include <vector>

#include "core/game_files.h"
#include "formats/effects.h"

using namespace omikron;

namespace {

void put32(std::vector<uint8_t>& out, uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

void putFloat(std::vector<uint8_t>& out, float v) {
  uint32_t bits;
  std::memcpy(&bits, &v, 4);
  put32(out, bits);
}

}  // namespace

TEST_CASE("Effects: a descriptor holds the effect ids, the weapon name, the growth duration and the arming delay") {
  std::vector<uint8_t> file;
  put32(file, 0x56302e35);
  put32(file, 1);  // one descriptor
  put32(file, 0x43);
  put32(file, 0x44);
  put32(file, 0x45);
  put32(file, 0x6172424d);  // "MBra"
  put32(file, 0);
  putFloat(file, 2.5f);
  putFloat(file, 5.0f);
  putFloat(file, 0.25f);
  putFloat(file, 0.5f);
  putFloat(file, 0.75f);
  put32(file, 0);  // no animation bank
  const auto parsed = formats::parseEffectFile(file);
  REQUIRE(parsed.ok());
  REQUIRE(parsed.value().descriptors.size() == 1);
  const formats::EffectDescriptor& e = parsed.value().descriptors[0];
  CHECK(e.spawnId == 0x43);
  CHECK(e.trailId == 0x44);
  CHECK(e.impactId == 0x45);
  CHECK(e.name == 0x6172424d);
  CHECK(e.growthDuration == 2.5f);
  CHECK(e.armingDelay == 5.0f);
  CHECK(e.scaleRate[0] == 0.25f);
  CHECK(e.scaleRate[2] == 0.75f);
}

TEST_CASE("Effects: a bad magic or a truncated file is rejected") {
  CHECK_FALSE(formats::parseEffectFile(std::vector<uint8_t>{1, 2, 3}).ok());
  std::vector<uint8_t> wrong(16, 0);
  CHECK_FALSE(formats::parseEffectFile(wrong).ok());
  std::vector<uint8_t> truncated;
  put32(truncated, 0x56302e35);
  put32(truncated, 3);  // three descriptors announced, none present
  CHECK_FALSE(formats::parseEffectFile(truncated).ok());
}

TEST_CASE("Effects: the game's shoot2.sfx has 14 descriptors, the first for weapon \"MBra\"") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (gameDir == nullptr) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto bytes = files.read("SCPTDATA/shoot2.sfx");
  REQUIRE(bytes.ok());
  const auto parsed = formats::parseEffectFile(bytes.value());
  REQUIRE(parsed.ok());
  CHECK(parsed.value().descriptors.size() == 14);
  CHECK(parsed.value().descriptors[0].name == 0x6172424d);
  CHECK(parsed.value().descriptors[0].armingDelay == 5.0f);
}
