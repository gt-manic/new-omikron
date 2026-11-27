#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/iam_global.h"

using namespace omikron;
using namespace omikron::formats;

namespace {

void put32(std::vector<uint8_t>& b, size_t off, uint32_t v) { std::memcpy(&b[off], &v, 4); }
void put16(std::vector<uint8_t>& b, size_t off, uint16_t v) { std::memcpy(&b[off], &v, 2); }

template <class R>
std::string why(const R& r) {
  return r.ok() ? std::string() : r.error();
}

// Minimal GLOBAL: 2 scripts, 2 pairs (states 0 and 8), 1 destination, 1 camera, then the script.
std::vector<uint8_t> makeGlobal() {
  const size_t scriptsAt = 0x50, pairsAt = scriptsAt + 16, destAt = pairsAt + 16, cameraAt = destAt + 0x24,
               codeAt = cameraAt + 0x2C;
  std::vector<uint8_t> r(codeAt + 4, 0);

  put32(r, 0x00, 0x67);
  put32(r, 0x04, 0x013109DC);
  put32(r, 0x08, static_cast<uint32_t>(scriptsAt));
  put32(r, 0x0C, static_cast<uint32_t>(pairsAt));
  put32(r, 0x10, static_cast<uint32_t>(destAt));
  put32(r, 0x14, static_cast<uint32_t>(cameraAt));
  put16(r, 0x18, 2);
  put16(r, 0x1A, 2);
  put16(r, 0x1C, 1);
  put16(r, 0x1E, 1);
  for (int i = 0; i < 16; ++i) put16(r, 0x20 + 2 * i, static_cast<uint16_t>(i == 15 ? -1 : 100 + i));
  put16(r, 0x40, 330);
  put16(r, 0x42, 446);
  put16(r, 0x44, 448);
  put16(r, 0x46, 447);
  put16(r, 0x48, 198);

  put32(r, scriptsAt, static_cast<uint32_t>(codeAt));
  put16(r, scriptsAt + 4, 0x19);
  put32(r, scriptsAt + 8, static_cast<uint32_t>(codeAt + 1));
  put16(r, scriptsAt + 12, 4);

  put16(r, pairsAt, 10);        // A
  put16(r, pairsAt + 2, 20);    // B
  put16(r, pairsAt + 4, 30);    // result
  put16(r, pairsAt + 6, 0);     // state 0: physical combination
  put16(r, pairsAt + 8, 11);
  put16(r, pairsAt + 10, 21);
  put16(r, pairsAt + 12, 31);
  put16(r, pairsAt + 14, 8);    // state 8: spell recipe

  put16(r, destAt, 790);
  put16(r, destAt + 2, 64);
  std::memcpy(&r[destAt + 4], "Lahoreh - Gare", 14);

  put32(r, cameraAt, 256);
  put16(r, cameraAt + 0x18, 11);
  put16(r, cameraAt + 0x1A, 12);
  put16(r, cameraAt + 0x1E, 910);

  r[codeAt] = 0x07;
  r[codeAt + 1] = 0x03;
  return r;
}

uint64_t fnv(uint64_t h, const void* p, size_t n) {
  const auto* b = static_cast<const uint8_t*>(p);
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 0x100000001B3ULL;
  return h;
}

// Canonical stream: same definition as tools/gen_iam_global_golden.py.
uint64_t globalHash(const Global& g) {
  std::vector<uint8_t> s;
  auto u32 = [&](int64_t v) {
    const uint32_t x = static_cast<uint32_t>(v);
    const auto* p = reinterpret_cast<const uint8_t*>(&x);
    s.insert(s.end(), p, p + 4);
  };
  auto str = [&](const std::string& t) {
    s.insert(s.end(), t.begin(), t.end());
    s.push_back(0);
  };
  u32(g.signature[0]);
  u32(g.signature[1]);
  u32(static_cast<int64_t>(g.scripts.size()));
  u32(static_cast<int64_t>(g.pairs.size()));
  u32(static_cast<int64_t>(g.destinations.size()));
  u32(static_cast<int64_t>(g.cameras.size()));
  for (const GlobalEventScript& e : g.scripts) {
    u32(e.scriptOffset);
    u32(e.type);
    u32(e.padding);
  }
  for (const GlobalPair& p : g.pairs) {
    u32(p.idA);
    u32(p.idB);
    u32(p.result);
    u32(p.state);
    u32(p.rawState);
  }
  for (const GlobalDestination& d : g.destinations) {
    u32(d.address);
    u32(d.area);
    str(d.label);
  }
  for (const CameraRecord& c : g.cameras) {
    for (int32_t v : c.position) u32(v);
    for (int32_t v : c.target) u32(v);
    for (int32_t v : c.rawPosition) u32(v);
    for (int32_t v : c.rawTarget) u32(v);
    for (int64_t v : {int64_t{c.tag}, int64_t{c.mode}, int64_t{c.roll}, int64_t{c.fov}, int64_t{c.rawRoll},
                      int64_t{c.rawFov}, int64_t{c.aimBindMode}, int64_t{c.pivotBindMode},
                      int64_t{c.aimSmoothing}, int64_t{c.positionSmoothing}, int64_t{c.angleSmoothing},
                      int64_t{c.reserved}}) {
      u32(v);
    }
  }
  for (int16_t v : g.objectIds) u32(v);
  u32(g.specialObject);
  for (int16_t v : g.messageObjects) u32(v);
  u32(g.adviceVariable);
  s.insert(s.end(), g.reserved.begin(), g.reserved.end());
  s.insert(s.end(), g.record.begin(), g.record.end());
  return fnv(0xCBF29CE484222325ULL, s.data(), s.size());
}

}  // namespace

