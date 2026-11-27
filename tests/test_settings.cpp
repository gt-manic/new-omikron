#include <doctest/doctest.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "game/settings.h"

using namespace omikron::game;

namespace {
std::vector<uint8_t> blankHeader(uint32_t version = 0x10001) {
  std::vector<uint8_t> h(GameSettings::kHeaderSize, 0);
  std::memcpy(h.data(), "OMK_SAVE", 8);
  std::memcpy(h.data() + 8, &version, 4);
  return h;
}
}  // namespace

TEST_CASE("Settings: IAM\\GAMES header decodes and rewrites without losing the rest") {
  std::vector<uint8_t> h = blankHeader();
  h[0x10] = 1;
  h[0x11] = 0;
  const uint32_t clip = 200;
  std::memcpy(h.data() + 0x14, &clip, 4);
  const int16_t fight = 2, shoot = 0, turn = 40, pitch = 25;
  std::memcpy(h.data() + 0x26, &fight, 2);
  std::memcpy(h.data() + 0x28, &shoot, 2);
  h[0x2A] = 0;
  std::memcpy(h.data() + 0x2C, &turn, 2);
  std::memcpy(h.data() + 0x2E, &pitch, 2);
  h[0x5A6] = 4;
  h[0x800] = 0xAB;  // a byte the decoded settings do not cover
  auto parsed = GameSettings::fromHeader(h);
  REQUIRE(parsed.ok());
  GameSettings& s = parsed.value();
  CHECK(s.clipDistance == 200);
  CHECK(s.fightDifficulty == 2);
  CHECK(s.shootDifficulty == 0);
  CHECK(s.duelOrbit == 0);
  CHECK(s.turnSensitivity == 40);
  CHECK(s.pitchSpeed == 25);
  CHECK(s.streetActivity == 4);
  s.fightDifficulty = 1;
  s.streetActivity = 2;
  const std::vector<uint8_t> out = s.toHeader();
  REQUIRE(out.size() == GameSettings::kHeaderSize);
  int16_t back = 0;
  std::memcpy(&back, out.data() + 0x26, 2);
  CHECK(back == 1);
  CHECK(out[0x5A6] == 2);
  CHECK(out[0x800] == 0xAB);
}

TEST_CASE("Settings: signature and version are checked, migrating 0x10000 clears the video mode") {
  std::vector<uint8_t> h = blankHeader();
  h[0] = 'X';
  CHECK_FALSE(GameSettings::fromHeader(h).ok());
  CHECK_FALSE(GameSettings::fromHeader(std::span<const uint8_t>(h.data(), 100)).ok());
  std::vector<uint8_t> bad = blankHeader(0x20000);
  CHECK_FALSE(GameSettings::fromHeader(bad).ok());
  std::vector<uint8_t> old = blankHeader(0x10000);
  old[0x5A4] = 3;
  old[0x5A5] = 1;
  auto parsed = GameSettings::fromHeader(old);
  REQUIRE(parsed.ok());
  CHECK(parsed.value().videoMode == 0);
  CHECK(parsed.value().windowMode == 0);
}

// The `GAMES` header archived with each oracle session holds the settings it was played with: fight 2, shoot 0, duel camera
// orbit off for sessions 5 to 7; fight 1, shoot 1, orbit on for sessions 2 to 4.
TEST_CASE("Oracle: settings in the sessions' GAMES headers") {
  const char* traces = std::getenv("OMIKRON_ORACLE_TRACES");
  if (traces == nullptr) return;
  const struct {
    const char* dir;
    int fight, shoot, orbit;
    uint32_t clip;
  } expected[] = {{"Session 2", 1, 1, 1, 150}, {"Session 4", 1, 1, 1, 150}, {"Session 5", 2, 0, 0, 200}, {"Session 7", 2, 0, 0, 200}};
  // Session 7's `GAMES` file is the one from the training fight.
  size_t checked = 0;
  for (const auto& e : expected) {
    const std::filesystem::path path = std::filesystem::path(traces) / e.dir / "GAMES";
    if (!std::filesystem::exists(path)) continue;
    std::ifstream in(path, std::ios::binary);
    std::vector<uint8_t> header(GameSettings::kHeaderSize);
    REQUIRE(in.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size())));
    auto parsed = GameSettings::fromHeader(header);
    REQUIRE(parsed.ok());
    CHECK_MESSAGE(parsed.value().shootDifficulty == e.shoot, e.dir);
    CHECK_MESSAGE(parsed.value().duelOrbit == e.orbit, e.dir);
    CHECK_MESSAGE(parsed.value().clipDistance == e.clip, e.dir);
    CHECK_MESSAGE(parsed.value().fightDifficulty == e.fight, e.dir);
    ++checked;
  }
  CHECK(checked == 4);
}
