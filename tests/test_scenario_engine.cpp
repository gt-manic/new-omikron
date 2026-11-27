#include <doctest/doctest.h>

#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "game/perso_moves.h"
#include "game/scenario_engine.h"
#include "game/scenario_zones.h"
#include "game/scene_slots.h"
#include "game/world.h"
#include "perso_fixture.h"

using namespace omikron;
using namespace omikron::game;
using namespace omikron::vm;

namespace {

using Bytes = std::vector<uint8_t>;

struct FakeSource : SceneSource {
  std::map<uint32_t, formats::Area> areas;
  Result<std::shared_ptr<formats::Area>> area(uint32_t id) override {
    const auto it = areas.find(id);
    if (it == areas.end()) return fail("unknown area");
    return std::make_shared<formats::Area>(it->second);
  }
  Result<std::shared_ptr<formats::Scene>> scene(int32_t) override { return fail("no scene"); }
};

// Scenario engine host: a call log and a configurable player.
struct TestHost : ScenarioEngine::Host {
  std::vector<std::string> log;
  bool demo = false, holds = false, shooting = false, combatComplete = false;
  bool demoMode() override { return demo; }
  bool playerHoldsObject() override { return holds; }
  bool playerShooting() override { return shooting; }
  bool playerCombatComplete() override { return combatComplete; }
  void triggerPersoAction() override { log.push_back("action"); }
  void startScreenFlash(uint32_t rgb, int duration) override { log.push_back("flash " + std::to_string(rgb) + " " + std::to_string(duration)); }
  void seedScenarioStart() override { log.push_back("seed"); }
  void loadScenarioStart() override { log.push_back("load"); }
  void endDialogue() override { log.push_back("dialogue"); }
  void swapActiveScene() override { log.push_back("swap"); }
  void freeScenarioData() override { log.push_back("free"); }
  void loadScenarioFromSave(int id) override { log.push_back("save " + std::to_string(id)); }
};

// Area 10 scripts (each sets one scenario variable 1 to 4 to 1):
//   6  : zone mode 1 (tag 5)  -> variable 1
//   11 : zone mode 2          -> variable 2
//   16 : zone mode 3          -> variable 3
//   21 : event 0x1A           -> variable 4
//   26 : area entry (nothing)
constexpr uint32_t kEntry1 = 6, kEntry2 = 11, kEntry3 = 16, kEvent1A = 21;

Bytes setVar(uint8_t var) { return {0x0E, var, 0x00, 0x01, 0x03}; }

formats::Area makeArea(uint16_t tag = 5, bool withEvent = true) {
  formats::Area a;
  a.record = {0, 0, 0, 0, 0x02, 0x03};  // entry at 4: nothing
  for (uint8_t var = 1; var <= 4; ++var) {
    const Bytes s = setVar(var);
    a.record.insert(a.record.end(), s.begin(), s.end());
  }
  a.entryScript = 4;
  formats::SceneZone zone;
  zone.scriptMode[0] = kEntry1;
  zone.scriptMode[1] = kEntry2;
  zone.scriptMode[2] = kEntry3;
  zone.tag = tag;
  const int32_t quad[4][3] = {{0, 0, 0}, {100, 0, 0}, {100, 0, 100}, {0, 0, 100}};
  std::memcpy(zone.corners, quad, sizeof quad);
  a.zones.push_back(zone);
  if (withEvent) a.addresses.push_back(formats::SceneAddress{kEvent1A, 0x1A});
  return a;
}

struct Fixture {
  FakeSource source;
  World world;
  TagVm vm;
  SceneSlots scenes;
  AreaTransition transition;
  ScenarioZones zones;
  TestHost host;
  ScenarioEngine engine;
  explicit Fixture(uint16_t tag = 5, bool withEvent = true)
      : world(persotest::makeScenarioState()),
        vm(world),
        scenes(source, world.scenario(), vm),
        transition(vm, scenes),
        engine(world, vm, scenes, transition, zones, &host) {
    world.attachScenes(&scenes);
    world.attachTransitions(&transition);
    source.areas[10] = makeArea(tag, withEvent);
    source.areas[11] = makeArea();
    REQUIRE_FALSE(scenes.loadArea(10, 0).has_value());
    REQUIRE(scenes.loadSlotAsync(0).value());
    engine.mode = 1;
  }
  const formats::SceneZone& zone() { return scenes.slot(0).area->zones[0]; }
  // `ScanScenarioZones`: the player is in the zone this frame.
  void scan() { REQUIRE(zones.blocks.activate(zone(), 0)); }
  int frame() {
    const int r = engine.run(1);
    REQUIRE(engine.errors().empty());
    return r;
  }
  int32_t var(int i) { return world.scenario().getScenarioVariable(i).value(); }
  ScenarioBlocks::Slot& slot(int i = 0) { return zones.blocks.slots[static_cast<size_t>(i)]; }
};

}  // namespace

