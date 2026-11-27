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
#include "core/text.h"
#include "formats/iam_container.h"
#include "formats/iam_objects.h"

using namespace omikron;
using namespace omikron::formats;

namespace {

void put32(std::vector<uint8_t>& b, size_t off, uint32_t v) { std::memcpy(&b[off], &v, 4); }
void put16(std::vector<uint8_t>& b, size_t off, uint16_t v) { std::memcpy(&b[off], &v, 2); }

// Synthetic container: `pages` directory pages, then 4-byte records (value 0xA0 + index) at the given
// indices; other entries stay empty.
std::vector<uint8_t> makeContainer(size_t pages, const std::vector<size_t>& indices) {
  std::vector<uint8_t> f(pages * 0x800 + indices.size() * 4, 0);
  size_t at = pages * 0x800;
  for (size_t i : indices) {
    put32(f, (i >> 8) * 0x800 + (i & 0xFF) * 8, static_cast<uint32_t>(at));
    put32(f, (i >> 8) * 0x800 + (i & 0xFF) * 8 + 4, 4);
    put32(f, at, 0xA0 + static_cast<uint32_t>(i));
    at += 4;
  }
  return f;
}

uint64_t fnv1a(uint64_t h, const uint8_t* data, size_t n) {
  for (size_t i = 0; i < n; ++i) h = (h ^ data[i]) * 0x100000001B3ULL;
  return h;
}

template <class R>
std::string why(const R& r) {
  return r.ok() ? std::string() : r.error();
}

}  // namespace

TEST_CASE("Text: CP1252 to UTF-8") {
  CHECK(cp1252ToUtf8("abc") == "abc");
  CHECK(cp1252ToUtf8("caf\xE9") == "caf\xC3\xA9");        // é
  CHECK(cp1252ToUtf8("20\xB0") == "20\xC2\xB0");           // °
  CHECK(cp1252ToUtf8("\x80") == "\xE2\x82\xAC");           // €: CP1252 only
  CHECK(cp1252ToUtf8("\x93x\x94") == "\xE2\x80\x9Cx\xE2\x80\x9D");  // curly quotes
  CHECK(cp1252ToUtf8("\x81") == "\xEF\xBF\xBD");           // undefined byte: U+FFFD
  const char field[8] = {'o', 'k', '\0', 'x', 'x', 'x', 'x', 'x'};
  CHECK(fixedFieldToUtf8(field, sizeof(field)) == "ok");   // stops at the first NUL
}

TEST_CASE("IAM: one-page directory") {
  auto c = IamContainer::parse(makeContainer(1, {0, 1, 2}));
  REQUIRE_MESSAGE(c.ok(), why(c));
  CHECK(c.value().count() == 3);
  const auto r = c.value().record(1);
  REQUIRE(r.ok());
  REQUIRE(r.value().size() == 4);
  uint32_t v;
  std::memcpy(&v, r.value().data(), 4);
  CHECK(v == 0xA1);
  CHECK_FALSE(c.value().record(3).ok());  // past the last record
}

TEST_CASE("IAM: multiple pages, record count is last non-empty + 1, gaps allowed") {
  auto c = IamContainer::parse(makeContainer(2, {0, 5, 258}));  // 258 is in the 2nd page
  REQUIRE_MESSAGE(c.ok(), why(c));
  CHECK(c.value().count() == 259);
  CHECK(c.value().record(258).ok());
  CHECK_FALSE(c.value().record(100).ok());  // empty record
  uint32_t v;
  std::memcpy(&v, c.value().record(258).value().data(), 4);
  CHECK(v == 0xA0 + 258);
}

TEST_CASE("IAM: invalid containers are rejected") {
  SUBCASE("file without a full page") {
    CHECK_FALSE(IamContainer::parse(std::vector<uint8_t>(100, 0)).ok());
  }
  SUBCASE("empty directory: no data, no end") {
    CHECK_FALSE(IamContainer::parse(std::vector<uint8_t>(0x800 * 70, 0)).ok());
  }
  SUBCASE("record outside the file") {
    auto f = makeContainer(1, {0});
    put32(f, 4, 1000);  // size 1000 in a file of about 2 KB
    put32(f, 0, 0x7F0);
    CHECK_FALSE(IamContainer::parse(f).ok());
  }
}

TEST_CASE("IAM: fixed-stride access") {
  std::vector<uint8_t> f(0x800 * 3, 0);
  put32(f, 0x800 * 2, 0xBEEF);
  const auto r = fixedStrideRecord(f, 0x800, 2, 4);
  REQUIRE(r.ok());
  uint32_t v;
  std::memcpy(&v, r.value().data(), 4);
  CHECK(v == 0xBEEF);
  CHECK_FALSE(fixedStrideRecord(f, 0x800, 3, 4).ok());
}

