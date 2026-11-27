#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/scenario_zones.h"
#include "game/scene_slots.h"
#include "game/world.h"
#include "perso_fixture.h"
#include "trace_replay.h"

using namespace omikron;
using namespace omikron::game;

// ---------------------------------------------------------------------------------------------------------------------
// Replays `ScanScenarioZones` against oracle traces. Analysis traces give per frame the player position and yaw (`Perso` region,
// +0xF4 and +0x1A4), the `Perso+0x51D` flag at frame end, both area slots (`SceneFicheSlots` region, sessions 4 to 7) and, for the
// session 7 trace, the scenario state (active zone bits). `scenar` events give commands 8 (`CameraFromSceneEntity`, player inside
// the quad) and 7 (`ActivateScenarioBlock`) issued by `ScanScenarioZones` (callers 0x46780F and 0x46791B): polygon heap address,
// scene slot.
//
// Checks: (1) order and content of each frame's commands; (2) the `Perso+0x51D` flag; (3) the polygon address is the predicted
// zone's, 0x44 apart per zone rank in its record (addresses are not reproduced but must stay consistent with each other).
// Without the scenario state region, active zones are unknown: all are assumed active and observed commands need only appear
// among predicted ones, in the same order.
// Optional: OMIKRON_ORACLE_TRACES and OMIKRON_GAME_DIR.

