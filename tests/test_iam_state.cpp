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
#include "formats/iam_state.h"

using namespace omikron;
using namespace omikron::formats;

namespace {

void put32(std::vector<uint8_t>& b, size_t off, uint32_t v) { std::memcpy(&b[off], &v, 4); }
void put16(std::vector<uint8_t>& b, size_t off, uint16_t v) { std::memcpy(&b[off], &v, 2); }

template <class R>
std::string why(const R& r) {
  return r.ok() ? std::string() : r.error();
}

constexpr size_t align4(size_t n) { return (n + 3) & ~size_t{3}; }

// Synthetic state with small counts, in the engine layout (consecutive sections, 4-byte aligned).
struct Counts {
  uint16_t vars = 4, areaScene = 3, placements = 5, spawns = 10, addresses = 9, zones = 20;
};

std::vector<uint8_t> makeState(const Counts& c = {}) {
  std::vector<uint8_t> b(kScenarioStateSize, 0);
  put32(b, 0x00, 0x67);
  put32(b, 0x04, 0x013109DC);
  const uint16_t counts[6] = {c.vars, c.areaScene, c.placements, c.spawns, c.addresses, c.zones};
  const int bits[6] = {32, 16, 2, 1, 1, 1};
  size_t pos = 0x58C;
  for (int s = 0; s < 6; ++s) {
    put32(b, 0x08 + 4 * static_cast<size_t>(s), static_cast<uint32_t>(pos));
    put16(b, 0x20 + 2 * static_cast<size_t>(s), counts[s]);
    const size_t size = (size_t{counts[s]} * bits[s] + 7) / 8;
    pos += s == 5 ? size : align4(size);
  }
  put16(b, 0x586, 1);                          // current area
  put16(b, 0x588, static_cast<uint16_t>(-1));  // linked scene
  return b;
}

uint64_t fnv(uint64_t h, const void* p, size_t n) {
  const auto* b = static_cast<const uint8_t*>(p);
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 0x100000001B3ULL;
  return h;
}

// Canonical stream, defined as in tools/gen_iam_state_golden.py (bits and fields decoded).
uint64_t stateHash(const ScenarioState& st) {
  const auto bytes = st.bytes();
  std::vector<uint8_t> s;
  auto u32 = [&](int64_t v) {
    const uint32_t x = static_cast<uint32_t>(v);
    const auto* p = reinterpret_cast<const uint8_t*>(&x);
    s.insert(s.end(), p, p + 4);
  };
  auto i16 = [&](size_t off) {
    int16_t v;
    std::memcpy(&v, bytes.data() + off, 2);
    return v;
  };
  auto i32 = [&](size_t off) {
    int32_t v;
    std::memcpy(&v, bytes.data() + off, 4);
    return v;
  };
  u32(st.signature(0));
  u32(st.signature(1));
  constexpr ScenarioSection kSections[6] = {ScenarioSection::Variables,      ScenarioSection::AreaScene,
                                            ScenarioSection::PlacementFlags, ScenarioSection::SpawnBits,
                                            ScenarioSection::AddressBits,    ScenarioSection::ZoneBits};
  for (auto sec : kSections) u32(st.sectionCount(sec));
  for (auto sec : kSections) u32(st.sectionOffset(sec));
  for (int a = 0; a < 3; ++a) u32(st.positionRaw(a));
  u32(st.angleRaw());
  u32(st.currentArea());
  u32(st.linkedScene());
  u32(st.activePersoId());
  for (int list = 0; list < 3; ++list) {
    for (int16_t v : st.objectListSlots(list)) u32(v);
  }
  for (uint32_t i = 0; i < st.sectionCount(ScenarioSection::Variables); ++i) {
    u32(i32(st.sectionOffset(ScenarioSection::Variables) + 4 * i));
  }
  for (uint32_t i = 0; i < st.sectionCount(ScenarioSection::AreaScene) + 1; ++i) {  // + the padding entry
    u32(i16(st.sectionOffset(ScenarioSection::AreaScene) + 2 * i));
  }
  for (uint32_t i = 0; i < st.sectionCount(ScenarioSection::PlacementFlags); ++i) {
    u32((bytes[st.sectionOffset(ScenarioSection::PlacementFlags) + i / 4] >> ((i & 3) * 2)) & 3);
  }
  for (auto sec : {ScenarioSection::SpawnBits, ScenarioSection::AddressBits, ScenarioSection::ZoneBits}) {
    for (uint32_t i = 0; i < st.sectionCount(sec); ++i) u32((bytes[st.sectionOffset(sec) + i / 8] >> (i & 7)) & 1);
  }
  s.insert(s.end(), bytes.begin(), bytes.end());
  return fnv(0xCBF29CE484222325ULL, s.data(), s.size());
}

}  // namespace