TEST_CASE("Scenario engine: zone lifecycle, enter, stay, action, exit, release") {
  Fixture f;
  const size_t baseline = f.vm.contextCount();  // the area entry context
  CHECK(baseline == 1);

  // Frame 1: the player enters the zone. The context is created and its entry script runs in the same frame.
  f.scan();
  CHECK(f.slot().state == 1);
  CHECK(f.frame() == 1);
  CHECK(f.slot().state == 3);
  REQUIRE(f.slot().context != nullptr);
  CHECK(f.slot().context->tagId == 5);
  CHECK(f.slot().context->entry[0] == kEntry1);
  CHECK(f.var(1) == 1);
  CHECK(f.var(2) == 0);
  CHECK(f.vm.contextCount() == baseline + 1);

  // Frame 2: the player stays, no action: nothing changes (3 -> 2 by the scan, 2 -> 3 by the engine).
  f.scan();
  CHECK(f.slot().state == 2);
  f.frame();
  CHECK(f.slot().state == 3);
  CHECK(f.var(2) == 0);

  // Frame 3: action requested in the zone: the mode 2 script runs, then the zone is back to "staying".
  f.scan();
  CHECK(f.engine.checkScenarioActive(4));
  CHECK(f.engine.actionPending);
  f.frame();
  CHECK(f.var(2) == 1);
  CHECK(f.engine.actionCount == 1);
  CHECK_FALSE(f.engine.actionPending);
  CHECK(f.slot().state == 3);
  CHECK(f.vm.activeScriptDepth == 0);  // incremented on request, decremented at script end
  CHECK(f.host.log.empty());           // the action found its zone: neither event 0x1A nor gesture

  // Frame 4: the player leaves (no refresh): exit script, slot freed.
  f.frame();
  CHECK(f.slot().state == 0);
  CHECK(f.slot().tag == -1);
  CHECK(f.zones.blocks.activeCount == 0);
  CHECK(f.var(3) == 1);
  CHECK(f.vm.contextCount() == baseline + 1);  // the release happens on the next frame

  // Frame 5: parameter 4 frees the context, and the block slot forgets it.
  f.frame();
  CHECK(f.vm.contextCount() == baseline);
  CHECK(f.slot().context == nullptr);
}

TEST_CASE("Scenario engine: re-entering the zone before release cancels the release") {
  Fixture f;
  f.scan();
  f.frame();
  const TagContext* first = f.slot().context;
  f.frame();  // exit: script 3, then release pending
  REQUIRE(f.slot().tag == -1);
  REQUIRE(f.slot().context == first);
  const size_t count = f.vm.contextCount();
  f.world.scenario().setScenarioVariable(1, 0);
  f.scan();  // the same slot is reused
  f.frame();
  CHECK(f.slot().context == first);          // same context: the release was cancelled
  CHECK(f.vm.contextCount() == count);
  CHECK(f.var(1) == 1);                      // the entry script ran again
  f.frame();
  f.frame();
  CHECK(f.vm.contextCount() == count - 1);  // exit without return: freed
}

