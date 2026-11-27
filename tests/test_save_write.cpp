#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "formats/iam_state.h"
#include "formats/save_games.h"
#include "game/save_thumbnail.h"

using namespace omikron;
using namespace omikron::formats;

// Writing `IAM\GAMES` (`SaveCurrentGameToSlot`, `SaveScenarioState`, `SaveGamesDataBase`, `WriteSaveGameData`, `ClearSaveSlot`,
// `ClearSaveSlotsByName`) against the original machine code run in the emulator (tools/gen_save_golden.py ->
// save_golden.tsv). Inputs come from the generator below, the same as the script's.

namespace {

constexpr uint64_t kFnvOffset = 0xCBF29CE484222325ull, kFnvPrime = 0x100000001B3ull;

uint64_t fnv1a(std::span<const uint8_t> data) {
  uint64_t h = kFnvOffset;
  for (uint8_t b : data) h = (h ^ b) * kFnvPrime;
  return h;
}

struct Prng {  // the generator of `tools/gen_save_golden.py`: 64-bit LCG, high 32 bits
  uint64_t s;
  explicit Prng(uint64_t seed) : s(seed) {}
  uint32_t next() {
    s = s * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<uint32_t>(s >> 32);
  }
  std::vector<uint8_t> bytes(size_t n) {
    std::vector<uint8_t> out(n);
    for (uint8_t& b : out) b = static_cast<uint8_t>((next() >> 8) & 0xFF);
    return out;
  }
};

Prng stream(uint64_t seed, uint64_t k) { return Prng(seed * 1000003 + k); }
std::vector<uint8_t> makeBytes(uint64_t seed, uint64_t k, size_t n) { return stream(seed, k).bytes(n); }

constexpr uint32_t kLayoutOffsets[6] = {0x58C, 0x1064, 0x126C, 0x1314, 0x1398, 0x13FC};
constexpr uint16_t kLayoutCounts[6] = {694, 259, 670, 1032, 791, 4558};

// Synthetic scenario state: arbitrary bytes with the real layout of the six sections and a valid current area.
std::vector<uint8_t> makeBlob(uint64_t seed) {
  Prng p = stream(seed, 1);
  std::vector<uint8_t> b = p.bytes(0x2000);
  for (size_t i = 0; i < 6; ++i) std::memcpy(b.data() + 8 + 4 * i, &kLayoutOffsets[i], 4);
  for (size_t i = 0; i < 6; ++i) std::memcpy(b.data() + 0x20 + 2 * i, &kLayoutCounts[i], 2);
  const uint16_t area = static_cast<uint16_t>(p.next() % 259);
  std::memcpy(b.data() + 0x586, &area, 2);
  return b;
}

ScenarioState makeState(uint64_t seed) {
  auto state = ScenarioState::fromBuffer(makeBlob(seed));
  REQUIRE(state.ok());
  return std::move(state.value());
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

float bitsToFloat(const std::string& hex) { return std::bit_cast<float>(static_cast<uint32_t>(std::stoul(hex, nullptr, 16))); }
uint64_t hex64(const std::string& hex) { return std::stoull(hex, nullptr, 16); }

std::vector<std::vector<std::string>> goldenRows(char kind) {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/save_golden.tsv");
  REQUIRE(in.good());
  std::vector<std::vector<std::string>> rows;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string> f = split(line, '\t');
    if (f[0][0] == kind) rows.push_back(std::move(f));
  }
  return rows;
}

// The simulated file of `gen_save_golden.py`: old header, old slot content, markers in the other slots.
std::vector<uint8_t> makeFile(uint64_t seed, int slot, bool withSlot) {
  std::vector<uint8_t> file(kSaveFileSize, 0);
  const std::vector<uint8_t> oldHeader = makeBytes(seed, 6, kSaveHeaderSize);
  std::copy(oldHeader.begin(), oldHeader.end(), file.begin());
  if (withSlot) {
    const std::vector<uint8_t> oldSlot = makeBytes(seed, 5, kSaveSlotSize);
    std::copy(oldSlot.begin(), oldSlot.end(), file.begin() + static_cast<std::ptrdiff_t>(saveSlotOffset(slot)));
  }
  for (int s = 0; s < kSaveSlotCount; ++s) {
    if (s == slot) continue;
    std::fill_n(file.begin() + static_cast<std::ptrdiff_t>(saveSlotOffset(s)), 0x40, uint8_t{0xA5});
    std::fill_n(file.begin() + static_cast<std::ptrdiff_t>(saveSlotOffset(s + 1) - 0x10), 0x10, uint8_t{0x5A});
  }
  return file;
}

std::span<const uint8_t> view(const std::vector<uint8_t>& v, size_t off, size_t n) { return std::span<const uint8_t>(v).subspan(off, n); }

}  // namespace

