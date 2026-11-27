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
#include "formats/iam_container.h"
#include "formats/iam_scene.h"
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

// Minimal scene: one entry in each table, texts, and a script at the end.
std::vector<uint8_t> makeScene() {
  const size_t spawnAt = 0x44, placementAt = spawnAt + 0x14, zoneAt = placementAt + 0x18;
  const size_t objectAt = zoneAt + 0x44, persoAt = objectAt + 0x18, shortAt = persoAt + 0x114;
  const size_t cameraAt = shortAt + 0x10, addressAt = cameraAt + 0x2C, textAt = addressAt + 8;
  const char texts[] = "Tatouage\0Aime la justice\0";
  const size_t scriptAt = textAt + sizeof(texts) - 1;
  std::vector<uint8_t> r(scriptAt + 3, 0);

  put32(r, 0x04, static_cast<uint32_t>(scriptAt));  // entry script
  put32(r, 0x08, static_cast<uint32_t>(spawnAt));
  put32(r, 0x0C, static_cast<uint32_t>(placementAt));
  put32(r, 0x10, static_cast<uint32_t>(zoneAt));
  put32(r, 0x14, static_cast<uint32_t>(objectAt));
  put32(r, 0x18, static_cast<uint32_t>(persoAt));
  put32(r, 0x1C, static_cast<uint32_t>(shortAt));
  put32(r, 0x20, static_cast<uint32_t>(cameraAt));
  put32(r, 0x24, static_cast<uint32_t>(addressAt));
  for (size_t k = 0; k < 8; ++k) put16(r, 0x28 + 2 * k, k == 5 ? 1 : 1);  // one entry everywhere

  // spawn: position (1 m, 0, -1 m), angle 1024 = 90°
  put16(r, spawnAt, 0xFFFF);
  put16(r, spawnAt + 2, 77);
  put32(r, spawnAt + 4, 256);
  put32(r, spawnAt + 8, 0);
  put32(r, spawnAt + 12, static_cast<uint32_t>(-256));
  put16(r, spawnAt + 0x10, 1024);
  put16(r, spawnAt + 0x12, 12);
  // placement: 3 angles
  put16(r, placementAt, 0xFFFF);
  put16(r, placementAt + 2, 5);
  put16(r, placementAt + 0x10, 1024);
  put16(r, placementAt + 0x12, 2048);
  put16(r, placementAt + 0x14, 3072);
  put16(r, placementAt + 0x16, 3);
  // zone: mode 2 script, corners, sector, tag with the "single use" bit
  put32(r, zoneAt + 4, static_cast<uint32_t>(scriptAt));
  for (int c = 0; c < 4; ++c) {
    put32(r, zoneAt + 0x0C + 12 * c, 256);   // x = 1 m
    put32(r, zoneAt + 0x10 + 12 * c, 0);     // y = 0
    put32(r, zoneAt + 0x14 + 12 * c, 512);   // z = 2 m
  }
  put16(r, zoneAt + 0x3C, 1024);  // 90°
  put16(r, zoneAt + 0x3E, 512);   // 45°
  put16(r, zoneAt + 0x40, 0x8123);
  put16(r, zoneAt + 0x42, 0xFFFF);
  // object definition
  put16(r, objectAt, 15);
  put16(r, objectAt + 10, 200);
  std::memcpy(&r[objectAt + 0x0E], "MEDIKITG", 8);
  // character
  put32(r, persoAt + 0x00, static_cast<uint32_t>(textAt));
  put32(r, persoAt + 0x04, static_cast<uint32_t>(textAt + 9));
  std::memcpy(&r[persoAt + 0x08], "KUMA'R 825", 10);
  std::memcpy(&r[persoAt + 0x28], "Adventurer", 10);
  std::memcpy(&r[persoAt + 0x48], "H1AVNT", 6);
  std::memcpy(&r[persoAt + 0x90], "KUM_FN", 6);
  put16(r, persoAt + 0xAA, 100);  // health
  put16(r, persoAt + 0x10E, 0xFFFF);
  put16(r, persoAt + 0x110, 136);
  // camera
  put32(r, cameraAt, 256);
  put16(r, cameraAt + 0x1E, 853);
  put16(r, cameraAt + 0x1A, 12);
  // address
  put32(r, addressAt, static_cast<uint32_t>(scriptAt));
  put32(r, addressAt + 4, 2);
  // texts, then script (0x07 0x03)
  std::memcpy(&r[textAt], texts, sizeof(texts) - 1);
  r[scriptAt] = 0x07;
  r[scriptAt + 1] = 0x03;
  return r;
}

}  // namespace

