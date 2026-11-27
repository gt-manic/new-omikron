#include <doctest/doctest.h>

#include <cstdint>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/animation.h"
#include "formats/scx.h"

using namespace omikron;
using namespace omikron::formats;

namespace {

using Bytes = std::vector<uint8_t>;

void put32(Bytes& b, size_t off, uint32_t v) { std::memcpy(&b[off], &v, 4); }
void putF(Bytes& b, size_t off, float v) { std::memcpy(&b[off], &v, 4); }

// Test bank: 2 tracks. Track 0 (id 7, "Bassin"): 3 translation keys, 3 rotation keys; track 1 (id 0xFFFFFFFF): a stale
// translation count with no offset, 1 rotation key.
Bytes makeBank() {
  const size_t tracks = 8, pos = tracks + 2 * 0x28, rot = pos + 3 * 12, rot1 = rot + 3 * 16;
  Bytes b(rot1 + 16, 0);
  put32(b, 0, 2);   // frames
  put32(b, 4, 2);   // tracks
  put32(b, tracks, 7);
  std::memcpy(&b[tracks + 4], "Bassin", 6);
  put32(b, tracks + 0x18, 3);
  put32(b, tracks + 0x1C, static_cast<uint32_t>(pos));
  put32(b, tracks + 0x20, 3);
  put32(b, tracks + 0x24, static_cast<uint32_t>(rot));
  put32(b, tracks + 0x28, kAnimNoTrackId);
  put32(b, tracks + 0x28 + 0x18, 99);  // stale: ignored while the offset is zero
  put32(b, tracks + 0x28 + 0x20, 1);
  put32(b, tracks + 0x28 + 0x24, static_cast<uint32_t>(rot1));
  for (int k = 0; k < 3; ++k)
    for (int c = 0; c < 3; ++c) putF(b, pos + k * 12 + c * 4, static_cast<float>(10 * k + c));
  for (int k = 0; k < 3; ++k) putF(b, rot + k * 16, 1.0f);  // (w, x, y, z) = (1, 0, 0, 0)
  putF(b, rot + 16 + 4, 0.5f);
  putF(b, rot1, 1.0f);
  return b;
}

}  // namespace

TEST_CASE("Animation bank: tracks, keys, offsets relative to the bank start") {
  const Bytes data = makeBank();
  const auto r = parseAnimBank(data);
  REQUIRE_MESSAGE(r.ok(), r.error());
  const AnimBank& bank = r.value();
  CHECK(bank.frameCount == 2);
  REQUIRE(bank.tracks.size() == 2);
  CHECK(bank.extent == data.size());

  const AnimTrack& root = bank.tracks[0];
  CHECK(root.trackId == 7);
  CHECK(root.name == "Bassin");
  REQUIRE(root.positionKeys.size() == 3);
  CHECK(root.positionKeys[2][1] == 21.0f);
  REQUIRE(root.rotationKeys.size() == 3);
  CHECK(root.rotationKeys[1][1] == 0.5f);

  const AnimTrack& col = bank.tracks[1];
  CHECK(col.trackId == kAnimNoTrackId);
  CHECK(col.positionKeys.empty());  // stale count, no offset
  CHECK(col.rotationKeys.size() == 1);

  CHECK(bank.findTrack(7) == &bank.tracks[0]);
  CHECK(bank.findTrack(8) == nullptr);
}

TEST_CASE("Animation bank: same bank read at a nonzero offset") {
  const Bytes bank = makeBank();
  Bytes file(100, 0xAA);
  file.insert(file.end(), bank.begin(), bank.end());
  const auto r = parseAnimBank(file, 100);
  REQUIRE_MESSAGE(r.ok(), r.error());
  CHECK(r.value().tracks[0].positionKeys.size() == 3);
  CHECK(r.value().extent == bank.size());
}

TEST_CASE("Animation bank: the first track with an id wins") {
  Bytes data = makeBank();
  put32(data, 8 + 0x28, 7);  // the second track also takes id 7
  const auto r = parseAnimBank(data);
  REQUIRE(r.ok());
  CHECK(r.value().findTrack(7) == &r.value().tracks[0]);
}

TEST_CASE("Animation bank: truncated banks are rejected") {
  const Bytes data = makeBank();
  CHECK_FALSE(parseAnimBank(std::span<const uint8_t>(data.data(), 4)).ok());
  CHECK_FALSE(parseAnimBank(std::span<const uint8_t>(data.data(), 8 + 0x28)).ok());       // track table cut
  CHECK_FALSE(parseAnimBank(std::span<const uint8_t>(data.data(), data.size() - 1)).ok());  // last key cut
  Bytes bad = makeBank();
  put32(bad, 8 + 0x1C, 0xFFFFFFF0);  // offset outside the bank
  CHECK_FALSE(parseAnimBank(bad).ok());
}

