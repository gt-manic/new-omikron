#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/scene_slots.h"
#include "game/world.h"
#include "trace_replay.h"
#include "vm/tag_interpreter.h"

using namespace omikron;
using namespace omikron::game;
using namespace omikron::vm;

namespace {

// Minimal scenario state: 8 variables, 16 areas (area -> linked scene table), 4 placements, 8 spawns, 32 addresses, 64 zones.
formats::ScenarioState makeState() {
  std::vector<uint8_t> b(formats::kScenarioStateSize, 0);
  auto put32 = [&](size_t o, uint32_t v) { std::memcpy(&b[o], &v, 4); };
  auto put16 = [&](size_t o, uint16_t v) { std::memcpy(&b[o], &v, 2); };
  const uint16_t counts[6] = {8, 16, 4, 8, 32, 64};
  const int bits[6] = {32, 16, 2, 1, 1, 1};
  size_t pos = 0x58C;
  put32(0x00, 0x67);
  put32(0x04, 0x013109DC);
  for (int s = 0; s < 6; ++s) {
    put32(0x08 + 4 * static_cast<size_t>(s), static_cast<uint32_t>(pos));
    put16(0x20 + 2 * static_cast<size_t>(s), counts[s]);
    const size_t size = (static_cast<size_t>(counts[s]) * static_cast<size_t>(bits[s]) + 7) / 8;
    pos += s == 5 ? size : (size + 3) & ~size_t{3};
  }
  put16(0x586, 1);
  put16(0x588, 0xFFFF);
  auto s = formats::ScenarioState::fromBuffer(b);
  REQUIRE(s.ok());
  for (int a = 0; a < 16; ++a) s.value().setAreaScene(a, -1);
  return std::move(s.value());
}

struct FakeSource : SceneSource {
  std::map<uint32_t, formats::Area> areas;
  std::map<int32_t, formats::Scene> scenes;
  int areaLoads = 0, sceneLoads = 0;
  Result<std::shared_ptr<formats::Area>> area(uint32_t id) override {
    ++areaLoads;
    const auto it = areas.find(id);
    if (it == areas.end()) return fail("unknown area");
    return std::make_shared<formats::Area>(it->second);
  }
  Result<std::shared_ptr<formats::Scene>> scene(int32_t id) override {
    ++sceneLoads;
    const auto it = scenes.find(id);
    if (it == scenes.end()) return fail("unknown scene");
    return std::make_shared<formats::Scene>(it->second);
  }
};

struct RecordingHooks : SceneHooks {
  std::vector<std::string> log;
  int pendingAsync = 0;  // number of assetsLoaded() calls that answer "not done"
  void loadAssets(int step, int slot, uint32_t, const formats::Area&, const formats::Scene*) override { log.push_back("assets" + std::to_string(step) + "@" + std::to_string(slot)); }
  bool assetsLoaded() override { return pendingAsync-- <= 0; }
  void setAsyncChunkSize(uint32_t mode) override { log.push_back("async " + std::to_string(mode)); }
  void areaSettingsApplied(int slot, const formats::Area&) override { log.push_back("settings@" + std::to_string(slot)); }
  void zonesChanged(int slot) override { log.push_back("zones@" + std::to_string(slot)); }
  void unloadSlotContent(uint32_t area, int32_t linked, bool all) override { log.push_back("unload " + std::to_string(area) + "/" + std::to_string(linked) + (all ? "+" : "")); }
  void shopStockLoaded(const formats::Area&) override { log.push_back("shop"); }
  void areaColorsRefreshed(uint32_t area, const formats::Area&) override { log.push_back("colors " + std::to_string(area)); }
  void releaseAreaScene() override { log.push_back("releaseAreaScene"); }
  int16_t persoIdBySlot(int32_t slot) override { return static_cast<int16_t>(1000 + slot); }
  int16_t inventorySlotItem(int32_t slot) override { return static_cast<int16_t>(2000 + slot); }
};

// Test area: entry script at 4 (a nop then 0x03), an address table (scripts at 8 and 12), zones and spawns.
formats::Area makeArea(const std::string& sky = "") {
  formats::Area a;
  a.record = {0, 0, 0, 0, 0x02, 0x03, 0, 0, 0x0D, 0x01, 0x00, 0x03, 0x0D, 0x02, 0x00, 0x03};  // 4: nop,end ; 8: var 1=1,end ; 12: var 2=1,end
  a.entryScript = 4;
  a.sky = sky;
  formats::SceneZone z;
  z.tag = 0x8005;  // single-use bit: the tag compares as a signed short
  a.zones.push_back(z);
  formats::SceneSpawn sp;
  sp.slot = 7;
  sp.persoId = 42;
  a.spawns.push_back(sp);
  a.addresses.push_back({8, 3});    // event 3 -> script 8
  a.addresses.push_back({12, 0x19});  // event 0x19 -> script 12 (run immediately)
  return a;
}

formats::Scene makeScene() {
  formats::Scene s;
  s.record = {0, 0, 0, 0, 0x02, 0x03, 0, 0, 0x0D, 0x05, 0x00, 0x03};  // 4: nop,end ; 8: var 5=1,end
  s.entryScript = 4;
  formats::SceneZone z;
  z.tag = 77;
  s.zones.push_back(z);
  formats::SceneSpawn sp;
  sp.slot = 9;
  sp.persoId = 43;
  s.spawns.push_back(sp);
  s.addresses.push_back({8, 3});  // same event 3 as the area: the linked scene wins
  return s;
}

struct Fixture {
  FakeSource source;
  RecordingHooks hooks;
  World world;
  TagVm vm;
  SceneSlots scenes;
  Fixture() : world(makeState()), vm(world), scenes(source, world.scenario(), vm, &hooks) {
    world.attachScenes(&scenes);
    source.areas[10] = makeArea();
    source.areas[11] = makeArea();
    source.scenes[5] = makeScene();
    world.scenario().setAreaScene(10, 5);  // area 10 has linked scene 5
  }
};

}  // namespace

