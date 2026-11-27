#include <doctest/doctest.h>

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/scene_effects.h"
#include "formats/scx.h"
#include "game/effect_sprites.h"
#include "game/effect_system.h"
#include "vortex_golden.h"

using namespace omikron;
using namespace omikron::game;

namespace {

const char* gameDir() { return std::getenv("OMIKRON_GAME_DIR"); }

}  // namespace

TEST_CASE("Scene effects: Grid.sfx has its slots, paths and node groups") {
  if (!gameDir()) {
    MESSAGE("OMIKRON_GAME_DIR not set: installed effect file skipped");
    return;
  }
  GameFiles files(gameDir());
  auto bytes = files.read("SCPTDATA/grid.sfx");
  REQUIRE(bytes.ok());
  auto parsed = formats::parseSceneEffects(bytes.value());
  REQUIRE(parsed.ok());
  const formats::SceneEffects& fx = parsed.value();
  REQUIRE(fx.slots.size() == 10);
  CHECK(fx.slots[0].name == "part01");
  CHECK(fx.slots[0].spriteId == 9);
  CHECK(fx.slots[0].flags == 0x1050);
  CHECK(fx.slots[0].direction[0] == 19.0f);
  CHECK(fx.slots[0].lifetime == 35.0f);
  CHECK(fx.slots[0].count == 2);
  CHECK(fx.slots[0].blend == 4);
  CHECK(fx.slots[7].name == "fxtun1");
  CHECK(fx.slots[7].count == 3);
  REQUIRE(fx.paths.size() == 11);
  CHECK(fx.paths[3].parentType == 1);
  CHECK(fx.paths[3].effect == 4);
  CHECK(fx.paths[6].objectId == 20);
  REQUIRE(fx.groups.size() == 5);
  CHECK(fx.groups[1].nodes.size() == 27);
  CHECK(fx.groups[2].nodes[0].effect == 7);
}

TEST_CASE("Scene effects: all 67 installed .sfx files parse to the last byte") {
  if (!gameDir()) {
    MESSAGE("OMIKRON_GAME_DIR not set: installed effect files skipped");
    return;
  }
  GameFiles files(gameDir());
  auto names = files.list("SCPTDATA");
  REQUIRE(names.ok());
  size_t count = 0;
  for (const std::string& name : names.value()) {
    if (name.size() < 4 || (name.substr(name.size() - 4) != ".sfx" && name.substr(name.size() - 4) != ".SFX" && name.substr(name.size() - 4) != ".Sfx")) continue;
    auto bytes = files.read("SCPTDATA/" + name);
    REQUIRE(bytes.ok());
    auto parsed = formats::parseSceneEffects(bytes.value());
    CHECK_MESSAGE(parsed.ok(), name);
    ++count;
  }
  CHECK(count >= 60);
}