TEST_CASE("SCENE: LoadSceneResource unit conversions") {
  CHECK(convertCoordinate(256) == 38);       // 1 m = 39.37, minus 1.0
  CHECK(convertCoordinate(0) == -1);
  CHECK(convertCoordinate(-256) == -40);
  CHECK(convertZoneCornerY(0) == -10);       // -1, then -9
  CHECK(convertZoneCornerY(256) == 29);      // 38 - 9
  CHECK(convertAngle(1024) == 90);
  CHECK(convertAngle(2048) == 180);
  CHECK(convertAngle(4095) == 359);
  CHECK(convertAngle(-16) == -1);
}

TEST_CASE("SCENE: minimal scene parses one entry per table") {
  const auto result = parseScene(makeScene());
  REQUIRE_MESSAGE(result.ok(), why(result));
  const Scene& sc = result.value();

  REQUIRE(sc.spawns.size() == 1);
  CHECK(sc.spawns[0].slot == -1);
  CHECK(sc.spawns[0].persoId == 77);
  CHECK(sc.spawns[0].position[0] == 38);
  CHECK(sc.spawns[0].position[1] == -1);
  CHECK(sc.spawns[0].position[2] == -40);
  CHECK(sc.spawns[0].angle == 90);
  CHECK(sc.spawns[0].flagBit == 12);  // not converted

  REQUIRE(sc.placements.size() == 1);
  CHECK(sc.placements[0].objectId == 5);
  CHECK(sc.placements[0].rotation[0] == 90);
  CHECK(sc.placements[0].rotation[1] == 180);
  CHECK(sc.placements[0].rotation[2] == 270);
  CHECK(sc.placements[0].flagsIndex == 3);

  REQUIRE(sc.zones.size() == 1);
  const SceneZone& z = sc.zones[0];
  CHECK(z.scriptMode[0] == 0);
  CHECK(z.scriptMode[1] == sc.entryScript);
  CHECK(z.corners[0][0] == 38);
  CHECK(z.corners[0][1] == -10);  // Y lowered by 9
  CHECK(z.corners[3][2] == convertCoordinate(512));
  CHECK(z.facingAngle == 90);
  CHECK(z.facingWidth == 45);
  CHECK(z.tag == 0x8123);
  CHECK(z.reserved == -1);

  REQUIRE(sc.objects.size() == 1);
  CHECK(sc.objects[0].id == 15);
  CHECK(sc.objects[0].value == 200);
  CHECK(sc.objects[0].name == "MEDIKITG");

  REQUIRE(sc.persos.size() == 1);
  const ScenePerso& p = sc.persos[0];
  CHECK(p.name == "KUMA'R 825");
  CHECK(p.job == "Adventurer");
  CHECK(p.controlBank[0] == "H1AVNT");
  CHECK(p.controlBank[1].empty());
  CHECK(p.model == "KUM_FN");
  CHECK(p.signs == "Tatouage");
  CHECK(p.interests == "Aime la justice");
  CHECK(p.runtimeSlot == -1);
  CHECK(p.id == 136);
  CHECK(p.i16At(0xAA) == 100);

  REQUIRE(sc.cameras.size() == 1);
  CHECK(sc.cameras[0].rawFov == 853);
  CHECK(sc.cameras[0].fov == 74);
  CHECK(sc.cameras[0].position[0] == 38);

  REQUIRE(sc.addresses.size() == 1);
  CHECK(sc.addresses[0].scriptOffset == sc.entryScript);
  CHECK(sc.addresses[0].group == 2);

  CHECK(sc.scriptFrom(sc.entryScript)[0] == 0x07);
  CHECK(sc.scriptFrom(sc.entryScript)[1] == 0x03);
}