TEST_CASE("Scenario state: layout and rejections") {
  const auto ok = ScenarioState::fromBuffer(makeState());
  REQUIRE_MESSAGE(ok.ok(), why(ok));
  CHECK(ok.value().currentArea() == 1);
  CHECK(ok.value().linkedScene() == -1);
  CHECK(ok.value().signature(0) == 0x67);
  CHECK(ok.value().sectionCount(ScenarioSection::SpawnBits) == 10);
  CHECK(ok.value().sectionOffset(ScenarioSection::Variables) == 0x58C);

  SUBCASE("wrong size") {
    CHECK_FALSE(ScenarioState::fromBuffer(std::vector<uint8_t>(0x1000, 0)).ok());
    CHECK_FALSE(ScenarioState::fromStartFile(std::vector<uint8_t>(0x1000, 0)).ok());
  }
  SUBCASE("misplaced section") {
    auto b = makeState();
    put32(b, 0x10, 0x600);
    CHECK_FALSE(ScenarioState::fromBuffer(b).ok());
  }
  SUBCASE("current area out of table") {
    auto b = makeState();
    put16(b, 0x586, 5);
    CHECK_FALSE(ScenarioState::fromBuffer(b).ok());
  }
  SUBCASE("sections past the buffer") {
    Counts c;
    c.zones = 60000;
    CHECK_FALSE(ScenarioState::fromBuffer(makeState(c)).ok());
  }
}

TEST_CASE("Scenario state: variables and area -> scene table") {
  auto r = ScenarioState::fromBuffer(makeState());
  REQUIRE(r.ok());
  ScenarioState& st = r.value();

  CHECK(st.getScenarioVariable(2).value() == 0);
  CHECK(st.setScenarioVariable(2, -7));
  CHECK(st.getScenarioVariable(2).value() == -7);
  CHECK(st.getScenarioVariable(1).value() == 0);  // neighbours unchanged
  CHECK_FALSE(st.getScenarioVariable(4).ok());    // Deviation: the original checks nothing; we do
  CHECK_FALSE(st.setScenarioVariable(-1, 1));

  CHECK(st.setAreaScene(1, 57));
  CHECK(st.getAreaScene(1).value() == 57);
  CHECK(st.getAreaScene(0).value() == 0);
  CHECK_FALSE(st.getAreaScene(3).ok());
}