TEST_CASE("Save: SaveScenarioState position, heading, area and copy match the original machine code") {
  size_t cases = 0;
  for (const auto& f : goldenRows('S')) {
    REQUIRE(f.size() == 16);
    const uint64_t seed = std::stoull(f[1]);
    const int16_t area = static_cast<int16_t>(std::stoull(f[2]));
    const int16_t linked = static_cast<int16_t>(std::stoll(f[3]));
    SavePose pose{true, bitsToFloat(f[5]), bitsToFloat(f[6]), bitsToFloat(f[7]), bitsToFloat(f[8])};
    ScenarioState state = makeState(seed);
    const std::array<uint8_t, kScenarioStateSize> copy = state.serializeForSave(area, linked, pose);
    int32_t raw[4];
    std::memcpy(raw, copy.data() + 0x2C, sizeof raw);
    for (int i = 0; i < 4; ++i) CHECK_MESSAGE(raw[i] == std::stoi(f[9 + static_cast<size_t>(i)]), "case " << seed << ", field " << i);
    int16_t rec[2];
    std::memcpy(rec, copy.data() + 0x586, sizeof rec);
    CHECK(rec[0] == std::stoi(f[13]));
    CHECK(rec[1] == std::stoi(f[14]));
    CHECK_MESSAGE(fnv1a(copy) == hex64(f[15]), "case " << seed << ": copy hash");
    CHECK(std::memcmp(copy.data(), state.bytes().data(), copy.size()) == 0);  // the live state receives the same fields as the copy
    ++cases;
  }
  CHECK(cases == 600);
}

TEST_CASE("Save: SaveScenarioState rounding rules for position and heading") {
  CHECK(ScenarioState::quantizePosition(0.0f) == 0);
  CHECK(ScenarioState::quantizePosition(-0.0f) == 0);
  // 1 unit: 6.5024 steps of 1/256 -> truncation, then the nearest of n and n + 1.
  CHECK(ScenarioState::quantizePosition(1.0f) == 7);   // 6.5024 truncated to 6, 7 is nearer
  CHECK(ScenarioState::quantizePosition(0.5f) == 3);   // 3.25 -> 3
  CHECK(ScenarioState::quantizePosition(-1.0f) == -6);  // -6.5024 truncated to -6: candidate -5 is farther, -7 is not tried
  CHECK(ScenarioState::quantizeAngle(0.0f) == 0);
  CHECK(ScenarioState::quantizeAngle(90.0f) == 1024);
  CHECK(ScenarioState::quantizeAngle(359.99f) == 4095);
  CHECK(ScenarioState::quantizeAngle(360.0f) == 0);
  CHECK(ScenarioState::quantizeAngle(-90.0f) == 3072);  // `& 0xFFF`: two's complement
}

TEST_CASE("Save: SaveScenarioState without an active character keeps the state position and heading") {
  ScenarioState state = makeState(7);
  const std::vector<uint8_t> before(state.bytes().begin(), state.bytes().end());
  const auto copy = state.serializeForSave(12, 34, SavePose{});
  CHECK(std::memcmp(copy.data() + 0x2C, before.data() + 0x2C, 16) == 0);
  CHECK(state.currentArea() == 12);
  CHECK(state.linkedScene() == 34);
}