TEST_CASE("IAM\\OBJECT: record decoding") {
  std::vector<uint8_t> b(kObjectRecordSize, 0);
  put16(b, 0, 15);
  put16(b, 2, 0);
  put16(b, 4, 3);
  put16(b, 6, 6);
  put16(b, 8, 100);
  put16(b, 10, 200);
  put16(b, 12, 7);
  std::memcpy(&b[0x0E], "MEDIKITG", 8);
  std::memcpy(&b[0x18], "Medikit Large", 13);
  std::memcpy(&b[0x118], "Soigne \xE0 distance 20\xB0", 21);

  const auto r = parseObjectRecord(b);
  REQUIRE_MESSAGE(r.ok(), why(r));
  CHECK(r.value().id == 15);
  CHECK(r.value().flags == 3);
  CHECK(r.value().statId == 6);
  CHECK(r.value().effectAmount == 100);
  CHECK(r.value().value == 200);
  CHECK(r.value().quantity == 7);
  CHECK(r.value().name == "MEDIKITG");
  CHECK(r.value().shortDescription == "Medikit Large");
  CHECK(r.value().longDescription == "Soigne \xC3\xA0 distance 20\xC2\xB0");  // UTF-8

  CHECK_FALSE(parseObjectRecord(std::vector<uint8_t>(100, 0)).ok());
}

// Corpus: needs the game installation (OMIKRON_GAME_DIR). Hashes from tools/gen_iam_golden.py.
TEST_CASE("Corpus: IAM containers and object catalog match the golden") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }

  struct Row {
    std::string type;
    size_t count;
    uint64_t hash;
  };
  std::map<std::string, Row> golden;
  {
    std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/iam_golden.tsv");
    REQUIRE(in.good());
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      std::istringstream ls(line);
      std::string name, type, n, hash;
      std::getline(ls, name, '\t');
      std::getline(ls, type, '\t');
      std::getline(ls, n, '\t');
      std::getline(ls, hash, '\t');
      golden[name] = {type, std::stoull(n), std::stoull(hash, nullptr, 16)};
    }
  }
  REQUIRE(golden.size() == 4);

  const GameFiles files(gameDir);
  for (const char* name : {"SCENE", "AREA", "DIALOG"}) {
    const auto bytes = files.read(std::string("IAM/") + name);
    REQUIRE(bytes.ok());
    auto container = IamContainer::parse(bytes.value());
    REQUIRE_MESSAGE(container.ok(), name << ": " << why(container));
    const Row& row = golden.at(name);
    CHECK_MESSAGE(container.value().count() == row.count, name);

    uint64_t h = 0xCBF29CE484222325ULL;
    std::vector<IamEntry> byOffset;
    for (size_t i = 0; i < container.value().count(); ++i) {
      const IamEntry& e = container.value().entry(i);
      h = fnv1a(h, reinterpret_cast<const uint8_t*>(&e.offset), 4);
      h = fnv1a(h, reinterpret_cast<const uint8_t*>(&e.size), 4);
      const auto rec = container.value().record(i);
      REQUIRE_MESSAGE(rec.ok(), name << " " << i);
      h = fnv1a(h, rec.value().data(), rec.value().size());
      byOffset.push_back(e);
    }
    // Index order is not offset order: once sorted by offset, records do not overlap.
    std::sort(byOffset.begin(), byOffset.end(),
              [](const IamEntry& a, const IamEntry& b) { return a.offset < b.offset; });
    for (size_t i = 1; i < byOffset.size(); ++i) {
      CHECK_MESSAGE(uint64_t{byOffset[i - 1].offset} + byOffset[i - 1].size <= byOffset[i].offset,
                    name << ": overlap");
    }
    CHECK_MESSAGE(h == row.hash, name << ": hash mismatch");
  }

  const auto objectFile = files.read("IAM/OBJECT");
  REQUIRE(objectFile.ok());
  const auto objects = parseObjectCatalog(objectFile.value());
  REQUIRE_MESSAGE(objects.ok(), why(objects));
  const Row& row = golden.at("OBJECT");
  CHECK(objects.value().size() == row.count);
  CHECK(objects.value().size() == 1002);

  uint64_t h = 0xCBF29CE484222325ULL;
  for (size_t i = 0; i < objects.value().size(); ++i) {
    const ObjectRecord& o = objects.value()[i];
    CHECK_MESSAGE(o.id == i, "object id is its block index: " << i);
    for (uint16_t f : {o.id, o.type, o.flags, o.statId, o.effectAmount, o.value, o.quantity}) {
      const uint32_t wide = f;
      h = fnv1a(h, reinterpret_cast<const uint8_t*>(&wide), 4);
    }
    for (const std::string* s : {&o.name, &o.shortDescription, &o.longDescription}) {
      h = fnv1a(h, reinterpret_cast<const uint8_t*>(s->data()), s->size());
      const uint8_t nul = 0;
      h = fnv1a(h, &nul, 1);
    }
  }
  CHECK_MESSAGE(h == row.hash, "OBJECT: hash mismatch");

  // Object 15: Medikit Large.
  const ObjectRecord& medikit = objects.value()[15];
  CHECK(medikit.name == "MEDIKITG");
  CHECK(medikit.statId == 6);
  CHECK(medikit.effectAmount == 100);
  CHECK(medikit.value == 200);
}