TEST_CASE("Scenario state: bits and 2-bit fields with the original's sign extension") {
  Counts c;
  c.placements = 8;
  c.spawns = 16;
  auto r = ScenarioState::fromBuffer(makeState(c));
  REQUIRE(r.ok());
  ScenarioState& st = r.value();

  SUBCASE("2-bit fields: positions 0 to 2 plain, position 3 sign-extended") {
    for (int i = 0; i < 4; ++i) CHECK(st.setTwoBitFlag(i, static_cast<uint8_t>(i == 3 ? 3 : i + 1)));
    CHECK(st.getTwoBitFlag(0).value() == 1);
    CHECK(st.getTwoBitFlag(1).value() == 2);
    CHECK(st.getTwoBitFlag(2).value() == 3);
    CHECK(st.getTwoBitFlag(3).value() == -1);  // 3 in bits 6-7: (char)0xC0 >> 6
    CHECK(st.setTwoBitFlag(3, 2));
    CHECK(st.getTwoBitFlag(3).value() == -2);  // 2 in bits 6-7: (char)0x80 >> 6
    CHECK(st.setTwoBitFlag(3, 1));
    CHECK(st.getTwoBitFlag(3).value() == 1);
    // writing a field leaves its neighbours alone
    CHECK(st.setTwoBitFlag(1, 0));
    CHECK(st.getTwoBitFlag(0).value() == 1);
    CHECK(st.getTwoBitFlag(2).value() == 3);
    CHECK(st.setTwoBitFlag(2, 0xFF));  // only the low 2 bits of the value count
    CHECK(st.getTwoBitFlag(2).value() == 3);
    CHECK_FALSE(st.getTwoBitFlag(8).ok());
  }
  SUBCASE("spawn bits: bit 7 of a byte reads as -1") {
    CHECK(st.readScenarioFlagBit(3).value() == 0);
    CHECK(st.writeScenarioFlagBit(3, 1));
    CHECK(st.readScenarioFlagBit(3).value() == 1);
    CHECK(st.writeScenarioFlagBit(7, 1));
    CHECK(st.readScenarioFlagBit(7).value() == -1);  // sign extension of (char)0x80
    CHECK(st.readScenarioFlagBit(6).value() == 0);
    CHECK(st.writeScenarioFlagBit(15, 1));
    CHECK(st.readScenarioFlagBit(15).value() == -1);
    CHECK(st.writeScenarioFlagBit(3, 0));
    CHECK(st.readScenarioFlagBit(3).value() == 0);
    CHECK(st.readScenarioFlagBit(7).value() == -1);  // the neighbour stays set
    CHECK_FALSE(st.readScenarioFlagBit(16).ok());
    CHECK_FALSE(st.writeScenarioFlagBit(-1, 1));
  }
}

TEST_CASE("Scenario state: addresses and zones ignore tag bit 15") {
  auto r = ScenarioState::fromBuffer(makeState());
  REQUIRE(r.ok());
  ScenarioState& st = r.value();

  CHECK_FALSE(st.isAddressEnabled(4).value());
  CHECK(st.setAddressEnabled(4, true));
  CHECK(st.isAddressEnabled(4).value());
  CHECK_FALSE(st.isAddressEnabled(5).value());
  CHECK(st.setAddressEnabled(4, false));
  CHECK_FALSE(st.isAddressEnabled(4).value());
  CHECK_FALSE(st.isAddressEnabled(9).ok());

  CHECK(st.getScenarioFlag(2).value() == 0);
  CHECK(st.setTagZoneEnabled(0x8002, true));    // bit 15 ("single use") is masked: index 2
  CHECK(st.getScenarioFlag(2).value() == 1);
  CHECK(st.getScenarioFlag(0x8002).value() == 1);
  CHECK(st.setTagZoneEnabled(7, true));
  CHECK(st.getScenarioFlag(7).value() == -1);   // byte bit 7: sign extension
  CHECK_FALSE(st.getScenarioFlag(20).ok());
  CHECK_FALSE(st.setTagZoneEnabled(0x7FFF, true));
}

