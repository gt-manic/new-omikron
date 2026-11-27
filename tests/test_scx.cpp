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
#include "formats/scx.h"
#include "scx_builder.h"

using namespace omikron;
using namespace omikron::formats;

namespace {

using namespace scxtest;

template <class R>
std::string why(const R& r) {
  return r.ok() ? std::string() : r.error();
}

uint64_t fnv(uint64_t h, const void* p, size_t n) {
  const auto* b = static_cast<const uint8_t*>(p);
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 0x100000001B3ULL;
  return h;
}

// Canonical stream: same definition as tools/gen_scx_golden.py.
uint64_t scxHash(const Scx& s) {
  Bytes out;
  auto u32 = [&](int64_t v) { p32(out, static_cast<uint32_t>(v)); };
  auto str = [&](const std::string& t) {
    out.insert(out.end(), t.begin(), t.end());
    out.push_back(0);
  };
  u32(s.payloadSize);
  u32(s.skippedDwords);
  u32(static_cast<int64_t>(s.objects.size()));
  u32(static_cast<int64_t>(s.params.size()));
  u32(static_cast<int64_t>(s.sounds3d.size()));
  u32(static_cast<int64_t>(s.anims.size()));
  u32(static_cast<int64_t>(s.wavs.size()));
  u32(static_cast<int64_t>(s.sprites.size()));
  u32(static_cast<int64_t>(s.models.size()));
  u32(s.nodeCount);
  u32(static_cast<int64_t>(s.messageNames.size()));
  u32(s.hasCamera ? 1 : 0);
  for (const ScxSound3d& e : s.sounds3d) {
    str(e.name);
    u32(e.pathCount);
  }
  for (const ScxAnim& e : s.anims) {
    str(e.name);
    u32(e.editorNumber);
  }
  for (const ScxWav& e : s.wavs) {
    str(e.name);
    u32(e.shortId);
  }
  for (const ScxSprite& e : s.sprites) {
    str(e.name);
    u32(e.type);
  }
  for (const std::string& e : s.models) str(e);
  for (const std::string& e : s.messageNames) str(e);
  for (uint32_t v : s.params) u32(v);
  for (const ScxObject& o : s.objects) {
    str(o.name);
    u32(o.id);
    u32(o.layer);
    u32(o.flags);
    u32(o.currentStep);
    u32(o.loopCount);
    u32(o.iteration);
    uint32_t bits;
    std::memcpy(&bits, &o.time, 4);
    u32(bits);
    u32(o.active);
    u32(o.lock);
    u32(o.hasLink ? 1 : 0);
    str(o.hasLink ? o.linkName : std::string());
    u32(o.partner);
    u32(static_cast<int64_t>(o.steps.size()));
    u32(static_cast<int64_t>(o.commands.size()));
    u32(static_cast<int64_t>(o.nodeNames.size()));
    u32(static_cast<int64_t>(o.cameraNames.size()));
    for (const auto* list : {&o.steps, &o.commands}) {
      for (const ScxCommand& c : *list) {
        u32(c.code);
        u32(c.paramCount);
        u32(c.firstParam);
        u32(c.next);
        u32(c.limit);
        u32(c.counter);
      }
    }
    for (const std::string& n : o.nodeNames) str(n);
    for (const std::string& n : o.cameraNames) str(n);
  }
  // block area
  u32(static_cast<int64_t>(s.blocks.size()));
  u32(static_cast<int64_t>(s.blocksEnd));
  size_t pathFile = 0, anim = 0;
  for (const ScxBlock& b : s.blocks) {
    u32(static_cast<int64_t>(b.kind));
    u32(b.offset);
    u32(b.size);
    u32(b.extra);
    if (b.kind == ScxBlock::Kind::Path3dp) {
      const ScxPathFile& pf = (*s.pathFiles)[pathFile++];
      u32(static_cast<int64_t>(pf.size()));
      for (const ScxPath& p : pf) {
        str(p.name);
        u32(p.duration);
        u32(static_cast<int64_t>(p.keys.size()));
        for (const ScxKey& k : p.keys) {
          u32(k.time);
          for (float v : k.position) {
            uint32_t bits;
            std::memcpy(&bits, &v, 4);
            u32(bits);
          }
          for (float v : k.rotation) {
            uint32_t bits;
            std::memcpy(&bits, &v, 4);
            u32(bits);
          }
        }
      }
    } else if (b.kind == ScxBlock::Kind::Anim3da) {
      u32(s.animInfo[anim].frameCount);
      u32(s.animInfo[anim].nodeCount);
      ++anim;
    }
  }
  return fnv(0xCBF29CE484222325ULL, out.data(), out.size());
}

}  // namespace

