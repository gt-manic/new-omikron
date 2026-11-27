#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "core/game_files.h"
#include "game/scenario_engine.h"
#include "game/scenario_zones.h"
#include "game/scene_slots.h"
#include "game/world.h"
#include "perso_fixture.h"
#include "trace_replay.h"

using namespace omikron;
using namespace omikron::game;

// ---------------------------------------------------------------------------------------------------------------------
// Replay of `UpdateScenarMode` (mode 1) against the oracle. The session 7 analysis trace gives, at the end of each frame: player
// position and yaw (`Perso` region), loaded area slots and their record addresses (`SceneFicheSlots` region), scenario state
// (`ScenarioState` region); during the frame, `RunTagScript` entries (`tag_enter`: context, cursor, state, mode) and scenario
// commands (`CheckScenarioActive` = the player action).
//
// Order of an original frame: `RunScenarMode(1)` (the `tag_enter`s come first), then the characters (`MD*` messages, including
// the player action, then the zone scan that fills the block slots for the next frame). The replay: scenario state, host and slots
// taken from the end of the previous frame; `ScenarioEngine::run(1)`; the frame's `CheckScenarioActive` commands; the current
// frame's slots; `ScenarioZones::scan` (the frame's position and yaw).
//
// Compared: zone script STARTS (and scene engine events), i.e. `RunTagScript` entries in state 1 whose cursor is the mode entry
// point (a `tag_enter` whose cursor, relative to the loaded record address, is one of a zone's three scripts or an address table
// script): frame, mode, record and offset. Other pool contexts (area entries, screens, dialogues) are not fully replayed (part of
// their effects depends on unported systems), so they are not compared.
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