namespace {

// Test `.ANI`: one class (id 9) with two animations, the second without a bank.
Bytes makeAni() {
  const Bytes bank = makeBank();
  const size_t cls = 8, anim0 = cls + 0x18, anim1 = anim0 + 0x24, bankAt = anim1 + 0x24;
  Bytes b(bankAt + bank.size(), 0xCD);
  put32(b, 0, 0x56302E33);
  put32(b, 4, 1);
  put32(b, cls, 9);
  put32(b, cls + 4, static_cast<uint32_t>(anim0));
  put32(b, cls + 8, 1);
  uint16_t w[2] = {0x64, 0xC8};
  std::memcpy(&b[cls + 0x0C], w, 4);
  int16_t dur = 40;
  std::memcpy(&b[cls + 0x10], &dur, 2);

  put32(b, anim0, 0x09);  // walk
  put32(b, anim0 + 4, 1);
  put32(b, anim0 + 8, static_cast<uint32_t>(bankAt));
  putF(b, anim0 + 0x0C, 1.0f);
  putF(b, anim0 + 0x10, -12.0f);
  int16_t snd[2] = {161, -1};
  std::memcpy(&b[anim0 + 0x14], snd, 4);
  put32(b, anim0 + 0x18, static_cast<uint32_t>(anim1));
  std::memset(&b[anim0 + 0x1C], 0, 8);

  put32(b, anim1, 0x0E);
  put32(b, anim1 + 4, 4);
  put32(b, anim1 + 8, 0);
  put32(b, anim1 + 0x18, 0);
  std::memset(&b[anim1 + 0x1C], 0, 8);
  std::memcpy(&b[anim1 + 0x1C], "Assis", 5);
  std::memcpy(&b[bankAt], bank.data(), bank.size());
  return b;
}

}  // namespace

TEST_CASE("ANI: classes, linked list, record fields") {
  const Bytes data = makeAni();
  const auto r = parseAni(data);
  REQUIRE_MESSAGE(r.ok(), r.error());
  REQUIRE(r.value().classes.size() == 1);
  const AniClass& c = r.value().classes[0];
  CHECK(c.id == 9);
  CHECK(c.flags == 1);
  CHECK(c.words[0] == 0x64);
  CHECK(c.words[1] == 0xC8);
  CHECK(c.actionDuration == 40);
  REQUIRE(c.animations.size() == 2);

  const AniAnimation& walk = c.animations[0];
  CHECK(walk.kind == 9);
  CHECK(walk.id == 1);
  CHECK(walk.hasBank);
  CHECK(walk.bank.tracks.size() == 2);
  CHECK(walk.footFrame[0] == 1.0f);
  CHECK(walk.footFrame[1] == -12.0f);
  CHECK(walk.footSound[0] == 161);
  CHECK(walk.footSound[1] == -1);
  CHECK(walk.name.empty());

  const AniAnimation& sit = c.animations[1];
  CHECK_FALSE(sit.hasBank);
  CHECK(sit.name == "Assis");

  CHECK(r.value().findClass(9) == &c);
  CHECK(r.value().findClass(10) == nullptr);
  CHECK(c.findById(4) == &sit);
  CHECK(c.findById(0) == nullptr);
  CHECK(c.findByKind(9).size() == 1);
  CHECK(c.findByKind(0x20).empty());
}

TEST_CASE("ANI: missing magic, looped list, animation outside the file are rejected") {
  Bytes bad = makeAni();
  put32(bad, 0, 0x12345678);
  CHECK_FALSE(parseAni(bad).ok());

  Bytes loop = makeAni();
  put32(loop, 8 + 0x18 + 0x24 + 0x18, static_cast<uint32_t>(8 + 0x18));  // the second animation links back to the first
  CHECK_FALSE(parseAni(loop).ok());

  Bytes outside = makeAni();
  put32(outside, 8 + 4, static_cast<uint32_t>(outside.size() - 4));
  CHECK_FALSE(parseAni(outside).ok());

  CHECK_FALSE(parseAni(std::span<const uint8_t>(makeAni().data(), 12)).ok());
}

namespace {

uint64_t fnv(uint64_t h, const void* p, size_t n) {
  const auto* b = static_cast<const uint8_t*>(p);
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 0x100000001B3ULL;
  return h;
}

// Canonical stream: same definition as tools/gen_animation_golden.py.
struct Stream {
  Bytes out;
  void u32(int64_t v) {
    const uint32_t x = static_cast<uint32_t>(v);
    const auto* p = reinterpret_cast<const uint8_t*>(&x);
    out.insert(out.end(), p, p + 4);
  }
  void f32(float v) {
    const auto* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + 4);
  }
  void str(const std::string& t) {
    out.insert(out.end(), t.begin(), t.end());
    out.push_back(0);
  }
  void bank(const AnimBank& b) {
    u32(b.frameCount);
    u32(static_cast<int64_t>(b.tracks.size()));
    for (const AnimTrack& t : b.tracks) {
      u32(t.trackId);
      str(t.name);
      u32(static_cast<int64_t>(t.positionKeys.size()));
      for (const Vec3& p : t.positionKeys)
        for (float c : p) f32(c);
      u32(static_cast<int64_t>(t.rotationKeys.size()));
      for (const Quat& q : t.rotationKeys)
        for (float c : q) f32(c);
    }
  }
  uint64_t hash() const { return fnv(0xCBF29CE484222325ULL, out.data(), out.size()); }
};