// The save-load vortex: the GRID scene is loaded from frame 1 (paths 0 to 3 emit from the start) and object 20 starts at frame
// 217 (paths 6 to 9, then 10 twenty-two frames later). The effect functions' `rand()` calls, served from the recorded data, must
// come in the same order and from the same callers, frame by frame.
TEST_CASE("Scene effects: the vortex draws rand() like the original (frames 1 to 344)") {
  if (!gameDir()) {
    MESSAGE("OMIKRON_GAME_DIR not set: vortex skipped");
    return;
  }
  if (!vortexgolden::present()) {
    MESSAGE("no recording of the original's vortex: skipped");
    return;
  }
  GameFiles files(gameDir());
  auto fxBytes = files.read("SCPTDATA/grid.sfx");
  REQUIRE(fxBytes.ok());
  auto fx = formats::parseSceneEffects(fxBytes.value());
  REQUIRE(fx.ok());
  auto scxBytes = files.read("SCPTDATA/Grid.SCX");
  REQUIRE(scxBytes.ok());
  auto scx = formats::parseScx(scxBytes.value());
  REQUIRE(scx.ok());
  auto sprites = loadScxSprites(files, "Grid.SCX", scx.value());
  REQUIRE(sprites.ok());
  REQUIRE(sprites.value().size() == 4);
  CHECK(sprites.value()[0].type == 9);
  CHECK(sprites.value()[0].model->quads.size() >= 1);
  const vortexgolden::Golden golden = vortexgolden::load();
  REQUIRE(!golden.rands.empty());

  EffectSystem effects;
  uint32_t frame = 0;
  size_t next = 0, mismatches = 0, missing = 0, unused = 0;
  uint32_t firstBad = 0;
  effects.random.fn = [&](uint32_t caller) -> int {
    const auto it = golden.rands.find(frame);
    if (it == golden.rands.end() || next >= it->second.size()) {
      ++missing;
      if (!firstBad) firstBad = frame;
      return 0;
    }
    const vortexgolden::Golden::Rand r = it->second[next++];
    if (r.caller != caller) {
      ++mismatches;
      if (!firstBad) firstBad = frame;
    }
    return r.value;
  };
  REQUIRE(effects.load(118, std::make_shared<const formats::SceneEffects>(std::move(fx.value())), std::move(sprites.value())));
  for (frame = 1; frame <= 344; ++frame) {  // at frame 345 the vortex scene is replaced (area 237)
    next = 0;
    if (frame == 217) effects.activateObjectPaths(20);  // `ActivateSceneObjectById(20)`: object "Wait5sec" starts
    effects.update(1.0f);
    const auto it = golden.rands.find(frame);
    const size_t expected = it == golden.rands.end() ? 0 : it->second.size();
    if (next < expected) {
      unused += expected - next;
      if (!firstBad) firstBad = frame;
    }
  }
  CHECK_MESSAGE(mismatches == 0, mismatches, " caller mismatches (first at frame ", firstBad, ")");
  CHECK_MESSAGE(missing == 0, missing, " draws missing from the trace (first at frame ", firstBad, ")");
  CHECK_MESSAGE(unused == 0, unused, " trace draws never requested (first at frame ", firstBad, ")");
  for (const std::string& e : effects.errors()) MESSAGE(e);
}

namespace {

// A sprite model: one 4-vertex quad (0 and 2 opposite), untextured.
std::shared_ptr<const formats::ThreeDoModel> quadModel() {
  auto m = std::make_shared<formats::ThreeDoModel>();
  for (int i = 0; i < 4; ++i) {
    formats::Vertex v;
    v.x = (i == 0 || i == 3) ? -1.0f : 1.0f;
    v.y = (i < 2) ? -1.0f : 1.0f;
    m->vertices.push_back(v);
  }
  formats::Quad q;
  q.v[0] = 0;
  q.v[1] = 1;
  q.v[2] = 2;
  q.v[3] = 3;
  q.texture = formats::kNoTexture;
  m->quads.push_back(q);
  return m;
}

// A synthetic effect file: one slot (`id` 1: a type-9 sprite, `count` particles living `life` frames, flags 0x10 for a start
// rotation), a group of two nodes in a straight line and a path running it `passes` times while emitting the slot.
std::shared_ptr<const formats::SceneEffects> syntheticEffects(int16_t count, float life, int passes, int objectSet = 1, int objectId = -1) {
  auto fx = std::make_shared<formats::SceneEffects>();
  formats::SfxSlot slot;
  slot.id = 1;
  slot.soundId = 0xFFFF;
  slot.spriteId = 9;
  slot.flags = 0x10;
  slot.lifetime = life;
  slot.count = count;
  slot.size = 2.0f;
  slot.colorStart = slot.colorEnd = 0x00102030;
  slot.blend = 4;
  fx->slots.push_back(slot);
  formats::SfxNodeGroup group;
  group.id = 0;
  for (int i = 0; i < 2; ++i) {
    formats::SfxNode node;
    node.index = i;
    node.position = {static_cast<float>(i * 10), 0, 0};
    node.duration = 3.0f;
    group.nodes.push_back(node);
  }
  fx->groups.push_back(group);
  formats::SfxPath path;
  path.id = 7;
  path.objectSet = objectSet;
  path.objectId = objectId;
  path.groupId = 0;
  path.effect = 1;
  path.maxPasses = passes;
  path.pass = 1;
  fx->paths.push_back(path);
  return fx;
}

EffectSystem::SpriteList oneSprite() {
  EffectSpriteModel s;
  s.type = 9;
  s.model = quadModel();
  return {s};
}

}  // namespace

