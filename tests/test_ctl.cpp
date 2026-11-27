#include <doctest/doctest.h>

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/ctl.h"

using namespace omikron;
using namespace omikron::formats;

namespace {

using Bytes = std::vector<uint8_t>;

void put32(Bytes& b, size_t off, uint32_t v) { std::memcpy(&b[off], &v, 4); }
void putF(Bytes& b, size_t off, float v) { std::memcpy(&b[off], &v, 4); }
void put16(Bytes& b, size_t off, uint16_t v) { std::memcpy(&b[off], &v, 2); }

// Minimal bank: 1 track "Bassin" (id 0), 2 rotation keys.
Bytes makeBank() {
  const size_t rot = 8 + 0x28;
  Bytes b(rot + 32, 0);
  put32(b, 0, 1);
  put32(b, 4, 1);
  put32(b, 8, 0);
  std::memcpy(&b[12], "Bassin", 6);
  put32(b, 8 + 0x20, 2);
  put32(b, 8 + 0x24, static_cast<uint32_t>(rot));
  putF(b, rot, 1.0f);
  putF(b, rot + 16, 1.0f);
  return b;
}

// A `.CTL`: a start table (bit 0) "A_Moves" (id 0x64) with three moves:
//   M0 "STAND" id 10, start flag 0x20, children {M1}, translation block (flag 0x80)
//   M1 "Walk"  id 11, parents {M0}, link -> M0, message "MDWALK"
//   M2 pass node (0x8000) with no name or bank, id 12, link -> M1 (searched in all tables)
// and a second table "Aux" whose move "stand" (id 20) shares M0's bank (same name, different case).
Bytes makeCtl() {
  const Bytes bank = makeBank();
  const size_t tables = 0x58, moves = tables + 2 * 0x20, moves2 = moves + 3 * 0x58;
  size_t pos = moves2 + 1 * 0x58;
  Bytes b(pos + 1024, 0);
  put32(b, 0, kCtlMagic);
  put32(b, 4, 0x101);
  put32(b, 0x0C, 2);
  put32(b, tables + 0, 0x64);
  put32(b, tables + 4, 3);
  put32(b, tables + 8, 1);
  std::memcpy(&b[tables + 0x14], "A_Moves", 7);
  put32(b, tables + 0x20 + 0, 0x65);
  put32(b, tables + 0x20 + 4, 1);
  std::memcpy(&b[tables + 0x20 + 0x14], "Aux", 3);

  auto move = [&](size_t off, uint32_t id, uint32_t mask, uint32_t flags, uint32_t link, uint8_t nParents, uint8_t nChildren, uint16_t blend) {
    put32(b, off, id);
    put32(b, off + 4, mask);
    put32(b, off + 8, flags);
    putF(b, off + 0x18, 1.0f);
    put32(b, off + 0x28, link);
    put16(b, off + 0x4E, blend);
    b[off + 0x56] = nParents;
    b[off + 0x57] = nChildren;
  };
  move(moves + 0 * 0x58, 10, 0x04, 0x20 | 0x80, 0, 0, 1, 3);
  move(moves + 1 * 0x58, 11, 0x04, 0x10, 10, 1, 0, 2);
  move(moves + 2 * 0x58, 12, 0, 0x8000, 11, 0, 0, 0);
  move(moves2, 20, 0, 0, 0, 0, 0, 4);

  // names: M0, M1, then the Aux table move (M2 has no name: flags 0x8000)
  std::memcpy(&b[pos], "STAND", 5), pos += 12;
  std::memcpy(&b[pos], "Walk", 4), pos += 12;
  std::memcpy(&b[pos], "stand", 5), pos += 12;
  // child lists (M0: {11}), then parent lists (M1: {10})
  put32(b, pos, 11), pos += 4;
  put32(b, pos, 10), pos += 4;
  // M0 translation (flags 0x80): {t0, t1, x, y, z}
  putF(b, pos, 0.0f), putF(b, pos + 4, 5.0f), putF(b, pos + 8, 0.0f), putF(b, pos + 12, 0.0f), putF(b, pos + 16, -3.33f);
  pos += 0x14;
  // M1 message
  std::memcpy(&b[pos], "MDWALK", 6), pos += 12;
  // banks: STAND (M0), Walk (M1); "stand" in the Aux table shares M0's
  for (int i = 0; i < 2; ++i) {
    put32(b, pos, static_cast<uint32_t>(bank.size()));
    std::memcpy(&b[pos + 4], bank.data(), bank.size());
    pos += 4 + bank.size();
  }
  b.resize(pos);
  return b;
}

}  // namespace

