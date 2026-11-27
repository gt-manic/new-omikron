#include <doctest/doctest.h>

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/area_transition.h"
#include "game/perso.h"
#include "game/scene_graph.h"
#include "game/scene_scripts.h"
#include "game/world.h"
#include "scx_builder.h"
#include "trace_replay.h"
#include "vm/tag_interpreter.h"

using namespace omikron;
using namespace omikron::game;
using namespace omikron::vm;
using namespace scxtest;

namespace {

template <class R>
std::string why(const R& r) {
  return r.ok() ? std::string() : r.error();
}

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
  Result<std::shared_ptr<formats::Area>> area(uint32_t id) override {
    const auto it = areas.find(id);
    if (it == areas.end()) return fail("unknown area");
    return std::make_shared<formats::Area>(it->second);
  }
  Result<std::shared_ptr<formats::Scene>> scene(int32_t) override { return fail("no scene"); }
};

struct FakeScx : ScxSource {
  std::map<std::string, Bytes> files;
  Result<std::shared_ptr<const formats::Scx>> scx(const std::string& name) override {
    const auto it = files.find(name);
    if (it == files.end()) return fail("unknown SCX file: " + name);
    auto parsed = formats::parseScx(it->second);
    if (!parsed.ok()) return fail(parsed.error());
    return std::make_shared<const formats::Scx>(std::move(parsed.value()));
  }
};

formats::Area makeArea(const std::string& effects = "FX") {
  formats::Area a;
  a.record = {0, 0, 0, 0, 0x02, 0x03};
  a.entryScript = 4;
  a.decor = "DECOR";
  a.effects = effects;
  return a;
}

// Test scripted scene: OPEN (19, 2 steps), CLOSE (20, 1 step), LOOP (30, infinite loop), P1 / P2 (40 and 41, linked pair with P1 as the
// active member).
Bytes makeEffects() {
  return makeScx({{"OPEN", 19, 0, 0, 2, 1, "", {}},
                  {"CLOSE", 20, 0, 0, 1, 1, "", {}},
                  {"LOOP", 30, 0, 0, 1, 1, "", {}, -1},
                  {"P1", 40, 0, 0x0101, 1, 1, "P2", {}},
                  {"P2", 41, 0, 0, 1, 1, "", {}}});
}

struct Fixture {
  FakeSource areas;
  FakeScx scx;
  SceneGraph graph;
  World world;
  TagVm vm;
  SceneSlots scenes;
  AreaTransition transition;
  std::vector<int> fired;  // slots notified by TransitionScene
  Fixture() : graph(scx), world(makeState()), vm(world), scenes(areas, world.scenario(), vm, &graph), transition(vm, scenes) {
    world.attachScenes(&scenes);
    world.attachTransitions(&transition);
    scx.files["FX.SCX"] = makeEffects();
    for (uint32_t id : {10u, 11u, 12u}) areas.areas[id] = makeArea();
    graph.transitionScene = [this](int slot) {
      fired.push_back(slot);
      REQUIRE_FALSE(transition.transitionScene(slot).has_value());
    };
  }
  void load(uint32_t area, int slot) {
    REQUIRE_FALSE(scenes.loadArea(area, slot).has_value());
    REQUIRE(scenes.loadSlotAsync(slot).value());
  }
  formats::ScxObject* object(int entry, int16_t id) {
    for (formats::ScxObject& o : graph.entryScene(entry)->objects) {
      if (o.id == id) return &o;
    }
    return nullptr;
  }
};

}  // namespace

TEST_CASE("Scene graph: area loading and scene chain") {
  Fixture f;
  f.load(10, 0);
  CHECK(f.graph.errors().empty());
  CHECK(f.graph.entry(0).areaId == 10);
  CHECK(f.graph.entry(0).state == 2);
  CHECK(f.graph.entry(0).decor == "DECOR.3DO");
  REQUIRE(f.graph.entry(0).scene.has_value());
  CHECK(f.graph.entry(0).scene->objects.size() == 5);
  CHECK(f.graph.chain() == std::vector<uint32_t>{10});

  f.load(11, 1);
  CHECK(f.graph.entry(1).areaId == 11);
  CHECK(f.graph.chain() == std::vector<uint32_t>{10, 11});
  CHECK(f.graph.errors().empty());

  // Replacing slot 1's area: the old entry is unloaded, the new one takes its place in the chain.
  REQUIRE_FALSE(f.scenes.switchAreaSlot(1, 12).has_value());
  REQUIRE(f.scenes.loadSlotAsync(1).value());
  CHECK(f.graph.chain() == std::vector<uint32_t>{10, 12});
  CHECK(f.graph.findEntry(11) == -1);
  CHECK(f.graph.findEntry(12) >= 0);
  CHECK(f.graph.errors().empty());
}

TEST_CASE("Scene graph: active scene list") {
  Fixture f;
  f.load(10, 0);
  f.load(11, 1);
  f.graph.removeSceneFromActiveList(11);
  CHECK(f.graph.entry(f.graph.findEntry(11)).state == 1);
  CHECK(f.graph.chain() == std::vector<uint32_t>{10});
  f.graph.removeSceneFromActiveList(11);  // already out of the chain
  CHECK(f.graph.chain() == std::vector<uint32_t>{10});
  f.graph.addSceneToActiveList(11);
  CHECK(f.graph.entry(f.graph.findEntry(11)).state == 2);
  CHECK(f.graph.chain() == std::vector<uint32_t>{10, 11});
  f.graph.addSceneToActiveList(11);  // already in
  CHECK(f.graph.chain() == std::vector<uint32_t>{10, 11});
  f.graph.addSceneToActiveList(99);  // unknown area
  f.graph.removeSceneFromActiveList(-1);
  CHECK(f.graph.chain() == std::vector<uint32_t>{10, 11});
  f.graph.flipActiveSceneOrder();
  CHECK(f.graph.chain() == std::vector<uint32_t>{11, 10});
  CHECK(f.graph.findOtherEntry(10) == f.graph.findEntry(11));
  CHECK(f.graph.findOtherEntry(99) == 0);  // the first occupied entry
}

