#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>

#include "core/game_files.h"
#include "game/dialogue.h"
#include "game/scene_objects.h"
#include "game/tag_characters.h"
#include "game/text_menu.h"
#include "perso_fixture.h"

using namespace omikron;
using namespace omikron::game;

namespace {

// Test area: two character entries (ids 10 and 11, slots 0 and 1), their records, and what it takes to load them.
struct CharSource : SceneSource {
  std::map<uint32_t, formats::Area> areas;
  Result<std::shared_ptr<formats::Area>> area(uint32_t id) override {
    const auto it = areas.find(id);
    if (it == areas.end()) return fail("unknown area");
    return std::make_shared<formats::Area>(it->second);
  }
  Result<std::shared_ptr<formats::Scene>> scene(int32_t) override { return fail("no scene"); }
};

formats::ScenePerso makeFiche(int16_t id, const std::string& bank) {
  formats::ScenePerso f;
  f.id = id;
  f.controlBank[0] = bank;
  f.model = "RIG";
  std::memcpy(f.raw.data() + 0x110, &id, 2);
  return f;
}

formats::Area makeCharArea() {
  formats::Area a;
  a.record = {0, 0, 0, 0, 0x03};
  a.entryScript = 4;
  for (int i = 0; i < 2; ++i) {
    formats::SceneSpawn sp;
    sp.slot = static_cast<int16_t>(i);
    sp.persoId = static_cast<int16_t>(10 + i);
    sp.position[0] = 100 * (i + 1);
    sp.position[1] = 5;
    sp.position[2] = -7;
    sp.angle = static_cast<int16_t>(90 * (i + 1));
    sp.flagBit = static_cast<int16_t>(i);
    a.spawns.push_back(sp);
    a.persos.push_back(makeFiche(sp.persoId, "H1AVNT"));
  }
  return a;
}

struct CountingHost : CharacterHost {
  std::vector<std::array<int, 3>> gauges;
  void hudGaugesChanged(int stat, int target, int display) override { gauges.push_back({stat, target, display}); }
};

// The character world with both entries loaded in slot 0.
struct CharWorld {
  CharSource source;
  persotest::NoScx scx;
  SceneGraph graph;
  World world;
  vm::TagVm vm;
  SceneSlots scenes;
  persotest::FakeModels models;
  PersoSystem persos;
  CountingHost host;
  CharacterUpdater updater;
  GameFiles files;
  TagCharacters characters;
  vm::TagContext ctx;

  explicit CharWorld(const std::string& gameDir = "/nonexistent")
      : graph(scx), world(persotest::makeScenarioState()), vm(world), scenes(source, world.scenario(), vm, &graph), persos(graph, scenes, world.scenario(), models), updater(persos, host), files(gameDir),
        characters(files, scenes, graph, persos, updater, world.scenario()) {
    models.models["RIG.3DO"] = std::make_shared<formats::ThreeDoModel>(persotest::rigModel());
    source.areas[1] = makeCharArea();
    REQUIRE_FALSE(scenes.loadArea(1, 0).has_value());
    scenes.persoSlotIds.fill(-1);
    scenes.persoSlotIds[0] = 10;
    scenes.persoSlotIds[1] = 11;
    for (int i = 0; i < 2; ++i) {
      REQUIRE(persos.load(i, "RIG.3DO", 0));
      persos.setPosition(i, {static_cast<float>(100 * (i + 1)), 5, -7}, static_cast<float>(90 * (i + 1)));
      REQUIRE(persos.attach(i));
    }
    ctx.sceneSlot = 0;
  }

  Result<vm::TagWorldResult> run(uint16_t opcode, std::initializer_list<int32_t> args) {
    vm::TagWorldCall call{opcode, ctx, vm, {}, args.size()};
    size_t i = 0;
    for (int32_t a : args) call.args[i++] = a;
    return characters.opcode(call);
  }
  // The player: the character in slot `slot`, with its controller.
  Perso& makePlayer(int slot) {
    persos.activate(slot);
    REQUIRE(updater.startControl(slot, std::make_shared<formats::CtlFile>(persotest::makeGraph())));
    return persos.at(slot);
  }
  // The active character's record: the scenario state record, id included.
  std::span<uint8_t> activeRecord(int16_t id) {
    auto rec = world.scenario().activePersoRecordMutable();
    std::memcpy(rec.data() + 0x110, &id, 2);
    return rec;
  }
};

int16_t statAt(std::span<const uint8_t> record, size_t offset) {
  int16_t v;
  std::memcpy(&v, record.data() + offset, 2);
  return v;
}

}  // namespace

TEST_CASE("tag_characters: GetCharacterStat reads the record offsets") {
  CharWorld w;
  auto rec = w.activeRecord(10);
  const std::pair<int, size_t> shorts[] = {{1, 0xAA}, {2, 0x9C}, {3, 0x9E}, {5, 0xAE}, {8, 0x9A}, {0x10, 0xA0}, {0x11, 0xA2}, {0x12, 0xA4}, {0x13, 0xA6}, {0x14, 0xA8}, {0x17, 0xC8},
                                           {0x18, 0xC6}, {0x19, 0xC0}, {0x1A, 0xB4}, {0x1B, 0xBA}, {0x1C, 0xB8}, {0x1D, 0xB6}, {0x1E, 0xBC}, {0x1F, 0xBE}, {0x20, 0xC4}, {0x21, 0xC2}, {0x25, 0xFA}};
  int16_t v = -100;
  for (const auto& [stat, offset] : shorts) {
    std::memcpy(rec.data() + offset, &v, 2);
    const auto got = w.characters.getCharacterStat(0, stat);
    REQUIRE(got.ok());
    CHECK(got.value() == v);  // words are read signed
    --v;
  }
  const uint16_t money = 0xFFF0;  // stat 4 is read unsigned
  std::memcpy(rec.data() + 0xAC, &money, 2);
  CHECK(w.characters.getCharacterStat(0, 4).value() == 0xFFF0);
  const int32_t big = -123456;  // stat 7 is a 32-bit integer
  std::memcpy(rec.data() + 0xB0, &big, 4);
  CHECK(w.characters.getCharacterStat(0, 7).value() == -123456);
  // Pointer stats have no value.
  for (int stat : {0, 6, 9, 10, 11, 12, 13, 14, 15}) CHECK_FALSE(w.characters.getCharacterStat(0, stat).ok());
  CHECK_FALSE(w.characters.getCharacterStat(0, 0x30).ok());
}