TEST_CASE("SceneSlots: loads an area and its linked scene") {
  Fixture f;
  CHECK(f.scenes.slot(0).areaId == kNoArea);
  CHECK(f.scenes.slot(0).linkedSceneId == -1);
  REQUIRE_FALSE(f.scenes.loadArea(10, 0).has_value());
  CHECK(f.scenes.slot(0).areaId == 10);
  CHECK(f.scenes.slot(0).linkedSceneId == 5);  // from the scenario table
  CHECK(f.scenes.slot(0).area != nullptr);
  CHECK(f.scenes.slot(0).linkedScene != nullptr);
  CHECK(f.scenes.loadStep == 1);
  CHECK(f.hooks.log == std::vector<std::string>{"shop"});  // slot 0 is the active slot

  REQUIRE_FALSE(f.scenes.loadArea(11, 1).has_value());  // area without linked scene
  CHECK(f.scenes.slot(1).linkedSceneId == -1);
  CHECK(f.scenes.slot(1).linkedScene == nullptr);
  CHECK(f.hooks.log.size() == 1);  // no shop: inactive slot

  CHECK(f.scenes.loadArea(99, 0).has_value());  // area outside the scenario table
}

TEST_CASE("SceneSlots: slot queries") {
  Fixture f;
  REQUIRE_FALSE(f.scenes.loadArea(10, 0).has_value());
  REQUIRE_FALSE(f.scenes.loadArea(11, 1).has_value());

  CHECK(f.scenes.areaRecord(10) == f.scenes.slot(0).area.get());
  CHECK(f.scenes.areaRecord(11) == f.scenes.slot(1).area.get());
  CHECK(f.scenes.areaRecord(12) == nullptr);
  CHECK(f.scenes.areaRecord(kNoArea) == nullptr);
  CHECK(f.scenes.linkedSceneRecord(5) == f.scenes.slot(0).linkedScene.get());
  CHECK(f.scenes.linkedSceneRecord(6) == nullptr);
  CHECK(f.scenes.linkedSceneRecord(-1) == nullptr);

  const auto zone = f.scenes.findZoneByTag(static_cast<int16_t>(0x8005));  // the tag is a signed short
  REQUIRE(zone.has_value());
  CHECK(zone->slot == 0);
  CHECK_FALSE(zone->inLinkedScene);
  const auto linkedZone = f.scenes.findZoneByTag(77);
  REQUIRE(linkedZone.has_value());
  CHECK(linkedZone->inLinkedScene);
  CHECK_FALSE(f.scenes.findZoneByTag(5).has_value());  // 0x8005 without bit 15 is not the same tag
}