TEST_CASE("Scene graph: object activation, script duration, hand-off to TransitionScene") {
  Fixture f;
  f.load(10, 0);
  f.load(11, 1);
  formats::ScxObject* open = f.object(0, 19);
  REQUIRE(open != nullptr);
  CHECK(open->layer == 0);  // inactive until activated

  f.graph.activateSceneObject(19, 10, 3, 1);
  CHECK(f.graph.errors().empty());
  CHECK(open->layer == 1);
  CHECK((open->active & 4) != 0);  // bit 2 set by flag 1
  CHECK(f.graph.currentScene == 10);
  CHECK(f.graph.otherScene == 11);
  CHECK(f.graph.bindings()[3].object == open);
  CHECK(f.graph.bindings()[3].area == 10);
  CHECK(f.graph.bindings()[3].flag == 1);

  // Two steps, one per frame: the script ends on the second, and TransitionScene fires in the same frame.
  f.graph.update(1.0f);
  CHECK(open->currentStep == 1);
  CHECK(open->layer == 1);
  CHECK(f.fired.empty());
  f.graph.update(1.0f);
  CHECK(open->layer == 0);
  CHECK(f.fired == std::vector<int>{3});
  CHECK(f.graph.bindings()[3].object == nullptr);
  f.graph.update(1.0f);
  CHECK(f.fired == std::vector<int>{3});  // only once
  CHECK(open->time == doctest::Approx(2.0f));
}

// Opcodes 0x39 / 0x3A (`ActivateTagAreaScene` / `LoadTagAreaScene`): an object carrying a camera cut key (+0x5E to +0x61) switches the
// camera to mode 0xD; the graph, as the session's scene hook, forwards the duration to `transitionCamera`.
TEST_CASE("Scene graph: transition camera of opcodes 0x39 / 0x3A") {
  Fixture f;
  f.load(10, 0);
  formats::ScxObject* open = f.object(0, 19);
  REQUIRE(open != nullptr);
  std::vector<int32_t> cameras;
  f.graph.transitionCamera = [&](int32_t duration) { cameras.push_back(duration); };
  SceneHooks& hooks = f.graph;
  CHECK_FALSE(hooks.objectHasPlayerSlotFlags(19, 10));  // no key: no camera
  open->cameraKeys[2] = 1;
  REQUIRE(hooks.objectHasPlayerSlotFlags(19, 10));
  hooks.startTransitionCamera(12);
  CHECK(cameras == std::vector<int32_t>{12});
}

TEST_CASE("Scene graph: flag 0, infinite loop and linked objects") {
  Fixture f;
  f.load(10, 0);

  SUBCASE("flag 0: bit 2 cleared, no table slot") {
    f.graph.activateSceneObject(20, 10, -1, 0);
    formats::ScxObject* close = f.object(0, 20);
    CHECK((close->active & 4) == 0);
    f.graph.update(1.0f);
    CHECK(close->layer == 0);
    CHECK(f.fired.empty());
  }
  SUBCASE("infinite loop: the script never ends") {
    f.graph.activateSceneObject(30, 10, 5, 1);
    for (int i = 0; i < 50; ++i) f.graph.update(1.0f);
    CHECK(f.object(0, 30)->layer == 1);
    CHECK(f.fired.empty());
  }
  SUBCASE("linked pair: the active member plays then hands the lock to its partner") {
    formats::ScxObject* p1 = f.object(0, 40);
    formats::ScxObject* p2 = f.object(0, 41);
    REQUIRE(p1->lock == 1);
    REQUIRE(p2->lock == 0);
    f.graph.activateSceneObject(40, 10, 1, 1);
    f.graph.update(1.0f);
    CHECK(p1->layer == 0);
    CHECK(p1->lock == 0);  // hand-off
    CHECK(p2->lock == 1);
    CHECK(f.fired == std::vector<int>{1});
    // The partner can now play.
    f.graph.activateSceneObject(41, 10, 2, 1);
    f.graph.update(1.0f);
    CHECK(p2->lock == 0);
    CHECK(p1->lock == 1);
    CHECK(f.fired == std::vector<int>{1, 2});
  }
  SUBCASE("the member waiting for its partner is refused (4) and inactive") {
    f.graph.activateSceneObject(41, 10, 2, 1);  // P2 does not hold the lock
    CHECK(f.object(0, 41)->layer == 1);
    f.graph.update(1.0f);
    CHECK(f.object(0, 41)->layer == 0);
    CHECK(f.fired == std::vector<int>{2});
  }
}

TEST_CASE("Scene graph: impossible activations report errors instead of crashing") {
  Fixture f;
  f.load(10, 0);
  f.graph.activateSceneObject(999, 10, -1, 1);  // unknown object
  CHECK(f.graph.errors().size() == 1);
  f.graph.activateSceneObject(19, 77, -1, 1);   // area without an entry
  CHECK(f.graph.errors().size() == 2);
  f.graph.activateSceneObject(19, 10, 64, 1);   // nonexistent table slot
  CHECK(f.graph.errors().size() == 3);
  CHECK_FALSE(f.graph.objectHasPlayerSlotFlags(19, 10));
  CHECK_FALSE(f.graph.objectHasPlayerSlotFlags(999, 10));
}