TEST_CASE("tag_characters: GetCharacterStat on keyed and indexed stats") {
  CharWorld w;
  auto rec = w.activeRecord(10);
  const int16_t keys[4] = {5, 6, 7, 8}, first[4] = {50, 60, 70, 80}, second[4] = {51, 61, 71, 81};
  std::memcpy(rec.data() + 0xE2, keys, 8);
  std::memcpy(rec.data() + 0xEA, first, 8);
  std::memcpy(rec.data() + 0xF2, second, 8);
  CHECK(w.characters.getCharacterStat(0, 0x15, 7).value() == 70);
  CHECK(w.characters.getCharacterStat(0, 0x16, 8).value() == 81);
  CHECK(w.characters.getCharacterStat(0, 0x15, 99).value() == 2);  // missing key: 2 for 0x15, 1 for 0x16
  CHECK(w.characters.getCharacterStat(0, 0x16, 99).value() == 1);
  const int16_t hi[2] = {0x1234, -2}, lo[2] = {0x0055, 0x00AA}, extra[2] = {9, 10};
  std::memcpy(rec.data() + 0xD2, hi, 4);
  std::memcpy(rec.data() + 0xDA, lo, 4);
  std::memcpy(rec.data() + 0xCA, extra, 4);
  CHECK(w.characters.getCharacterStat(0, 0x22, 0).value() == 0x12340055);
  CHECK(static_cast<uint32_t>(w.characters.getCharacterStat(0, 0x22, 1).value()) == 0xFFFE00AA);  // the high half is the +0xD2 word as is
  const int16_t ammo[3] = {11, 12, 13}, shots[3] = {21, 22, 23};
  std::memcpy(rec.data() + 0x104, ammo, 6);
  std::memcpy(rec.data() + 0xFC, shots, 6);
  CHECK(w.characters.getCharacterStat(0, 0x23, 2).value() == 13);
  CHECK(w.characters.getCharacterStat(0, 0x24, 1).value() == 22);
  CHECK_FALSE(w.characters.getCharacterStat(0, 0x23, 5000).ok());  // the original reads past the record
}

TEST_CASE("tag_characters: SetCharacterStat caps and writes like the original") {
  CharWorld w;
  auto rec = w.activeRecord(10);
  const std::pair<int, size_t> capped[] = {{1, 0xAA}, {2, 0x9C}, {3, 0x9E}, {0x10, 0xA0}, {0x11, 0xA2}, {0x12, 0xA4}, {0x13, 0xA6}, {0x14, 0xA8}};
  for (const auto& [stat, offset] : capped) {
    CHECK_FALSE(w.characters.setCharacterStat(0, stat, 500).has_value());
    CHECK(statAt(rec, offset) == 200);
    CHECK_FALSE(w.characters.setCharacterStat(0, stat, -3).has_value());  // unsigned compare: a negative value gives 200
    CHECK(statAt(rec, offset) == 200);
    CHECK_FALSE(w.characters.setCharacterStat(0, stat, 150).has_value());
    CHECK(statAt(rec, offset) == 150);
  }
  CHECK_FALSE(w.characters.setCharacterStat(0, 4, 70000).has_value());
  CHECK(static_cast<uint16_t>(statAt(rec, 0xAC)) == 0xFFFF);
  CHECK_FALSE(w.characters.setCharacterStat(0, 5, -5).has_value());  // no cap
  CHECK(statAt(rec, 0xAE) == -5);
  CHECK_FALSE(w.characters.setCharacterStat(0, 0x23, (2 << 16) | 0x1234).has_value());  // ammo: index in the high half
  CHECK(statAt(rec, 0x104 + 4) == 0x1234);
  const std::vector<uint8_t> before(rec.begin(), rec.end());
  CHECK_FALSE(w.characters.setCharacterStat(0, 0x21, 9).has_value());  // id without a write: nothing changes
  CHECK(std::equal(before.begin(), before.end(), rec.begin()));
  CHECK(w.characters.setCharacterStat(0, 0x23, (200 << 16)).has_value());  // the index leaves the record
}

TEST_CASE("tag_characters: a non-active character's stat is written to the area record") {
  CharWorld w;
  w.activeRecord(10);
  CHECK_FALSE(w.characters.setCharacterStat(1, 2, 33).has_value());  // slot 1 is character 11
  CHECK(statAt(w.source.areas[1].persos[1].raw, 0x9C) == 0);         // the source is untouched (the loaded area is a copy)
  CHECK(w.characters.getCharacterStat(1, 2).value() == 33);
  CHECK(w.characters.getCharacterStat(0, 2).value() == 0);           // the active record is unchanged
  CHECK(w.characters.getCharacterStat(-1, 2).value() == 0);          // a slot outside the array: the active character's record
}

TEST_CASE("tag_characters: the HUD updates only for the player, outside shooting, and not for stats 4 and 5") {
  CharWorld w;
  w.activeRecord(10);
  w.makePlayer(0);
  w.characters.setCharacterStat(0, 1, 77);  // health: no update from SetCharacterStat
  CHECK(w.host.gauges.empty());
  w.characters.setCharacterStat(0, 2, 30);
  REQUIRE(w.host.gauges.size() == 1);
  CHECK(w.host.gauges[0] == std::array<int, 3>{2, 30, 77});  // the displayed health is the record's after the write
  w.characters.setCharacterStat(0, 4, 30);
  w.characters.setCharacterStat(0, 5, 30);
  CHECK(w.host.gauges.size() == 1);
  w.characters.setCharacterStat(1, 2, 30);  // another character
  CHECK(w.host.gauges.size() == 1);
  w.persos.at(0).state = PersoState::Shooting;
  w.characters.setCharacterStat(0, 2, 31);
  CHECK(w.host.gauges.size() == 1);
}