namespace {

float f32(const std::vector<uint8_t>& image, size_t off) {
  float v;
  std::memcpy(&v, &image[off], 4);
  return v;
}
uint32_t u32(const std::vector<uint8_t>& image, size_t off) {
  uint32_t v;
  std::memcpy(&v, &image[off], 4);
  return v;
}

struct Cmd {
  int command;
  uint32_t pointer;  // polygon address (observed)
  int zoneId;        // stable zone id (predicted): slot * 100000 + linked * 50000 + rank
  uint32_t bit;
};

struct Stats {
  size_t frames = 0, frameMismatches = 0, observedCommands = 0, predictedCommands = 0, flagMismatches = 0, pointerMismatches = 0, skippedFrames = 0, rebuilds = 0, loadFailures = 0;
  size_t framesWithCommands = 0, orderMismatches = 0, missing = 0, extra = 0;
  std::vector<std::string> samples;
  std::vector<uint32_t> badFrames, badFlagFrames;
  std::map<uint32_t, size_t> stateOfBad, stateOfGood, stateOfBadFlag;
};

struct Slots4 {
  uint32_t pointer[2] = {0, 0}, linkedPointer[2] = {0, 0}, area[2] = {kNoArea, kNoArea};
  int32_t linked[2] = {-1, -1};
  bool operator==(const Slots4& o) const {
    return area[0] == o.area[0] && area[1] == o.area[1] && linked[0] == o.linked[0] && linked[1] == o.linked[1];
  }
};

Slots4 decodeSlots(const std::vector<uint8_t>& image) {
  Slots4 t;
  for (int k = 0; k < 2; ++k) {
    t.pointer[k] = u32(image, 16 * static_cast<size_t>(k));
    t.linkedPointer[k] = u32(image, 16 * static_cast<size_t>(k) + 4);
    t.area[k] = u32(image, 16 * static_cast<size_t>(k) + 8);
    t.linked[k] = static_cast<int32_t>(u32(image, 16 * static_cast<size_t>(k) + 12));
  }
  return t;
}

int zoneId(const ZoneRef& r) { return r.slot * 100000 + (r.linked ? 50000 : 0) + static_cast<int>(r.index); }

Stats replayTrace(const std::string& path, const GameFiles& files, bool verbose, float radius, float margin = ScenePolygonGrid().verticalMargin) {
  Stats st;
  std::string header;
  replay::forEachRecord(path, &header, [](const replay::Rec&) {});
  const int persoRegion = replay::findRegion(header, "Perso");
  const int slotsRegion = replay::findRegion(header, "SceneFicheSlots");
  const int scenarioRegion = replay::findRegion(header, "ScenarioState");
  if (persoRegion < 0 || slotsRegion < 0) return st;
  const bool knownZones = scenarioRegion >= 0;

  GameSceneSource source(files);
  const auto startFile = files.read("IAM/START");
  if (!startFile.ok()) return st;
  auto start = formats::ScenarioState::fromStartFile(startFile.value());
  if (!start.ok()) return st;
  World world(std::move(start.value()));
  vm::TagVm vm(world);
  SceneSlots slots(source, world.scenario(), vm);
  world.attachScenes(&slots);

  ScenarioZones zones;
  zones.grid().verticalMargin = margin;
  std::vector<Cmd> predicted;
  Slots4 current;   // this frame's `SceneFicheSlots` region
  Slots4 rebuilt;   // the region at the last rebuild: polygons point into the records of that time
  std::optional<Slots4> loaded;
  // Zone polygon address: loaded record (`SceneFicheSlots`) + zone table offset (+0x30 area, +0x10 scene) + 0x0C + 0x44 per rank.
  auto polygonAddress = [&](const ZoneRef& ref) -> uint32_t {
    const SceneSlots::Slot& slot = slots.slot(ref.slot);
    const formats::Scene* record = ref.linked ? static_cast<const formats::Scene*>(slot.linkedScene.get()) : static_cast<const formats::Scene*>(slot.area.get());
    if (!record) return 0;
    const uint32_t base = ref.linked ? rebuilt.linkedPointer[ref.slot] : rebuilt.pointer[ref.slot];
    uint32_t offset;
    std::memcpy(&offset, &record->record[ref.linked ? 0x10 : 0x30], 4);
    return base + offset + 0x0C + 0x44 * static_cast<uint32_t>(ref.index);
  };
  zones.setObserver([&](int command, const ZoneRef& ref, int slot) { predicted.push_back({command, polygonAddress(ref), zoneId(ref), static_cast<uint32_t>(slot)}); });
  int16_t row = -1;
  uint32_t scenarioBase = 0;
  std::vector<uint8_t> scenarioImage;
  std::map<uint32_t, int> pointerToZone;  // traces without scenario state: observed address -> zone id
  std::map<int, uint32_t> zoneToPointer;

  // `AddSceneZonesToCollision`: loads the records if the slots changed, then rebuilds the active zones' polygons.
  auto rebuild = [&](uint32_t frame) {
    if (knownZones && !scenarioImage.empty() && scenarioBase != 0) {
      auto state = formats::ScenarioState::fromBuffer(replay::scenarioToDiskForm(scenarioImage, scenarioBase));
      if (state.ok()) world.scenario() = std::move(state.value());
    }
    if (!loaded || !(*loaded == current)) {
      slots.reset();
      for (int k = 0; k < 2; ++k) {
        if (current.area[k] == kNoArea) continue;
        world.scenario().setAreaScene(static_cast<int>(current.area[k]), static_cast<int16_t>(current.linked[k]));
        if (const auto err = slots.loadArea(current.area[k], k)) {
          ++st.loadFailures;
          if (verbose) std::printf("frame %u: area %u: %s\n", frame, current.area[k], err->message.c_str());
        }
      }
      loaded = current;
    }
    rebuilt = current;
    zones.rebuild(slots, [&](int16_t tag) {
      if (!knownZones) return true;
      const auto f = world.scenario().getScenarioFlag(static_cast<uint32_t>(static_cast<int32_t>(tag)));
      return f.ok() && f.value() != 0;
    });
    ++st.rebuilds;
    if (verbose) std::printf("frame %u: rebuild: areas %d/%d linked scenes %d/%d (%x %x / %x %x), %zu polygons\n", frame, static_cast<int>(current.area[0]), static_cast<int>(current.area[1]), current.linked[0], current.linked[1], current.pointer[0], current.linkedPointer[0], current.pointer[1], current.linkedPointer[1], zones.grid().polygonCount());
  };

  uint32_t previousState = 0;
  Perso perso;  // the player: flag +0x51D persists across frames when `ScanScenarioZones` is not called
  bool started = false;
  replay::forEachSimFrame(path, [&](uint32_t frame, const std::map<int, std::vector<uint8_t>>& images, const std::vector<replay::Rec>& events) {
    std::vector<Cmd> observed;
    bool rebound = false;
    size_t firstScan = events.size();  // index of the first `scenar` event from `ScanScenarioZones`
    for (size_t i = 0; i < events.size(); ++i) {
      const replay::Rec& r = events[i];
      if (r.kind == 28 && static_cast<int>(r.w[0]) == scenarioRegion && r.w[1] != 0) scenarioBase = r.w[1];
      if (r.kind == 28 && static_cast<int>(r.w[0]) == persoRegion) rebound = true;
      if (r.kind == 20 && (r.w[0] == 7 || r.w[0] == 8) && (r.w[5] == 0x46780F || r.w[5] == 0x46791B)) {
        observed.push_back({static_cast<int>(r.w[0]), r.w[2], 0, r.w[3]});
        firstScan = std::min(firstScan, i);
      }
    }
    const auto p = images.find(persoRegion);
    const auto s = images.find(slotsRegion);
    if (p == images.end() || p->second.size() < 0x520 || s == images.end() || s->second.size() < 0x20) {
      ++st.skippedFrames;
      return;
    }
    if (scenarioRegion >= 0) {
      const auto sc = images.find(scenarioRegion);
      if (sc != images.end() && scenarioBase != 0) scenarioImage = sc->second;
    }
    if (rebound) {
      ++st.skippedFrames;
      if (row >= 0) zones.grid().resetCulling(row);
      row = -1;
      return;
    }
    if (row < 0) REQUIRE(zones.grid().registerOwner(1, row));
    current = decodeSlots(s->second);
    if (!started || !(*loaded == current)) {  // first call or area slots changed: rebuild now (the actual load end is not traced)
      rebuild(frame);
      started = true;
    }

    // What rebuilds polygons in the original: tag opcodes 0x40 / 0x41 / 0x47 / 0x48 (zone on or off, linked scene loaded or
    // unloaded) and command `SwitchSceneSlot` (9); a slot load end is not traced (the `SceneFicheSlots` change stands in for it).
    // Applied before or after the frame's first scan according to their position in the trace.
    auto isTrigger = [&](const replay::Rec& r) {
      if (r.kind == 6) return r.w[0] == 0x40 || r.w[0] == 0x41 || r.w[0] == 0x47 || r.w[0] == 0x48;
      if (r.kind != 20) return false;
      const uint32_t cmd = r.w[0] & 0xFFFF;
      return cmd == 9;
    };
    bool rebuildAfter = false;
    for (size_t i = 0; i < events.size(); ++i) {
      if (!isTrigger(events[i])) continue;
      if (i < firstScan) {
        rebuild(frame);
      } else {
        rebuildAfter = true;
      }
    }

    perso.polygonRow = row;
    perso.position = {f32(p->second, 0xF4), f32(p->second, 0xF8), f32(p->second, 0xFC)};
    perso.yaw = f32(p->second, 0x1A4);
    const uint8_t observedFlag = p->second[0x51D];
    predicted.clear();
    // States where the original calls `ScanScenarioZones`: walking (`FollowCharacterPath`: Active, KnockedDown, Climbing, Falling,
    // Swimming), dead (`CheckCharacterControl`), script pause and cutscene. Not duel, shooting, character script, reset, move to a
    // point, path or follow camera.
    const uint32_t state = u32(p->second, 0x194);
    auto scanning = [](uint32_t st2) { return st2 == 1 || (st2 >= 9 && st2 <= 14) || st2 == 16 || st2 == 17; };
    // The state at frame start (end of the previous one) decides the call: a script may change it later in the frame.
    const bool scans = scanning(previousState) && scanning(state);
    previousState = state;
    if (scans) zones.scan(perso, radius);
    if (const char* dump = std::getenv("OMIKRON_DUMP")) {  // "from-to": the full visible list (broad phase), by zone id
      unsigned lo = 0, hi = 0;
      std::sscanf(dump, "%u-%u", &lo, &hi);
      if (frame >= lo && frame <= hi) {
        const float pos[3] = {perso.position[0], perso.position[1], perso.position[2]};
        int cursor = zones.grid().sortAndCull(row, pos, radius);
        uint32_t poly, bit;
        std::string line;
        while (zones.grid().next(cursor, poly, bit)) {
          const ZoneRef& z = zones.zones()[poly - 1];
          line += " " + std::to_string(zoneId(z)) + (pointInQuad(z.zone->corners, pos[0], pos[2]) ? "*" : "");
        }
        std::printf("LIST frame %u (%.3f, %.3f, %.3f):%s\n", frame, pos[0], pos[1], pos[2], line.c_str());
      }
    }
    if (rebuildAfter) rebuild(frame);
    ++st.frames;
    st.observedCommands += observed.size();
    st.predictedCommands += predicted.size();
    st.framesWithCommands += !observed.empty();

    bool ok = true;
    std::string why;
    if (knownZones) {
      if (observed.size() != predicted.size()) {
        ok = false;
        why = "command count";
      }
      for (size_t i = 0; ok && i < observed.size(); ++i) {
        if (observed[i].command != predicted[i].command || observed[i].bit != predicted[i].bit) {
          ok = false;
          why = "command";
        } else if (observed[i].pointer != predicted[i].pointer) {
          ok = false;
          why = "polygon address";
          ++st.pointerMismatches;
        }
      }
    } else {
      // Active zones unknown: each observed command must appear among predicted ones in the same relative order; a zone's observed
      // address must stay the same.
      size_t j = 0;
      for (size_t i = 0; i < observed.size(); ++i) {
        const auto a = pointerToZone.find(observed[i].pointer);
        bool found = false;
        for (size_t k = j; k < predicted.size(); ++k) {
          const bool sameZone = a == pointerToZone.end() ? zoneToPointer.count(predicted[k].zoneId) == 0 : a->second == predicted[k].zoneId;
          if (predicted[k].command == observed[i].command && predicted[k].bit == observed[i].bit && sameZone) {
            if (a == pointerToZone.end()) {
              pointerToZone[observed[i].pointer] = predicted[k].zoneId;
              zoneToPointer[predicted[k].zoneId] = observed[i].pointer;
            }
            j = k + 1;
            found = true;
            break;
          }
        }
        if (!found) {
          ok = false;
          why = "observed command missing from predicted commands";
          break;
        }
      }
    }
    if (ok) ++st.stateOfGood[state];
    if (!ok) {
      ++st.frameMismatches;
      st.badFrames.push_back(frame);
      ++st.stateOfBad[state];
      const bool rangeStart = st.badFrames.size() < 2 || st.badFrames[st.badFrames.size() - 2] + 1 != frame;
      if (st.samples.size() < 40 && rangeStart) {
        std::string line = "frame " + std::to_string(frame) + " (" + why + ") position " + std::to_string(perso.position[0]) + "," + std::to_string(perso.position[1]) + "," + std::to_string(perso.position[2]) + " yaw " + std::to_string(perso.yaw) + ": observed";
        for (const Cmd& c : observed) line += " " + std::to_string(c.command) + "/" + std::to_string(c.bit) + "/" + std::to_string(c.pointer);
        line += "; predicted";
        for (const Cmd& c : predicted) line += " " + std::to_string(c.command) + "/" + std::to_string(c.bit) + "/z" + std::to_string(c.zoneId) + "/" + std::to_string(c.pointer);
        for (const Cmd& c : predicted) {
          if (c.command != 8) continue;
          for (const ZoneRef& z : zones.zones()) {
            if (zoneId(z) != c.zoneId) continue;
            char buf[300];
            std::snprintf(buf, sizeof buf, " [z%d: (%d,%d) (%d,%d) (%d,%d) (%d,%d)]", c.zoneId, z.zone->corners[0][0], z.zone->corners[0][2], z.zone->corners[1][0], z.zone->corners[1][2], z.zone->corners[2][0], z.zone->corners[2][2], z.zone->corners[3][0], z.zone->corners[3][2]);
            line += buf;
          }
        }
        st.samples.push_back(line);
      }
    }
    // Quad flag: exact with the scenario state; without it, an observed flag requires a predicted command 7.
    const bool flagOk = knownZones ? perso.quadActivated == observedFlag : !(observedFlag && !perso.quadActivated);
    if (!flagOk) {
      if (verbose) std::printf("FLAG frame %u: observed %d, predicted %d, observed commands %zu, predicted %zu, state %u (start %u), position %f %f %f yaw %f\n", frame, observedFlag, perso.quadActivated, observed.size(), predicted.size(), state, scans ? state : 0u, perso.position[0], perso.position[1], perso.position[2], perso.yaw);
      ++st.flagMismatches;
      st.badFlagFrames.push_back(frame);
      ++st.stateOfBadFlag[state];
    }
  });
  return st;
}

}  // namespace

