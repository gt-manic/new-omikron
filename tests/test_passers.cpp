#include <doctest/doctest.h>

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/iam_container.h"
#include "formats/opt.h"
#include "game/passers.h"
#include "game/scene_slots.h"
#include "trace_replay.h"

using namespace omikron;
using namespace omikron::game;
using namespace omikron::formats;

namespace {

std::vector<uint8_t> optBytes(const std::vector<std::pair<uint32_t, uint32_t>>& tables, size_t extra = 0) {
  // 0x4C-byte header then the tables in order; each table: (count, stride).
  std::vector<uint8_t> b(0x4C, 0);
  auto put = [&](size_t at, uint32_t v) { std::memcpy(&b[at], &v, 4); };
  put(0, kOptMagic);
  size_t offset = 0x4C;
  const size_t countAt[7] = {0x14, 0x1C, 0x24, 0x2C, 0x34, 0x3C, 0x44};
  const size_t offAt[7] = {0x18, 0x20, 0x28, 0x30, 0x38, 0x40, 0x48};
  for (size_t i = 0; i < 7; ++i) {
    put(countAt[i], tables[i].first);
    put(offAt[i], static_cast<uint32_t>(offset));
    offset += static_cast<size_t>(tables[i].first) * tables[i].second;
  }
  b.resize(offset + extra, 0);
  return b;
}

}  // namespace

TEST_CASE("OPT: header and tables") {
  auto bytes = optBytes({{2, 0x18}, {3, 0x14}, {1, 0x14}, {2, 0xC}, {1, 0x10}, {1, 4}, {2, 2}});
  float x = 12.5f;
  std::memcpy(&bytes[0x4C], &x, 4);                       // T0[0].position.x
  bytes[0x4C + 0x14] = 3;                                 // laneCount
  bytes[0x4C + 0x15] = 2;                                 // pointCount
  const uint16_t first = 1;
  std::memcpy(&bytes[0x4C + 0x10], &first, 2);            // firstPoint
  const size_t t1 = 0x4C + 2 * 0x18;
  float v = -4.0f;
  std::memcpy(&bytes[t1 + 0x14 + 4], &v, 4);              // T1[1].vector.x
  const int16_t ev = 7;
  std::memcpy(&bytes[t1 + 0x14 + 0x10], &ev, 2);          // T1[1].event
  const auto r = parseOpt(bytes);
  REQUIRE(r.ok());
  const OptFile& f = r.value();
  CHECK(f.nodes.size() == 2);
  CHECK(f.points.size() == 3);
  CHECK(f.nodes[0].position[0] == 12.5f);
  CHECK(f.nodes[0].laneCount == 3);
  CHECK(f.nodes[0].pointCount == 2);
  CHECK(f.nodes[0].firstPoint == 1);
  CHECK(f.points[1].vector[0] == -4.0f);
  CHECK(f.points[1].event == 7);
  CHECK(f.refList.size() == 2);

  CHECK_FALSE(parseOpt(std::span<const uint8_t>(bytes.data(), 0x20)).ok());                    // truncated header
  CHECK_FALSE(parseOpt(std::span<const uint8_t>(bytes.data(), bytes.size() - 1)).ok());        // truncated last table
  auto bad = bytes;
  bad[0] = 'X';
  CHECK_FALSE(parseOpt(bad).ok());
}

TEST_CASE("OPT: the six game files are consistent") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game files skipped");
    return;
  }
  const GameFiles files(gameDir);
  auto names = files.list("TRAJECTOIRES");
  REQUIRE(names.ok());
  size_t seen = 0;
  for (const std::string& name : names.value()) {
    std::string extension = name.size() < 4 ? std::string() : name.substr(name.size() - 4);
    for (char& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (extension != ".opt") continue;
    ++seen;
    auto bytes = files.read("TRAJECTOIRES/" + name);
    REQUIRE(bytes.ok());
    const auto r = parseOpt(bytes.value());
    INFO(name);
    REQUIRE(r.ok());
    const OptFile& f = r.value();
    // Table indices hold together: each node points to existing points and lanes, each lane to an existing node.
    for (const OptNode& n : f.nodes) {
      CHECK(n.firstPoint >= 0);
      CHECK(static_cast<size_t>(n.firstPoint) + n.pointCount <= f.points.size());
      CHECK(n.laneBase >= 0);
      CHECK((n.laneCount == 0 || static_cast<size_t>(n.laneBase) + n.laneCount <= f.lanes.size()));
    }
    for (const OptLane& l : f.lanes) CHECK((l.node >= 0 && static_cast<size_t>(l.node) < f.nodes.size()));
    for (const OptPoint& p : f.points) CHECK(p.event < static_cast<int>(f.events.size()));
  }
  CHECK(seen == 6);
}

namespace {

struct Draw {
  uint32_t value, caller;
};

// The population's `rand()` draws at the given frame of a trace (other callers of the frame, weather and particles, are left out).
std::vector<Draw> populationDraws(const std::string& path, uint32_t frame) {
  std::vector<Draw> out;
  replay::forEachRecord(path, nullptr, [&](const replay::Rec& r) {
    if (r.frame != frame || r.kind != 3) return;
    if (r.w[1] == PasserSystem::kRandListEntry || r.w[1] == PasserSystem::kRandPasserKind || r.w[1] == PasserSystem::kRandPasserSpeed || r.w[1] == PasserSystem::kRandTrafficKind)
      out.push_back({r.w[0], r.w[1]});
  });
  return out;
}

std::string findTrace(const char* dir, const char* name) {
  for (const auto& e : std::filesystem::recursive_directory_iterator(dir)) {
    if (e.is_regular_file() && e.path().filename() == name) return e.path().string();
  }
  return {};
}

}  // namespace