struct Slots4 {
  uint32_t pointer[2] = {0, 0}, linkedPointer[2] = {0, 0}, area[2] = {kNoArea, kNoArea};
  int32_t linked[2] = {-1, -1};
  int32_t active = 0;
  bool sameRecords(const Slots4& o) const {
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
  if (image.size() >= 0x24) t.active = static_cast<int32_t>(u32(image, 0x20));
  return t;
}

// A script start: frame, script mode (1 to 3), record (scene slot * 2 + linked scene) and offset in the record.
struct Start {
  uint32_t frame;
  int mode;
  int record;
  uint32_t offset;
  char kind = '?';  // 'z': zone script, 'a': address table script (engine event)
  bool operator==(const Start& o) const { return mode == o.mode && record == o.record && offset == o.offset; }
};

std::string describe(const Start& s) {
  return std::string(1, s.kind) + "m" + std::to_string(s.mode) + "/r" + std::to_string(s.record) + "/+" + std::to_string(s.offset);
}

// A `RunTagScript` entry (`tag_enter`): state, mode and cursor position (loaded record and offset; -1: outside known records or
// null cursor).
struct Enter {
  int state, mode, record;
  uint32_t offset;
  bool operator==(const Enter& o) const { return state == o.state && mode == o.mode && record == o.record && offset == o.offset; }
};

std::string describe(const Enter& e) {
  return "(s" + std::to_string(e.state) + " m" + std::to_string(e.mode) + " r" + std::to_string(e.record) + "/+" + std::to_string(e.offset) + ")";
}

struct Stats {
  size_t fullMismatches = 0, observedEnters = 0;
  std::vector<std::string> fullSamples;
  size_t frames = 0, observedStarts = 0, predictedStarts = 0, frameMismatches = 0, errors = 0, skipped = 0, rebuilds = 0, actions = 0, transitionScenes = 0, entryStarts = 0, exitStarts = 0, actionStarts = 0, eventStarts = 0;
  std::vector<std::string> samples;
  std::vector<std::string> engineErrors;
};

// Engine host: player state comes from the previous frame's `Perso` region.
struct ReplayHost : ScenarioEngine::Host {
  bool holds = false, shooting = false, combatComplete = false;
  size_t actionGestures = 0;
  bool playerHoldsObject() override { return holds; }
  bool playerShooting() override { return shooting; }
  bool playerCombatComplete() override { return combatComplete; }
  void triggerPersoAction() override { ++actionGestures; }
};

struct ZoneHooks : SceneHooks {
  ScenarioEngine* engine = nullptr;
  void zonesChanged(int) override {
    if (engine) engine->zonesChanged();
  }
};

struct ZoneListener : World::Listener {
  ScenarioEngine* engine = nullptr;
  void zonesChanged() override {
    if (engine) engine->zonesChanged();
  }
};

// `RunTagScript` entries produced by the reimplemented engine.
struct EnterTracer : vm::TagTracer {
  std::vector<std::tuple<const uint8_t*, int, uint32_t, int>> enters;  // record, mode, cursor, state (in pool order)
  void runEnter(const vm::TagContext& ctx) override { enters.emplace_back(ctx.code.data(), static_cast<int>(ctx.mode), ctx.cursor, static_cast<int>(ctx.state)); }
};

// `ignoredCommands`: mask of scenario commands the replay does not apply (mutations: the test must then fail).
Stats replayTrace(const std::string& path, const GameFiles& files, bool verbose, float radius, uint64_t ignoredCommands = 0) {
  Stats st;
  std::string header;
  replay::forEachRecord(path, &header, [](const replay::Rec&) {});
  const int persoRegion = replay::findRegion(header, "Perso");
  const int slotsRegion = replay::findRegion(header, "SceneFicheSlots");
  const int scenarioRegion = replay::findRegion(header, "ScenarioState");
  if (persoRegion < 0 || slotsRegion < 0 || scenarioRegion < 0) return st;

  GameSceneSource source(files);
  const auto startFile = files.read("IAM/START");
  if (!startFile.ok()) return st;
  auto start = formats::ScenarioState::fromStartFile(startFile.value());
  if (!start.ok()) return st;
  World world(std::move(start.value()));
  vm::TagVm vm(world);
  ZoneHooks hooks;
  SceneSlots slots(source, world.scenario(), vm, &hooks);
  world.attachScenes(&slots);
  AreaTransition transitions(vm, slots);
  world.attachTransitions(&transitions);
  ScenarioZones zones;
  ReplayHost host;
  ScenarioEngine engine(world, vm, slots, transitions, zones, &host);
  engine.mode = 1;
  hooks.engine = &engine;
  ZoneListener listener;
  listener.engine = &engine;
  world.setListener(&listener);
  EnterTracer tracer;
  vm.setTracer(&tracer);

  // For a loaded record address: the record (area or linked scene) of each slot, from the `SceneFicheSlots` region.
  Slots4 current;
  std::optional<Slots4> loaded;
  std::vector<uint8_t> scenarioImage;
  uint32_t scenarioBase = 0;
  auto applyScenario = [&]() {
    if (scenarioImage.empty() || scenarioBase == 0) return;
    auto state = formats::ScenarioState::fromBuffer(replay::scenarioToDiskForm(scenarioImage, scenarioBase));
    if (state.ok()) world.scenario() = std::move(state.value());
  };
  auto loadSlots = [&](uint32_t frame) {
    // The original slots differ from the engine's: records are reloaded at once. When the engine scripts made the same change
    // (opcodes 0x47 / 0x48, area transitions), there is nothing to do.
    bool same = true;
    for (int k = 0; k < 2; ++k) {
      const SceneSlots::Slot& mine = slots.slot(k);
      same = same && mine.areaId == current.area[k] && (mine.areaId == kNoArea || mine.linkedSceneId == current.linked[k]);
    }
    if (same && loaded) {
      slots.activeSlot = current.active;
      loaded = current;
      return;
    }
    slots.reset();  // also empties the tag context pool
    zones.blocks.reset();
    vm.activeScriptDepth = 0;
    vm.activeContextIndex = -1;
    for (int k = 0; k < 2; ++k) {
      if (current.area[k] == kNoArea) continue;
      world.scenario().setAreaScene(static_cast<int>(current.area[k]), static_cast<int16_t>(current.linked[k]));
      if (const auto err = slots.loadArea(current.area[k], k)) {
        if (verbose) std::printf("frame %u: area %u: %s\n", frame, current.area[k], err->message.c_str());
        continue;
      }
      // The end of loading creates the entry contexts of the area and its linked scene (`ActivateSceneSlot`): they take the first
      // pool slots.
      for (int guard = 0; guard < 16; ++guard) {
        const auto done = slots.loadSlotAsync(k);
        if (!done.ok() || done.value()) break;
      }
    }
    slots.activeSlot = current.active;
    loaded = current;
    ++st.rebuilds;
    engine.zonesChanged();
  };
  // Base address of loaded records before the current frame: converts an observed cursor to (record, offset).
  auto locate = [&](uint32_t cursor, int mode, const Slots4& at) -> std::optional<Start> {
    for (int k = 0; k < 2; ++k) {
      for (int linked = 0; linked < 2; ++linked) {
        const uint32_t base = linked ? at.linkedPointer[k] : at.pointer[k];
        if (base == 0) continue;
        const SceneSlots::Slot& slot = slots.slot(k);
        const formats::Scene* record = linked ? static_cast<const formats::Scene*>(slot.linkedScene.get()) : static_cast<const formats::Scene*>(slot.area.get());
        if (!record || cursor < base || cursor - base >= record->record.size()) continue;
        const uint32_t offset = cursor - base;
        // Only zone and address table scripts count.
        for (const formats::SceneZone& z : record->zones) {
          if (mode >= 1 && mode <= 3 && z.scriptMode[mode - 1] == offset) return Start{0, mode, k * 2 + linked, offset, 'z'};
        }
        for (const formats::SceneAddress& a : record->addresses) {
          if (mode == 1 && a.scriptOffset == offset) return Start{0, mode, k * 2 + linked, offset, 'a'};
        }
      }
    }
    return std::nullopt;
  };
  auto locatePredicted = [&](const uint8_t* code, int mode, uint32_t cursor) -> std::optional<Start> {
    for (int k = 0; k < 2; ++k) {
      const SceneSlots::Slot& slot = slots.slot(k);
      if (slot.area && slot.area->record.data() == code) return Start{0, mode, k * 2, cursor};
      if (slot.linkedScene && slot.linkedScene->record.data() == code) return Start{0, mode, k * 2 + 1, cursor};
    }
    return std::nullopt;
  };

  Slots4 previous;
  bool havePrevious = false;
  uint32_t previousState = 0;
  Perso perso;
  int16_t row = -1;
  bool started = false;
  replay::forEachSimFrame(path, [&](uint32_t frame, const std::map<int, std::vector<uint8_t>>& images, const std::vector<replay::Rec>& events) {
    bool rebound = false;
    std::vector<Start> observed;
    std::vector<Enter> observedEnters;
    std::vector<size_t> commands;  // scenario commands acting on contexts (cases of the switch below)
    const Slots4 atStart = havePrevious ? previous : current;
    for (size_t i = 0; i < events.size(); ++i) {
      const replay::Rec& r = events[i];
      if (r.kind == 28 && static_cast<int>(r.w[0]) == scenarioRegion && r.w[1] != 0) scenarioBase = r.w[1];
      if (r.kind == 28 && static_cast<int>(r.w[0]) == persoRegion) rebound = true;
      if (r.kind == 4 && havePrevious) {
        // Cursor position in a known record.
        Enter e{static_cast<int>(r.w[2]), static_cast<int>(r.w[3]), -1, 0};
        for (int k = 0; k < 2 && e.record < 0; ++k) {
          for (int linked = 0; linked < 2; ++linked) {
            const uint32_t base = linked ? atStart.linkedPointer[k] : atStart.pointer[k];
            const SceneSlots::Slot& slot = slots.slot(k);
            const formats::Scene* record = linked ? static_cast<const formats::Scene*>(slot.linkedScene.get()) : static_cast<const formats::Scene*>(slot.area.get());
            if (base == 0 || !record || r.w[1] < base || r.w[1] - base >= record->record.size()) continue;
            e.record = k * 2 + linked;
            e.offset = r.w[1] - base;
          }
        }
        observedEnters.push_back(e);
      }
      if (r.kind == 4 && r.w[2] == 1 && havePrevious) {  // tag_enter, state 1
        if (auto s = locate(r.w[1], static_cast<int>(r.w[3]), atStart)) {
          s->frame = frame;
          observed.push_back(*s);
        }
      }
      const uint32_t cmd = r.w[0] & 0xFFFF;
      if (r.kind == 20 && ((cmd >= 2 && cmd <= 6) || cmd == 0 || cmd == 0x3F)) commands.push_back(i);
    }
    const auto p = images.find(persoRegion);
    const auto s = images.find(slotsRegion);
    if (p == images.end() || p->second.size() < 0x520 || s == images.end() || s->second.size() < 0x20) {
      ++st.skipped;
      return;
    }
    const auto sc = images.find(scenarioRegion);
    if (rebound) {
      ++st.skipped;
      if (row >= 0) zones.grid().resetCulling(row);
      row = -1;
      if (sc != images.end() && scenarioBase != 0) scenarioImage = sc->second;
      current = decodeSlots(s->second);
      previous = current;
      havePrevious = false;
      return;
    }
    if (row < 0) REQUIRE(zones.grid().registerOwner(1, row));

    // --- Frame start: the state is the one at the end of the previous frame ----------------------------------------------
    std::vector<Start> predicted;
    if (havePrevious) {
      applyScenario();
      tracer.enters.clear();
      engine.run(1);
      for (const auto& [code, mode, cursor, state] : tracer.enters) {
        if (state != 1 || mode < 1 || mode > 3) continue;
        if (auto st2 = locatePredicted(code, mode, cursor)) {
          // A start: the cursor is the mode entry point.
          bool entry = false;
          const SceneSlots::Slot& slot = slots.slot(st2->record / 2);
          const formats::Scene* record = (st2->record % 2) ? static_cast<const formats::Scene*>(slot.linkedScene.get()) : static_cast<const formats::Scene*>(slot.area.get());
          for (const formats::SceneZone& z : record->zones) {
            if (z.scriptMode[mode - 1] == cursor) {
              entry = true;
              st2->kind = 'z';
            }
          }
          if (mode == 1 && !entry) {
            for (const formats::SceneAddress& a : record->addresses) {
              if (a.scriptOffset == cursor) {
                entry = true;
                st2->kind = 'a';
              }
            }
          }
          if (!entry) continue;
          st2->frame = frame;
          predicted.push_back(*st2);
        }
      }
      for (size_t i : commands) {
        const replay::Rec& r = events[i];
        if ((ignoredCommands >> (r.w[0] & 0xFFFF)) & 1) continue;
        switch (r.w[0] & 0xFFFF) {
          case 0:
            engine.startDialogue(0);
            break;
          case 0x3F:
            engine.endDialogue();
            break;
          case 2:
            engine.loadPersoAnimBank();
            break;
          case 3:
            if (auto e = transitions.transitionScene(static_cast<int>(r.w[1]))) st.engineErrors.push_back(e->message);
            ++st.transitionScenes;
            break;
          case 4:
            engine.completeCameraWait(static_cast<int>(r.w[1]));
            break;
          case 5:
            engine.setScenarioVariable(static_cast<int>(r.w[2]), static_cast<int32_t>(r.w[3]));
            break;
          case 6:
            ++st.actions;
            engine.checkScenarioActive(4);
            break;
        }
      }
    }

    if (const char* dump = std::getenv("OMIKRON_FRAMES")) {  // "from-to": frame details
      unsigned lo = 0, hi = 0;
      std::sscanf(dump, "%u-%u", &lo, &hi);
      if (frame >= lo && frame <= hi) {
        std::printf("FRAME %u: blocks", frame);
        for (const ScenarioBlocks::Slot& b : zones.blocks.slots) {
          if (b.tag != -1 || b.state != 0) std::printf(" [tag %d state %d scene %d]", b.tag, b.state, b.sceneSlot);
        }
        std::printf("; observed");
        for (const replay::Rec& r : events) {
          if (r.kind != 4) continue;
          const auto at = locate(r.w[1], static_cast<int>(r.w[3]), atStart);
          std::printf(" (ctx %x cur %x state %u mode %u%s)", r.w[0], r.w[1], r.w[2], r.w[3], at ? (" " + describe(*at)).c_str() : "");
        }
        std::printf("; predicted");
        for (const auto& [code, mode, cursor, state2] : tracer.enters) {
          const auto at = locatePredicted(code, mode, cursor);
          std::printf(" (state %d mode %d cur %u%s)", state2, mode, cursor, at ? (" " + describe(*at)).c_str() : "");
        }
        std::printf("; pool %zu\n", vm.contextCount());
      }
    }

    // --- Start comparison --------------------------------------------------------------------------------------------------
    if (havePrevious) {
      ++st.frames;
      st.observedStarts += observed.size();
      st.predictedStarts += predicted.size();
      for (const Start& o : observed) {
        st.entryStarts += o.mode == 1;
        st.actionStarts += o.mode == 2;
        st.exitStarts += o.mode == 3;
      }
      bool ok = observed.size() == predicted.size();
      for (size_t i = 0; ok && i < observed.size(); ++i) ok = observed[i] == predicted[i];
      if (!ok) {
        ++st.frameMismatches;
        if (st.samples.size() < 400) {
          std::string line = "frame " + std::to_string(frame) + ": observed";
          for (const Start& o : observed) line += " " + describe(o);
          line += "; predicted";
          for (const Start& o : predicted) line += " " + describe(o);
          st.samples.push_back(line);
        }
      }
    }

    if (havePrevious) {
      std::vector<Enter> mine;
      for (const auto& [code, mode, cursor, state2] : tracer.enters) {
        Enter e{state2, mode, -1, 0};
        if (cursor != 0) {
          for (int k = 0; k < 2 && e.record < 0; ++k) {
            const SceneSlots::Slot& slot = slots.slot(k);
            if (slot.area && slot.area->record.data() == code) e = Enter{state2, mode, k * 2, cursor};
            else if (slot.linkedScene && slot.linkedScene->record.data() == code) e = Enter{state2, mode, k * 2 + 1, cursor};
          }
        }
        mine.push_back(e);
      }
      st.observedEnters += observedEnters.size();
      bool same = mine.size() == observedEnters.size();
      for (size_t i = 0; same && i < mine.size(); ++i) same = mine[i] == observedEnters[i];
      if (!same) {
        ++st.fullMismatches;
        if (st.fullSamples.size() < 1000) {
          std::string line = "frame " + std::to_string(frame) + ": observed";
          for (const Enter& e : observedEnters) line += " " + describe(e);
          line += "; predicted";
          for (const Enter& e : mine) line += " " + describe(e);
          st.fullSamples.push_back(line);
        }
      }
    }

    // --- Frame end: slots, player state, scan ------------------------------------------------------------------------------
    if (sc != images.end() && scenarioBase != 0) scenarioImage = sc->second;
    current = decodeSlots(s->second);
    applyScenario();
    loadSlots(frame);
    started = true;
    const uint32_t state = u32(p->second, 0x194);
    host.holds = u32(p->second, 0xA4) != 0 && p->second[0x51B] != 0;
    host.shooting = state == static_cast<uint32_t>(PersoState::Shooting);
    host.combatComplete = state == static_cast<uint32_t>(PersoState::CombatComplete);
    perso.polygonRow = row;
    perso.position = {f32(p->second, 0xF4), f32(p->second, 0xF8), f32(p->second, 0xFC)};
    perso.yaw = f32(p->second, 0x1A4);
    auto scanning = [](uint32_t st2) { return st2 == 1 || (st2 >= 9 && st2 <= 14) || st2 == 16 || st2 == 17; };
    if (scanning(previousState) && scanning(state)) zones.scan(perso, radius);
    previousState = state;
    previous = current;
    havePrevious = true;
  });
  st.errors = engine.errors().size();
  st.engineErrors = engine.errors();
  return st;
}

}  // namespace