TEST_CASE("SCX: minimal file") {
  const auto result = parseScx(makeScx({{"DOOR_A", 7, 0x30, 0, 1, 1, "", {"door", "frame"}}, {"DOOR_B", 8, 0, 0, 1, 1, "", {}}}));
  REQUIRE_MESSAGE(result.ok(), why(result));
  const Scx& s = result.value();
  REQUIRE(s.objects.size() == 2);
  CHECK(s.objects[0].name == "DOOR_A");
  CHECK(s.objects[0].id == 7);
  CHECK(s.objects[0].layer == 0);       // ResetSceneObjectFlags
  CHECK(s.objects[0].flags == 0x30);    // bits 4 and 5 kept, bits 0..3 cleared
  CHECK(s.objects[0].loopCount == 1);
  CHECK(s.objects[0].nodeNames == std::vector<std::string>{"door", "frame"});
  REQUIRE(s.objects[0].steps.size() == 1);
  CHECK(s.objects[0].steps[0].code == 0x6000017);
  CHECK(s.objects[0].steps[0].firstParam == 0);
  CHECK(s.objects[0].steps[0].next == 0);
  CHECK(s.objects[0].steps[0].limit == 0xFFFFFFFF);
  CHECK(s.objects[0].commands[0].next == -1);
  CHECK(s.params == std::vector<uint32_t>{10, 20, 30});
  REQUIRE(s.wavs.size() == 1);
  CHECK(s.wavs[0].name == "SND.WAV");
  CHECK(s.wavs[0].shortId == 77);
  CHECK(s.messageNames == std::vector<std::string>{"MESSAGE"});
  CHECK(s.skippedDwords == 1);
  CHECK_FALSE(s.hasCamera);
  CHECK(s.findById(8)->name == "DOOR_B");
  CHECK(s.findByName("DOOR_A")->id == 7);
  CHECK(s.findByName("X") == nullptr);
  CHECK(s.findById(99) == nullptr);
}

TEST_CASE("SCX: linked objects (door leaves)") {
  SUBCASE("the active member plays, its partner waits") {
    // OPEN is linked to CLOSE, which carries the active bit: CLOSE takes the lock.
    const auto r = parseScx(makeScx({{"OPEN", 1, 0, 0x0000, 1, 1, "CLOSE", {}}, {"CLOSE", 2, 0, 0x0101, 1, 1, "", {}}}));
    REQUIRE_MESSAGE(r.ok(), why(r));
    const Scx& s = r.value();
    CHECK(s.objects[0].partner == 1);
    CHECK(s.objects[1].partner == 0);
    CHECK(s.objects[1].active == 1);
    CHECK(s.objects[1].lock == 1);
    CHECK(s.objects[0].active == 0);
    CHECK(s.objects[0].lock == 0);
  }
  SUBCASE("the member carrying the link is active") {
    const auto r = parseScx(makeScx({{"OPEN", 1, 0, 0x0101, 1, 1, "CLOSE", {}}, {"CLOSE", 2, 0, 0x0101, 1, 1, "", {}}}));
    REQUIRE_MESSAGE(r.ok(), why(r));
    const Scx& s = r.value();
    CHECK(s.objects[0].active == 1);
    CHECK(s.objects[0].lock == 1);
    CHECK(s.objects[1].active == 0);  // `TransferLinkedObjectVisibility` turns the partner off
    CHECK(s.objects[1].lock == 0);
  }
  SUBCASE("neither is active: the first lock goes to the member carrying the link") {
    const auto r = parseScx(makeScx({{"OPEN", 1, 0, 0, 1, 1, "CLOSE", {}}, {"CLOSE", 2, 0, 0, 1, 1, "", {}}}));
    REQUIRE_MESSAGE(r.ok(), why(r));
    CHECK(r.value().objects[0].lock == 1);
    CHECK(r.value().objects[1].lock == 0);
  }
  SUBCASE("missing parent or self-reference: no link") {
    const auto r = parseScx(makeScx({{"OPEN", 1, 0, 0, 1, 1, "NOPE", {}}, {"CLOSE", 2, 0, 0, 1, 1, "CLOSE", {}}}));
    REQUIRE_MESSAGE(r.ok(), why(r));
    CHECK(r.value().objects[0].partner == -1);
    CHECK(r.value().objects[1].partner == -1);
  }
}