TEST_CASE("Save: SaveCurrentGameToSlot rewritten file matches the original machine code") {
  const auto rows = goldenRows('C');
  CHECK(rows.size() == 24);
  for (const auto& f : rows) {
    REQUIRE(f.size() == 18);
    const uint64_t seed = std::stoull(f[1]);
    const int slot = std::stoi(f[2]);
    const int16_t area = static_cast<int16_t>(std::stoull(f[3]));
    const int16_t linked = static_cast<int16_t>(std::stoll(f[4]));
    SavePose pose{true, bitsToFloat(f[6]), bitsToFloat(f[7]), bitsToFloat(f[8]), bitsToFloat(f[9])};
    const uint32_t clock = static_cast<uint32_t>(std::stoull(f[10]));
    const uint32_t ms = static_cast<uint32_t>(std::stoull(f[11]));
    const uint32_t units = static_cast<uint32_t>(std::stoull(f[12]));
    ScenarioState state = makeState(seed);
    const auto stateBytes = state.serializeForSave(area, linked, pose);
    const std::vector<uint8_t> header = makeBytes(seed, 2, kSaveHeaderSize);
    const std::vector<uint8_t> nameBytes = makeBytes(seed, 3, kSaveNameSize);
    const std::vector<uint8_t> thumb = makeBytes(seed, 4, kSaveThumbnailSize);
    SaveSlotImage image;
    std::copy(nameBytes.begin(), nameBytes.end(), image.name.begin());
    image.clockTime = clock;
    image.subHour = static_cast<uint32_t>(gameTimeHourOffset(ms, units));
    image.state = stateBytes;
    image.thumbnail = thumb;
    std::vector<uint8_t> file = makeFile(seed, slot, true);
    const std::vector<uint8_t> original = file;
    const auto written = writeSaveSlot(file, slot, header, image);
    REQUIRE_MESSAGE(written.ok(), (written.ok() ? "" : written.error()));
    const size_t base = saveSlotOffset(slot);
    CHECK_MESSAGE(fnv1a(view(file, 0, kSaveHeaderSize)) == hex64(f[13]), "case " << seed << ": header");
    CHECK_MESSAGE(fnv1a(view(file, base, 0x20)) == hex64(f[14]), "case " << seed << ": name");
    CHECK_MESSAGE(fnv1a(view(file, base + 0x20, 8)) == hex64(f[15]), "case " << seed << ": clock and sub-hour");
    CHECK_MESSAGE(fnv1a(view(file, base + 0x28, kSaveStateSize)) == hex64(f[16]), "case " << seed << ": state");
    CHECK_MESSAGE(fnv1a(view(file, base + kSaveThumbnailOffset, kSaveThumbnailSize)) == hex64(f[17]), "case " << seed << ": thumbnail");
    // Nothing else changed: neither the other slots nor the size.
    CHECK(file.size() == kSaveFileSize);
    for (size_t i = kSaveHeaderSize; i < file.size(); ++i) {
      if (i >= base && i < base + kSaveSlotSize) continue;
      if (file[i] != original[i]) {
        FAIL("byte changed outside the slot: " << i);
        break;
      }
    }
  }
}

TEST_CASE("Save: GetGameTimeHourOffset is the signed remainder of game time by units per hour") {
  CHECK(gameTimeHourOffset(2630634, 3600000) == 2630634);
  CHECK(gameTimeHourOffset(3600000 + 5, 3600000) == 5);
  CHECK(gameTimeHourOffset(0xFFFFFF00u, 3600000) == -256);  // (int)ms is negative: the remainder keeps the dividend sign
  CHECK(gameTimeHourOffset(7, 0) == 0);                      // the original would divide by zero
}