TEST_CASE("GLOBAL: minimal file") {
  const auto result = parseGlobal(makeGlobal());
  REQUIRE_MESSAGE(result.ok(), why(result));
  const Global& g = result.value();

  CHECK(g.signature[0] == 0x67);
  CHECK(g.signature[1] == 0x013109DC);

  REQUIRE(g.scripts.size() == 2);
  CHECK(g.scripts[0].type == 0x19);
  CHECK(g.scriptFrom(g.scripts[0].scriptOffset)[0] == 0x07);
  CHECK(g.scripts[1].type == 4);

  REQUIRE(g.pairs.size() == 2);
  CHECK(g.pairs[0].idA == 10);
  CHECK(g.pairs[0].result == 30);
  CHECK(g.pairs[0].rawState == 0);
  CHECK(g.pairs[0].state == 0);
  CHECK(g.pairs[1].rawState == 8);  // 8 on disk becomes 1 in memory
  CHECK(g.pairs[1].state == 1);

  REQUIRE(g.destinations.size() == 1);
  CHECK(g.destinations[0].address == 790);
  CHECK(g.destinations[0].area == 64);
  CHECK(g.destinations[0].label == "Lahoreh - Gare");

  REQUIRE(g.cameras.size() == 1);
  CHECK(g.cameras[0].position[0] == 38);
  CHECK(g.cameras[0].rawFov == 910);
  CHECK(g.cameras[0].fov == 79);

  CHECK(g.objectIds[0] == 100);
  CHECK(g.objectIds[15] == -1);
  CHECK(g.specialObject == 330);
  CHECK(g.messageObjects[0] == 446);
  CHECK(g.messageObjects[1] == 448);
  CHECK(g.messageObjects[2] == 447);
  CHECK(g.adviceVariable == 198);
}

TEST_CASE("GLOBAL: invalid files are rejected") {
  SUBCASE("too short") { CHECK_FALSE(parseGlobal(std::vector<uint8_t>(0x20, 0)).ok()); }
  SUBCASE("negative count") {
    auto r = makeGlobal();
    put16(r, 0x1A, static_cast<uint16_t>(-1));
    CHECK_FALSE(parseGlobal(r).ok());
  }
  SUBCASE("table outside the file") {
    auto r = makeGlobal();
    put16(r, 0x1C, 1000);
    CHECK_FALSE(parseGlobal(r).ok());
  }
  SUBCASE("script outside the file") {
    auto r = makeGlobal();
    put32(r, 0x50, 999999);
    CHECK_FALSE(parseGlobal(r).ok());
  }
}

// Corpus: needs the game installation (OMIKRON_GAME_DIR). Hash from tools/gen_iam_global_golden.py.
TEST_CASE("Corpus: IAM\\GLOBAL decodes like the reference decoder") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }

  uint64_t expected = 0;
  {
    std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/iam_global_golden.tsv");
    REQUIRE(in.good());
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      std::istringstream ls(line);
      std::string f[6];
      for (auto& x : f) std::getline(ls, x, '\t');
      expected = std::stoull(f[5], nullptr, 16);
    }
  }

  const GameFiles files(gameDir);
  const auto bytes = files.read("IAM/GLOBAL");
  REQUIRE(bytes.ok());
  CHECK(bytes.value().size() == 6760);
  const auto global = parseGlobal(bytes.value());
  REQUIRE_MESSAGE(global.ok(), why(global));
  const Global& g = global.value();

  CHECK(globalHash(g) == expected);

  // Known counts and values.
  CHECK(g.signature[0] == 0x67);
  CHECK(g.signature[1] == 0x013109DC);
  CHECK(g.scripts.size() == 11);
  CHECK(g.pairs.size() == 11);
  CHECK(g.destinations.size() == 39);
  CHECK(g.cameras.size() == 4);
  CHECK(g.specialObject == 330);
  CHECK(g.messageObjects[0] == 446);
  CHECK(g.messageObjects[1] == 448);
  CHECK(g.messageObjects[2] == 447);
  CHECK(g.adviceVariable == 198);
  CHECK(g.objectIds[15] == -1);

  size_t states8 = 0, states0 = 0;
  for (const GlobalPair& p : g.pairs) {
    if (p.rawState == 8) ++states8;
    if (p.rawState == 0) ++states0;
    CHECK(p.state == (p.rawState != 0 ? 1 : 0));
  }
  CHECK(states8 == 6);  // 3 spells and 3 variants
  CHECK(states0 == 5);  // physical combinations

  // The 39 destinations: 16 + 17 + 4 + 2 in areas 0, 1, 64 and 101.
  size_t area0 = 0, area1 = 0, area64 = 0, area101 = 0;
  for (const GlobalDestination& d : g.destinations) {
    if (d.area == 0) ++area0;
    if (d.area == 1) ++area1;
    if (d.area == 64) ++area64;
    if (d.area == 101) ++area101;
  }
  CHECK(area0 == 16);
  CHECK(area1 == 17);
  CHECK(area64 == 4);
  CHECK(area101 == 2);
  CHECK(g.cameras[2].fov == 79);  // "CAM GLOBAL BUSTE J": 910 -> 79 whole degrees
}