TEST_CASE("Scene effects: an initially active path spawns its slot's particles, which live lifetime + 1 frames") {
  EffectSystem fx;
  int calls = 0;
  fx.random.fn = [&](uint32_t) { return ++calls; };
  REQUIRE(fx.load(5, syntheticEffects(2, 3.0f, 999), oneSprite()));
  CHECK(fx.activeBank() == 1);
  fx.update(1.0f);
  CHECK(fx.particleCount() == 2);
  CHECK(fx.emitterCount() == 0);  // both timers expired on the same frame
  CHECK(fx.spriteCount(5) == 2);
  const auto sprites = fx.spritesOf(5);
  REQUIRE(sprites.size() == 2);
  CHECK(sprites[0]->scaleX == 2.0f);
  CHECK(sprites[0]->blend == 4);
  CHECK(sprites[0]->alpha == 0.5f);  // start opacity without flag 2
  CHECK(sprites[0]->color == 0x102030u);
  CHECK(sprites[0]->frame == 0);
  for (int i = 0; i < 3; ++i) fx.update(1.0f);
  CHECK(fx.spriteCount(5) == 8);  // 2 new per frame, the first 4 frames are still alive (age 0 to 3)
  fx.update(1.0f);
  CHECK(fx.spriteCount(5) == 8);  // the first pair (age 4 > 3) is removed, the new one enters
  CHECK(fx.particleCount() == 8);
  CHECK(fx.spritePoolUsed() == 8);
  fx.unload(5);
  CHECK(fx.particleCount() == 0);
  CHECK(fx.spritePoolUsed() == 0);
  CHECK_FALSE(fx.loaded(5));
}

TEST_CASE("Scene effects: an object-bound path waits for its object; a non-zero display mode blocks scene activations") {
  {
    EffectSystem fx;
    REQUIRE(fx.load(5, syntheticEffects(1, 2.0f, 999, 0, 20), oneSprite()));
    fx.update(1.0f);
    CHECK(fx.particleCount() == 0);
    fx.activateObjectPaths(21);  // another object
    fx.update(1.0f);
    CHECK(fx.particleCount() == 0);
    fx.activateObjectPaths(20);
    fx.update(1.0f);
    CHECK(fx.particleCount() == 1);
  }
  {
    EffectSystem fx;
    REQUIRE(fx.load(5, syntheticEffects(1, 2.0f, 999), oneSprite(), 1));
    fx.update(1.0f);
    CHECK(fx.particleCount() == 0);  // `BuildSceneSoundEmitters` returns before activating paths when the display mode is not 0
    fx.setPathActive(7, true);       // `EnableTagPath`
    fx.update(1.0f);
    CHECK(fx.particleCount() == 1);
    fx.setPathActive(7, false);
    fx.update(1.0f);
    CHECK(fx.particleCount() == 1);  // no new particle; the existing one ages
  }
}

TEST_CASE("Scene effects: a two-pass path stops after the second; time restarts at 0 each pass") {
  EffectSystem fx;
  fx.random.fn = [](uint32_t) { return 0; };
  REQUIRE(fx.load(5, syntheticEffects(1, 100.0f, 2), oneSprite()));
  // The group lasts 3 frames (sum except the last node): pass 1 emits on frames 1 to 3 (time reaches 3 on the third step: pass 2,
  // time reset to 0), pass 2 on frames 4 to 6; on the sixth step the passes are used up and the path stops.
  size_t emitted = 0;
  for (int frame = 0; frame < 12; ++frame) {
    fx.update(1.0f);
    emitted = fx.particleCount();
  }
  const auto paths = fx.paths(5);
  REQUIRE(paths.size() == 1);
  CHECK_FALSE(paths[0].active);
  CHECK(paths[0].pass == 2);
  CHECK(emitted == 6);  // 3 + 3 emissions
}