TEST_CASE("SceneSlots: a character's execution slot") {
  Fixture f;
  REQUIRE_FALSE(f.scenes.loadArea(10, 0).has_value());
  f.scenes.persoSlotIds[3] = 99;
  CHECK(f.scenes.resolvePersoSlot(42, 10).value() == 7);   // area spawn
  CHECK(f.scenes.resolvePersoSlot(43, 10).value() == 9);   // linked scene spawn
  CHECK(f.scenes.resolvePersoSlot(99, 10).value() == 3);   // slot table
  CHECK(f.scenes.resolvePersoSlot(99, kNoArea).value() == 3);
  CHECK(f.scenes.resolvePersoSlot(1234, 10).value() == -1);
  CHECK(f.scenes.resolvePersoSlot(-1, 10).value() == -1);
  CHECK_FALSE(f.scenes.resolvePersoSlot(42, 11).ok());     // missing area: the original would crash
}

TEST_CASE("SceneSlots: activation, previous area and active slot") {
  Fixture f;
  REQUIRE_FALSE(f.scenes.loadArea(10, 1).has_value());
  f.scenes.previousAreaId = -1;
  REQUIRE_FALSE(f.scenes.activate(10, 1).has_value());
  CHECK(f.scenes.activeSlot == 0);          // restored
  CHECK(f.scenes.previousAreaId == 10);     // previous was -1: it becomes the activated area

  f.scenes.previousAreaId = 118;
  REQUIRE_FALSE(f.scenes.activate(10, 1).has_value());
  CHECK(f.scenes.previousAreaId == 118);    // otherwise it is kept

  // one context for the area and one for the linked scene, each with parameter 1 and the entry script
  const auto& slot = f.scenes.slot(1);
  REQUIRE(slot.areaContext != nullptr);
  REQUIRE(slot.sceneContext != nullptr);
  CHECK(slot.areaContext->entry[0] == 4);
  CHECK(slot.areaContext->paramCount >= 1);
  CHECK(slot.areaContext->paramRing[0] == kTagParamEntry1);
  CHECK(slot.areaContext->sceneSlot == 1);
  CHECK(f.scenes.activate(12, 1).has_value());  // area not in any slot: error
}

TEST_CASE("SceneSlots: LoadSceneSlotAsync, nine steps between two frames") {
  Fixture f;
  CHECK(f.scenes.loadSlotAsync(0).value() == false);  // empty slot
  REQUIRE_FALSE(f.scenes.loadArea(10, 1).has_value());
  f.hooks.log.clear();
  f.hooks.pendingAsync = 2;  // loading is not done on step 2's first two checks
  CHECK(f.scenes.loadSlotAsync(1).value() == false);
  CHECK(f.scenes.loadStep == 2);
  CHECK(f.hooks.log == std::vector<std::string>{"assets1@1"});
  CHECK(f.scenes.loadSlotAsync(1).value() == false);
  CHECK(f.scenes.loadStep == 2);
  f.scenes.previousAreaId = 118;
  CHECK(f.scenes.loadSlotAsync(1).value() == true);  // the rest chains in the same call
  CHECK(f.scenes.loadStep == 0);
  CHECK(f.hooks.log.back() == "zones@1");
  CHECK(f.hooks.log[f.hooks.log.size() - 2] == "settings@1");
  CHECK(f.scenes.slot(1).areaContext != nullptr);
  CHECK(f.scenes.activeSlot == 0);
  CHECK(f.scenes.previousAreaId == 118);
  CHECK(f.scenes.loadSlotAsync(1).value() == true);  // nothing left to load
}