TEST_CASE("CTL: tables, moves, lists, link, blocks, shared names, banks") {
  const Bytes data = makeCtl();
  const auto r = parseCtl(data);
  REQUIRE_MESSAGE(r.ok(), r.error());
  const CtlFile& ctl = r.value();
  CHECK(ctl.headerFlags == 0x101);
  CHECK(ctl.end == data.size());
  REQUIRE(ctl.tables.size() == 2);
  CHECK(ctl.tables[0].name == "A_Moves");
  CHECK(ctl.tables[0].id == 0x64);
  REQUIRE(ctl.tables[0].moves.size() == 3);

  const CtlMove& stand = ctl.tables[0].moves[0];
  const CtlMove& walk = ctl.tables[0].moves[1];
  const CtlMove& pass = ctl.tables[0].moves[2];
  CHECK(stand.name == "STAND");
  CHECK(stand.id == 10);
  CHECK(stand.inputMask == 0x04);
  CHECK(stand.startFrame == 1.0f);
  CHECK(stand.blend == 3);
  REQUIRE(stand.children.size() == 1);
  CHECK(stand.children[0] == 1);  // id 11 is the table's move at index 1
  CHECK(stand.hasTranslation);
  CHECK(stand.translation.t1 == 5.0f);
  CHECK(stand.translation.xyz[2] == doctest::Approx(-3.33f));
  CHECK_FALSE(stand.hasRotation);
  CHECK(stand.bank == 0);

  CHECK(walk.name == "Walk");
  REQUIRE(walk.parents.size() == 1);
  CHECK(walk.parents[0] == 0);
  CHECK(walk.link == CtlRef{0, 0});
  CHECK(walk.message == "MDWALK");
  CHECK(walk.bank == 1);

  CHECK(pass.name.empty());  // flags & 0x8002: no name or bank
  CHECK(pass.bank == -1);
  CHECK(pass.link == CtlRef{0, 1});

  // banks are shared by name (case-insensitive), across tables too
  const CtlMove& aux = ctl.tables[1].moves[0];
  CHECK(aux.name == "stand");
  CHECK(aux.bank == stand.bank);
  CHECK(ctl.banks.size() == 2);
  CHECK(ctl.banks[0].tracks[0].name == "Bassin");

  // queries
  CHECK(ctl.findTable(0x65) == &ctl.tables[1]);
  CHECK(ctl.findTable(1) == nullptr);
  CHECK(ctl.firstTable() == 0);
  CHECK(ctl.startMove(0) == CtlRef{0, 0});
  CHECK_FALSE(ctl.startMove(1).valid());
  CHECK(&ctl.move({0, 1}) == &walk);
}

TEST_CASE("CTL: rejects bad magic, truncated sections and unresolved links") {
  Bytes bad = makeCtl();
  put32(bad, 0, 0x12345678);
  CHECK_FALSE(parseCtl(bad).ok());

  const Bytes good = makeCtl();
  CHECK_FALSE(parseCtl(std::span<const uint8_t>(good.data(), 0x30)).ok());
  CHECK_FALSE(parseCtl(std::span<const uint8_t>(good.data(), good.size() - 10)).ok());  // last bank cut

  Bytes link = makeCtl();
  put32(link, 0x58 + 2 * 0x20 + 1 * 0x58 + 0x28, 999);  // link to a nonexistent id
  CHECK_FALSE(parseCtl(link).ok());

  Bytes child = makeCtl();
  const size_t childListAt = good.size() - 2 * (4 + makeBank().size()) - 0x0C - 0x14 - 8;  // M0's child list
  put32(child, childListAt, 77);
  CHECK_FALSE(parseCtl(child).ok());
}