TEST_CASE("Scenario engine: a context freed elsewhere leaves no stale pointer") {
  Fixture f;
  f.scan();
  f.frame();
  f.frame();  // exit
  TagContext* ctx = f.slot().context;
  REQUIRE(ctx != nullptr);
  f.vm.freeContext(ctx);  // e.g. a scene unload
  f.scan();
  f.frame();  // the context is recreated without reading the stale pointer
  CHECK(f.engine.errors().empty());
  REQUIRE(f.slot().context != nullptr);
  CHECK(f.vm.owns(f.slot().context));
}

TEST_CASE("Scenario engine: single-use zone, the action script does not run again") {
  Fixture f(0x8005);
  f.scan();
  f.frame();  // enter
  f.scan();
  f.engine.checkScenarioActive(4);
  f.frame();
  CHECK(f.var(2) == 1);
  CHECK(f.slot().state == 5);
  f.world.scenario().setScenarioVariable(2, 0);
  // The player stays: 5 -> 4 by the scan, 4 -> 5 by the engine; a new action request runs nothing.
  f.scan();
  CHECK(f.slot().state == 4);
  f.engine.checkScenarioActive(4);
  f.frame();
  CHECK(f.slot().state == 5);
  CHECK(f.var(2) == 0);
  CHECK(f.engine.actionCount == 0);
  // An action with no ready zone falls back to event 0x1A.
  CHECK(f.var(4) == 1);
  // Exit: release.
  f.frame();
  CHECK(f.slot().tag == -1);
}

TEST_CASE("Scenario engine: action without a zone, event 0x1A or object gesture") {
  Fixture f;
  // No active zone: the player without an object triggers event 0x1A.
  CHECK_FALSE(f.engine.checkScenarioActive(4));  // no active block: the request is refused
  f.engine.actionPending = true;                  // a request already set (the block has gone since)
  f.frame();
  CHECK(f.var(4) == 1);
  CHECK_FALSE(f.engine.actionPending);
  CHECK(f.host.log.empty());

  // Demo mode: nothing.
  f.world.scenario().setScenarioVariable(4, 0);
  f.host.demo = true;
  f.engine.actionPending = true;
  f.frame();
  CHECK(f.var(4) == 0);
  CHECK_FALSE(f.engine.checkScenarioActive(4));
  f.host.demo = false;

  // The player holds an object: its gesture, except when shooting or after combat.
  f.host.holds = true;
  f.engine.actionPending = true;
  f.frame();
  CHECK(f.var(4) == 0);
  CHECK(f.host.log == std::vector<std::string>{"action"});
  f.host.log.clear();
  f.host.shooting = true;
  f.engine.actionPending = true;
  f.frame();
  CHECK(f.host.log.empty());
  f.host.shooting = false;
  f.host.combatComplete = true;
  f.engine.actionPending = true;
  f.frame();
  CHECK(f.host.log.empty());

  // Other arguments, and an ongoing dialogue, refuse the request.
  Fixture g;
  g.scan();
  CHECK_FALSE(g.engine.checkScenarioActive(3));
  g.engine.mode = 3;
  CHECK_FALSE(g.engine.checkScenarioActive(4));
  g.engine.mode = 1;
  CHECK(g.engine.checkScenarioActive(4));
}

TEST_CASE("Scenario engine: a player holding an object only resumes the action block") {
  Fixture f;
  f.host.holds = true;
  f.scan();
  f.frame();
  f.scan();
  f.engine.checkScenarioActive(4);
  f.frame();
  // The resume pass reaches the block end without meeting 0x4B: without shooting, the script is not started.
  CHECK(f.var(2) == 0);
  CHECK(f.engine.actionCount == 0);
  CHECK(f.host.log == std::vector<std::string>{"action"});  // no zone answered: the object gesture
  f.host.log.clear();

  f.host.shooting = true;
  f.scan();
  f.engine.checkScenarioActive(4);
  f.frame();
  CHECK(f.var(2) == 1);
  CHECK(f.engine.actionCount == 1);
  CHECK(f.engine.tagActive);
  CHECK(f.host.log.empty());
}