TEST_CASE("Save: WriteSaveGameData new file and SaveGamesDataBase header replacement") {
  for (const auto& f : goldenRows('N')) {
    const uint64_t seed = std::stoull(f[1]);
    const std::vector<uint8_t> header = makeBytes(seed, 2, kSaveHeaderSize);
    auto file = makeNewSaveFile(header);
    REQUIRE(file.ok());
    CHECK(file.value().size() == kSaveHeaderSize + static_cast<size_t>(std::stoul(f[3])));  // the header and 0x802800 bytes of zero padding
    CHECK(fnv1a(view(file.value(), 0, kSaveHeaderSize)) == hex64(f[2]));
    CHECK(std::all_of(file.value().begin() + kSaveHeaderSize, file.value().end(), [](uint8_t b) { return b == 0; }));
  }
  for (const auto& f : goldenRows('H')) {
    const uint64_t seed = std::stoull(f[1]);
    const std::vector<uint8_t> header = makeBytes(seed, 2, kSaveHeaderSize);
    std::vector<uint8_t> file = makeFile(seed, -1, false);
    const std::vector<uint8_t> original = file;
    REQUIRE(replaceSaveHeader(file, header).ok());
    CHECK(fnv1a(view(file, 0, kSaveHeaderSize)) == hex64(f[2]));
    CHECK(std::equal(file.begin() + kSaveHeaderSize, file.end(), original.begin() + kSaveHeaderSize));
  }
}

TEST_CASE("Save: ClearSaveSlot and ClearSaveSlotsByName clear only the targeted slot names") {
  for (const auto& f : goldenRows('Z')) {
    const uint64_t seed = std::stoull(f[1]);
    const int slot = std::stoi(f[2]);
    std::vector<uint8_t> file(kSaveFileSize, 0);
    std::vector<uint8_t> name = makeBytes(seed, 5, 0x40);
    for (uint8_t& b : name) b |= 1;
    std::copy(name.begin(), name.end(), file.begin() + static_cast<std::ptrdiff_t>(saveSlotOffset(slot)));
    const std::vector<uint8_t> original = file;
    REQUIRE(clearSaveSlot(file, slot).ok());
    std::vector<size_t> changed;
    for (size_t i = 0; i < file.size(); ++i) {
      if (file[i] != original[i]) changed.push_back(i);
    }
    REQUIRE(changed.size() == 1);
    CHECK(changed[0] == std::stoull(f[3]));
    CHECK(file[changed[0]] == 0);
  }
  for (const auto& f : goldenRows('B')) {
    const uint64_t seed = std::stoull(f[1]);
    // The 256 slot names: the script's `table_names`.
    Prng p = stream(seed, 7);
    std::vector<uint8_t> file(kSaveFileSize, 0);
    for (int s = 0; s < kSaveSlotCount; ++s) {
      std::vector<uint8_t> n(32, 0);
      const uint32_t c = p.next() % 6;
      if (c == 1) std::memcpy(n.data(), "AAA", 3);
      else if (c == 2) {
        std::memcpy(n.data(), "AAA", 3);
        const std::vector<uint8_t> garbage = p.bytes(28);
        std::copy(garbage.begin(), garbage.end(), n.begin() + 4);
      } else if (c == 3) std::memcpy(n.data(), "BBB", 3);
      else if (c == 4) std::fill(n.begin(), n.end(), uint8_t{'C'});
      else if (c == 5) std::memcpy(n.data(), "AAB", 3);
      std::copy(n.begin(), n.end(), file.begin() + static_cast<std::ptrdiff_t>(saveSlotOffset(s)));
    }
    std::string query;
    for (size_t i = 0; i + 1 < f[2].size(); i += 2) query.push_back(static_cast<char>(std::stoi(f[2].substr(i, 2), nullptr, 16)));
    const std::vector<uint8_t> original = file;
    const auto cleared = clearSaveSlotsByName(file, query);
    REQUIRE(cleared.ok());
    std::string got;
    for (int s = 0; s < kSaveSlotCount; ++s) {
      const size_t off = saveSlotOffset(s);
      if (file[off] != original[off]) got += (got.empty() ? "" : ",") + std::to_string(s);
      CHECK(std::equal(file.begin() + static_cast<std::ptrdiff_t>(off) + 1, file.begin() + static_cast<std::ptrdiff_t>(off) + 0x8028, original.begin() + static_cast<std::ptrdiff_t>(off) + 1));
    }
    CHECK_MESSAGE(got == (f.size() > 3 ? f[3] : std::string()), "case " << seed << " (\"" << query << "\")");
    CHECK(cleared.value() == static_cast<int>(f.size() > 3 && !f[3].empty() ? split(f[3], ',').size() : 0));
  }
}