uint64_t aniHash(const AniFile& f) {
  Stream s;
  s.u32(static_cast<int64_t>(f.classes.size()));
  for (const AniClass& c : f.classes) {
    s.u32(c.id);
    s.u32(c.flags);
    s.u32(c.words[0]);
    s.u32(c.words[1]);
    s.u32(c.actionDuration);
    s.u32(static_cast<int64_t>(c.animations.size()));
    for (const AniAnimation& a : c.animations) {
      s.u32(a.kind);
      s.u32(a.id);
      s.f32(a.footFrame[0]);
      s.f32(a.footFrame[1]);
      s.u32(a.footSound[0]);
      s.u32(a.footSound[1]);
      s.str(a.name);
      s.u32(a.hasBank ? 1 : 0);
      if (a.hasBank) s.bank(a.bank);
    }
  }
  return s.hash();
}

std::string hex(uint64_t h) {
  char buf[17];
  std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
  return buf;
}

bool endsWithNoCase(const std::string& s, const std::string& suffix) {
  if (s.size() < suffix.size()) return false;
  for (size_t i = 0; i < suffix.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(s[s.size() - suffix.size() + i])) != suffix[i]) return false;
  return true;
}

}  // namespace

TEST_CASE("Animation: game .ANI, .3DA and SCX banks decode like the reference decoder") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  std::ifstream golden(std::string(OMIKRON_TEST_DATA_DIR) + "/animation_golden.tsv");
  REQUIRE(golden.good());
  const GameFiles files(gameDir);

  std::string line;
  size_t anis = 0, das = 0, scxs = 0, animations = 0, banks = 0, tracks = 0, rotKeys = 0;
  while (std::getline(golden, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream in(line);
    std::string name, count, hash;
    std::getline(in, name, '\t');
    std::getline(in, count, '\t');
    std::getline(in, hash, '\t');
    const auto bytes = files.read(name);
    REQUIRE_MESSAGE(bytes.ok(), name);
    const Bytes& file = bytes.value();

    if (endsWithNoCase(name, ".ani")) {
      const auto ani = parseAni(file);
      REQUIRE_MESSAGE(ani.ok(), name << ": " << (ani.ok() ? "" : ani.error()));
      size_t n = 0;
      for (const AniClass& c : ani.value().classes) {
        n += c.animations.size();
        for (const AniAnimation& a : c.animations) {
          if (!a.hasBank) continue;
          ++banks;
          tracks += a.bank.tracks.size();
          for (const AnimTrack& t : a.bank.tracks) rotKeys += t.rotationKeys.size();
        }
      }
      animations += n;
      CHECK_MESSAGE(n == std::stoul(count), name);
      CHECK_MESSAGE(hex(aniHash(ani.value())) == hash, name);
      ++anis;
    } else if (endsWithNoCase(name, ".3da")) {
      const auto bank = parse3da(file);
      REQUIRE_MESSAGE(bank.ok(), name << ": " << (bank.ok() ? "" : bank.error()));
      Stream s;
      s.bank(bank.value());
      CHECK_MESSAGE(hex(s.hash()) == hash, name);
      CHECK_MESSAGE(bank.value().extent == file.size(), name << ": a .3DA is a bank with nothing after it");
      ++das;
    } else {
      const auto scx = parseScx(file);
      REQUIRE_MESSAGE(scx.ok(), name);
      Stream s;
      size_t n = 0;
      for (const ScxBlock& b : scx.value().blocks) {
        if (b.kind != ScxBlock::Kind::Anim3da) continue;
        const auto bank = parseAnimBank(std::span<const uint8_t>(file).subspan(b.dataOffset, b.size));
        REQUIRE_MESSAGE(bank.ok(), name << ": " << (bank.ok() ? "" : bank.error()));
        s.u32(b.size);
        s.bank(bank.value());
        ++n;
      }
      CHECK_MESSAGE(n == std::stoul(count), name);
      CHECK_MESSAGE(hex(s.hash()) == hash, name);
      banks += n;
      ++scxs;
    }
  }
  MESSAGE(anis << " .ANI (" << animations << " animations), " << das << " .3DA, " << scxs << " SCX; " << banks << " banks, " << tracks
               << " .ANI tracks, " << rotKeys << " .ANI rotation keys");
  CHECK(anis == 11);
  CHECK(das == 2);
  CHECK(scxs == 220);
  CHECK(animations == 265);
}