// Corpus: needs the game installation (OMIKRON_GAME_DIR). Hash from tools/gen_iam_state_golden.py.
TEST_CASE("Scenario state corpus: IAM\\START decodes like the reference decoder") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }

  uint64_t expected = 0;
  {
    std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/iam_start_golden.tsv");
    REQUIRE(in.good());
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      std::istringstream ls(line);
      std::string f[9];
      for (auto& x : f) std::getline(ls, x, '\t');
      expected = std::stoull(f[8], nullptr, 16);
    }
  }

  const GameFiles files(gameDir);
  const auto bytes = files.read("IAM/START");
  REQUIRE(bytes.ok());
  const auto start = ScenarioState::fromStartFile(bytes.value());
  REQUIRE_MESSAGE(start.ok(), why(start));
  const ScenarioState& st = start.value();

  CHECK(stateHash(st) == expected);

  CHECK(st.signature(0) == 0x67);
  CHECK(st.signature(1) == 0x013109DC);
  CHECK(st.sectionOffset(ScenarioSection::Variables) == 0x58C);
  CHECK(st.sectionOffset(ScenarioSection::AreaScene) == 0x1064);
  CHECK(st.sectionOffset(ScenarioSection::PlacementFlags) == 0x126C);
  CHECK(st.sectionOffset(ScenarioSection::SpawnBits) == 0x1314);
  CHECK(st.sectionOffset(ScenarioSection::AddressBits) == 0x1398);
  CHECK(st.sectionOffset(ScenarioSection::ZoneBits) == 0x13FC);
  CHECK(st.sectionCount(ScenarioSection::Variables) == 694);
  CHECK(st.sectionCount(ScenarioSection::AreaScene) == 259);
  CHECK(st.sectionCount(ScenarioSection::PlacementFlags) == 670);
  CHECK(st.sectionCount(ScenarioSection::SpawnBits) == 1032);
  CHECK(st.sectionCount(ScenarioSection::AddressBits) == 791);
  CHECK(st.sectionCount(ScenarioSection::ZoneBits) == 4558);
  CHECK(st.currentArea() == 118);
  CHECK(st.linkedScene() == -1);
  CHECK(st.positionRaw(0) == -1);
  CHECK(st.angleRaw() == -1);
  CHECK(st.activePersoId() == -1);
  CHECK(st.objectIds(0) == std::vector<int16_t>{6, 171});
  CHECK(st.objectIds(1) == std::vector<int16_t>{176, 163});
  CHECK(st.objectIds(2).empty());

  size_t variablesSet = 0, areasLinked = 0, spawns = 0, addresses = 0, zones = 0, ones = 0, threes = 0;
  for (int i = 0; i < 694; ++i) variablesSet += st.getScenarioVariable(i).value() != 0;
  for (int i = 0; i < 259; ++i) areasLinked += st.getAreaScene(i).value() != -1;
  for (int i = 0; i < 1032; ++i) {
    const int v = st.readScenarioFlagBit(i).value();
    spawns += v != 0;
    const bool plausible = (i & 7) == 7 ? (v == 0 || v == -1) : (v == 0 || v == 1);
    CHECK_MESSAGE(plausible, "bit " << i);
  }
  for (int i = 0; i < 791; ++i) addresses += st.isAddressEnabled(i).value();
  for (int i = 0; i < 4558; ++i) zones += st.getScenarioFlag(static_cast<uint32_t>(i)).value() != 0;
  for (int i = 0; i < 670; ++i) {
    const int v = st.getTwoBitFlag(i).value();
    ones += v == 1;
    threes += v == 3 || v == -1;  // 3 reads as -1 at position 3
  }
  CHECK(variablesSet == 0);
  CHECK(areasLinked == 0);
  CHECK(spawns == 628);
  CHECK(addresses == 289);
  CHECK(zones == 3834);
  CHECK(ones == 217);
  CHECK(threes == 453);
}

// Saves: reads the user's file only, with no committed hash (content changes with every game). Only checks that each used
// slot decodes and follows the layout.
TEST_CASE("Scenario state corpus: used IAM\\GAMES slots follow the state layout") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto games = files.read("IAM/GAMES");
  if (!games.ok()) {
    MESSAGE("IAM/GAMES missing: save test skipped");
    return;
  }
  const auto& g = games.value();
  constexpr size_t kBase = 0xDA8, kSlot = 0x8028, kStateAt = 0x28;
  size_t used = 0;
  for (size_t slot = 0; kBase + (slot + 1) * kSlot <= g.size(); ++slot) {
    const size_t at = kBase + slot * kSlot;
    if (!std::any_of(g.begin() + static_cast<long>(at), g.begin() + static_cast<long>(at) + 0x20,
                     [](uint8_t b) { return b != 0; })) {
      continue;
    }
    ++used;
    const auto state = ScenarioState::fromBuffer(
        std::span<const uint8_t>(g).subspan(at + kStateAt, kScenarioStateSize));
    CHECK_MESSAGE(state.ok(), "slot " << slot << ": " << why(state));
    if (state.ok()) {
      CHECK_MESSAGE(state.value().sectionCount(ScenarioSection::AreaScene) == 259, "slot " << slot);
      CHECK_MESSAGE(state.value().activePersoId() != 0, "slot " << slot);
    }
  }
  MESSAGE(used << " used save slot(s) checked");
}