namespace {

uint64_t fnv(uint64_t h, const void* p, size_t n) {
  const auto* b = static_cast<const uint8_t*>(p);
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 0x100000001B3ULL;
  return h;
}

// Canonical stream, defined as in the golden generator.
struct Stream {
  Bytes out;
  void u32(int64_t v) {
    const uint32_t x = static_cast<uint32_t>(v);
    const auto* p = reinterpret_cast<const uint8_t*>(&x);
    out.insert(out.end(), p, p + 4);
  }
  void f32(float v) {
    uint32_t x;
    std::memcpy(&x, &v, 4);
    u32(x);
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

uint64_t ctlHash(const CtlFile& c) {
  Stream s;
  s.u32(c.headerFlags);
  s.u32(static_cast<int64_t>(c.tables.size()));
  s.u32(static_cast<int64_t>(c.profiles.size()));
  s.u32(static_cast<int64_t>(c.banks.size()));
  s.u32(static_cast<int64_t>(c.end));
  for (const CtlTable& t : c.tables) {
    s.u32(t.id);
    s.u32(t.flags);
    s.u32(static_cast<int64_t>(t.moves.size()));
    s.str(t.name);
    for (const CtlMove& m : t.moves) {
      s.u32(m.id);
      s.u32(m.inputMask);
      s.u32(m.flags);
      s.u32(m.combat);
      s.f32(m.windowStart);
      s.f32(m.windowEnd);
      s.f32(m.startFrame);
      s.u32(m.mode);
      s.u32(m.blend);
      s.u32(m.phase);
      s.u32(m.hold);
      s.u32(m.priority);
      s.u32(m.bank + 1);
      s.str(m.name);
      s.u32(static_cast<int64_t>(m.parents.size()));
      for (int p : m.parents) s.u32(p);
      s.u32(static_cast<int64_t>(m.children.size()));
      for (int ch : m.children) s.u32(ch);
      s.u32(m.link.valid() ? m.link.table + 1 : 0);
      s.u32(m.link.valid() ? m.link.index + 1 : 0);
      s.u32(m.hasRotation ? 1 : 0);
      if (m.hasRotation) {
        s.f32(m.rotation.t0), s.f32(m.rotation.t1);
        for (float v : m.rotation.xyz) s.f32(v);
      }
      s.u32(m.hasTranslation ? 1 : 0);
      if (m.hasTranslation) {
        s.f32(m.translation.t0), s.f32(m.translation.t1);
        for (float v : m.translation.xyz) s.f32(v);
      }
      s.str(m.message);
      s.u32(m.hasHit ? 1 : 0);
      if (m.hasHit)
        for (uint32_t w : m.hit.words) s.u32(w);
      s.u32(static_cast<int64_t>(m.voices.size()));
      for (const CtlVoice& v : m.voices) {
        s.f32(v.lifetime), s.f32(v.rangeStart), s.f32(v.rangeEnd), s.f32(v.trigger);
        s.u32(v.color);
        s.u32(static_cast<uint16_t>(v.sprite));
        s.u32(static_cast<uint16_t>(v.sound));
        s.u32(v.node);
        s.u32(v.flags);
        s.f32(v.scale);
      }
    }
  }
  for (const CtlProfile& p : c.profiles) {
    s.u32(p.id);
    for (uint16_t d : p.delays) s.u32(d);
    for (const CtlProfileGroup& g : p.groups) {
      s.u32(g.weight);
      s.u32(static_cast<int64_t>(g.items.size()));
      for (const CtlProfileItem& it : g.items) {
        s.u32(it.number);
        s.u32(it.extra);
        s.u32(static_cast<int64_t>(it.actions.size()));
        for (uint32_t a : it.actions) s.u32(a);
      }
    }
  }
  for (const AnimBank& b : c.banks) s.bank(b);
  return s.hash();
}

std::string hex(uint64_t h) {
  char buf[17];
  std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
  return buf;
}

}  // namespace

TEST_CASE("Corpus: the 7 .CTL files decode like the reference decoder, to the last byte") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game-data test skipped");
    return;
  }
  std::ifstream golden(std::string(OMIKRON_TEST_DATA_DIR) + "/ctl_golden.tsv");
  REQUIRE(golden.good());
  const GameFiles files(gameDir);

  std::string line;
  size_t checked = 0, moves = 0, named = 0, banks = 0, profiles = 0, passNodes = 0;
  while (std::getline(golden, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream in(line);
    std::string name, nTables, nMoves, hash;
    std::getline(in, name, '\t');
    std::getline(in, nTables, '\t');
    std::getline(in, nMoves, '\t');
    std::getline(in, hash, '\t');
    const auto bytes = files.read(name);
    REQUIRE_MESSAGE(bytes.ok(), name);
    const auto ctl = parseCtl(bytes.value());
    REQUIRE_MESSAGE(ctl.ok(), name << ": " << (ctl.ok() ? "" : ctl.error()));
    const CtlFile& c = ctl.value();
    size_t n = 0;
    for (const CtlTable& t : c.tables) {
      n += t.moves.size();
      for (const CtlMove& m : t.moves) {
        named += !m.name.empty();
        passNodes += (m.flags & ctl_flag::Pass) != 0;
      }
    }
    CHECK_MESSAGE(c.tables.size() == std::stoul(nTables), name);
    CHECK_MESSAGE(n == std::stoul(nMoves), name);
    CHECK_MESSAGE(c.end == bytes.value().size(), name << ": the final cursor must land on the file size");
    CHECK_MESSAGE(hex(ctlHash(c)) == hash, name);
    CHECK_MESSAGE(c.firstTable() >= 0, name << ": a start table");
    CHECK_MESSAGE(c.startMove(c.firstTable()).valid(), name << ": a start move");
    moves += n;
    banks += c.banks.size();
    profiles += c.profiles.size();
    ++checked;
  }
  MESSAGE(checked << " files, " << moves << " moves (" << named << " named, " << passNodes << " pass nodes), " << banks << " banks, "
                  << profiles << " profiles");
  CHECK(checked == 7);
  CHECK(moves == 1286);
}