TEST_CASE("Scene effects: path position interpolates the nodes over time") {
  EffectSystem fx;
  fx.random.fn = [](uint32_t) { return 0; };
  REQUIRE(fx.load(5, syntheticEffects(1, 100.0f, 999), oneSprite()));
  fx.update(1.0f);  // time 0 when the position is sampled: the first node
  auto paths = fx.paths(5);
  REQUIRE(paths.size() == 1);
  CHECK(paths[0].position[0] == doctest::Approx(0.0f));
  fx.update(1.0f);  // time 1 of 3: one third of the segment
  paths = fx.paths(5);
  CHECK(paths[0].position[0] == doctest::Approx(10.0f / 3.0f));
  fx.update(1.0f);
  paths = fx.paths(5);
  CHECK(paths[0].position[0] == doctest::Approx(20.0f / 3.0f));
}

// `BuildSceneSoundEmitters` (object part) and `UpdateObjectProximitySounds`: a scene object with flag 0x40000000 gets the 0x10-byte
// entry keyed by its first four letters; the emitter fires when elapsed time reaches the period, while the object is in camera range.
TEST_CASE("Scene effects: scene object emitters (BuildSceneSoundEmitters, UpdateObjectProximitySounds)") {
  auto fx = std::make_shared<formats::SceneEffects>();
  formats::SfxSlot slot;
  slot.id = 5;
  slot.spriteId = -1;  // no particle: only emitters are checked
  slot.soundId = -1;
  fx->slots.push_back(slot);
  const uint32_t key = 'T' | ('O' << 8) | ('R' << 16) | ('C' << 24);
  fx->soundEmitters.push_back({5, key, 100.0f, 4.0f});      // 4-frame period
  fx->soundEmitters.push_back({0, 0x44434241u, 50.0f, 0});  // zero slot id: ignored
  fx->soundEmitters.push_back({9, 0x44434241u, 50.0f, 0});  // unknown slot: ignored

  EffectSystem system;
  std::vector<uint32_t> callers;
  system.random.fn = [&](uint32_t caller) {
    callers.push_back(caller);
    return 7;  // 7 % 4 = 3
  };
  std::array<float, 3> position = {10, 0, 0};
  system.objectPosition = [&](uint32_t, int object, std::array<float, 3>& out) {
    if (object != 1) return false;
    out = position;
    return true;
  };
  std::array<float, 3> camera = {0, 0, 0};
  system.listener = [&](std::array<float, 3>& p, float& far) {
    p = camera;
    far = 100.0f;
    return true;
  };
  // object 0: no flag; object 1: flag and matching key; object 2: flag, other key; object 3: flag and the ignored entries' key
  const std::vector<EffectSystem::SceneObjectKey> objects = {{key, false}, {key, true}, {0x55555555u, true}, {0x44434241u, true}};
  REQUIRE(system.load(7, fx, {}, 0, objects));
  REQUIRE(system.objectEmitters(7).size() == 1);
  const auto built = system.objectEmitters(7)[0];
  CHECK(built.slotId == 5);
  CHECK(built.object == 1);
  CHECK(built.timer == 100.0f);
  CHECK(built.repeat == 4.0f);
  CHECK(built.elapsed == 3.0f);  // rand() % ftol(repeat)
  REQUIRE(callers.size() == 1);
  CHECK(callers[0] == EffectSystem::kRandOffset);

  system.updateObjectEmitters(1.0f);  // elapsed 3 < 4: does not fire yet
  CHECK(system.emitterCount() == 0);
  CHECK(system.objectEmitters(7)[0].elapsed == 4.0f);
  CHECK(system.objectEmitters(7)[0].timer == 99.0f);
  system.updateObjectEmitters(1.0f);  // 4 >= 4: fires
  CHECK(system.emitterCount() == 1);
  CHECK(system.objectEmitters(7)[0].elapsed == 0.0f);
  system.updateEmitters(1.0f);  // the effect emitter (no particle, no sound) is released
  CHECK(system.emitterCount() == 0);

  // Out of range (100 units here, object at 150): fires without spawning anything
  position = {150, 0, 0};
  for (int i = 0; i < 5; ++i) system.updateObjectEmitters(1.0f);
  CHECK(system.emitterCount() == 0);
  position = {99, 0, 0};
  for (int i = 0; i < 5; ++i) system.updateObjectEmitters(1.0f);
  CHECK(system.emitterCount() >= 1);

  // Without a camera nothing moves
  system.listener = [](std::array<float, 3>&, float&) { return false; };
  const float timer = system.objectEmitters(7)[0].timer;
  system.updateObjectEmitters(1.0f);
  CHECK(system.objectEmitters(7)[0].timer == timer);

  // Unloading the scene releases its emitters
  system.unload(7);
  CHECK(system.objectEmitters(7).empty());
}