TEST_CASE("Oracle: scenario engine follows the zone scripts of the session 7 trace") {
  const char* tracesDir = std::getenv("OMIKRON_ORACLE_TRACES");
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!tracesDir || !gameDir) {
    MESSAGE("OMIKRON_ORACLE_TRACES or OMIKRON_GAME_DIR not set: oracle check skipped");
    return;
  }
  const GameFiles files(gameDir);
  const bool verbose = std::getenv("OMIKRON_VERBOSE") != nullptr;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(tracesDir)) {
    const std::string name = entry.path().filename().string();
    if (!entry.is_regular_file() || name.rfind("oracle_trace_", 0) != 0 || entry.path().extension() != ".bin") continue;
    if (entry.path().parent_path().filename().string() != "Ana7") continue;
    GamePersoModelSource models(files);
    persotest::PersoWorld world(&models);
    REQUIRE(world.persos.load(1, "HO1_FN.3DO", 0));
    const float radius = world.persos.polygonRadius(1);
    const std::string path = entry.path().string();
    const Stats st = replayTrace(path, files, verbose, radius);
    std::printf("Ana7: %zu frames, observed script starts %zu (entry %zu, action %zu, exit %zu), predicted %zu, %zu frames differ; "
                "%zu player actions, %zu reloads, %zu engine errors\n",
                st.frames, st.observedStarts, st.entryStarts, st.actionStarts, st.exitStarts, st.predictedStarts, st.frameMismatches, st.actions, st.rebuilds, st.errors);
    for (const std::string& line : st.samples) std::printf("    %s\n", line.c_str());
    std::printf("Ana7: full RunTagScript entry stream: %zu observed, %zu frames differ\n", st.observedEnters, st.fullMismatches);
    if (verbose) {
      for (const std::string& line : st.fullSamples) std::printf("    stream %s\n", line.c_str());
    }
    for (size_t i = 0; i < std::min<size_t>(st.engineErrors.size(), 10); ++i) std::printf("    error: %s\n", st.engineErrors[i].c_str());

    // Zone script starts (entry, action, exit) and engine events: exact, frame by frame and in order.
    CHECK(st.frames > 5000);
    CHECK(st.entryStarts >= 40);
    CHECK(st.actionStarts >= 4);
    CHECK(st.exitStarts >= 16);
    CHECK(st.frameMismatches == 0);
    CHECK(st.predictedStarts == st.observedStarts);
    CHECK(st.engineErrors.empty());
    // All pool `RunTagScript` entries: differing frames are those where the original waits on an unported system (intro I2D screens
    // and camera cuts: states 6 and 7; async loading of neighbour areas, finishing 1 to 17 frames later); they must not grow.
    CHECK(st.observedEnters > 15000);
    CHECK(st.fullMismatches <= 160);

    // Mutations: without the player action (6), `TransitionScene` (3), post-duel resume (2), `CompleteCameraWait` (4) or dialogues
    // (0, 0x3F), the replay diverges.
    CHECK(replayTrace(path, files, false, radius, uint64_t{1} << 6).frameMismatches > 0);
    CHECK(replayTrace(path, files, false, radius, uint64_t{1} << 3).fullMismatches > st.fullMismatches);
    CHECK(replayTrace(path, files, false, radius, uint64_t{1} << 2).frameMismatches > 0);
    CHECK(replayTrace(path, files, false, radius, (uint64_t{1} << 0) | (uint64_t{1} << 0x3F)).fullMismatches > st.fullMismatches);
  }
}
