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
#include "formats/three_do.h"
#include "formats/three_dt.h"

using namespace omikron;
using namespace omikron::formats;

namespace {

void put32(std::vector<uint8_t>& b, size_t off, uint32_t v) { std::memcpy(&b[off], &v, 4); }
void put16(std::vector<uint8_t>& b, size_t off, uint16_t v) { std::memcpy(&b[off], &v, 2); }

struct EntrySpec {
  std::string name;
  uint32_t dataSize;
  uint8_t format;
  uint16_t w, h;
};

// Builds a minimal `.3DO`: header, root node (texture count at +0xD0), table.
std::vector<uint8_t> makeThreeDo(const std::vector<EntrySpec>& entries, uint32_t version = 4) {
  const size_t rootOff = 0x2C, rootSize = 0x100, tableOff = rootOff + rootSize;
  std::vector<uint8_t> b(tableOff + entries.size() * 0x50, 0);
  put32(b, 0, kThreeDoMagic);
  put32(b, 4, version);
  put32(b, 8, static_cast<uint32_t>(rootOff));
  put32(b, 0x0C, static_cast<uint32_t>(tableOff));
  put32(b, rootOff + 0xD0, static_cast<uint32_t>(entries.size()));
  for (size_t i = 0; i < entries.size(); ++i) {
    const size_t e = tableOff + i * 0x50;
    std::memcpy(&b[e], entries[i].name.c_str(), entries[i].name.size());
    put32(b, e + 0x3C, entries[i].dataSize);
    b[e + 0x48] = entries[i].format;
    put16(b, e + 0x4C, entries[i].w);
    put16(b, e + 0x4E, entries[i].h);
  }
  return b;
}

// Error message of a Result, or an empty string (avoids a `?:` inside message macros).
template <class R>
std::string why(const R& r) {
  return r.ok() ? std::string() : r.error();
}

uint64_t fnv1a(uint64_t h, const std::vector<uint8_t>& data) {
  for (uint8_t b : data) h = (h ^ b) * 0x100000001B3ULL;
  return h;
}

}  // namespace

TEST_CASE("3DO: the texture table is read and the header checked as in the original") {
  const auto file = makeThreeDo({{"ANISBUS", 16, 4, 4, 4}, {"AUTRE", 0x1234, 8, 256, 256}});
  const auto table = parseTextureTable(file);
  REQUIRE(table.ok());
  REQUIRE(table.value().size() == 2);
  CHECK(table.value()[0].name == "ANISBUS");
  CHECK(table.value()[0].isRaw());  // 16 bytes for 4 x 4
  CHECK(table.value()[0].paletteBytes() == 48);
  CHECK_FALSE(table.value()[1].isRaw());
  CHECK(table.value()[1].paletteBytes() == 768);

  CHECK_FALSE(parseTextureTable(makeThreeDo({}, 3)).ok());  // version 3 rejected (GUNBL2)
  auto badMagic = file;
  badMagic[0] ^= 0xFF;
  CHECK_FALSE(parseTextureTable(badMagic).ok());
  CHECK_FALSE(parseTextureTable(std::vector<uint8_t>(file.begin(), file.begin() + 0x20)).ok());
  CHECK(parseTextureTable(makeThreeDo({})).value().empty());

  auto truncated = file;
  truncated.resize(truncated.size() - 1);  // the last entry runs past the file
  CHECK_FALSE(parseTextureTable(truncated).ok());
}

TEST_CASE("3DT: palette then data, raw or compressed, in descriptor order") {
  // Texture 0: 16 colors, 2 x 2 raw. Texture 1: 16 colors, 4 x 2, LZSS: literal 0x05
  // then an RLE of 5 + 2 = 7 repeats, 8 bytes in all.
  const std::vector<uint8_t> lzss{0x05, 0x80, (5 << 2)};
  const auto file = makeThreeDo({{"A", 4, 4, 2, 2}, {"B", static_cast<uint32_t>(lzss.size()), 4, 4, 2}});
  const auto table = parseTextureTable(file);
  REQUIRE(table.ok());

  std::vector<uint8_t> dt;
  for (int i = 0; i < 48; ++i) dt.push_back(static_cast<uint8_t>(i));  // palette 0
  for (uint8_t v = 1; v <= 4; ++v) dt.push_back(v);
  for (int i = 0; i < 48; ++i) dt.push_back(static_cast<uint8_t>(100 + i));  // palette 1
  dt.insert(dt.end(), lzss.begin(), lzss.end());

  const auto decoded = decodeThreeDt(table.value(), dt);
  REQUIRE_MESSAGE(decoded.ok(), why(decoded));
  REQUIRE(decoded.value().textures.size() == 2);
  CHECK(decoded.value().trailingBytes == 0);

  const auto& t0 = decoded.value().textures[0];
  CHECK_FALSE(t0.wasCompressed);
  CHECK(t0.palette[47] == 47);
  CHECK(t0.indices == std::vector<uint8_t>{1, 2, 3, 4});

  const auto& t1 = decoded.value().textures[1];
  CHECK(t1.wasCompressed);
  CHECK(t1.palette[0] == 100);
  CHECK(t1.indices == std::vector<uint8_t>(8, 0x05));

  SUBCASE("trailing data is reported, not rejected") {
    auto longer = dt;
    longer.push_back(0);
    const auto r = decodeThreeDt(table.value(), longer);
    REQUIRE(r.ok());
    CHECK(r.value().trailingBytes == 1);
  }
  SUBCASE("truncated palette or data is rejected") {
    CHECK_FALSE(decodeThreeDt(table.value(), std::vector<uint8_t>(dt.begin(), dt.begin() + 20)).ok());
    CHECK_FALSE(decodeThreeDt(table.value(), std::vector<uint8_t>(dt.begin(), dt.end() - 1)).ok());
  }
}