// Animation effect records (`LoadEffectFile`): active records of the game's `.sfx` files name animations of the same-named scripted
// scene (the 16-bit editor number `FindSoundEntryById` compares), which is how `load` gives them an effect block. A few name an
// animation removed from the SCX (`impasse`, `ACSvent`, `Atoit`, `mahaleel`): `FindSoundEntryById` returns 0 and the record is unused.
TEST_CASE("Scene effects: animation effect records of the game .sfx files name animations of their SCX") {
  if (!gameDir()) {
    MESSAGE("OMIKRON_GAME_DIR not set: installed effect files skipped");
    return;
  }
  GameFiles files(gameDir());
  auto names = files.list("SCPTDATA");
  REQUIRE(names.ok());
  size_t checked = 0, records = 0, matched = 0;
  for (const std::string& name : names.value()) {
    if (name.size() < 4) continue;
    std::string ext = name.substr(name.size() - 4);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext != ".sfx") continue;
    auto bytes = files.read("SCPTDATA/" + name);
    REQUIRE(bytes.ok());
    auto parsed = formats::parseSceneEffects(bytes.value());
    REQUIRE(parsed.ok());
    if (parsed.value().animRecords.empty()) continue;
    auto scxBytes = files.read("SCPTDATA/" + name.substr(0, name.size() - 3) + "scx");
    if (!scxBytes.ok()) scxBytes = files.read("SCPTDATA/" + name.substr(0, name.size() - 3) + "SCX");
    if (!scxBytes.ok()) {
      MESSAGE(name << ": no SCX with the same name");
      continue;
    }
    auto scx = formats::parseScx(scxBytes.value());
    REQUIRE(scx.ok());
    ++checked;
    for (const formats::SfxAnimRecord& r : parsed.value().animRecords) {
      if ((r.flags & 0x80) == 0) continue;
      ++records;
      bool found = false;
      for (const formats::ScxAnim& a : scx.value().anims) found = found || static_cast<int16_t>(a.editorNumber & 0xFFFF) == r.animationId;
      if (found) ++matched;
      else MESSAGE(name << ": animation " << r.animationId << " of record " << r.id << " is not in the SCX");
    }
  }
  CHECK(checked >= 8);
  CHECK(records >= 60);
  CHECK(matched * 5 >= records * 4);  // at least 80% of active records find their animation
}