TEST_CASE("tag_characters: 0x56 and 0x5D go through scenario variables") {
  CharWorld w;
  auto rec = w.activeRecord(10);
  w.makePlayer(0);
  w.scenes.persoSlotIds[0] = 10;
  const int16_t hp = 61;
  std::memcpy(rec.data() + 0xAA, &hp, 2);
  REQUIRE(w.run(0x56, {-1, 1, 3}).ok());  // the player, health -> variable 3
  CHECK(w.world.scenario().getScenarioVariable(3).value() == 61);
  w.world.scenario().setScenarioVariable(4, 1000);
  w.host.gauges.clear();
  REQUIRE(w.run(0x5D, {-1, 3, 4}).ok());  // variable 4 -> player stat 3 (capped); the HUD first, with the previous health
  CHECK(statAt(rec, 0x9E) == 200);
  REQUIRE(w.host.gauges.size() == 2);  // once from the handler, once from SetCharacterStat
  CHECK(w.host.gauges[0] == std::array<int, 3>{3, 1000, 61});
  CHECK(w.host.gauges[1] == std::array<int, 3>{3, 200, 61});
  // A character of the active scene, by id: the entry gives slot 1.
  w.world.scenario().setScenarioVariable(5, 42);
  REQUIRE(w.run(0x5D, {11, 2, 5}).ok());
  CHECK(w.characters.getCharacterStat(1, 2).value() == 42);
  REQUIRE(w.run(0x56, {11, 2, 6}).ok());
  CHECK(w.world.scenario().getScenarioVariable(6).value() == 42);
  CHECK_FALSE(w.run(0x56, {99, 2, 6}).ok());   // no entry for this character
  CHECK_FALSE(w.run(0x56, {-1, 9, 6}).ok());   // pointer stat
  CHECK_FALSE(w.run(0x56, {-1, 1, 5000}).ok());  // variable outside the state
}

TEST_CASE("tag_characters: ShowActivePerso and HideActivePerso set and clear the two controller bits") {
  CharWorld w;
  w.activeRecord(10);
  Perso& p = w.makePlayer(0);
  REQUIRE(p.control);
  const uint32_t before = p.control->flags;
  CHECK((before & 0x81) == 0);
  REQUIRE(w.run(0x68, {}).ok());
  CHECK((p.control->flags & 0x81) == 0x81);  // the original: 0x85 after ShowActivePerso (0x04: input allowed)
  CHECK(p.control->queue().size() == 1);
  CHECK(p.control->queue()[0] == CharacterControl::kNoInput);
  p.control->lastAction = 5;
  REQUIRE(w.run(0x69, {}).ok());
  CHECK((p.control->flags & 0x81) == 0);
  CHECK(p.control->lastAction == CharacterControl::kNoInput);  // RenderEnabled(0) resets the slot
  // No player: nothing.
  w.persos.activate(-1);
  CHECK(w.run(0x68, {}).ok());
  // Deviation: a player without a controller makes the original write past its table; here it is an error.
  w.persos.activate(1);
  CHECK_FALSE(w.run(0x68, {}).ok());
}

TEST_CASE("tag_characters: 0x4E and 0x4F attach, place and detach scene characters") {
  CharWorld w;
  w.activeRecord(10);
  w.persos.detachFromScene(1);
  CHECK(w.persos.at(1).active == 1);
  CHECK(w.world.scenario().readScenarioFlagBit(1).value() == 0);
  REQUIRE(w.run(0x4E, {11, 0}).ok());  // attached, bit set, not repositioned
  CHECK(w.persos.at(1).active == 2);
  CHECK(w.world.scenario().readScenarioFlagBit(1).value() != 0);
  w.persos.setPosition(1, {1, 2, 3}, 4);
  REQUIRE(w.run(0x4E, {11, 1}).ok());  // with `enable`, it gets back the entry's position and heading
  CHECK(w.persos.at(1).position == formats::Vec3{200, 5, -7});
  CHECK(w.persos.at(1).yaw == 180.0f);
  REQUIRE(w.run(0x4F, {11}).ok());
  CHECK(w.persos.at(1).active == 1);
  CHECK(w.world.scenario().readScenarioFlagBit(1).value() == 0);
  CHECK(w.run(0x4F, {99}).ok());       // no entry: nothing
  CHECK_FALSE(w.run(0x4E, {99, 1}).ok());  // 0x4E would dereference 0
  // An entry with slot -1 (character never loaded): nothing happens.
  w.scenes.findSpawn(0, 11)->slot = -1;
  CHECK(w.run(0x4E, {11, 1}).ok());
  CHECK(w.run(0x4F, {11}).ok());
}

TEST_CASE("tag_characters: tag -1 of 0x4E / 0x4F clears / sets the render bit of the player model") {
  CharWorld w;
  w.activeRecord(10);
  w.makePlayer(0);
  Perso& p = w.persos.at(0);
  const auto flagsOf = [&] { return w.graph.entryNodes(p.homeEntry).node(p.root).flags; };
  REQUIRE(w.run(0x4F, {-1}).ok());  // "Remove": the model is not rendered
  CHECK((flagsOf() & 2) == 2);
  REQUIRE(w.run(0x4E, {-1, 0}).ok());
  CHECK((flagsOf() & 2) == 0);
  // Every node of the subtree.
  REQUIRE(w.run(0x4F, {-1}).ok());
  SceneNodeTree& tree = w.graph.entryNodes(p.homeEntry);
  tree.walkSubtree(p.root, [&](int n) { CHECK((tree.node(n).flags & 2) == 2); });
  // No player: nothing.
  w.persos.activate(-1);
  CHECK(w.run(0x4E, {-1, 0}).ok());
}