TEST_CASE("SCX: invalid files") {
  const Bytes good = makeScx({{"A", 1, 0, 0, 1, 1, "", {}}});
  REQUIRE(parseScx(good).ok());
  SUBCASE("too short") { CHECK_FALSE(parseScx(Bytes(8, 0)).ok()); }
  SUBCASE("magic") {
    Bytes b = good;
    b[1] ^= 0xFF;
    CHECK_FALSE(parseScx(b).ok());
  }
  SUBCASE("version") {
    Bytes b = good;
    put32At(b, 4, 6);
    CHECK_FALSE(parseScx(b).ok());
  }
  SUBCASE("truncated payload") {
    Bytes b = good;
    b.resize(b.size() - 12 - 8);
    CHECK_FALSE(parseScx(b).ok());
  }
  SUBCASE("truncated block area") {
    Bytes b = good;
    b.resize(b.size() - 8);
    CHECK_FALSE(parseScx(b).ok());
  }
  SUBCASE("parameter index outside the pool") { CHECK_FALSE(parseScx(makeScx({{"A", 1, 0, 0, 1, 1, "", {}}}, 3)).ok()); }
  SUBCASE("next command outside the array") { CHECK_FALSE(parseScx(makeScx({{"A", 1, 0, 0, 1, 1, "", {}}}, 0, 1)).ok()); }
  SUBCASE("missing end tag") {
    Bytes b = good;
    put32At(b, b.size() - 12 - 4, 0x12345678);  // the last payload word (the 12-byte WAV block follows it)
    CHECK_FALSE(parseScx(b).ok());
  }
}

TEST_CASE("SCX: the 220 game files decode like the reference decoder") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  std::ifstream golden(std::string(OMIKRON_TEST_DATA_DIR) + "/scx_golden.tsv");
  REQUIRE(golden.good());
  const GameFiles files(gameDir);
  std::string line;
  size_t checked = 0, objects = 0, linked = 0, blocks = 0;
  while (std::getline(golden, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream in(line);
    std::string name, nObjects, nParams, hash;
    std::getline(in, name, '\t');
    std::getline(in, nObjects, '\t');
    std::getline(in, nParams, '\t');
    std::getline(in, hash, '\t');
    const auto bytes = files.read("SCPTDATA/" + name);
    REQUIRE_MESSAGE(bytes.ok(), name);
    const auto scx = parseScx(bytes.value());
    REQUIRE_MESSAGE(scx.ok(), name << ": " << why(scx));
    CHECK_MESSAGE(scx.value().objects.size() == std::stoul(nObjects), name);
    CHECK_MESSAGE(scx.value().params.size() == std::stoul(nParams), name);
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(scxHash(scx.value())));
    CHECK_MESSAGE(std::string(buf) == hash, name);
    CHECK_MESSAGE(scx.value().blocksEnd == bytes.value().size(), name << ": the block area must end with the file");
    for (const ScxBlock& b : scx.value().blocks) {
      uint32_t at;
      std::memcpy(&at, bytes.value().data() + b.offset, 4);
      CHECK_MESSAGE(at == b.offset, name << ": a block prefix gives its own offset");
    }
    blocks += scx.value().blocks.size();
    objects += scx.value().objects.size();
    for (const ScxObject& o : scx.value().objects) linked += o.partner >= 0;
    ++checked;
  }
  MESSAGE(checked << " files, " << objects << " objects, " << linked << " linked objects, " << blocks << " blocks");
  CHECK(checked == 220);
}

// The 29 files with a camera block: 125 editings, 1,073 states and keys, 418 takes; an editing's duration is the sum of the last key
// times of its takes (125 of 125); 95 editings are stored in their object's four key bytes (the other 30 name an object missing from
// the file).
TEST_CASE("SCX: camera files of the game") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  std::ifstream golden(std::string(OMIKRON_TEST_DATA_DIR) + "/scx_golden.tsv");
  REQUIRE(golden.good());
  const GameFiles files(gameDir);
  std::string line;
  size_t withCamera = 0, editings = 0, states = 0, keys = 0, takes = 0, stored = 0, durationMismatch = 0;
  while (std::getline(golden, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream in(line);
    std::string name;
    std::getline(in, name, '\t');
    const auto bytes = files.read("SCPTDATA/" + name);
    REQUIRE_MESSAGE(bytes.ok(), name);
    const auto scx = parseScx(bytes.value());
    REQUIRE_MESSAGE(scx.ok(), name << ": " << why(scx));
    CHECK_MESSAGE(scx.value().hasCamera == (scx.value().camera != nullptr), name);
    if (!scx.value().camera) continue;
    const ScxCameraFile& c = *scx.value().camera;
    ++withCamera;
    editings += c.editings.size();
    states += c.states.size();
    keys += c.keys.size();
    takes += c.takes.size();
    for (const ScxCameraEditing& e : c.editings) {
      float total = 0;
      for (const uint32_t t : e.takes) total += c.takes[t].keys.empty() ? 0.0f : c.keys[c.takes[t].keys.back()].time;
      if (total != static_cast<float>(e.duration)) ++durationMismatch;
      CHECK(c.findEditing(e.key) != nullptr);
    }
    for (const ScxObject& o : scx.value().objects) {
      for (const uint8_t k : o.cameraKeys) stored += k != 0;
    }
  }
  CHECK(withCamera == 29);
  CHECK(editings == 125);
  CHECK(states == 1073);
  CHECK(keys == 1073);
  CHECK(takes == 418);
  CHECK(durationMismatch == 0);
  CHECK(stored == 95);
}
