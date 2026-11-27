#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/iam_area.h"
#include "formats/iam_container.h"
#include "formats/iam_units.h"
#include "iam_scene_hash.h"

using namespace omikron;
using namespace omikron::formats;

namespace {

void put32(std::vector<uint8_t>& b, size_t off, uint32_t v) { std::memcpy(&b[off], &v, 4); }
void put16(std::vector<uint8_t>& b, size_t off, uint16_t v) { std::memcpy(&b[off], &v, 2); }

template <class R>
std::string why(const R& r) {
  return r.ok() ? std::string() : r.error();
}

// Minimal area: 0xB4-byte header, one spawn, one shortkey and one address.
std::vector<uint8_t> makeArea() {
  const size_t spawnAt = 0xB4, shortAt = spawnAt + 0x14, addressAt = shortAt + 0x10, scriptAt = addressAt + 8;
  std::vector<uint8_t> r(scriptAt + 2, 0);

  put32(r, 0x04, static_cast<uint32_t>(scriptAt));  // area entry script
  const int16_t stock[16] = {15, 16, 23, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
  std::memcpy(&r[0x08], stock, sizeof(stock));
  put32(r, 0x28, static_cast<uint32_t>(spawnAt));    // tables offset by 0x20
  put32(r, 0x2C, static_cast<uint32_t>(spawnAt));    // empty tables: valid pointer, zero count
  put32(r, 0x30, static_cast<uint32_t>(spawnAt));
  put32(r, 0x34, static_cast<uint32_t>(spawnAt));
  put32(r, 0x38, static_cast<uint32_t>(spawnAt));
  put32(r, 0x3C, static_cast<uint32_t>(shortAt));
  put32(r, 0x40, static_cast<uint32_t>(shortAt));
  put32(r, 0x44, static_cast<uint32_t>(addressAt));
  put16(r, 0x48, 1);  // 1 spawn
  put16(r, 0x52, 1);  // 1 shortkey
  put16(r, 0x56, 1);  // 1 address

  std::memcpy(&r[0x58], "ANEKBAH", 7);
  std::memcpy(&r[0x61], "ANEKFX", 6);
  std::memcpy(&r[0x85], "ASKY", 4);
  put16(r, 0x8E, 42);
  put32(r, 0x90, 0xD5E8F9);
  put32(r, 0x94, 0x78AAC5);
  put32(r, 0xA0, 80);
  put32(r, 0xA4, 0x201);
  put16(r, 0xAC, 3);
  put16(r, 0xB0, 2);
  put16(r, 0xB2, 1);

  put16(r, spawnAt, 0xFFFF);
  put16(r, spawnAt + 2, 9);
  put32(r, spawnAt + 4, 256);
  put16(r, spawnAt + 0x10, 1024);

  put32(r, shortAt, 256);                               // x = 1 m
  put32(r, shortAt + 4, 0);
  put32(r, shortAt + 8, static_cast<uint32_t>(-256));
  put16(r, shortAt + 0x0C, 2048);                       // 180°
  put16(r, shortAt + 0x0E, 790);                        // address id

  put32(r, addressAt, static_cast<uint32_t>(scriptAt));
  put32(r, addressAt + 4, 5);
  r[scriptAt] = 0x07;
  r[scriptAt + 1] = 0x03;
  return r;
}

}  // namespace

TEST_CASE("AREA: minimal area, header and tables offset by 0x20") {
  const auto result = parseArea(makeArea());
  REQUIRE_MESSAGE(result.ok(), why(result));
  const Area& a = result.value();

  CHECK(a.entryScript != 0);
  CHECK(a.shopStock[0] == 15);
  CHECK(a.shopStock[2] == 23);
  CHECK(a.shopStock[3] == -1);
  CHECK(a.decor == "ANEKBAH");
  CHECK(a.effects == "ANEKFX");
  CHECK(a.map2d.empty());
  CHECK(a.sky == "ASKY");
  CHECK(a.music == 42);
  CHECK(a.dayColors[0] == 0xD5E8F9);
  CHECK(a.dayColors[1] == 0x78AAC5);
  CHECK(a.clipDistance == 80);
  CHECK(a.pshBank == 0x201);
  CHECK(a.slideBank == 3);
  CHECK(a.renderMode == 2);
  CHECK(a.renderByte == 1);

  REQUIRE(a.spawns.size() == 1);
  CHECK(a.spawns[0].persoId == 9);
  CHECK(a.spawns[0].position[0] == 38);
  CHECK(a.spawns[0].angle == 90);
  CHECK(a.placements.empty());
  CHECK(a.zones.empty());

  // Area shortkeys are converted (LoadAreaResource), scene ones are not.
  REQUIRE(a.shortKeys.size() == 1);
  CHECK(a.shortKeys[0].position[0] == 38);
  CHECK(a.shortKeys[0].position[1] == -1);
  CHECK(a.shortKeys[0].position[2] == -40);
  CHECK(a.shortKeys[0].angle == 180);
  CHECK(a.shortKeys[0].addressId == 790);

  REQUIRE(a.addresses.size() == 1);
  CHECK(a.addresses[0].group == 5);
  CHECK(a.scriptFrom(a.entryScript)[1] == 0x03);
}

TEST_CASE("AREA: the same table read as a scene is not converted") {
  // Same bytes: `parseSceneTables` leaves shortkeys raw when `convertShortKeys == false`.
  auto r = makeArea();
  const auto asArea = parseSceneTables(r, 0x20, kAreaHeaderSize, true);
  const auto raw = parseSceneTables(r, 0x20, kAreaHeaderSize, false);
  REQUIRE(asArea.ok());
  REQUIRE(raw.ok());
  CHECK(asArea.value().shortKeys[0].position[0] == 38);
  CHECK(raw.value().shortKeys[0].position[0] == 256);
  CHECK(raw.value().shortKeys[0].angle == 2048);
}

TEST_CASE("AREA: invalid records are rejected") {
  SUBCASE("too short") { CHECK_FALSE(parseArea(std::vector<uint8_t>(0x80, 0)).ok()); }
  SUBCASE("negative count") {
    auto r = makeArea();
    put16(r, 0x4C, static_cast<uint16_t>(-3));
    CHECK_FALSE(parseArea(r).ok());
  }
  SUBCASE("table outside the record") {
    auto r = makeArea();
    put16(r, 0x52, 500);
    CHECK_FALSE(parseArea(r).ok());
  }
}

// Corpus: needs the game installation (OMIKRON_GAME_DIR). Hashes from tools/gen_iam_scene_golden.py (offset 0x20).
TEST_CASE("AREA corpus: all 259 areas decode like the reference decoder") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }

  struct Row {
    size_t spawns, placements, zones, persos, cameras, shortKeys;
    uint64_t hash;
  };
  std::map<size_t, Row> golden;
  {
    std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/iam_area_golden.tsv");
    REQUIRE(in.good());
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      std::istringstream ls(line);
      std::string f[8];
      for (auto& x : f) std::getline(ls, x, '\t');
      golden[std::stoull(f[0])] = {std::stoull(f[1]), std::stoull(f[2]), std::stoull(f[3]), std::stoull(f[4]),
                                   std::stoull(f[5]), std::stoull(f[6]), std::stoull(f[7], nullptr, 16)};
    }
  }
  REQUIRE(golden.size() == 259);

  const GameFiles files(gameDir);
  const auto bytes = files.read("IAM/AREA");
  REQUIRE(bytes.ok());
  const auto container = IamContainer::parse(bytes.value());
  REQUIRE(container.ok());
  REQUIRE(container.value().count() == 259);

  size_t spawns = 0, placements = 0, zones = 0, objects = 0, persos = 0, cameras = 0, shortKeys = 0,
         addresses = 0, withEntryScript = 0, withStock = 0, stockIds = 0;
  std::vector<bool> seenAddress(791, false);
  for (size_t i = 0; i < 259; ++i) {
    const auto record = container.value().record(i);
    REQUIRE(record.ok());
    const auto area = parseArea(record.value());
    REQUIRE_MESSAGE(area.ok(), "area " << i << ": " << why(area));
    const Area& a = area.value();
    const Row& row = golden.at(i);
    CHECK_MESSAGE(a.spawns.size() == row.spawns, i);
    CHECK_MESSAGE(a.shortKeys.size() == row.shortKeys, i);
    CHECK_MESSAGE(iamhash::areaHash(a) == row.hash, "area " << i << ": hash differs");

    spawns += a.spawns.size();
    placements += a.placements.size();
    zones += a.zones.size();
    objects += a.objects.size();
    persos += a.persos.size();
    cameras += a.cameras.size();
    shortKeys += a.shortKeys.size();
    addresses += a.addresses.size();
    if (a.entryScript) ++withEntryScript;
    size_t stock = 0;
    for (int16_t id : a.shopStock) stock += id != -1;
    if (stock) ++withStock;
    stockIds += stock;
    for (const SceneShortKey& k : a.shortKeys) {
      if (k.addressId >= 0 && k.addressId < 791) seenAddress[static_cast<size_t>(k.addressId)] = true;
    }
  }
  // Expected corpus totals.
  CHECK(spawns == 830);
  CHECK(placements == 546);
  CHECK(zones == 4066);
  CHECK(objects == 546);
  CHECK(persos == 830);
  CHECK(cameras == 3806);
  CHECK(shortKeys == 791);
  CHECK(addresses == 133);
  CHECK(withEntryScript == 117);
  CHECK(withStock == 40);
  CHECK(stockIds == 300);
  // Shortkey address ids are a permutation of 0..790.
  CHECK(std::count(seenAddress.begin(), seenAddress.end(), true) == 791);
}