// `LoadAndActivateSceneByIndex`: `ApplyObjectRenderFlags(0x10C, 8)` on the outgoing player, `ClearObjectRenderFlags(0x10C, 8)` on
// the incoming one (the body left behind by a soul transfer).
TEST_CASE("tag_characters: the body the player leaves turns translucent, the one taken turns opaque") {
  CharWorld w;
  constexpr uint32_t kLeftBody = 0x1000u | 0x2000u | 0x08000000u;
  const auto subtreeFlags = [&](int slot, uint32_t expected) {
    const Perso& p = w.persos.at(slot);
    SceneNodeTree& tree = w.graph.entryNodes(p.homeEntry);
    int count = 0;
    tree.walkSubtree(p.root, [&](int n) {
      CHECK((tree.node(n).flags & kLeftBody) == expected);
      ++count;
    });
    CHECK(count > 1);
  };
  w.makePlayer(0);
  subtreeFlags(0, 0);
  w.persos.activate(1);
  subtreeFlags(0, kLeftBody);
  subtreeFlags(1, 0);
  w.persos.activate(0);  // back into the first body
  subtreeFlags(0, 0);
  subtreeFlags(1, kLeftBody);
}

TEST_CASE("tag_characters: InitCameraForPerso") {
  CharWorld w;
  CHECK(w.characters.initCameraForPerso(0));
  CHECK(w.host.unsupported().at("SetCameraMode") == 1);
  CHECK(w.updater.globals.cameraDescriptor.persoIndex == 0);
  CHECK(w.updater.globals.cameraDescriptor.persoIndex2 == 0);
  CHECK(w.updater.globals.cameraDescriptor.field10 == -1);
  CHECK_FALSE(w.characters.initCameraForPerso(50));   // free slot
  CHECK_FALSE(w.characters.initCameraForPerso(100));  // outside the array
}

// Swapping the active character needs the real control banks: the installation's `ANIMS\H1AVNT.CTL`.
TEST_CASE("tag_characters: 0x38 swaps the player and rewrites the previous one's entry") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: active character swap skipped");
    return;
  }
  CharWorld w(gameDir);
  w.activeRecord(-1);
  // First swap (no player): the entry of 10 takes slot -1 and keeps its id.
  REQUIRE(w.run(0x38, {10}).ok());
  CHECK(w.persos.activeSceneIndex == 0);
  CHECK(w.persos.at(0).state == PersoState::Active);
  REQUIRE(w.persos.at(0).control);
  CHECK(w.updater.controller.controlled == nullptr);  // `g_pPlayerController`: only `InitializePlayerController` (shooting scenes) sets it
  CHECK(w.world.scenario().activePersoId() == 10);
  CHECK(w.updater.host().unsupported().at("SetCameraMode") == 1);
  CHECK(w.updater.globals.cameraDescriptor.persoIndex == 0);
  const formats::SceneSpawn* a = w.scenes.findSpawn(0, 10);
  REQUIRE(a);
  CHECK(a->slot == -1);
  CHECK(a->persoId == 10);
  REQUIRE(w.run(0x38, {10}).ok());  // already the player: nothing
  CHECK(w.updater.host().unsupported().at("SetCameraMode") == 1);
  // Second swap: the entry of 11 receives the previous player (id 10, slot 0), which is deactivated. The new player's camera
  // category restarts at 0 (`LoadPersoAnimBank`).
  w.persos.at(1).cameraCategory = 2;
  REQUIRE(w.run(0x38, {11}).ok());
  CHECK(w.persos.activeSceneIndex == 1);
  CHECK(w.persos.at(1).cameraCategory == 0);
  CHECK(w.world.scenario().activePersoId() == 11);
  CHECK(w.persos.at(0).state == PersoState::Idle);
  CHECK(w.persos.at(0).controlSlot == -1);
  CHECK_FALSE(w.persos.at(0).control);
  CHECK(w.persos.at(1).state == PersoState::Active);
  REQUIRE(w.persos.at(1).control);
  CHECK(w.updater.controller.controlled == nullptr);
  const formats::SceneSpawn* b = w.scenes.findSpawn(0, 10);  // the area's first entry with id 10 is still the one from the first swap
  REQUIRE(b);
  CHECK(b->slot == -1);
  const auto& spawns = w.scenes.slot(0).area->spawns;
  CHECK(spawns[1].persoId == 10);
  CHECK(spawns[1].slot == 0);
  // A character with no entry, or not loaded.
  CHECK_FALSE(w.run(0x38, {99}).ok());
  CHECK_FALSE(w.run(0x38, {10}).ok());  // the entry found (from the first swap) has slot -1
}

namespace {

struct FakeObjectModels : ObjectModelSource {
  Result<std::shared_ptr<const formats::ThreeDoModel>> object(const std::string&) override { return std::make_shared<const formats::ThreeDoModel>(persotest::rigModel()); }
};

}  // namespace

TEST_CASE("tag_characters: 0x4B returns the id of the object the player holds, else -1") {
  CharWorld w;
  Perso& player = w.makePlayer(0);
  w.scenes.objectSlotIds.fill(-1);
  w.scenes.objectSlotIds[5] = 681;
  REQUIRE(w.run(0x4B, {7}).ok());  // nothing held
  CHECK(w.world.scenario().getScenarioVariable(7).value() == -1);
  player.objectRecord = 5;
  REQUIRE(w.run(0x4B, {7}).ok());
  CHECK(w.world.scenario().getScenarioVariable(7).value() == 681);
  player.objectRecord = 0x32;  // outside the table: -1 (the original tests `< 0x32`)
  REQUIRE(w.run(0x4B, {7}).ok());
  CHECK(w.world.scenario().getScenarioVariable(7).value() == -1);
  player.objectRecord = 5;
  player.active = 0;  // character not loaded: `GetPersoObjectRecordIndex` returns -1
  REQUIRE(w.run(0x4B, {7}).ok());
  CHECK(w.world.scenario().getScenarioVariable(7).value() == -1);
  CHECK_FALSE(w.run(0x4B, {5000}).ok());  // variable outside the state
}