TEST_CASE("Save: write functions reject a short file and an out-of-range slot") {
  std::vector<uint8_t> shortFile(1000, 0);
  const std::vector<uint8_t> header(kSaveHeaderSize, 0);
  CHECK_FALSE(replaceSaveHeader(shortFile, header).ok());
  CHECK_FALSE(clearSaveSlot(shortFile, 0).ok());
  CHECK_FALSE(clearSaveSlotsByName(shortFile, "A").ok());
  std::vector<uint8_t> file(kSaveFileSize, 0);
  const std::vector<uint8_t> state(kSaveStateSize, 0), thumb(kSaveThumbnailSize, 0);
  SaveSlotImage image;
  image.state = state;
  image.thumbnail = thumb;
  CHECK_FALSE(writeSaveSlot(file, 256, header, image).ok());
  CHECK_FALSE(writeSaveSlot(file, -1, header, image).ok());
  CHECK(writeSaveSlot(file, 255, header, image).ok());
  CHECK_FALSE(clearSaveSlot(file, 256).ok());
  const std::vector<uint8_t> badHeader(10, 0);
  CHECK_FALSE(makeNewSaveFile(badHeader).ok());
  SaveSlotImage badImage;
  badImage.state = std::span<const uint8_t>(state).first(10);
  badImage.thumbnail = thumb;
  CHECK_FALSE(writeSaveSlot(file, 0, header, badImage).ok());
}

TEST_CASE("Save: thumbnail is 128 x 96 in 5-5-5 with the top five bits of each channel") {
  using omikron::game::PixelOrder;
  // A 256 x 192 image: red grows with the column, green with the row, blue is fixed.
  const int w = 256, h = 192;
  std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      uint8_t* p = &rgba[(static_cast<size_t>(y) * w + x) * 4];
      p[0] = static_cast<uint8_t>(x);
      p[1] = static_cast<uint8_t>(y);
      p[2] = 0xA8;
      p[3] = 0xFF;
    }
  }
  const auto thumb = omikron::game::makeSaveThumbnail(rgba, w, h, PixelOrder::Rgba);
  REQUIRE(thumb.size() == 0x3000);
  // Thumbnail pixel (x, y) comes from the center of the image's 2 x 2 block: column 2x + 1, row 2y + 1.
  for (const auto& [x, y] : std::vector<std::pair<int, int>>{{0, 0}, {127, 0}, {0, 95}, {127, 95}, {64, 48}}) {
    const uint16_t expected = static_cast<uint16_t>((((2 * x + 1) >> 3) << 10) | (((2 * y + 1) >> 3) << 5) | (0xA8 >> 3));
    CHECK(thumb[static_cast<size_t>(y * 128 + x)] == expected);
  }
  // Blue and red swapped when the byte order is BGRA.
  std::vector<uint8_t> bgra = rgba;
  for (size_t i = 0; i < bgra.size(); i += 4) std::swap(bgra[i], bgra[i + 2]);
  CHECK(omikron::game::makeSaveThumbnail(bgra, w, h, PixelOrder::Bgra) == thumb);
  CHECK((thumb[0] & 0x8000) == 0);  // bit 15 stays clear
  // A too-short or empty image: a black thumbnail.
  const auto empty = omikron::game::makeSaveThumbnail(std::span<const uint8_t>(), 0, 0, PixelOrder::Rgba);
  CHECK(std::all_of(empty.begin(), empty.end(), [](uint16_t v) { return v == 0; }));
}