TEST_CASE("SceneSlots: switching a slot's area") {
  Fixture f;
  REQUIRE_FALSE(f.scenes.loadArea(10, 1).has_value());
  REQUIRE_FALSE(f.scenes.activate(10, 1).has_value());
  f.hooks.log.clear();

  SUBCASE("same area: only colors are refreshed") {
    REQUIRE_FALSE(f.scenes.switchAreaSlot(1, 10).has_value());
    CHECK(f.hooks.log == std::vector<std::string>{"colors 10"});
  }
  SUBCASE("other area: the old one is unloaded, its contexts freed, step 1 runs at once") {
    const size_t contextsBefore = f.vm.contextCount();
    REQUIRE(contextsBefore >= 2);
    f.hooks.pendingAsync = 1000;  // the decor is read asynchronously
    REQUIRE_FALSE(f.scenes.switchAreaSlot(1, 11).has_value());
    CHECK(f.scenes.slot(1).areaId == 11);
    CHECK(f.scenes.slot(1).linkedSceneId == -1);
    CHECK(f.scenes.slot(1).areaContext == nullptr);
    CHECK(f.vm.contextCount() == 0);
    // Async mode 1, then `LoadAreaResource`'s `LoadSceneSlotAsync` pass: the decor (step 1), then waiting for the reads.
    // ReleaseSkyMesh only runs if both areas are loaded and skyless; here the other slot is empty.
    CHECK(f.hooks.log == std::vector<std::string>{"unload 10/5+", "zones@1", "async 1", "assets1@1"});
    CHECK(f.scenes.loadStep == 2);
  }
  SUBCASE("other area, synchronous reads: the whole load runs in the same pass") {
    REQUIRE_FALSE(f.scenes.switchAreaSlot(1, 11).has_value());
    CHECK(f.scenes.loadStep == 0);
    CHECK(f.scenes.slot(1).areaContext != nullptr);
    CHECK(f.hooks.log.back() == "zones@1");
  }
}

TEST_CASE("SceneSlots: releasing a slot") {
  Fixture f;
  REQUIRE_FALSE(f.scenes.loadArea(10, 0).has_value());
  REQUIRE_FALSE(f.scenes.activate(10, 0).has_value());
  REQUIRE(f.vm.contextCount() == 2);
  f.hooks.log.clear();
  f.scenes.release(0);
  CHECK(f.vm.contextCount() == 0);
  CHECK(f.scenes.slot(0).areaId == kNoArea);
  CHECK(f.scenes.slot(0).linkedSceneId == -1);
  CHECK(f.scenes.slot(0).area == nullptr);
  CHECK(f.scenes.slot(0).areaContext == nullptr);
  CHECK(f.hooks.log == std::vector<std::string>{"unload 10/5+"});

  f.scenes.reset();
  CHECK(f.scenes.activeSlot == 0);
  CHECK(f.scenes.persoSlotIds[50] == -1);
}