// Leaving the temple in the session 5 trace: at frame 445 the original loads area 1 and its population (`LoadScenePaths` ->
// `LoadPersoControlBanks`); the trace has 61 `GetRandomEntryByType` draws, 59 from `SpawnPasser`, 59 speeds and 39 from
// `CreatePasserObject`, in order. The engine must draw in the same order, from the same callers, and create 59 passers and 40 traffic objects.
TEST_CASE("Oracle: the population of area 1 (session 5, frame 445)") {
  const char* tracesDir = std::getenv("OMIKRON_ORACLE_TRACES");
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!tracesDir || !gameDir) {
    MESSAGE("OMIKRON_ORACLE_TRACES or OMIKRON_GAME_DIR not set: population skipped");
    return;
  }
  const std::string path = findTrace(tracesDir, "oracle_trace_20261006_133439.bin");
  REQUIRE_FALSE(path.empty());
  const std::vector<Draw> trace = populationDraws(path, 445);
  REQUIRE(trace.size() == 61 + 59 + 59 + 39);

  const GameFiles files(gameDir);
  GameSceneSource scenes(files);
  auto area = scenes.area(1);
  REQUIRE(area.ok());
  GamePersoModelSource models(files);
  CollisionEntries entries;
  PasserSystem passers(files, models, entries);
  size_t next = 0, mismatches = 0;
  passers.randomFn = [&](uint32_t caller) {
    if (next >= trace.size()) {
      ++mismatches;
      return 0;
    }
    const Draw d = trace[next++];
    if (d.caller != caller) {
      ++mismatches;
      MESSAGE("draw " << next << ": caller " << std::hex << caller << ", trace has " << d.caller);
    }
    return static_cast<int>(d.value);
  };
  REQUIRE(passers.loadAnimationBank(area.value()->animBank + ".ANI"));
  REQUIRE(passers.loadScenePaths(area.value()->paths + ".OPT", 1, *area.value()));
  for (const std::string& e : passers.errors()) MESSAGE(e);
  CHECK(passers.errors().empty());
  CHECK(mismatches == 0);
  CHECK(next == trace.size());
  CHECK(passers.passerCount() == 59);
  CHECK(passers.trafficCount() == 40);
}

// Every area with paths: the crowd loads without error, advances 900 frames (halts, place swaps, lane changes), and the segment
// lists stay sound: each active slot is in exactly one list, no cycle, no removal missed its target.
TEST_CASE("Corpus: every area's crowd advances without corrupting its lists") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: corpus skipped");
    return;
  }
  const GameFiles files(gameDir);
  GameSceneSource scenes(files);
  auto container = IamContainer::parse(files.read("IAM/AREA").value());
  REQUIRE(container.ok());
  size_t loaded = 0, passersTotal = 0, trafficTotal = 0, halts = 0;
  for (size_t id = 0; id < container.value().count(); ++id) {
    auto area = scenes.area(static_cast<uint32_t>(id));
    if (!area.ok() || area.value()->paths.empty() || area.value()->animBank.empty()) continue;
    INFO("area " << id << " " << area.value()->paths);
    GamePersoModelSource models(files);
    CollisionEntries entries;
    PasserSystem passers(files, models, entries);
    GameRandom random(12345);
    passers.random = &random;
    REQUIRE(passers.loadAnimationBank(area.value()->animBank + ".ANI"));
    REQUIRE(passers.loadScenePaths(area.value()->paths + ".OPT", static_cast<uint32_t>(id), *area.value()));
    CHECK(passers.errors().empty());
    for (const std::string& e : passers.errors()) MESSAGE(e);
    ++loaded;
    passersTotal += static_cast<size_t>(passers.passerCount());
    trafficTotal += static_cast<size_t>(passers.trafficCount());
    for (int frame = 0; frame < 900; ++frame) {
      passers.update(1.0f);
      for (const PasserSystem::Pending& p : passers.pending()) halts += p.first ? 1 : 0;
    }
    CHECK(passers.listFaults == 0);
    // The lists: each link reached only once.
    std::vector<int> seen(passers.listNodes().size(), 0);
    size_t reached = 0;
    const auto walk = [&](int head) {
      for (int n = head; n >= 0; n = passers.listNodes()[static_cast<size_t>(n)].next) {
        REQUIRE(static_cast<size_t>(n) < seen.size());
        if (++seen[static_cast<size_t>(n)] > 1) {
          FAIL("link " << n << " in two lists or a cycle");
          return;
        }
        ++reached;
      }
    };
    for (size_t i = 0; i < passers.nodeCount(); ++i) walk(passers.nodeHead(static_cast<int>(i)));
    for (size_t i = 0; i < passers.pointCount(); ++i) walk(passers.pointHead(static_cast<int>(i)));
    for (size_t i = 0; i < passers.laneCount(); ++i) walk(passers.laneHead(static_cast<int>(i)));
    size_t active = 0;
    for (const PasserSystem::Slot& s : passers.slots()) {
      active += (s.flags & PasserSystem::Active) ? 1 : 0;
      for (float v : s.position) CHECK(std::isfinite(v));
      for (float v : s.visual) CHECK(std::isfinite(v));
    }
    CHECK(reached == active);
  }
  MESSAGE(loaded << " areas, " << passersTotal << " passers, " << trafficTotal << " traffic objects, " << halts << " halts seen");
  CHECK(loaded >= 4);
}
