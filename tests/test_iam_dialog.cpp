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
#include "formats/iam_dialog.h"
#include "formats/iam_units.h"

using namespace omikron;
using namespace omikron::formats;

namespace {

void put32(std::vector<uint8_t>& b, size_t off, uint32_t v) { std::memcpy(&b[off], &v, 4); }
void put16(std::vector<uint8_t>& b, size_t off, uint16_t v) { std::memcpy(&b[off], &v, 2); }

template <class R>
std::string why(const R& r) {
  return r.ok() ? std::string() : r.error();
}

// Minimal dialog: 1 entry, 1 camera, then the script and the 6 text strings.
std::vector<uint8_t> makeDialog() {
  const size_t entryAt = 8, cameraAt = entryAt + 0x40, dataAt = cameraAt + 0x2C;
  const uint8_t script[] = {0x07, 0x03};  // arbitrary content; only the offset matters
  const char text[] = "Bonjour\0Un\0Deux\0Trois\0Quatre\0Suite tr\xe8s\0";  // 0xE8 = 'è' in CP1252
  std::vector<uint8_t> r(dataAt + sizeof(script) + sizeof(text) - 1, 0);

  put16(r, 0, static_cast<uint16_t>(-3));  // owner: may be a negative id
  put16(r, 2, 1);
  put16(r, 4, 1);
  put16(r, 6, 1);

  put32(r, entryAt + 0x04, static_cast<uint32_t>(dataAt));  // choice 1 condition
  put32(r, entryAt + 0x14, static_cast<uint32_t>(dataAt));  // choice 1 validation script
  put32(r, entryAt + 0x20, static_cast<uint32_t>(dataAt + sizeof(script)));
  put16(r, entryAt + 0x24, 7);
  put16(r, entryAt + 0x26, static_cast<uint16_t>(-1));
  put16(r, entryAt + 0x2C, 42);
  std::memcpy(&r[entryAt + 0x2E], "A1B2C3", 6);
  put16(r, entryAt + 0x38, 5);
  put16(r, entryAt + 0x3A, static_cast<uint16_t>(-1));
  put16(r, entryAt + 0x3C, 6);
  put16(r, entryAt + 0x3E, 9);

  put32(r, cameraAt + 0x00, 256);                              // 1 m
  put32(r, cameraAt + 0x04, static_cast<uint32_t>(-256));      // -1 m
  put32(r, cameraAt + 0x0C, 0);
  put16(r, cameraAt + 0x18, 228);
  put16(r, cameraAt + 0x1A, 12);
  put16(r, cameraAt + 0x1C, 4090);   // roll
  put16(r, cameraAt + 0x1E, 853);    // field of view
  put16(r, cameraAt + 0x20, static_cast<uint16_t>(-1));
  put16(r, cameraAt + 0x24, 5);

  std::memcpy(&r[dataAt], script, sizeof(script));
  std::memcpy(&r[dataAt + sizeof(script)], text, sizeof(text) - 1);
  return r;
}

uint64_t fnv(uint64_t h, const void* p, size_t n) {
  const auto* b = static_cast<const uint8_t*>(p);
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 0x100000001B3ULL;
  return h;
}

// Canonical stream: same definition as tools/gen_iam_dialog_golden.py.
uint64_t dialogHash(const Dialog& d) {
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
  u32(d.ownerTagId);
  u32(static_cast<int64_t>(d.entries.size()));
  u32(static_cast<int64_t>(d.cameras.size()));
  for (const DialogEntry& e : d.entries) {
    for (uint32_t v : e.visibilityScript) u32(v);
    for (uint32_t v : e.choiceScript) u32(v);
    u32(0);  // text offset: not kept, represented by the strings
    for (const std::string& t : e.text) str(t);
    for (int16_t v : e.nextEntryId) u32(v);
    u32(e.id);
    str(e.voice);
    for (int16_t v : e.menuCameras) u32(v);
    for (int16_t v : e.lineCameras) u32(v);
  }
  for (const DialogCamera& c : d.cameras) {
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
  s.insert(s.end(), d.record.begin(), d.record.end());
  return fnv(0xCBF29CE484222325ULL, s.data(), s.size());
}

}  // namespace

TEST_CASE("DIALOG: LoadDialogFile camera conversion") {
  // ftol(x × 100 / 256 × 0.3937007874015748 − 1.0), truncated toward zero
  CHECK(convertCoordinate(256) == 38);    // 1 m = 39.37 units, minus 1.0: 38.37
  CHECK(convertCoordinate(0) == -1);      // -1.0
  CHECK(convertCoordinate(-256) == -40);  // -39.37 - 1.0 = -40.37 truncated toward zero
  CHECK(convertCoordinate(25600) == 3936);
  CHECK(convertAngle(853) == 74);         // 74.97° truncated
  CHECK(convertAngle(910) == 79);
  CHECK(convertAngle(967) == 84);
  CHECK(convertAngle(4090) == 359);
  CHECK(convertAngle(0) == 0);
  CHECK(convertAngle(-16) == -1);         // truncated toward zero: -1.41
}

TEST_CASE("DIALOG: minimal record") {
  const auto result = parseDialog(makeDialog());
  REQUIRE_MESSAGE(result.ok(), why(result));
  const Dialog& d = result.value();

  CHECK(d.ownerTagId == -3);
  REQUIRE(d.entries.size() == 1);
  REQUIRE(d.cameras.size() == 1);

  const DialogEntry& e = d.entries[0];
  CHECK(e.visibilityScript[0] == 0);
  CHECK(e.visibilityScript[1] != 0);
  CHECK(e.choiceScript[1] == e.visibilityScript[1]);
  CHECK(e.text[0] == "Bonjour");
  CHECK(e.text[1] == "Un");
  CHECK(e.text[4] == "Quatre");
  CHECK(e.text[5] == "Suite tr\xc3\xa8s");  // UTF-8
  // The dialogue panel reads the original bytes: its fonts are indexed by CP1252 byte (French version accents).
  CHECK(e.textRaw[5] == "Suite tr\xe8s");
  CHECK(e.textRaw[0] == "Bonjour");
  CHECK(e.nextEntryId[0] == 7);
  CHECK(e.nextEntryId[1] == -1);
  CHECK(e.id == 42);
  CHECK(e.voice == "A1B2C3");
  CHECK(e.menuCameras[0] == 5);
  CHECK(e.menuCameras[1] == -1);
  CHECK(e.lineCameras[1] == 9);

  // The script starts at the given offset and runs to the end of the record.
  CHECK(d.scriptFrom(e.visibilityScript[1])[0] == 0x07);
  CHECK(d.scriptFrom(e.visibilityScript[1])[1] == 0x03);

  const DialogCamera& c = d.cameras[0];
  CHECK(c.rawPosition[0] == 256);
  CHECK(c.position[0] == 38);
  CHECK(c.position[1] == -40);
  CHECK(c.rawRoll == 4090);
  CHECK(c.roll == 359);
  CHECK(c.rawFov == 853);
  CHECK(c.fov == 74);
  CHECK(c.tag == 228);
  CHECK(c.mode == 12);
  CHECK(c.aimBindMode == -1);
  CHECK(c.aimSmoothing == 5);
}

TEST_CASE("DIALOG: invalid records are rejected") {
  SUBCASE("too short") { CHECK_FALSE(parseDialog(std::vector<uint8_t>(4, 0)).ok()); }
  SUBCASE("entries outside the record") {
    auto r = makeDialog();
    put16(r, 2, 400);
    CHECK_FALSE(parseDialog(r).ok());
  }
  SUBCASE("negative count") {
    auto r = makeDialog();
    put16(r, 2, static_cast<uint16_t>(-1));
    CHECK_FALSE(parseDialog(r).ok());
  }
  SUBCASE("camera count duplicate differs") {
    auto r = makeDialog();
    put16(r, 6, 2);
    CHECK_FALSE(parseDialog(r).ok());
  }
  SUBCASE("script outside the record") {
    auto r = makeDialog();
    put32(r, 8 + 0x04, 100000);
    CHECK_FALSE(parseDialog(r).ok());
  }
  SUBCASE("unterminated text") {
    auto r = makeDialog();
    r.back() = 'x';  // no trailing NUL
    CHECK_FALSE(parseDialog(r).ok());
  }
}

// Needs the game installation (OMIKRON_GAME_DIR). Hashes from tools/gen_iam_dialog_golden.py.
TEST_CASE("Corpus: the 420 dialogs decode like the reference decoder") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }

  struct Row {
    size_t entries, cameras;
    uint64_t hash;
  };
  std::map<size_t, Row> golden;
  {
    std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/iam_dialog_golden.tsv");
    REQUIRE(in.good());
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      std::istringstream ls(line);
      std::string i, e, c, h;
      std::getline(ls, i, '\t');
      std::getline(ls, e, '\t');
      std::getline(ls, c, '\t');
      std::getline(ls, h, '\t');
      golden[std::stoull(i)] = {std::stoull(e), std::stoull(c), std::stoull(h, nullptr, 16)};
    }
  }
  REQUIRE(golden.size() == 420);

  const GameFiles files(gameDir);
  const auto bytes = files.read("IAM/DIALOG");
  REQUIRE(bytes.ok());
  const auto container = IamContainer::parse(bytes.value());
  REQUIRE(container.ok());
  REQUIRE(container.value().count() == 420);

  size_t entries = 0, cameras = 0, voices = 0, withCondition = 0;
  for (size_t i = 0; i < 420; ++i) {
    const auto record = container.value().record(i);
    REQUIRE(record.ok());
    const auto dialog = parseDialog(record.value());
    REQUIRE_MESSAGE(dialog.ok(), "dialog " << i << ": " << why(dialog));
    const Dialog& d = dialog.value();
    const Row& row = golden.at(i);
    CHECK_MESSAGE(d.entries.size() == row.entries, i);
    CHECK_MESSAGE(d.cameras.size() == row.cameras, i);
    CHECK_MESSAGE(dialogHash(d) == row.hash, "dialog " << i << ": hash differs");

    for (const DialogEntry& e : d.entries) {
      ++entries;
      if (!e.voice.empty()) ++voices;
      for (uint32_t s : e.visibilityScript) withCondition += s != 0;
      for (uint32_t s : e.visibilityScript) {
        if (s != 0) CHECK_MESSAGE(s < d.record.size(), i);
      }
    }
    cameras += d.cameras.size();
  }
    CHECK(entries == 1382);
  CHECK(cameras == 1923);
  CHECK(voices == 1156);
  CHECK(withCondition == 247);
}