TEST_CASE("Scene graph: unloading an area interrupts the scripts bound to it") {
  Fixture f;
  f.load(10, 0);
  f.load(11, 1);
  f.graph.activateSceneObject(19, 11, 7, 1);  // object of area 11
  formats::ScxObject* open = f.object(1, 19);
  REQUIRE(open->layer == 1);
  REQUIRE_FALSE(f.scenes.switchAreaSlot(1, 12).has_value());  // area 11 is unloaded
  CHECK(f.fired == std::vector<int>{7});
  CHECK(f.graph.bindings()[7].object == nullptr);
}

TEST_CASE("Scene graph: an area transition runs on its own until the old scene is removed") {
  Fixture f;
  f.load(10, 0);
  f.scenes.activeSlot = 0;

  // 0x2F: area 11, objects A = 19 and B = 20 (from the starting area, 10).
  Bytes code = {0x2F, 11, 0, 19, 0, 20, 0};
  TagContext* ctx = f.vm.createContext(0, code, 0);
  REQUIRE(ctx != nullptr);
  ctx->state = kTagStateRunning;
  REQUIRE(f.vm.step(*ctx).ok());
  CHECK(ctx->cursor == 7);
  CHECK(f.scenes.slot(1).areaId == 11);

  // Loading done: the area is added to the active list (already in the chain from loading), object A is activated and bound to the context.
  REQUIRE_FALSE(f.transition.endOfFrame().has_value());
  CHECK(f.vm.area.state == 5);
  CHECK(f.graph.bindings()[ctx->poolSlot].object == f.object(0, 19));
  CHECK(f.graph.chain() == std::vector<uint32_t>{10, 11});

  // A's script (2 steps) ends: TransitionScene -> 5 -> 7.
  f.graph.update(1.0f);
  CHECK(f.fired.empty());
  f.graph.update(1.0f);
  CHECK(f.fired == std::vector<int>{ctx->poolSlot});
  CHECK(f.vm.area.state == 7);

  // The context block ends: object B is activated (7 -> 9); its script ends: TransitionScene removes the inactive slot's scene.
  REQUIRE_FALSE(f.transition.contextReady(*ctx).has_value());
  CHECK(f.vm.area.state == 9);
  CHECK(f.graph.bindings()[ctx->poolSlot].object == f.object(0, 20));
  CHECK(f.scenes.switchActiveSlot(11));  // the player crosses the boundary: area 11 becomes active
  CHECK(f.graph.chain() == std::vector<uint32_t>{11, 10});  // chain reversed
  f.graph.update(1.0f);
  CHECK(f.fired.size() == 2);
  CHECK(f.vm.area.state == 0);
  CHECK(f.graph.chain() == std::vector<uint32_t>{11});
  CHECK(f.graph.entry(f.graph.findEntry(10)).state == 1);  // loaded, out of the chain
  CHECK(f.graph.errors().empty());
}

// Each of the game's 259 areas loads into the graph with its scripted scene; each finite-loop object, once activated, ends its script
// (one step per frame, commands not run) and notifies its context. The 220 SCX files are read from `SCPTDATA`.
TEST_CASE("Corpus: the game areas' scripted scenes in the scene graph") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto start = files.read("IAM/START");
  REQUIRE(start.ok());
  GameSceneSource source(files);
  GameScxSource scxSource(files);

  size_t areas = 0, withEffects = 0, objects = 0, completed = 0, infinite = 0, noSteps = 0, failures = 0;
  std::set<std::string> missingFiles;  // SCX files some areas name but the install lacks (unreachable areas)
  for (uint32_t id = 0; id < 259; ++id) {
    auto state = formats::ScenarioState::fromStartFile(start.value());
    REQUIRE(state.ok());
    World world(std::move(state.value()));
    TagVm vm(world);
    SceneGraph graph(scxSource);
    SceneSlots scenes(source, world.scenario(), vm, &graph);
    world.attachScenes(&scenes);
    if (!world.scenario().getAreaScene(static_cast<int>(id)).ok()) continue;
    {
      auto record = source.area(id);
      REQUIRE(record.ok());
      if (!record.value()->effects.empty() && !files.resolve("SCPTDATA/" + record.value()->effects + ".SCX").ok()) {
        missingFiles.insert(record.value()->effects);
        continue;
      }
    }
    if (auto e = scenes.loadArea(id, 0)) {
      ++failures;
      MESSAGE("area " << id << ": " << e->message);
      continue;
    }
    REQUIRE(scenes.loadSlotAsync(0).ok());
    ++areas;
    if (!graph.errors().empty()) {
      ++failures;
      MESSAGE("area " << id << ": " << graph.errors().front());
      continue;
    }
    CHECK(graph.chain() == std::vector<uint32_t>{id});
    if (!graph.entry(0).scene) continue;
    ++withEffects;
    std::vector<int> fired;
    graph.transitionScene = [&](int slot) { fired.push_back(slot); };
    std::vector<int16_t> ids;
    for (const formats::ScxObject& o : graph.entry(0).scene->objects) ids.push_back(o.id);
    for (int16_t objectId : ids) {
      ++objects;
      formats::ScxObject* o = nullptr;
      for (formats::ScxObject& x : graph.entryScene(0)->objects) {
        if (x.id == objectId) {
          o = &x;
          break;
        }
      }
      REQUIRE(o != nullptr);
      if (o->loopCount == -1) {
        ++infinite;
        continue;
      }
      if (o->steps.empty()) {
        // An object without steps never ends: `Script_PlayScript` returns 0 without resetting its layer (markers, e.g. "ambdouche").
        ++noSteps;
        continue;
      }
      fired.clear();
      graph.activateSceneObject(objectId, static_cast<int32_t>(id), 0, 1);
      for (int frame = 0; frame < 20000 && fired.empty(); ++frame) graph.update(1.0f);
      if (fired.empty()) {
        ++failures;
        if (failures < 6)
          MESSAGE("area " << id << ", object " << objectId << " (" << o->name << "): script does not end: steps " << o->steps.size()
                  << ", loop " << o->loopCount << ", partner " << o->partner << ", lock " << int(o->lock) << ", layer " << o->layer
                  << ", flags " << o->flags << ", step " << o->currentStep << ", iteration " << o->iteration);
      } else {
        ++completed;
      }
    }
    if (!graph.errors().empty()) {
      ++failures;
      MESSAGE("area " << id << ": " << graph.errors().front());
    }
  }
  MESSAGE(areas << " areas, " << withEffects << " with a scripted scene, " << objects << " objects (" << completed << " scripts completed, "
                << infinite << " infinite loops and " << noSteps << " without steps skipped); " << missingFiles.size()
                << " SCX files missing from the install");
  CHECK(missingFiles.size() == 23);
  CHECK(failures == 0);
  CHECK(areas > 200);
}