TEST_CASE("tag_characters: 0x4C and 0x4D attach the placed object to the scene and give it back to its model") {
  CharWorld w;
  FakeObjectModels objectModels;
  SceneObjects objects(w.graph, w.scenes, w.world.scenario(), objectModels);
  w.characters.attachObjects(&objects);
  REQUIRE(w.graph.loadDecor(1, "T.3DO"));
  const int entry = w.graph.findEntry(1);
  REQUIRE(entry >= 0);
  w.scenes.objectSlotIds.fill(-1);
  const int record = objects.spawn(681, "X.3DO", entry);  // the record loaded outside the scene (state 1)
  REQUIRE(record >= 0);
  formats::Area* area = w.scenes.areaRecord(1);
  REQUIRE(area);
  formats::ScenePlacement pl;
  pl.slot = static_cast<int16_t>(record);
  pl.objectId = 681;
  pl.flagsIndex = 2;
  area->placements.push_back(pl);
  formats::ScenarioState& scenario = w.world.scenario();
  // Bit 1 (the object is in place) is set, bit 2 is not: 0x4C sets bit 2 and attaches the node.
  REQUIRE(scenario.setTwoBitFlag(2, 1));
  CHECK(objects.record(record).state == 1);
  REQUIRE(w.run(0x4C, {681}).ok());
  CHECK(scenario.getTwoBitFlag(2).value() == 3);
  CHECK(objects.record(record).state == 2);
  // 0x4D: bit 2 is cleared, the node given back to its model.
  REQUIRE(w.run(0x4D, {681}).ok());
  CHECK(scenario.getTwoBitFlag(2).value() == 1);
  CHECK(objects.record(record).state == 1);
  // Without bit 1 (the object is no longer in place: it is in the inventory): no effect.
  REQUIRE(scenario.setTwoBitFlag(2, 0));
  REQUIRE(w.run(0x4C, {681}).ok());
  CHECK(scenario.getTwoBitFlag(2).value() == 0);
  CHECK(objects.record(record).state == 1);
  // Unknown placement: 0x4D does nothing; 0x4C crashes the original (an error here).
  CHECK(w.run(0x4D, {999}).ok());
  CHECK_FALSE(w.run(0x4C, {999}).ok());
  // Placement without a loaded record (slot -1): error before any effect.
  area->placements[0].slot = -1;
  REQUIRE(scenario.setTwoBitFlag(2, 1));
  CHECK_FALSE(w.run(0x4C, {681}).ok());
  CHECK(scenario.getTwoBitFlag(2).value() == 1);
}

TEST_CASE("tag_characters: 0x5B returns the active character's id") {
  CharWorld w;
  w.persos.activeSceneIndex = -1;
  REQUIRE(w.run(0x5B, {6}).ok());
  CHECK(w.world.scenario().getScenarioVariable(6).value() == -1);  // outside the array
  w.persos.activeSceneIndex = 1;
  REQUIRE(w.run(0x5B, {6}).ok());
  CHECK(w.world.scenario().getScenarioVariable(6).value() == 11);
  CHECK_FALSE(w.run(0x5B, {5000}).ok());
}

TEST_CASE("tag_characters: 0x81 and 0x82 set and clear the fall reaction") {
  CharWorld w;
  CHECK_FALSE(w.updater.globals.fallReaction);
  REQUIRE(w.run(0x81, {}).ok());
  CHECK(w.updater.globals.fallReaction);
  REQUIRE(w.run(0x82, {}).ok());
  CHECK_FALSE(w.updater.globals.fallReaction);
}

TEST_CASE("tag_characters: 0x7F snaps the player back onto its model") {
  CharWorld w;
  Perso& p = w.makePlayer(0);
  w.persos.activeSceneIndex = 0;
  w.persos.setNodePosition(0, {5, 6, 7});  // a cutscene moved the model
  p.velocity = {1, 2, 3};
  p.moveState = 4;
  p.fallAccum = 9;
  p.rotX = 30;
  REQUIRE(w.run(0x7F, {}).ok());
  CHECK(p.position[0] == doctest::Approx(5));
  CHECK(p.position[1] == doctest::Approx(6));
  CHECK(p.position[2] == doctest::Approx(7));
  CHECK(p.saved[0] == doctest::Approx(5));
  CHECK(p.velocity[1] == 0);
  CHECK(p.moveState == 0);
  CHECK(p.fallAccum == 0);
  CHECK(p.rotX == 0);
  CHECK(p.clamp > 1e30f);
}

TEST_CASE("tag_characters: 0x45 makes a character drop its object and forget it in the record") {
  CharWorld w;
  FakeObjectModels objectModels;
  SceneObjects objects(w.graph, w.scenes, w.world.scenario(), objectModels);
  w.characters.attachObjects(&objects);
  REQUIRE(w.graph.loadDecor(1, "T.3DO"));
  const int entry = w.graph.findEntry(1);
  REQUIRE(entry >= 0);
  w.scenes.objectSlotIds.fill(-1);
  const int record = objects.spawn(681, "X.3DO", entry);
  REQUIRE(record >= 0);
  Perso& holder = w.persos.at(1);  // character 11
  holder.objectRecord = record;
  auto fiche = w.persos.ficheBytes(11);
  REQUIRE(fiche.size() >= 0x110);
  const int16_t last = 681;
  std::memcpy(fiche.data() + 0x10E, &last, 2);
  REQUIRE(w.run(0x45, {11}).ok());
  CHECK(holder.objectRecord == -1);
  CHECK(statAt(w.persos.ficheBytes(11), 0x10E) == -1);
  // A character holding nothing: nothing.
  const int16_t kept = 5;
  std::memcpy(w.persos.ficheBytes(10).data() + 0x10E, &kept, 2);
  REQUIRE(w.run(0x45, {10}).ok());
  CHECK(statAt(w.persos.ficheBytes(10), 0x10E) == 5);
  CHECK(w.run(0x45, {99}).ok());  // unknown id: no slot (-1), nothing
}

TEST_CASE("tag_characters: 0x8A and 0x8B make a character look at the player, then stop") {
  CharWorld w;
  w.persos.activeSceneIndex = 0;
  CHECK(w.persos.at(1).lookAtTarget == -1);
  REQUIRE(w.run(0x8A, {11}).ok());
  CHECK(w.persos.at(1).lookAtTarget == 0);  // the active player's index
  REQUIRE(w.run(0x8B, {11}).ok());
  CHECK(w.persos.at(1).lookAtTarget == -1);
  CHECK(w.run(0x8A, {99}).ok());  // no slot: nothing
}