TEST_CASE("Scenario engine: modes 0, 2, 3 and 4, cinematic scene, pending save") {
  Fixture f;
  f.vm.area.state = 5;
  f.vm.area.objectA = 3;
  f.engine.mode = 0;
  CHECK(f.engine.run(1) == 1);  // mode 0 -> 1, nothing else
  CHECK(f.engine.mode == 1);
  CHECK(f.host.log.empty());

  CHECK(f.engine.run(0) == 1);
  CHECK(f.host.log == std::vector<std::string>{"seed"});
  CHECK(f.engine.mode == 1);
  CHECK(f.vm.area.state == 0);
  CHECK(f.vm.area.objectA == -1);
  f.host.log.clear();

  f.vm.area.state = 5;
  f.engine.mode = 3;
  f.engine.objectSearchIndex = 7;
  CHECK(f.engine.run(3) == 1);
  CHECK(f.host.log == std::vector<std::string>{"dialogue", "swap"});
  CHECK(f.engine.mode == 1);
  CHECK(f.engine.objectSearchIndex == -1);
  CHECK(f.vm.area.state == 0);
  f.host.log.clear();
  CHECK(f.engine.run(3) == 1);  // outside dialogue: only the swap
  CHECK(f.host.log == std::vector<std::string>{"swap"});
  f.host.log.clear();

  CHECK(f.engine.run(2) == 1);
  CHECK(f.engine.run(4) == 1);
  CHECK(f.host.log == std::vector<std::string>{"load", "free"});
  f.host.log.clear();

  f.engine.cinematicSceneActive = true;
  f.engine.run(1);
  CHECK(f.host.log == std::vector<std::string>{"swap", "load", "flash 16777215 15"});
  CHECK_FALSE(f.engine.cinematicSceneActive);
  f.host.log.clear();

  f.engine.pendingScenarioId = 4;
  f.engine.run(1);
  CHECK(f.host.log == std::vector<std::string>{"save 4", "flash 16777215 15"});
  CHECK(f.engine.pendingScenarioId == -1);
  f.host.log.clear();

  // A scene context is waiting: the save stays pending.
  f.engine.pendingScenarioId = 5;
  f.vm.sceneSlotTagContext = f.vm.context(0);
  f.engine.run(1);
  CHECK(f.host.log.empty());
  CHECK(f.engine.pendingScenarioId == 5);
  f.vm.sceneSlotTagContext = nullptr;
  CHECK(f.engine.errors().empty());
  f.engine.run(7);
  CHECK(f.engine.errors().size() == 1);
}

TEST_CASE("Scenario engine: contexts do not advance during a dialogue") {
  Fixture f;
  f.scan();
  f.engine.mode = 3;
  f.frame();
  CHECK(f.slot().state == 1);  // nothing moved
  CHECK(f.var(1) == 0);
  f.engine.mode = 1;
  f.frame();
  CHECK(f.slot().state == 3);
  CHECK(f.var(1) == 1);
}

TEST_CASE("Scenario engine: the other slot finishing its load returns 0") {
  Fixture f;
  REQUIRE_FALSE(f.scenes.loadArea(11, 1).has_value());
  TagContext* waiting = f.vm.context(0);
  REQUIRE(waiting != nullptr);
  f.vm.activeContextIndex = waiting->poolSlot;
  waiting->state = kTagStateAreaPending;  // not in state 10: the context is simply restarted
  int result = 1;
  for (int i = 0; i < 20 && result == 1; ++i) result = f.engine.run(1);
  CHECK(result == 0);
  CHECK(f.vm.activeContextIndex == -1);
  CHECK(f.engine.run(1) == 1);
}