TEST_CASE("SceneSlots: AddZoneToScene, event tables and local variables") {
  Fixture f;
  REQUIRE_FALSE(f.scenes.loadArea(10, 0).has_value());

  SUBCASE("the linked scene wins over the area, the local variable comes from the character") {
    REQUIRE_FALSE(f.scenes.addZone(3, 0, 6).has_value());
    REQUIRE(f.vm.contextCount() == 1);
    TagContext* ctx = f.vm.context(0);
    REQUIRE(ctx != nullptr);
    CHECK(ctx->code.data() == f.scenes.slot(0).linkedScene->record.data());  // linked scene script
    CHECK(ctx->entry[0] == 8);
    REQUIRE(ctx->locals.has_value());
    CHECK((*ctx->locals)[0] == 3);
    CHECK((*ctx->locals)[1] == 1006);  // persoIdBySlot(6)
    CHECK(ctx->paramCount == 2);
    CHECK(ctx->paramRing[0] == kTagParamEntry1);
    CHECK(ctx->paramRing[1] == kTagParamFree);
    CHECK(f.vm.lastZoneSlot == 0xFF);  // only type 0 changes it
  }
  SUBCASE("falls back to the area when the linked scene is unloaded") {
    REQUIRE_FALSE(f.scenes.loadArea(11, 1).has_value());
    f.source.areas[11] = makeArea();
    REQUIRE_FALSE(f.scenes.addZone(3, 1, 2).has_value());
    TagContext* ctx = f.vm.context(0);
    REQUIRE(ctx != nullptr);
    CHECK(ctx->code.data() == f.scenes.slot(1).area->record.data());
  }
  SUBCASE("unknown event: nothing") {
    REQUIRE_FALSE(f.scenes.addZone(77, 0, 0).has_value());
    CHECK(f.vm.contextCount() == 0);
  }
  SUBCASE("type 0x19: run at once then freed, local variable = inventory object") {
    REQUIRE_FALSE(f.scenes.addZone(0x19, 0, 4).has_value());
    CHECK(f.vm.contextCount() == 0);
    CHECK(f.world.scenario().getScenarioVariable(2).value() == 1);  // the type 0x19 script ran
  }
  SUBCASE("falls back to IAM\\GLOBAL") {
    formats::Global g;
    g.record = {0, 0, 0, 0, 0x03};
    g.scripts.push_back({4, 0, 0});  // type 0
    f.scenes.setGlobal(std::make_shared<formats::Global>(g));
    REQUIRE_FALSE(f.scenes.addZone(0, 0, 3).has_value());
    TagContext* ctx = f.vm.context(0);
    REQUIRE(ctx != nullptr);
    CHECK((*ctx->locals)[1] == 1003);
    CHECK(f.vm.lastZoneSlot == ctx->poolSlot);  // type 0: BYTE_004c012c
  }
}