TEST_CASE("tag_characters: 0x36 initializes the active character's camera") {
  CharWorld w;
  w.persos.activeSceneIndex = 0;
  REQUIRE(w.run(0x36, {}).ok());
  CHECK(w.host.unsupported().at("SetCameraMode") == 1);
  CHECK(w.updater.globals.cameraDescriptor.persoIndex == 0);
}

TEST_CASE("tag_characters: 0x62 puts the placement's object on the character, bounding box subtracted") {
  CharWorld w;
  FakeObjectModels objectModels;
  SceneObjects objects(w.graph, w.scenes, w.world.scenario(), objectModels);
  w.characters.attachObjects(&objects);
  REQUIRE(w.graph.loadDecor(1, "T.3DO"));
  const int entry = w.graph.findEntry(1);
  REQUIRE(entry >= 0);
  w.scenes.objectSlotIds.fill(-1);
  const int record = objects.spawn(681, "X.3DO", entry);
  REQUIRE(record >= 0);
  formats::Area* area = w.scenes.areaRecord(1);
  REQUIRE(area);
  formats::ScenePlacement pl;
  pl.slot = static_cast<int16_t>(record);
  pl.objectId = 681;
  pl.flagsIndex = 3;  // 0x62 looks up this field, not the object id
  area->placements.push_back(pl);
  Perso& holder = w.persos.at(1);  // character 11 at (200, 5, -7)
  holder.boundMax = 3.0f;
  REQUIRE(w.run(0x62, {11, 3}).ok());
  const SceneObjects::Record& r = objects.record(record);
  CHECK(r.position[0] == doctest::Approx(200.0f));
  CHECK(r.position[1] == doctest::Approx(5.0f + 3.0f - objects.boxTop(record)));
  CHECK(r.position[2] == doctest::Approx(-7.0f));
  CHECK_FALSE(w.run(0x62, {11, 681}).ok());  // the object id is not the 2-bit field
  CHECK_FALSE(w.run(0x62, {99, 3}).ok());    // character without a slot
}

TEST_CASE("World: 0x67 restarts the music only when the track changes") {
  CharWorld w;
  w.world.attachScenes(&w.scenes);
  w.scenes.musicTrack = -1;
  const auto play = [&](int32_t track) {
    vm::TagWorldCall call{0x67, w.ctx, w.vm, {}, 3};
    call.args[0] = track;
    call.args[1] = 100;  // the volume: not used
    call.args[2] = 0;
    return w.world.world(call);
  };
  REQUIRE(play(5).ok());
  CHECK(w.scenes.musicTrack == 5);
  REQUIRE(play(5).ok());
  CHECK(w.scenes.musicTrack == 5);
  REQUIRE(play(9).ok());
  CHECK(w.scenes.musicTrack == 9);
  CHECK(w.world.unsupported().empty());
}