TEST_CASE("Scenario engine: active zones and stale contexts (AddSceneZonesToCollision)") {
  Fixture f;
  f.world.scenario().setTagZoneEnabled(5, true);
  f.engine.zonesChanged();
  CHECK(f.zones.zones().size() == 1);
  f.world.scenario().setTagZoneEnabled(5, false);
  f.engine.zonesChanged();
  CHECK(f.zones.zones().empty());
  CHECK(f.engine.errors().empty());
}

TEST_CASE("Scenario engine: ResetSceneObjectTagContexts and context release") {
  Fixture f;
  f.scan();
  f.frame();
  TagContext* ctx = f.slot().context;
  REQUIRE(ctx != nullptr);
  f.host.log.clear();
  // contextFreed only touches contexts with a tag.
  f.engine.contextFreed(*ctx);
  CHECK(f.slot().context == nullptr);
  f.zones.blocks.reset();
  CHECK(f.zones.blocks.activeCount == 0);
  CHECK(f.slot().tag == -1);
  CHECK(f.slot().state == 0);
  TagContext plain;
  f.slot().context = &plain;
  f.engine.contextFreed(plain);  // tagId == -1: the original does not walk the slots
  CHECK(f.slot().context == &plain);
  f.slot().context = nullptr;
}

namespace {
struct CountingHost : CharacterHost {
  std::vector<int> messages;
  void displayTextMessage(int id) override { messages.push_back(id); }
};
}  // namespace

TEST_CASE("TriggerPersoBankMoveCommand: two-step toggle, held object, shooting and demo mode") {
  persotest::PersoWorld w;
  Perso& player = w.spawn(1);
  w.persos.activeSceneIndex = 1;
  CountingHost host;
  CharacterGlobals globals;
  PersoScenarioHost scenarioHost(w.persos, host, globals);

  // The original's initial state: request 0 (nothing starts until it is reset to -1), gesture pending (1).
  CHECK(globals.persoActionRequest == 0);
  CHECK(globals.persoBankMovePending);
  CHECK_FALSE(scenarioHost.playerHoldsObject());
  triggerPersoBankMove(w.persos, host, globals, false);
  CHECK(globals.persoBankMovePending);  // request != -1: nothing

  // Without an object: the first call clears the pending gesture (starting nothing), the next sets it again with the request.
  scenarioHost.triggerPersoAction();
  CHECK_FALSE(globals.persoBankMovePending);
  CHECK(host.messages.empty());
  scenarioHost.triggerPersoAction();
  CHECK(globals.persoBankMovePending);
  CHECK(globals.persoActionRequest == 0);

  // With a held object: the gesture (and message 2) starts on the first call of the pair.
  player.objectRecord = 3;
  CHECK(scenarioHost.playerHoldsObject());
  scenarioHost.triggerPersoAction();
  CHECK(host.messages == std::vector<int>{2});
  CHECK_FALSE(globals.persoBankMovePending);
  // Demo mode: no message (`ExecuteScenarCommand` does nothing).
  globals.persoBankMovePending = true;
  scenarioHost.demo = true;
  scenarioHost.triggerPersoAction();
  CHECK(host.messages.size() == 1);
  scenarioHost.demo = false;
  // Shooting: nothing changes.
  player.state = PersoState::Shooting;
  CHECK(scenarioHost.playerShooting());
  globals.persoBankMovePending = true;
  scenarioHost.triggerPersoAction();
  CHECK(globals.persoBankMovePending);
  CHECK(host.messages.size() == 1);
  player.state = PersoState::CombatComplete;
  CHECK(scenarioHost.playerCombatComplete());
  // An inactive character is not a player holding an object.
  player.active = 0;
  CHECK_FALSE(scenarioHost.playerHoldsObject());
}