// Every object activated in the oracle traces (proxy `activate` events) exists in the scripted scene of the area it names. This confirms
// the meaning of both arguments (object id, area id) and the area -> SCPTDATA file link of `LoadSceneEffects`.
// Optional: OMIKRON_ORACLE_TRACES and OMIKRON_GAME_DIR.
TEST_CASE("Oracle: objects activated in game exist in their area's scripted scene") {
  const char* tracesDir = std::getenv("OMIKRON_ORACLE_TRACES");
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!tracesDir || !gameDir) {
    MESSAGE("OMIKRON_ORACLE_TRACES or OMIKRON_GAME_DIR not set: oracle check skipped");
    return;
  }
  const GameFiles files(gameDir);
  GameSceneSource source(files);
  GameScxSource scxSource(files);

  std::set<std::pair<int32_t, int32_t>> seen;  // (area, object)
  size_t traces = 0, events = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(tracesDir)) {
    const std::string name = entry.path().filename().string();
    if (!entry.is_regular_file() || name.rfind("oracle_trace_", 0) != 0 || entry.path().extension() != ".bin") continue;
    bool any = false;
    replay::forEachRecord(entry.path().string(), nullptr, [&](const replay::Rec& r) {
      if (r.kind != 24) return;
      any = true;
      ++events;
      seen.insert({static_cast<int32_t>(r.w[1]), static_cast<int32_t>(r.w[0])});
    });
    traces += any;
  }
  size_t missing = 0;
  for (const auto& [area, object] : seen) {
    auto record = source.area(static_cast<uint32_t>(area));
    REQUIRE_MESSAGE(record.ok(), "area " << area);
    REQUIRE_MESSAGE(!record.value()->effects.empty(), "area " << area << " without a scripted scene");
    auto scx = scxSource.scx(record.value()->effects + ".SCX");
    REQUIRE_MESSAGE(scx.ok(), why(scx));
    if (!scx.value()->findById(static_cast<int16_t>(object))) {
      ++missing;
      MESSAGE("area " << area << " (" << record.value()->effects << "): object " << object << " missing");
    }
  }
  MESSAGE(traces << " trace(s), " << events << " activations, " << seen.size() << " distinct (area, object) pairs, " << missing << " missing");
  CHECK(missing == 0);
  CHECK(seen.size() > 10);
}

// The same objects with the real sequence commands. Each finite-loop object, once activated, ends its script or stops on a script error
// (reference to a missing path, bank or node: the data has some); none runs forever.
TEST_CASE("Corpus: scripted scene objects play their real sequences") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto listing = files.list("SCPTDATA");
  REQUIRE(listing.ok());
  GameScxSource source(files);

  size_t scenes = 0, objects = 0, finished = 0, errored = 0, infinite = 0, noSteps = 0, stuck = 0, idle = 0;
  size_t longest = 0;
  std::map<std::string, size_t> errorKinds;
  for (const std::string& name : listing.value()) {
    if (name.size() < 4 || (name.substr(name.size() - 4) != ".SCX" && name.substr(name.size() - 4) != ".scx")) continue;
    auto scx = source.scx(name);
    REQUIRE_MESSAGE(scx.ok(), name);
    ++scenes;
    for (size_t i = 0; i < scx.value()->objects.size(); ++i) {
      formats::Scx scene = *scx.value();
      formats::ScxObject& o = scene.objects[i];
      ++objects;
      if (o.loopCount == -1) {
        ++infinite;
        continue;
      }
      if (o.steps.empty()) {
        ++noSteps;
        continue;
      }
      SceneScripts handlers;
      SceneGraph graph(source, &handlers);
      graph.reinit(scene, o);
      bool done = false;
      for (size_t frame = 1; frame <= 20000 && !done; ++frame) {
        const uint8_t r = graph.playScript(scene, o, 1.0f);
        if (r == 0xFF) {
          ++errored;
          if (!handlers.errors().empty()) {
            const std::string& e = handlers.errors().front();
            const size_t cmd = e.find("command 0x");
            const size_t sep = e.find(": ", cmd == std::string::npos ? 0 : cmd);
            ++errorKinds[e.substr(sep == std::string::npos ? 0 : sep + 2, 22)];
          }
          done = true;
        } else if (o.layer == 0) {
          ++finished;
          longest = std::max(longest, frame);
          done = true;
        }
      }
      if (!done) {
        // A step holding an unlimited command (limit 0xFFFFFFFF) never ends: idle animations ("Respire", "Stand"...), despite an object loop
        // of 1. All objects that do not end are of this kind.
        bool unlimited = false;
        for (const formats::ScxCommand& st : o.steps) {
          for (const formats::ScxCommand* c = &st; c; c = c->next >= 0 ? &o.commands[static_cast<size_t>(c->next)] : nullptr) unlimited = unlimited || c->limit == 0xFFFFFFFFu;
        }
        if (unlimited) ++idle; else ++stuck;
      }
    }
  }
  std::string kinds;
  for (const auto& [k, n] : errorKinds) kinds += "\n  " + std::to_string(n) + " × " + k;
  MESSAGE(scenes << " scenes, " << objects << " objects: " << finished << " scripts completed (longest: " << longest << " frames), " << errored
                 << " stopped by a script error, " << infinite << " infinite loops, " << idle << " with an unlimited command and " << noSteps
                 << " without steps skipped, " << stuck << " that do not end for no reason" << kinds);
  CHECK(stuck == 0);
  CHECK(scenes == 220);
}