TEST_CASE("3DT: a texture that does not decompress to width x height is rejected") {
  const std::vector<uint8_t> lzss{0x05, 0x80, (6 << 2)};  // literal + 8 repeats = 9 bytes
  const auto table = parseTextureTable(makeThreeDo({{"B", 3, 4, 4, 2}}));  // 8 expected
  REQUIRE(table.ok());
  std::vector<uint8_t> dt(48, 0);
  dt.insert(dt.end(), lzss.begin(), lzss.end());
  CHECK_FALSE(decodeThreeDt(table.value(), dt).ok());
}

// Real game data: needs the game installation (OMIKRON_GAME_DIR). Reference hashes come from the Python decoder
// (tools/gen_three_dt_golden.py).
TEST_CASE("3DT: all 635 game 3DO / 3DT pairs decode like the reference decoder") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }

  struct Row {
    std::string status;
    size_t textures;
    uint64_t hash;
  };
  std::map<std::string, Row> golden;
  {
    std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/three_dt_golden.tsv");
    REQUIRE(in.good());
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      std::istringstream ls(line);
      std::string path, status, n, hash;
      std::getline(ls, path, '\t');
      std::getline(ls, status, '\t');
      std::getline(ls, n, '\t');
      std::getline(ls, hash, '\t');
      golden[path] = {status, std::stoull(n), std::stoull(hash, nullptr, 16)};
    }
  }
  REQUIRE(golden.size() == 635);

  const GameFiles files(gameDir);
  size_t counted = 0, rejected = 0, textures = 0, compressed = 0;
  for (const char* dir : {"DECORS", "OBJETS", "PERSOS", "MISC"}) {
    const auto names = files.list(std::string("MESHES/") + dir);
    REQUIRE(names.ok());
    for (const std::string& name : names.value()) {
      std::string lowerName = name;
      std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(), ::tolower);
      if (lowerName.size() < 4 || lowerName.substr(lowerName.size() - 4) != ".3do") continue;
      ++counted;

      const std::string key = std::string(dir) + "/" + name;
      const auto it = golden.find(key);
      REQUIRE_MESSAGE(it != golden.end(), "missing from the hashes: " << key);

      const auto doFile = files.read("MESHES/" + key);
      REQUIRE(doFile.ok());
      const auto table = parseTextureTable(doFile.value());

      if (it->second.status == "bad_version") {
        // Version 3: the original rejects the file too ("bad version number").
        CHECK_MESSAGE(!table.ok(), key);
        ++rejected;
        continue;
      }
      REQUIRE_MESSAGE(table.ok(), key << ": " << (why(table)));

      const auto dtFile = files.read("MESHES/" + key.substr(0, key.size() - 4) + ".3DT");
      REQUIRE_MESSAGE(dtFile.ok(), key);
      const auto decoded = decodeThreeDt(table.value(), dtFile.value());
      REQUIRE_MESSAGE(decoded.ok(), key << ": " << (why(decoded)));
      CHECK_MESSAGE(decoded.value().trailingBytes == 0, key);

      uint64_t h = 0xCBF29CE484222325ULL;
      for (const auto& t : decoded.value().textures) {
        h = fnv1a(h, t.palette);
        h = fnv1a(h, t.indices);
        ++textures;
        compressed += t.wasCompressed ? 1 : 0;
      }
      CHECK_MESSAGE(decoded.value().textures.size() == it->second.textures, key);
      CHECK_MESSAGE(h == it->second.hash, key << ": hash differs");
    }
  }
  CHECK(counted == 635);
  CHECK(rejected == 1);
  CHECK(textures == 2533);   // 2534 entries minus GUNBL2's
  CHECK(compressed == 2497);  // 36 raw
}