TEST_CASE("World: opcodes 0x47 and 0x48, an area's linked scene") {
  Fixture f;
  f.source.scenes[6] = makeScene();
  f.world.scenario().setAreaScene(11, -1);
  REQUIRE_FALSE(f.scenes.loadArea(10, 0).has_value());
  REQUIRE_FALSE(f.scenes.activate(10, 0).has_value());
  const size_t contexts = f.vm.contextCount();

  SUBCASE("0x48 unloads the area's linked scene and records the link") {
    static const std::vector<uint8_t> code = {0x48, 10, 0, 0x03};
    TagContext caller;
    caller.code = code;
    caller.state = kTagStateRunning;
    caller.sceneSlot = 0;
    REQUIRE(f.vm.step(caller).ok());
    CHECK(f.scenes.slot(0).linkedSceneId == -1);
    CHECK(f.world.scenario().getAreaScene(10).value() == -1);
    CHECK(f.vm.contextCount() == contexts - 1);          // the linked scene context is freed
    CHECK(f.scenes.slot(0).sceneContext == nullptr);
    CHECK((caller.flags & kTagFlagSceneSlot) != 0);      // the calling script's slot: flag 8
  }
  SUBCASE("0x47 replaces the linked scene") {
    static const std::vector<uint8_t> code = {0x47, 10, 0, 6, 0, 0x03};
    TagContext caller;
    caller.code = code;
    caller.state = kTagStateRunning;
    REQUIRE(f.vm.step(caller).ok());
    CHECK(f.scenes.slot(0).linkedSceneId == 6);
    CHECK(f.world.scenario().getAreaScene(10).value() == 6);
    CHECK(f.scenes.slot(0).sceneContext != nullptr);
    CHECK(f.vm.contextCount() == contexts);              // the old context freed, a new one created
  }
  SUBCASE("without an attached registry, both opcodes are counted") {
    World bare(makeState());
    TagVm vm(bare);
    static const std::vector<uint8_t> code = {0x48, 10, 0, 0x03};
    TagContext caller;
    caller.code = code;
    caller.state = kTagStateRunning;
    REQUIRE(vm.step(caller).ok());
    CHECK(bare.unsupported().at(0x48) == 1);
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// Replay against the real slot table, in oracle traces that follow the `SceneFicheSlots` region (0x0069bc40, 0x2C bytes): two
// 4-word slots (area, linked scene, area id, linked scene id), then the active slot and the "previous" one, plus the scenario
// state. Two checks:
//   1. when an area appears in a slot, its linked scene id is the one in the area -> linked scene table;
//   2. a 0x48 opcode in the trace sets the target area's linked scene id to -1, and the scenario table does the same.
// Optional: OMIKRON_ORACLE_TRACES and OMIKRON_GAME_DIR.

namespace {

struct SlotTable {
  uint32_t area[2] = {kNoArea, kNoArea};
  int32_t linked[2] = {-1, -1};
  uint32_t active = 0;
  int32_t previous = -1;
  bool operator==(const SlotTable& o) const {
    return area[0] == o.area[0] && area[1] == o.area[1] && linked[0] == o.linked[0] && linked[1] == o.linked[1] && active == o.active &&
           previous == o.previous;
  }
};

SlotTable decodeSlots(const std::vector<uint8_t>& image) {
  auto word = [&](size_t i) {
    uint32_t v;
    std::memcpy(&v, &image[4 * i], 4);
    return v;
  };
  SlotTable t;
  t.area[0] = word(2);
  t.linked[0] = static_cast<int32_t>(word(3));
  t.area[1] = word(6);
  t.linked[1] = static_cast<int32_t>(word(7));
  t.active = word(8);
  t.previous = static_cast<int32_t>(word(9));
  return t;
}

}  // namespace

TEST_CASE("Oracle: the slot table follows the scenario table and opcode 0x48") {
  const char* tracesDir = std::getenv("OMIKRON_ORACLE_TRACES");
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!tracesDir || !gameDir) {
    MESSAGE("OMIKRON_ORACLE_TRACES or OMIKRON_GAME_DIR not set: oracle check skipped");
    return;
  }
  const GameFiles files(gameDir);

  size_t traces = 0, areaChanges = 0, linkChecks = 0, linkMismatches = 0, unloads = 0, unloadMismatches = 0, scenarioMismatches = 0;
  std::vector<std::string> samples;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(tracesDir)) {
    const std::string name = entry.path().filename().string();
    if (!entry.is_regular_file() || name.rfind("oracle_trace_", 0) != 0 || entry.path().extension() != ".bin") continue;

    std::string header;
    int slotRegion = -1, scenarioRegion = -1;
    {
      std::ifstream in(entry.path(), std::ios::binary);
      std::vector<char> head(kTraceHeaderSize);
      in.read(head.data(), static_cast<std::streamsize>(head.size()));
      if (std::memcmp(head.data(), "OMIKTRC2", 8) != 0) continue;
      header = std::string(head.data() + 16);
      slotRegion = replay::findRegion(header, "SceneFicheSlots");
      scenarioRegion = replay::findRegion(header, "ScenarioState");
    }
    if (slotRegion < 0 || scenarioRegion < 0) continue;  // both checks need both regions
    ++traces;

    std::vector<uint8_t> slotImage(0x30, 0), scenarioImage(0x1640, 0);
    uint32_t scenarioBase = 0, frame = 0;
    SlotTable frameStart, frameEnd;
    std::vector<uint8_t> scenarioAtStart;
    struct Unload {
      uint32_t area;
      uint32_t frame;
    };
    std::vector<Unload> pendingUnloads;
    bool haveStart = false;

    auto scenarioAreaScene = [&](const std::vector<uint8_t>& image, uint32_t area) -> std::optional<int32_t> {
      auto s = formats::ScenarioState::fromBuffer(replay::scenarioToDiskForm(image, scenarioBase));
      if (!s.ok()) return std::nullopt;
      const auto v = s.value().getAreaScene(static_cast<int>(area));
      if (!v.ok()) return std::nullopt;
      return static_cast<int32_t>(v.value());
    };

    auto closeFrame = [&] {
      frameEnd = decodeSlots(slotImage);
      if (haveStart && scenarioBase != 0) {
        for (int k = 0; k < 2; ++k) {
          if (frameEnd.area[k] != frameStart.area[k] && frameEnd.area[k] != kNoArea) {  // an area was just loaded into slot k
            ++areaChanges;
            const auto expected = scenarioAreaScene(scenarioImage, frameEnd.area[k]);
            if (expected) {
              ++linkChecks;
              if (*expected != frameEnd.linked[k]) {
                ++linkMismatches;
                if (samples.size() < 8) samples.push_back("frame " + std::to_string(frame) + ": area " + std::to_string(frameEnd.area[k]) + ", observed linked scene " + std::to_string(frameEnd.linked[k]) + ", scenario table " + std::to_string(*expected));
              }
            }
          }
        }
        for (const Unload& u : pendingUnloads) {
          ++unloads;
          // The target area must be in a slot with linked scene -1 at frame end, and the scenario table at -1.
          bool found = false;
          for (int k = 0; k < 2; ++k) {
            if (frameEnd.area[k] == u.area) {
              found = true;
              if (frameEnd.linked[k] != -1) {
                ++unloadMismatches;
                if (samples.size() < 8) samples.push_back("frame " + std::to_string(u.frame) + ": 0x48 on area " + std::to_string(u.area) + ", linked scene still " + std::to_string(frameEnd.linked[k]));
              }
            }
          }
          const auto table = scenarioAreaScene(scenarioImage, u.area);
          if (found && table && *table != -1) ++scenarioMismatches;
        }
      }
      pendingUnloads.clear();
      frameStart = frameEnd;
      haveStart = true;
    };

    replay::forEachRecord(entry.path().string(), nullptr, [&](const replay::Rec& r) {
      if (r.frame != frame) {
        closeFrame();
        frame = r.frame;
      }
      if (r.kind == 28 && r.w[0] == static_cast<uint32_t>(scenarioRegion) && r.w[1] != 0) scenarioBase = r.w[1];
      if (r.kind == 27 && r.w[0] == static_cast<uint32_t>(slotRegion) && r.w[1] + 16 <= slotImage.size()) std::memcpy(&slotImage[r.w[1]], &r.w[2], 16);
      if (r.kind == 27 && r.w[0] == static_cast<uint32_t>(scenarioRegion) && r.w[1] + 16 <= scenarioImage.size()) std::memcpy(&scenarioImage[r.w[1]], &r.w[2], 16);
      if (r.kind == 6 && r.w[0] == 0x48) {  // UnloadTagLinkedScene: the operand is the area id
        uint16_t area;
        std::memcpy(&area, &r.w[4], 2);
        pendingUnloads.push_back({area, r.frame});
      }
    });
    closeFrame();
  }

  MESSAGE(traces << " trace(s) with both regions: " << areaChanges << " area loads, " << linkChecks << " linked scenes compared with the scenario table, "
                 << unloads << " 0x48 opcodes");
  for (const auto& s : samples) MESSAGE(s);
  CHECK(linkMismatches == 0);
  CHECK(unloadMismatches == 0);
  CHECK(scenarioMismatches == 0);
}