// --- Characters --------------------------------------------------------------------------------------------------------------------------------

namespace {

struct FakePersoModels : PersoModelSource {
  std::map<std::string, std::shared_ptr<const formats::ThreeDoModel>> models;
  Result<std::shared_ptr<const formats::ThreeDoModel>> model(const std::string& name) override {
    const auto it = models.find(name);
    if (it == models.end()) return fail("unknown model: " + name);
    return it->second;
  }
};

formats::Node persoNode(const std::string& name, uint32_t id, uint32_t triangles, int next = -1) {
  formats::Node n;
  n.name = name;
  n.id = id;
  n.trackId = id;
  n.triangleCount = triangles;
  n.nextSibling = next;
  return n;
}

// Two top-level nodes: "Ombre" (0 triangles) then "Corps" (5); the model root is the second.
std::shared_ptr<const formats::ThreeDoModel> twoRootsModel() {
  auto m = std::make_shared<formats::ThreeDoModel>();
  m->nodes = {persoNode("Ombre", 1, 0, 1), persoNode("Corps", 2, 5)};
  m->topNode = 0;
  return m;
}

// A "Hero" node (track 1): the model for body animations.
std::shared_ptr<const formats::ThreeDoModel> heroModel() {
  auto m = std::make_shared<formats::ThreeDoModel>();
  m->nodes = {persoNode("Hero", 1, 3)};
  m->topNode = 0;
  return m;
}

struct PersoFixture : Fixture {
  FakePersoModels models;
  PersoSystem persos;
  PersoFixture() : persos(graph, scenes, world.scenario(), models) {
    graph.setPersoHooks(&persos);
    models.models["TWO.3DO"] = twoRootsModel();
    models.models["HERO.3DO"] = heroModel();
    formats::Area& a = areas.areas[10];
    formats::SceneSpawn sp;
    sp.slot = -1;
    sp.persoId = 7;
    sp.position[0] = 100, sp.position[1] = 20, sp.position[2] = 200;
    sp.angle = 90;
    sp.flagBit = 3;
    a.spawns = {sp};
    formats::ScenePerso fiche;
    fiche.id = 7;
    fiche.model = "TWO";
    fiche.runtimeSlot = 0;
    a.persos = {fiche};
  }
};

}  // namespace

TEST_CASE("Persos: an area spawn loads its model, places it, and attachment follows the scenario bit") {
  PersoFixture f;
  f.load(10, 0);
  CHECK(f.persos.errors().empty());
  CHECK(f.scenes.persoSlotIds[0] == 7);
  CHECK(f.areas.areas[10].spawns[0].slot == -1);  // the source record's spawn is not the loaded slot's (copy)
  formats::Area* area = f.scenes.areaRecord(10);
  REQUIRE(area != nullptr);
  CHECK(area->spawns[0].slot == 0);
  CHECK(area->persos[0].runtimeSlot == -1);
  const Perso& p = f.persos.at(0);
  REQUIRE(p.loaded());
  CHECK(p.id == 7);
  CHECK(p.position == formats::Vec3{100, 20, 200});
  CHECK(p.saved == formats::Vec3{100, 20, 200});
  CHECK(p.yaw == 90.0f);
  CHECK(p.gravity > 12.8f);
  SceneNodeTree& tree = f.graph.entryNodes(0);
  // The model root is the top-level node with the most triangles.
  CHECK(tree.node(p.root).name == "Corps");
  CHECK(tree.position(p.root) == formats::Vec3{100, 20, 200});
  // Scenario bit 3 is not set: the model stays in its own scene.
  CHECK(p.active == 1);
  CHECK(tree.find("Corps", 0) == -1);
  CHECK(tree.find("Corps", p.scene) == p.root);
  CHECK(f.persos.findByHandle(0, p.root) == 0);
  CHECK(f.persos.findByHandle(0, p.root + 1) == -1);

  // Attached to the scene: the node becomes the first of the decor scene, found by name.
  REQUIRE(f.persos.attach(0));
  CHECK(f.persos.at(0).active == 2);
  CHECK(tree.sceneTop(0) == p.root);
  CHECK(tree.find("Corps", 0) == p.root);
  CHECK(tree.node(p.root).owner == 0);
  // Detached: removed from the decor scene, head of its own scene again.
  f.persos.detachFromScene(0);
  CHECK(f.persos.at(0).active == 1);
  CHECK(tree.find("Corps", 0) == -1);
  CHECK(tree.sceneTop(p.scene) == p.root);

  // Unloading the area frees the slot and the character.
  f.scenes.release(0);
  CHECK(f.scenes.persoSlotIds[0] == -1);
  CHECK_FALSE(f.persos.at(0).loaded());
}