TEST_CASE("SCENE: invalid records are rejected") {
  SUBCASE("too short") { CHECK_FALSE(parseScene(std::vector<uint8_t>(10, 0)).ok()); }
  SUBCASE("negative count") {
    auto r = makeScene();
    put16(r, 0x28, static_cast<uint16_t>(-1));
    CHECK_FALSE(parseScene(r).ok());
  }
  SUBCASE("table outside the record") {
    auto r = makeScene();
    put16(r, 0x2C, 500);  // 500 zones
    CHECK_FALSE(parseScene(r).ok());
  }
  SUBCASE("script outside the record") {
    auto r = makeScene();
    put32(r, 0x04, 99999);
    CHECK_FALSE(parseScene(r).ok());
  }
  SUBCASE("unterminated text") {
    auto r = makeScene();
    r[r.size() - 3] = 'x';  // last text byte before the script
    r[r.size() - 2] = 'y';
    r[r.size() - 1] = 'z';  // no NUL left after the second text
    // the Interests text is no longer terminated before the end of the record
    put32(r, 0x44 + 0x14 + 0x18 + 0x44 + 0x18 + 0x04, static_cast<uint32_t>(r.size() - 1));
    CHECK_FALSE(parseScene(r).ok());
  }
}

// Corpus: needs the game installation (OMIKRON_GAME_DIR). Hashes from tools/gen_iam_scene_golden.py.
TEST_CASE("SCENE: the 71 game scenes decode like the reference decoder") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }

  struct Row {
    size_t spawns, placements, zones, persos, cameras;
    uint64_t hash;
  };
  std::map<size_t, Row> golden;
  {
    std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/iam_scene_golden.tsv");
    REQUIRE(in.good());
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      std::istringstream ls(line);
      std::string f[7];
      for (auto& x : f) std::getline(ls, x, '\t');
      golden[std::stoull(f[0])] = {std::stoull(f[1]), std::stoull(f[2]), std::stoull(f[3]),
                                   std::stoull(f[4]), std::stoull(f[5]), std::stoull(f[6], nullptr, 16)};
    }
  }
  REQUIRE(golden.size() == 71);

  const GameFiles files(gameDir);
  const auto bytes = files.read("IAM/SCENE");
  REQUIRE(bytes.ok());
  const auto container = IamContainer::parse(bytes.value());
  REQUIRE(container.ok());
  REQUIRE(container.value().count() == 71);

  size_t spawns = 0, placements = 0, zones = 0, objects = 0, persos = 0, cameras = 0, addresses = 0, shortKeys = 0;
  for (size_t i = 0; i < 71; ++i) {
    const auto record = container.value().record(i);
    REQUIRE(record.ok());
    const auto scene = parseScene(record.value());
    REQUIRE_MESSAGE(scene.ok(), "scene " << i << ": " << why(scene));
    const Scene& sc = scene.value();
    const Row& row = golden.at(i);
    CHECK_MESSAGE(sc.spawns.size() == row.spawns, i);
    CHECK_MESSAGE(sc.zones.size() == row.zones, i);
    CHECK_MESSAGE(iamhash::sceneHash(sc) == row.hash, "scene " << i << ": hash differs");

    spawns += sc.spawns.size();
    placements += sc.placements.size();
    zones += sc.zones.size();
    objects += sc.objects.size();
    persos += sc.persos.size();
    cameras += sc.cameras.size();
    addresses += sc.addresses.size();
    shortKeys += sc.shortKeys.size();

    for (const SceneSpawn& s : sc.spawns) CHECK_MESSAGE(s.slot == -1, "scene " << i);
    for (const ScenePerso& p : sc.persos) CHECK_MESSAGE(p.runtimeSlot == -1, "scene " << i);
  }
  // Corpus totals.
  CHECK(spawns == 202);
  CHECK(placements == 124);
  CHECK(zones == 492);
  CHECK(objects == 124);
  CHECK(persos == 202);
  CHECK(cameras == 1571);
  CHECK(addresses == 10);
  CHECK(shortKeys == 0);
}