// `UpdateObjectSfxEffects`: two channels per animation. The first spawns its effect on every frame of [5, 8] when its flag (8)
// is set, at the node position, which the command moves frame by frame; the second only follows.
TEST_CASE("Scene effects: UpdateObjectSfxEffects (two channels per animation)") {
  auto fx = std::make_shared<formats::SceneEffects>();
  formats::SfxSlot slot;
  slot.id = 3;
  slot.spriteId = -1;
  slot.soundId = -1;
  fx->slots.push_back(slot);
  formats::SfxAnimRecord record;
  record.id = 0x10001;
  record.animationId = 40;
  record.flags = 0x88;  // active, first effect on every frame
  record.effect1 = 3;
  record.start1 = 5;
  record.end1 = 8;
  record.handle1 = 2;  // track node 1
  record.effect2 = 3;
  record.start2 = 0;
  record.end2 = 100;
  record.handle2 = 0;  // 0: track node 0
  fx->animRecords.push_back(record);
  fx->animationRecords = 1;
  fx->animRecords.push_back({});  // inactive: never bound
  fx->animationRecords = 2;

  EffectSystem system;
  REQUIRE(system.load(9, fx, {}, 0, {}, {10, 40, 41}));
  std::vector<int> located;
  EffectSystem::ObjectSfxContext context;
  context.frameCount = 20;
  context.dt = 1.0f;
  context.offset = {1, 0, 0};
  context.locate = [&](int handle, std::array<float, 3>& p) {
    located.push_back(handle);
    p = {10, 20, 30};
    return handle == 7 ? 0 : 1;
  };

  CHECK(system.updateObjectSfx(9, 0, context));  // animation 0 has no block: nothing
  CHECK(located.empty());
  // frames 0 to 4: the first channel follows (time < 5), so does the second; no emitter
  for (int i = 0; i < 5; ++i) CHECK(system.updateObjectSfx(9, 1, context));
  CHECK(system.emitterCount() == 0);
  // the first channel started at node 1 (handle 2 - 1) and the second at node 0: both positions are read every frame
  CHECK(located.front() == 1);
  size_t spawned = 0;
  for (int t = 5; t <= 9; ++t) {
    CHECK(system.updateObjectSfx(9, 1, context));
    spawned += system.emitterCount();
    system.updateEmitters(1.0f);  // emitters without particle or sound are released
  }
  CHECK(spawned == 4);  // times 5, 6, 7 and 8 of [5, 8]; not 9
  // a missing node is a script error
  context.locate = [](int, std::array<float, 3>&) { return 0; };
  CHECK_FALSE(system.updateObjectSfx(9, 1, context));
  CHECK_FALSE(system.errors().empty());
  // the end of the animation stops the channels
  context.locate = [](int, std::array<float, 3>& p) {
    p = {0, 0, 0};
    return 1;
  };
  context.frameCount = 3;
  CHECK(system.updateObjectSfx(9, 1, context));
  system.unload(9);
  CHECK(system.updateObjectSfx(9, 1, context));  // no block anymore
}