TEST_CASE("Persos: a set scenario bit attaches the character on load") {
  PersoFixture f;
  REQUIRE(f.world.scenario().writeScenarioFlagBit(3, 1));
  f.load(10, 0);
  CHECK(f.persos.errors().empty());
  CHECK(f.persos.at(0).active == 2);
  CHECK(f.graph.entryNodes(0).find("Corps") == f.persos.at(0).root);
  // The player is never unloaded by releasing a scene.
  f.persos.activeSceneIndex = 0;
  f.scenes.release(0);
  CHECK(f.persos.at(0).loaded());
}

TEST_CASE("Persos: missing record, missing model, no free slot") {
  PersoFixture f;
  f.areas.areas[10].persos.clear();
  f.load(10, 0);
  CHECK_FALSE(f.persos.errors().empty());  // record not found
  CHECK_FALSE(f.persos.at(0).loaded());
  PersoFixture g;
  g.models.models.erase("TWO.3DO");
  g.load(10, 0);
  CHECK_FALSE(g.persos.errors().empty());
  CHECK_FALSE(g.persos.at(0).loaded());
  PersoFixture h;
  h.scenes.persoSlotIds.fill(5);
  h.load(10, 0);
  CHECK_FALSE(h.persos.errors().empty());
  CHECK(h.scenes.areaRecord(10)->spawns[0].slot == -1);
}

// Body animation: a "Hero" character whose bank gives a (0, 0, 1) local step every frame; key 0 is the start position.
TEST_CASE("Persos: body animation moves the character and its node") {
  PersoFixture f;
  f.load(10, 0);
  f.persos.unload(0);  // the test spawn is not the one we want: load "Hero" by hand
  REQUIRE(f.persos.load(0, "HERO.3DO", 0));
  f.persos.setPosition(0, {0, 0, 0}, 0);
  REQUIRE(f.persos.attach(0));
  Perso& hero = f.persos.at(0);

  auto bank = std::make_shared<formats::AnimBank>();
  bank->frameCount = 10;
  formats::AnimTrack track;
  track.trackId = 1;
  track.positionKeys.assign(11, formats::Vec3{0, 0, 1});
  track.positionKeys[0] = {10, 0, 5};
  track.rotationKeys.assign(11, formats::Quat{1, 0, 0, 0});
  bank->tracks = {track};

  formats::Scx scene;
  formats::ScxObject o;
  o.name = "OBJ";
  o.id = 1;
  o.loopCount = 1;
  o.nodeNames = {"Hero"};
  formats::ScxCommand step;
  step.code = 0x2000004;
  step.paramCount = 10;
  step.firstParam = 0;
  step.limit = 1;
  o.steps.push_back(step);
  scene.params = {0, 0, 0, std::bit_cast<uint32_t>(1.0f), 0, 0, 0, std::bit_cast<uint32_t>(10.0f), std::bit_cast<uint32_t>(20.0f), std::bit_cast<uint32_t>(30.0f)};
  scene.objects.push_back(std::move(o));
  scene.anims.resize(1);
  scene.animInfo.push_back({10, 1});
  scene.animBanks.push_back(bank);

  SceneGraphEffects effects;
  SceneScripts handlers(&effects);
  SceneGraph g(f.scx, &handlers);
  // The test graph only plays the script: effects look at the fixture's graph (its entries, its characters).
  effects.attach(f.graph);
  effects.attachPersos(f.persos);
  f.graph.currentScene = 10;
  formats::ScxObject& obj = scene.objects[0];
  g.reinit(scene, obj);
  CHECK(obj.nodeHandles == std::vector<int32_t>{hero.root});
  // First step: placed on bank key 0 + the start offset (cm x 0.39370078); frame 1 is played with no movement (interval (0, 1]: key 1).
  g.playScript(scene, obj, 1.0f);
  const float kCm = 0.39370078f;
  CHECK(std::fabs(hero.position[0] - (10 + 10 * kCm)) < 1e-3f);
  CHECK(std::fabs(hero.position[1] - (0 + 20 * kCm)) < 1e-3f);
  CHECK(std::fabs(hero.position[2] - (5 + 30 * kCm) - 1.0f) < 1e-3f);  // + key 1's step
  CHECK(hero.anim->time() == 1.0f);
  // Ten frames in all: the pass counts on the eleventh step, the character moved one step per frame.
  for (int i = 2; i <= 10; ++i) g.playScript(scene, obj, 1.0f);
  CHECK(std::fabs(hero.position[2] - (5 + 30 * kCm) - 10.0f) < 1e-3f);
  CHECK(std::fabs(f.graph.entryNodes(0).position(hero.root)[2] - hero.position[2]) < 1e-3f);
  g.playScript(scene, obj, 1.0f);
  CHECK(obj.layer == 0);
  CHECK(handlers.errors().empty());
}