TEST_CASE("Oracle: ScanScenarioZones reproduces the zone commands of sessions 4 to 7") {
  const char* tracesDir = std::getenv("OMIKRON_ORACLE_TRACES");
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!tracesDir || !gameDir) {
    MESSAGE("OMIKRON_ORACLE_TRACES or OMIKRON_GAME_DIR not set: oracle check skipped");
    return;
  }
  const GameFiles files(gameDir);
  const bool verbose = std::getenv("OMIKRON_VERBOSE") != nullptr;
  std::map<std::string, Stats> results;
  std::map<std::string, std::string> paths;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(tracesDir)) {
    const std::string name = entry.path().filename().string();
    if (!entry.is_regular_file() || name.rfind("oracle_trace_", 0) != 0 || entry.path().extension() != ".bin") continue;
    const std::string dirName = entry.path().parent_path().filename().string();
    // Each trace's player model (as in test_player_replay): its root node gives the sort-and-cull radius. Analysis traces without
    // the area slots region (Ana3, Ana4, Sim2) are not used here.
    static const std::map<std::string, std::string> kModels = {{"Fiche4", "HO1_FN.3DO"}, {"Ana5", "PRO_FN.3DO"}, {"Ana6", "KRU_FN.3DO"}, {"Ana7", "HO1_FN.3DO"}};
    const auto model = kModels.find(dirName);
    if (model == kModels.end()) continue;
    GamePersoModelSource models(files);
    persotest::PersoWorld world(&models);
    REQUIRE(world.persos.load(1, model->second, 0));
    const float radius = std::getenv("OMIKRON_RADIUS") ? static_cast<float>(std::atof(std::getenv("OMIKRON_RADIUS"))) : world.persos.polygonRadius(1);
    const float margin = std::getenv("OMIKRON_MARGIN") ? static_cast<float>(std::atof(std::getenv("OMIKRON_MARGIN"))) : ScenePolygonGrid().verticalMargin;
    std::printf("%s: model %s, radius %f\n", dirName.c_str(), model->second.c_str(), radius);
    Stats st = replayTrace(entry.path().string(), files, verbose, radius, margin);
    if (st.frames == 0) continue;
    paths[dirName] = entry.path().string();
    std::printf("%s: %zu frames, %zu with observed commands (%zu observed, %zu predicted), %zu mismatched frames (%zu inconsistent addresses), %zu flag mismatches, %zu rebuilds, %zu skipped frames, %zu areas not loaded\n",
                dirName.c_str(), st.frames, st.framesWithCommands, st.observedCommands, st.predictedCommands, st.frameMismatches, st.pointerMismatches, st.flagMismatches, st.rebuilds, st.skippedFrames, st.loadFailures);
    for (const std::string& line : st.samples) std::printf("    %s\n", line.c_str());
    results[dirName] = std::move(st);
  }
  if (results.empty()) {
    MESSAGE("no analysis trace with the Perso and SceneFicheSlots regions");
    return;
  }

  // The session 7 trace also records scenario state: active zones are exact, so the comparison is too (command, rank, slot, polygon
  // address).
  if (results.count("Ana7")) {
    const Stats& st = results.at("Ana7");
    CHECK(st.observedCommands > 7000);
    CHECK(st.predictedCommands == st.observedCommands);
    CHECK(st.frameMismatches == 0);
    CHECK(st.pointerMismatches == 0);
    CHECK(st.flagMismatches <= 2);  // the frame where the player is (re)created: the original resets the flag with the character
  }
  // The others: active zones unknown (all assumed active), observed commands must appear among predicted ones, in order.
  for (const char* name : {"Fiche4", "Ana5", "Ana6"}) {
    if (!results.count(name)) continue;
    const Stats& st = results.at(name);
    CHECK(st.observedCommands > 100);
    CHECK(st.frameMismatches == 0);
    CHECK(st.flagMismatches == 0);
  }
  // Mutations: too small or too large a radius misses or adds commands (radii consistent with the Fiche4 trace run from about 25
  // to 100).
  if (paths.count("Fiche4")) {
    CHECK(replayTrace(paths.at("Fiche4"), files, false, 10.0f).frameMismatches > 1000);
    CHECK(replayTrace(paths.at("Fiche4"), files, false, 250.0f).frameMismatches > 100);
  }
}