// Dialogue 401 (owner 53, two single-choice entries) as recorded from the original over 40 frames: the order and frame of each
// `UpdateTextMenu` scenario command. OK keys (message `I2DM0`, key 0x10) arrive on frames 9, 17, 27 and 39. Camera ids and the
// character (slot 1) are the recorded ones; the player index (9 in the recording) is the test's own.
TEST_CASE("Dialogue: dialogue 401 issues the original's commands frame by frame") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: real dialogue skipped");
    return;
  }
  CharWorld w(gameDir);
  w.makePlayer(0);
  w.scenes.persoSlotIds[1] = 53;  // the owner of dialogue 401: slot 1 (Telis)
  w.persos.at(1).state = PersoState::ScriptControlled;  // driven by a scene object when the dialogue starts (recorded: 4 -> 5 on frame 0)
  Dialogue dialogue(w.files, w.scenes, w.graph, w.persos, w.updater, w.vm);
  struct Command {
    int frame;
    std::string name;
    std::array<int, 4> args;
  };
  std::vector<Command> got;
  int frame = 0;
  dialogue.commandTap = [&](const char* name, int a, int b, int c, int d) { got.push_back({frame, name, {a, b, c, d}}); };
  // `LoadDialogFile` replaces the bottom screen message with an empty text (`DisplayTextMessage("")`) before `StartDialogueScene`.
  int messagesCleared = 0;
  dialogue.clearMessage = [&] {
    ++messagesCleared;
    CHECK(w.persos.player()->state != PersoState::Dead);
  };
  REQUIRE_FALSE(dialogue.load(401).has_value());
  CHECK(messagesCleared == 1);
  CHECK(w.persos.player()->state == PersoState::Dead);
  CHECK(w.updater.globals.dialogueMenuState == 1);
  CHECK(dialogue.characterSlot() == 1);
  const std::set<int> keyFrames = {9, 17, 27, 39};  // 3515, 3523, 3533, 3545
  std::vector<std::pair<int, int>> speakerStates, playerStates;  // (frame, new state)
  TextMenu menuAt0, menuAt11;  // the text menu seen at the end of the frame
  PersoState speaker = w.persos.at(1).state, player = w.persos.player()->state;
  for (frame = 0; frame <= 40 && dialogue.active(); ++frame) {
    // `UpdateAllCharacters` order: by slot, so Telis (1) before the player; in the recording Telis's state 5 returns to 0 on the
    // frame after the key.
    if (w.persos.at(1).state == PersoState::SceneReinit) dialogue.reinitCharacterSceneState(w.persos.at(1));
    int phase = 0;
    uint32_t keys = keyFrames.count(frame) ? 0x10u : 0u;
    switch (w.updater.globals.dialogueMenuState) {
      case 1: phase = 1; keys = 0; break;
      case 2: case 7: case 8: phase = 2; break;
      case 3: phase = 3; keys = 0; break;
      case 4: phase = 4; break;
      case 5: phase = 5; break;
      case 6: phase = 6; keys = 0; break;
      default: break;
    }
    if (phase != 0) dialogue.update(phase, keys);
    if (frame == 0) menuAt0 = dialogue.textMenu();
    if (frame == 11) menuAt11 = dialogue.textMenu();
    if (w.persos.at(1).state != speaker) speakerStates.push_back({frame, static_cast<int>(speaker = w.persos.at(1).state)});
    if (w.persos.player()->state != player) playerStates.push_back({frame, static_cast<int>(player = w.persos.player()->state)});
  }
  // Recorded states: Telis 4 -> 5 (0), 5 -> 0 (10), 0 -> 5 (17), 5 -> 0 (28); the player 1 -> 16 (0) then 16 -> 1 (39).
  const std::vector<std::pair<int, int>> expectedSpeaker = {{0, 5}, {10, 0}, {17, 5}, {28, 0}};
  CHECK(speakerStates == expectedSpeaker);
  CHECK(playerStates == std::vector<std::pair<int, int>>{{39, 1}});  // `load` set the player to Dead before the first frame
  CHECK(dialogue.errors().empty());
  for (const std::string& e : dialogue.errors()) MESSAGE(e);
  CHECK(menuAt11.active);  // frame 11: the choice menu (one choice) of dialogue 401
  CHECK(menuAt11.palette == kTextMenuPaletteChoices);
  REQUIRE(menuAt11.items.size() == 1);
  CHECK(menuAt11.items[0].selected);
  CHECK(menuAt11.items[0].color == 0xFFFFFF);
  CHECK_FALSE(menuAt11.items[0].text.empty());
  CHECK(menuAt11.items[0].h == 0x60);
  CHECK(menuAt0.active);  // frame 0: the line, subtractive background
  CHECK(menuAt0.palette == kTextMenuPaletteLine);
  REQUIRE(menuAt0.items.size() == 1);
  CHECK(menuAt0.items[0].color == 0xFFFFFF);
  CHECK(menuAt0.items[0].w == 640 - 0x40);
  CHECK(menuAt0.baseY == 480 - 480 * 0x40 / 0x1e0);
  // Recorded order: (frame, command), then the cameras of the `SetupDialogCamera` calls.
  const std::vector<std::pair<int, std::string>> expected = {
      {0, "GetDialogEntryText"}, {0, "GetDialogEntryFields3C3E"}, {0, "SetupDialogCamera"}, {0, "GetDialogEntryData"},
      {10, "SkipDialogChoiceStrings"},
      {11, "AdvanceDialogStringPtr"}, {11, "ExecuteDialogCommand"}, {11, "GetDialogEntryFields383A"}, {11, "SetupDialogCamera"}, {11, "AdvanceDialogStringPtr"}, {11, "AdvanceDialogStringPtr"}, {11, "AdvanceDialogStringPtr"},
      {17, "RunDialogEntryScript"}, {17, "GetDialogEntryValuePtr"}, {17, "ResetDialogParam"}, {17, "GetDialogEntryFields3C3E"}, {17, "SetupDialogCamera"}, {17, "GetDialogEntryText"}, {17, "GetDialogEntryData"},
      {28, "SkipDialogChoiceStrings"},
      {29, "AdvanceDialogStringPtr"}, {29, "ExecuteDialogCommand"}, {29, "GetDialogEntryFields383A"}, {29, "SetupDialogCamera"}, {29, "AdvanceDialogStringPtr"}, {29, "AdvanceDialogStringPtr"}, {29, "AdvanceDialogStringPtr"},
      {39, "RunDialogEntryScript"}, {39, "GetDialogEntryValuePtr"}, {39, "EndDialogue"},
  };
  std::vector<std::pair<int, std::string>> actual;
  for (const Command& c : got) actual.push_back({c.frame, c.name});
  CHECK(actual == expected);
  std::vector<std::array<int, 3>> cameras;  // (first, second, character) of each SetupDialogCamera
  for (const Command& c : got) {
    if (c.name == "SetupDialogCamera") cameras.push_back({c.args[0], c.args[1], c.args[3]});
  }
  const std::vector<std::array<int, 3>> expectedCameras = {{0x1198, 0x1199, 1}, {0x119a, 0x119b, 1}, {0x117f, -1, 1}, {0xb, -1, 1}};
  CHECK(cameras == expectedCameras);
  // End of dialogue: the player leaves the Dead state, the menu is off.
  CHECK_FALSE(dialogue.active());
  CHECK(w.updater.globals.dialogueMenuState == 0);
  CHECK(w.persos.player()->state == PersoState::Active);
}

// Dialogue 401's panel with the real fonts: Telis's line is measured and drawn (one run per line, font D), the choice menu too,
// and the arrows follow the scroll.
TEST_CASE("Dialogue: dialogue 401 text menu is laid out and drawn with the game fonts") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: real dialogue skipped");
    return;
  }
  CharWorld w(gameDir);
  w.makePlayer(0);
  w.scenes.persoSlotIds[1] = 53;
  w.persos.at(1).state = PersoState::ScriptControlled;
  auto loaded = FontSet::load(w.files);
  REQUIRE(loaded.ok());
  FontSet fonts = std::move(loaded.value());
  TextLayoutHost measureHost;
  measureHost.fonts = &fonts;
  measureHost.screen.width = 640;
  measureHost.screen.height = 480;
  Dialogue dialogue(w.files, w.scenes, w.graph, w.persos, w.updater, w.vm);
  dialogue.measureText = [&](int x, int y, int right, int bottom, const std::string& text) {
    TextRenderParams params;
    params.flags = 0x40;
    TextRenderState state;
    return configureTextRenderer(state, measureHost, x, y, right, bottom, text, &params);
  };
  REQUIRE_FALSE(dialogue.load(401).has_value());
  dialogue.update(1, 0);  // Telis's line
  const TextMenu line = dialogue.textMenu();
  REQUIRE(line.active);
  REQUIRE(line.items.size() == 1);
  CHECK(line.baseY == 480 - 480 * 0x40 / 0x1e0);
  CHECK(line.lineHeight < 0);  // Telis's line fits in the frame: no scrolling
  std::vector<TextCall> calls;
  TextLayoutHost drawHost = measureHost;
  drawHost.calls = &calls;
  render::Ui2dList list;
  drawTextMenuPanel(line, 0, line.baseY, line.selectedItem, 479, static_cast<uint8_t>(line.displayState), 0, drawHost, list);
  REQUIRE_FALSE(calls.empty());
  CHECK(calls[0].font == 0x44);
  CHECK(calls[0].r == 0xFF);
  CHECK(calls[0].x >= 0x20);
  CHECK(calls[0].y >= line.baseY - 4 - 8);
  CHECK_FALSE(calls[0].text.empty());
  // The choice menu: OK key on the line, two frames (states 3, 6), then the menu.
  dialogue.update(2, 0x10);
  dialogue.update(3, 0);
  dialogue.update(5, 0x10);
  dialogue.update(6, 0);
  const TextMenu choices = dialogue.textMenu();
  REQUIRE(choices.items.size() >= 1);
  CHECK(choices.palette == kTextMenuPaletteChoices);
  calls.clear();
  drawTextMenuPanel(choices, 0, choices.baseY, choices.selectedItem, 479, 0, 0, drawHost, list);
  REQUIRE_FALSE(calls.empty());
  CHECK(calls[0].r == 0xFF);
}