// Sequence commands on the real decors: each game area loads with its 3DO decor (node tree) and its objects play their real sequences.
// Nodes named by moves and scales exist in the decor (the last of a name wins); body animations partly name characters, which the
// test does not all place in the scene.
TEST_CASE("Corpus: sequences move the nodes of the real decors") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto start = files.read("IAM/START");
  REQUIRE(start.ok());
  GameSceneSource source(files);
  GameScxSource scxSource(files);
  GameDecorSource decors(files);
  GamePersoModelSource persoModels(files);
  size_t persosLoaded = 0, persosAttached = 0, persosForced = 0, persoErrors = 0, rootMismatch = 0;
  std::map<std::string, size_t> persoErrorKinds;

  size_t areas = 0, objects = 0, completed = 0, failures = 0, moveCommands = 0, moveMissing = 0, scaleCommands = 0, scaleMissing = 0, bodyCommands = 0, bodyMissing = 0;
  size_t identityFirst = 0, identityLast = 0, paths = 0, missingDecor = 0;
  size_t dominant[4] = {0, 0, 0, 0}, nonUnit = 0;  // dominant component of each path's first key; keys whose norm is off 1
  size_t moved = 0, nonFinite = 0;
  std::map<std::string, size_t> errorKinds;
  std::set<std::string> missingMoves, missingBody;
  for (uint32_t id = 0; id < 259; ++id) {
    auto state = formats::ScenarioState::fromStartFile(start.value());
    REQUIRE(state.ok());
    World world(std::move(state.value()));
    TagVm vm(world);
    SceneGraphEffects effects;
    SceneScripts handlers(&effects);
    SceneGraph graph(scxSource, &handlers);
    effects.attach(graph);
    graph.setDecorSource(&decors);
    SceneSlots scenes(source, world.scenario(), vm, &graph);
    world.attachScenes(&scenes);
    PersoSystem persos(graph, scenes, world.scenario(), persoModels);
    graph.setPersoHooks(&persos);
    effects.attachPersos(persos);
    if (!world.scenario().getAreaScene(static_cast<int>(id)).ok()) continue;
    {
      auto record = source.area(id);
      REQUIRE(record.ok());
      if (!record.value()->effects.empty() && !files.resolve("SCPTDATA/" + record.value()->effects + ".SCX").ok()) continue;
    }
    if (auto e = scenes.loadArea(id, 0)) {
      ++failures;
      MESSAGE("area " << id << ": " << e->message);
      continue;
    }
    REQUIRE(scenes.loadSlotAsync(0).ok());
    ++areas;
    if (!graph.errors().empty()) {
      // Decors some areas name but the install lacks (or an empty name): unplayable areas.
      if (graph.errors().front().find("not found") != std::string::npos) {
        ++missingDecor;
      } else {
        ++failures;
        MESSAGE("area " << id << ": " << graph.errors().front());
      }
      continue;
    }
    for (int slot = 0; slot < PersoSystem::kCount; ++slot) {
      const Perso& p = persos.at(slot);
      if (!p.loaded()) continue;
      ++persosLoaded;
      if (p.active == 2) ++persosAttached;
      // The model root node is the `.3DO` top node (the one whose id is the root id).
      if (p.root - graph.entryNodes(p.homeEntry).sceneBase(p.scene) != p.model->topNode) ++rootMismatch;
    }
    // Assume every loaded character is attached to the scene (spawn scenario bits leave others out in the initial state).
    for (int slot = 0; slot < PersoSystem::kCount; ++slot) {
      if (persos.at(slot).active == 1) {
        persos.attach(slot);
        ++persosForced;
      }
    }
    for (const std::string& e : persos.errors()) ++persoErrorKinds[e.substr(0, 60)];
    persoErrors += persos.errors().size();
    if (!graph.entry(0).scene) continue;
    const SceneNodeTree& tree = graph.entryNodes(0);
    CHECK(tree.size() > 0);
    const formats::Scx& scene = *graph.entry(0).scene;
    for (const auto& file : *scene.pathFiles) {
      for (const formats::ScxPath& p : file) {
        ++paths;
        if (p.keys.empty()) continue;
        size_t best = 0;
        float norm = 0;
        for (size_t k = 0; k < 4; ++k) {
          norm += p.keys.front().rotation[k] * p.keys.front().rotation[k];
          if (std::fabs(p.keys.front().rotation[k]) > std::fabs(p.keys.front().rotation[best])) best = k;
        }
        ++dominant[best];
        if (std::fabs(norm - 1.0f) > 1e-3f) ++nonUnit;
        identityFirst += p.keys.front().rotation[0] == 1.0f && p.keys.front().rotation[1] == 0.0f;
        identityLast += p.keys.back().rotation[0] == 1.0f && p.keys.back().rotation[1] == 0.0f;
      }
    }
    for (const formats::ScxObject& o : scene.objects) {
      for (const formats::ScxCommand& step : o.steps) {
        for (const formats::ScxCommand* c = &step; c; c = c->next >= 0 ? &o.commands[static_cast<size_t>(c->next)] : nullptr) {
          const bool move = c->code == 0x3000008, scale = c->code >= 0x3000023 && c->code <= 0x3000025;
          const bool body = c->code == 0x2000004 || c->code == 0x200002A;
          if (!move && !scale && !body) continue;
          const std::string& name = o.nodeNames[scene.params[c->firstParam]];
          const bool found = tree.find(name) >= 0;
          (move ? moveCommands : scale ? scaleCommands : bodyCommands) += 1;
          if (!found) {
            (move ? moveMissing : scale ? scaleMissing : bodyMissing) += 1;
            if (move || scale) missingMoves.insert(std::to_string(id) + ":" + name);
            if (body) missingBody.insert(std::to_string(id) + ":" + name);
          }
        }
      }
    }
    std::vector<int> fired;
    graph.transitionScene = [&](int slot) { fired.push_back(slot); };
    std::vector<int16_t> ids;
    for (const formats::ScxObject& o : scene.objects) ids.push_back(o.id);
    std::vector<formats::Vec3> before;
    for (size_t i = 0; i < tree.size(); ++i) before.push_back(tree.node(static_cast<int>(i)).position);
    for (int16_t objectId : ids) {
      ++objects;
      formats::ScxObject* o = nullptr;
      for (formats::ScxObject& x : graph.entryScene(0)->objects) {
        if (x.id == objectId) o = &x;
      }
      REQUIRE(o != nullptr);
      if (o->loopCount == -1 || o->steps.empty()) continue;
      fired.clear();
      graph.activateSceneObject(objectId, static_cast<int32_t>(id), 0, 1);
      const size_t errorsBefore = handlers.errors().size();
      for (int frame = 0; frame < 20000 && fired.empty() && handlers.errors().size() == errorsBefore; ++frame) graph.update(1.0f);
      if (!fired.empty()) ++completed;
    }
    for (size_t i = 0; i < tree.size(); ++i) {
      const SceneNode& n = tree.node(static_cast<int>(i));
      for (size_t k = 0; k < 3; ++k) {
        if (!std::isfinite(n.position[k]) || !std::isfinite(n.offset[k]) || !std::isfinite(n.scale[k])) ++nonFinite;
      }
      for (float v : n.localRotation) {
        if (!std::isfinite(v)) ++nonFinite;
      }
      if (n.position != before[i] || (n.flags & kNodeRotationSetFlag)) ++moved;
    }
    for (const std::string& e : handlers.errors()) {
      const size_t at = e.find("command 0x");
      ++errorKinds[at == std::string::npos ? e.substr(0, 40) : e.substr(at, 22) + e.substr(e.find(": ", at) + 2, 28)];
    }
  }
  std::string kinds;
  for (const auto& [k, n] : errorKinds) kinds += "\n  " + std::to_string(n) + " × " + k;
  std::string miss, missB;
  for (const std::string& m : missingBody) missB += " " + m;
  for (const std::string& m : missingMoves) miss += " " + m;
  for (const auto& [k, n] : persoErrorKinds) kinds += "\n  perso " + std::to_string(n) + " × " + k;
  MESSAGE(areas << " areas, " << objects << " objects, " << completed << " scripts completed; " << moveCommands << " moves ("
                << moveMissing << " on a missing node), " << scaleCommands << " scales (" << scaleMissing << " missing), " << bodyCommands
                << " body animations (" << bodyMissing << " on a missing node); " << paths << " paths, " << identityFirst << " starting and "
                << identityLast << " ending with the neutral rotation (w = 1); " << moved << " nodes moved, " << nonFinite
                << " non-finite values; " << persosLoaded << " characters loaded (" << persosAttached << " attached to the scene, " << persosForced
                << " more attached for the test), " << rootMismatch << " model roots differing from the top node, " << persoErrors
                << " character errors; " << missingDecor << " missing decors; dominant component of the first key w/x/y/z: " << dominant[0]
                << "/" << dominant[1] << "/" << dominant[2] << "/" << dominant[3] << ", " << nonUnit << " non-unit quaternions" << kinds
                << "\nnodes missing for moves / scales:" << miss << "\nnodes missing for body animations:" << missB);
  CHECK(nonFinite == 0);
  CHECK(failures == 0);
  CHECK(missingDecor == 4);  // areas 29, 120, 182 (empty name) and 228
  // 145 moves name nodes no mesh of the install contains (areas 137, 145, 146, 156, 157, 163, 168, 172 to 174, 181, 183,
  // 1, 35, 41, 64, 75 to 77: stale areas, the original then reads a null handle); scales have none.
  CHECK(moveMissing == 98);  // 145 without characters, 109 with those the starting scenario attaches, 98 with all
  CHECK(scaleMissing == 0);
  CHECK(bodyMissing == 886);  // 1135 with only attached characters; left are the player ("UBassin") and characters loaded by other paths
}