// The global bank (`shoot2.sfx`, index 0): the five shot entry points. Three of them (`SpawnEffectById`,
// `SpawnEffectByDescriptorPointer`, `EmitProjectileTrailEffect`) compare their loop index with the ADDRESS of the slot counter
// (`CMP EAX,0x536b90`), not its value: a missing id spawns the cell after the table. `TriggerProjectileImpactEffect` and
// `SpawnEffectAtScenePosition` check that the slot exists.
TEST_CASE("Scene effects: global bank (shoot2.sfx), its entry points and the cell after the table") {
  auto fx = std::make_shared<formats::SceneEffects>();
  formats::SfxSlot visible;
  visible.id = 1;
  visible.soundId = -1;
  visible.spriteId = 9;
  visible.lifetime = 5.0f;
  visible.count = 2;
  visible.size = 2.0f;
  visible.direction = {0, 0, 0};
  fx->slots.push_back(visible);
  formats::SfxSlot moving = visible;
  moving.id = 3;
  moving.count = 1;
  moving.direction = {5, 0, 0};  // particle speed: 5
  fx->slots.push_back(moving);
  fx->overflowSlot.id = 0;
  fx->overflowSlot.spriteId = -1;  // the cell after: no sprite

  EffectSystem system;
  system.random.fn = [](uint32_t) { return 0; };
  system.activeScene = [](uint32_t& area) {
    area = 7;
    return true;
  };
  const std::array<float, 3> where = {100, 200, 300};
  formats::EffectDescriptor weapon;
  weapon.spawnId = 1;
  weapon.trailId = 99;   // missing: the original spawns the cell after
  weapon.impactId = 99;  // missing: this one stops

  // Nothing spawns without a loaded bank.
  CHECK_FALSE(system.globalLoaded());
  CHECK_FALSE(system.spawnById(1, where, nullptr, 0));
  CHECK_FALSE(system.spawnByDescriptor(&weapon, where, nullptr, 0));
  CHECK_FALSE(system.spawnAtScenePosition(1, where, 0));
  CHECK(system.emitterCount() == 0);

  system.loadGlobal(fx, oneSprite());
  CHECK(system.globalLoaded());
  CHECK(system.spawnById(1, where, nullptr, 0));
  CHECK(system.emitterCount() == 1);
  system.updateEmitters(1.0f);  // both timers expired: two particles, sprites bound to the active scene
  CHECK(system.particleCount() == 2);
  CHECK(system.spriteCount(7) == 2);
  CHECK(system.emitterCount() == 0);

  // Missing id: the cell after the table is used (SpawnEffectById, descriptor, trail); impact and scene position check.
  CHECK(system.spawnById(0x5d, where, nullptr, 1));
  CHECK(system.emitterCount() == 1);
  CHECK(system.emitTrail(&weapon, where, nullptr));
  CHECK(system.emitterCount() == 2);
  CHECK_FALSE(system.triggerImpact(&weapon, where, nullptr));
  CHECK_FALSE(system.spawnAtScenePosition(0x5d, where, 0));
  CHECK_FALSE(system.spawnAtScenePosition(0, where, 0));
  CHECK(system.emitterCount() == 2);
  // A null descriptor or one without the requested id does nothing.
  CHECK_FALSE(system.spawnByDescriptor(nullptr, where, nullptr, 0));
  formats::EffectDescriptor blank;
  CHECK_FALSE(system.emitTrail(&blank, where, nullptr));
  CHECK_FALSE(system.triggerImpact(&blank, where, nullptr));
  CHECK_FALSE(system.spawnByDescriptor(&blank, where, nullptr, 0));
  weapon.impactId = 3;
  CHECK(system.triggerImpact(&weapon, where, nullptr));
  CHECK(system.spawnAtScenePosition(3, where, 0x1ff));
  system.updateEmitters(1.0f);
  CHECK(system.emitterCount() == 0);

  // The projectile matrix orients the emitter: the impact particle leaves in another direction, at the same speed.
  const auto travel = [&](const Mat3* matrix) {
    system.unloadGlobal();
    system.loadGlobal(fx, oneSprite());
    REQUIRE(system.spawnById(3, where, matrix, 0));
    system.updateEmitters(1.0f);
    const auto sprites = system.spritesOf(7);
    REQUIRE(sprites.size() == 1);
    return std::array<float, 3>{sprites[0]->position[0] - where[0], sprites[0]->position[1] - where[1], sprites[0]->position[2] - where[2]};
  };
  const std::array<float, 3> straight = travel(nullptr);
  const Mat3 quarterTurn = {0, 0, 1, 0, 1, 0, -1, 0, 0};
  const std::array<float, 3> turned = travel(&quarterTurn);
  const auto norm = [](const std::array<float, 3>& v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
  CHECK(norm(straight) == doctest::Approx(5.0f).epsilon(1e-4));
  CHECK(norm(turned) == doctest::Approx(5.0f).epsilon(1e-4));
  CHECK((std::fabs(straight[0] - turned[0]) > 1.0f || std::fabs(straight[2] - turned[2]) > 1.0f));

  // `ReleaseEffectFile`: the bank's emitters and all particles go away with the file.
  REQUIRE(system.spawnById(1, where, nullptr, 0));
  system.unloadGlobal();
  CHECK_FALSE(system.globalLoaded());
  CHECK(system.emitterCount() == 0);
  CHECK(system.particleCount() == 0);
  CHECK(system.spritePoolUsed() == 0);
  // Without an active scene, `InstantiateEffectInSlot` searches the global bank and checks the id.
  system.loadGlobal(fx, oneSprite());
  CHECK(system.instantiate(1, where, 0x100));
  CHECK_FALSE(system.instantiate(0x5d, where, 0));
}

// The cell after the `shoot2.sfx` table (`SceneEffects::overflowSlot`), spawned by `SpawnEffectById(0x5d)` from
// `ApplyPersoAreaDamage` and `UpdateProjectiles`: 12 file bytes (the three zero counters of the next tables: id, sound, sprite),
// then the heap after the buffer (`LoadFileToMemory` mallocs the exact file size, 3948 bytes). The heap varies between runs: with
// flag 0x40 (three draws 0x46E429/45/61 per impact) and a particle delay (+0x28) such as 0x5811FAD3, the emitters never die (sound
// timer -1: parameter 4 is 1) and fill the 100-entry table. Deviation: the engine pads with zeros by default;
// `EffectSystem::globalOverflowHeap` replays an observed heap.
TEST_CASE("Scene effects: the cell after the shoot2.sfx table, zeros by default or an observed heap") {
  if (gameDir()) {
    GameFiles files(gameDir());
    auto bytes = files.read("SCPTDATA/shoot2.sfx");
    REQUIRE(bytes.ok());
    auto parsed = formats::parseSceneEffects(bytes.value());
    REQUIRE(parsed.ok());
    const formats::SceneEffects& real = parsed.value();
    CHECK(real.slots.size() == 42);
    CHECK(real.overflowFileBytes == 12);
    for (const formats::SfxSlot& slot : real.slots) CHECK(slot.id != 0x5d);
    CHECK(real.overflowSlot.id == 0);
    CHECK(real.overflowSlot.soundId == 0);
    CHECK(real.overflowSlot.spriteId == 0);
    CHECK(real.overflowSlot.flags == 0);
    CHECK(real.overflowSlot.spawnDelay == 0.0f);
  } else {
    MESSAGE("OMIKRON_GAME_DIR not set: installed shoot2.sfx skipped");
  }

  auto fx = std::make_shared<formats::SceneEffects>();
  formats::SfxSlot one;
  one.id = 1;
  fx->slots.push_back(one);
  fx->overflowFileBytes = 12;  // like shoot2.sfx
  fx->overflowSlot = formats::parseSfxSlot(fx->overflowBytes.data());
  const std::array<float, 3> where = {32518.4f, 1004.5f, -2487.2f};

  std::vector<uint32_t> callers;
  EffectSystem system;
  system.random.fn = [&](uint32_t caller) {
    callers.push_back(caller);
    return 0x4000;
  };

  // Default: the cell is zero; the emitter draws nothing, spawns no particle and goes away on the next update.
  system.loadGlobal(fx, oneSprite());
  CHECK(system.spawnById(0x5d, where, nullptr, 1));
  CHECK(callers.empty());
  CHECK(system.emitterCount() == 1);
  system.updateEmitters(1.0f);
  CHECK(system.emitterCount() == 0);
  CHECK(system.particleCount() == 0);

  // Observed heap: +0xC (first heap byte) holds 0x40, +0x28 (heap byte 0x1C) is 0x5811FAD3 (6.4e14).
  std::array<uint8_t, 0x50> heap{};
  heap[0] = 0x40;
  heap[0x1C] = 0xD3;
  heap[0x1D] = 0xFA;
  heap[0x1E] = 0x11;
  heap[0x1F] = 0x58;
  system.unloadGlobal();
  system.globalOverflowHeap = heap;
  system.loadGlobal(fx, oneSprite());
  CHECK(fx->overflowSlot.flags == 0);  // the parsed file is not modified
  REQUIRE(system.spawnById(0x5d, where, nullptr, 1));
  CHECK(callers == std::vector<uint32_t>{EffectSystem::kRandJitterX, EffectSystem::kRandJitterY, EffectSystem::kRandJitterZ});
  for (int frame = 0; frame < 2000; ++frame) system.updateEmitters(1.0f);
  CHECK(system.emitterCount() == 1);  // never dies
  CHECK(system.particleCount() == 0);
  // The 100-emitter table fills up; when full, `SpawnObjectEffect` returns before its draws.
  for (int n = 1; n < 100; ++n) REQUIRE(system.spawnById(0x5d, where, nullptr, 1));
  CHECK(system.emitterCount() == 100);
  CHECK(callers.size() == 300);
  CHECK(system.spawnById(0x5d, where, nullptr, 1));
  CHECK(callers.size() == 300);
  // `unloadGlobal` releases everything.
  system.unloadGlobal();
  CHECK(system.emitterCount() == 0);
}