// Deviation: with the "Subtitles" option off, Telis's voiced line is not drawn and moves on when its voice ends, without a key;
// choices are still drawn. A voice that fails to start keeps the text, and the option on gives the original behaviour (the line
// waits for the key).
TEST_CASE("Dialogue: without subtitles the voiced line of dialogue 401 is hidden and advances at voice end") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: real dialogue skipped");
    return;
  }
  for (const int variant : {0, 1, 2}) {  // 0: no subtitles; 1: no subtitles, the voice does not start; 2: subtitles
    CAPTURE(variant);
    CharWorld w(gameDir);
    w.makePlayer(0);
    w.scenes.persoSlotIds[1] = 53;
    w.persos.at(1).state = PersoState::ScriptControlled;
    Dialogue dialogue(w.files, w.scenes, w.graph, w.persos, w.updater, w.vm);
    dialogue.subtitles = [&] { return variant == 2; };
    dialogue.startSpeech = [&](int, const std::string&) { return variant != 1; };
    REQUIRE_FALSE(dialogue.load(401).has_value());
    dialogue.update(1, 0);  // Telis's voiced line
    const int lineState = w.updater.globals.dialogueMenuState;
    REQUIRE((lineState == 2 || lineState == 7 || lineState == 8));
    CHECK(dialogue.textMenu().active);
    CHECK(dialogue.lineHidden() == (variant == 0));
    dialogue.update(2, 0);  // the voice still plays: nothing moves
    CHECK(w.updater.globals.dialogueMenuState == lineState);
    w.updater.globals.speechStopped = true;  // end of stream (`CheckStreamTimeout`)
    dialogue.update(2, 0);
    if (variant == 0 || lineState == 8) {
      CHECK(w.updater.globals.dialogueMenuState == 3);
    } else {
      CHECK(w.updater.globals.dialogueMenuState == lineState);  // the original waits for the key
      dialogue.update(2, 0x10);
      CHECK(w.updater.globals.dialogueMenuState == 3);
    }
    dialogue.update(3, 0);
    CHECK_FALSE(dialogue.lineHidden());  // the follow-up line has no voice
    if (w.updater.globals.dialogueMenuState == 5) dialogue.update(5, 0x10);
    dialogue.update(6, 0);
    CHECK(w.updater.globals.dialogueMenuState == 4);
    CHECK_FALSE(dialogue.lineHidden());  // choices are still drawn
    CHECK(dialogue.textMenu().palette == kTextMenuPaletteChoices);
  }
}

TEST_CASE("SwapActiveScene: the player drops its object, back in place (bit 1 set) or freed (bit 1 cleared)") {
  CharWorld w;
  FakeObjectModels objectModels;
  SceneObjects objects(w.graph, w.scenes, w.world.scenario(), objectModels);
  REQUIRE(w.graph.loadDecor(1, "T.3DO"));
  const int entry = w.graph.findEntry(1);
  REQUIRE(entry >= 0);
  w.scenes.objectSlotIds.fill(-1);
  formats::Area* area = w.scenes.areaRecord(1);
  REQUIRE(area);
  formats::ScenarioState& scenario = w.world.scenario();
  Perso& holder = w.persos.at(1);
  const auto hold = [&](int flagsIndex, uint8_t flag) {
    const int record = objects.spawn(681 + flagsIndex, "X.3DO", entry);
    REQUIRE(record >= 0);
    objects.record(record).state = 2;
    objects.record(record).held = 2;
    formats::ScenePlacement pl;
    pl.slot = static_cast<int16_t>(record);
    pl.objectId = static_cast<int16_t>(681 + flagsIndex);
    pl.flagsIndex = static_cast<int16_t>(flagsIndex);
    area->placements.push_back(pl);
    REQUIRE(scenario.setTwoBitFlag(flagsIndex, flag));
    holder.objectRecord = record;
    return record;
  };
  // Bit 1 set: mode 0, the object returns to its placement (`UnloadSceneObjects` will free the record).
  const int back = hold(2, 1);
  objects.dropForSceneSwap(holder, 1);
  CHECK(holder.objectRecord == -1);
  CHECK(objects.record(back).held == 0);
  CHECK(objects.record(back).state == 2);
  // Bit 1 cleared: mode 1, the record is freed (+0x5e = 0: it can no longer be targeted).
  const int freed = hold(3, 2);
  objects.dropForSceneSwap(holder, 1);
  CHECK(holder.objectRecord == -1);
  CHECK(objects.record(freed).held == 0);
  CHECK(objects.record(freed).state == 0);
  // No placement in the area: mode 0 (`UnloadPersoScene`).
  const int lone = objects.spawn(700, "X.3DO", entry);
  REQUIRE(lone >= 0);
  objects.record(lone).state = 2;
  holder.objectRecord = lone;
  objects.dropForSceneSwap(holder, 1);
  CHECK(holder.objectRecord == -1);
  CHECK(objects.record(lone).state == 2);
  // Nothing held: nothing.
  objects.dropForSceneSwap(holder, 1);
  CHECK(holder.objectRecord == -1);
}