// The `AAPKAYL` patch (end of `Parse3DOScene`): with a nonzero display mode, the twenty named nodes of this decor (and their subtrees)
// are hidden (bit 0x2); with mode 0, none.
TEST_CASE("Corpus: the AAPKAYL decor hides its twenty nodes outside mode 0") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto start = files.read("IAM/START");
  REQUIRE(start.ok());
  GameSceneSource source(files);
  GameScxSource scxSource(files);
  GameDecorSource decors(files);

  int areaId = -1;
  for (uint32_t id = 0; id < 259 && areaId < 0; ++id) {
    auto record = source.area(id);
    if (!record.ok()) continue;
    std::string decor = record.value()->decor;
    std::transform(decor.begin(), decor.end(), decor.begin(), ::tolower);
    if (decor == "aapkayl") areaId = static_cast<int>(id);
  }
  REQUIRE(areaId >= 0);

  for (const uint32_t mode : {0u, 1u, 2u}) {
    auto state = formats::ScenarioState::fromStartFile(start.value());
    REQUIRE(state.ok());
    World world(std::move(state.value()));
    TagVm vm(world);
    SceneGraphEffects effects;
    SceneScripts handlers(&effects);
    SceneGraph graph(scxSource, &handlers);
    effects.attach(graph);
    graph.setDecorSource(&decors);
    graph.setDisplayMode(mode);
    SceneSlots scenes(source, world.scenario(), vm, &graph);
    world.attachScenes(&scenes);
    REQUIRE_FALSE(scenes.loadArea(static_cast<uint32_t>(areaId), 0).has_value());
    REQUIRE(scenes.loadSlotAsync(0).ok());

    int entry = -1;
    for (int i = 0; i < 2; ++i) {
      if (graph.entry(i).areaId == static_cast<uint32_t>(areaId) && graph.entry(i).hasNodes) entry = i;
    }
    REQUIRE(entry >= 0);
    const SceneNodeTree& tree = graph.entry(entry).nodes;
    const auto decor = decors.decor("AAPKAYL.3DO");
    REQUIRE(decor.ok());
    const std::vector<int> named = formats::aapkaylHiddenNodes(*decor.value());
    CHECK(named.size() == 20);
    size_t hidden = 0;
    for (size_t i = 0; i < tree.size(); ++i) hidden += (tree.node(static_cast<int>(i)).flags & 2u) != 0;
    if (mode == 0) {
      CHECK(hidden == 0);
    } else {
      CHECK(hidden >= named.size());  // the named nodes and their descendants
      for (const int node : named) CHECK((tree.node(node).flags & 2u) != 0);
    }
  }
}