// Corpus: needs the game installation (OMIKRON_GAME_DIR). Every game area loads into a slot with the linked scene named by the
// start state table, the async load completes, activation creates its contexts, and every event of its address tables (area and
// linked scene) resolves to a context (or, for type 0x19, runs) without error.
TEST_CASE("Corpus: the game areas load into the slot registry") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto start = files.read("IAM/START");
  REQUIRE(start.ok());
  auto state = formats::ScenarioState::fromStartFile(start.value());
  REQUIRE(state.ok());
  const auto globalBytes = files.read("IAM/GLOBAL");
  REQUIRE(globalBytes.ok());
  auto global = formats::parseGlobal(globalBytes.value());
  REQUIRE(global.ok());

  GameSceneSource source(files);
  game::World world(std::move(state.value()));
  TagVm vm(world);
  SceneSlots scenes(source, world.scenario(), vm);
  world.attachScenes(&scenes);
  scenes.setGlobal(std::make_shared<formats::Global>(std::move(global.value())));

  size_t areas = 0, withLinked = 0, events = 0, failures = 0;
  for (uint32_t id = 0; id < 259; ++id) {
    scenes.reset();
    const auto link = world.scenario().getAreaScene(static_cast<int>(id));
    if (!link.ok()) continue;  // the start state table has fewer areas
    ++areas;
    if (auto e = scenes.loadArea(id, 1)) {
      ++failures;
      MESSAGE("area " << id << ": " << e->message);
      continue;
    }
    if (link.value() != -1) {
      ++withLinked;
      CHECK(scenes.slot(1).linkedSceneId == link.value());
    }
    const auto done = scenes.loadSlotAsync(1);
    CHECK(done.ok());
    CHECK(scenes.slot(1).areaContext != nullptr);
    for (const formats::SceneAddress& a : scenes.slot(1).area->addresses) {
      ++events;
      if (auto e = scenes.addZone(static_cast<int16_t>(a.group), 1, 0)) {
        ++failures;
        MESSAGE("area " << id << ", event " << a.group << ": " << e->message);
      }
    }
    scenes.release(1);
    vm.freeContextsOfScene(1);
  }
  // The start state has no area -> scene links (0x47 creates them): each of the 71 scenes is linked to an area, as the opcode
  // does, then its events are resolved.
  size_t linkedScenes = 0;
  for (int32_t sceneId = 0; sceneId < 71; ++sceneId) {
    scenes.reset();
    const uint32_t areaId = static_cast<uint32_t>(sceneId * 3 % 259);
    if (!world.scenario().setAreaScene(static_cast<int>(areaId), -1)) continue;
    if (auto e = scenes.loadArea(areaId, 0)) {
      ++failures;
      MESSAGE("area " << areaId << ": " << e->message);
      continue;
    }
    if (auto e = scenes.loadLinkedScene(areaId, sceneId)) {
      ++failures;
      MESSAGE("scene " << sceneId << ": " << e->message);
      continue;
    }
    ++linkedScenes;
    CHECK(scenes.slot(0).linkedSceneId == sceneId);
    CHECK(world.scenario().getAreaScene(static_cast<int>(areaId)).value() == sceneId);
    for (const formats::SceneAddress& a : scenes.slot(0).linkedScene->addresses) {
      ++events;
      if (auto e = scenes.addZone(static_cast<int16_t>(a.group), 0, 0)) {
        ++failures;
        MESSAGE("scene " << sceneId << ", event " << a.group << ": " << e->message);
      }
    }
    scenes.release(0);
    vm.freeContextsOfScene(0);
    world.scenario().setAreaScene(static_cast<int>(areaId), -1);
  }
  MESSAGE(linkedScenes << " linked scenes loaded");
  MESSAGE(areas << " areas, " << withLinked << " with a linked scene; " << events << " area events resolved");
  CHECK(failures == 0);
  CHECK(areas > 200);
}
