#pragma once

// Minimal world for character tests: a `PersoSystem` with no loaded area, synthetic models and a synthetic `.CTL` move graph.

#include <doctest/doctest.h>

#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "formats/ctl.h"
#include "formats/three_do.h"
#include "game/area_transition.h"
#include "game/perso.h"
#include "game/scene_graph.h"
#include "game/world.h"
#include "vm/tag_interpreter.h"

namespace persotest {

using namespace omikron;
using namespace omikron::game;
namespace cf = omikron::formats::ctl_flag;

inline formats::ScenarioState makeScenarioState() {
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

struct NoAreas : SceneSource {
  Result<std::shared_ptr<formats::Area>> area(uint32_t) override { return fail("unknown area"); }
  Result<std::shared_ptr<formats::Scene>> scene(int32_t) override { return fail("no scene"); }
};
struct NoScx : ScxSource {
  Result<std::shared_ptr<const formats::Scx>> scx(const std::string&) override { return fail("unknown SCX file"); }
};
struct FakeModels : PersoModelSource {
  std::map<std::string, std::shared_ptr<const formats::ThreeDoModel>> models;
  Result<std::shared_ptr<const formats::ThreeDoModel>> model(const std::string& name) override {
    const auto it = models.find(name);
    if (it == models.end()) return fail("unknown model: " + name);
    return it->second;
  }
};

// A two-bone rig (root on track 0, child on track 1), used by every test character.
inline formats::ThreeDoModel rigModel() {
  formats::ThreeDoModel m;
  formats::Node root;
  root.name = "Racine";
  root.trackId = 0;
  root.parent = -1;
  root.triangleCount = 4;
  root.firstChild = 1;
  formats::Node child;
  child.name = "Os";
  child.trackId = 1;
  child.parent = 0;
  m.nodes = {root, child};
  m.topNode = 0;
  return m;
}

inline formats::AnimBank makeBank(uint32_t frames, float stepZ) {
  formats::AnimBank b;
  b.frameCount = frames;
  formats::AnimTrack root;
  root.trackId = 0;
  root.positionKeys.assign(frames + 1, formats::Vec3{0, 0, -stepZ});
  root.positionKeys[0] = {0, 0, 0};
  for (uint32_t k = 0; k <= frames; ++k) root.rotationKeys.push_back({1, 0, 0, 0});
  formats::AnimTrack child;
  child.trackId = 1;
  for (uint32_t k = 0; k <= frames; ++k) child.rotationKeys.push_back({1, 0, 0, 0});
  b.tracks = {root, child};
  return b;
}

inline formats::CtlMove makeMove(uint32_t id, const std::string& name, uint32_t flags, uint32_t mask, int bank) {
  formats::CtlMove mv;
  mv.id = id;
  mv.name = name;
  mv.flags = flags;
  mv.inputMask = mask;
  mv.startFrame = 1.0f;
  mv.bank = bank;
  return mv;
}

// A move graph with the tables the message handlers look up by id. Banks: 0 "idle" (10 frames, in place), 1 "walk" (6 frames,
// 3 per frame along -Z), 2 "jump" (8 frames), 3 "landing" (5 frames).
//   table 0x64 (start): Stand (start), Walk (child, input I2, message MDWALK, QUEUE_DRIVEN); Stand's children: Walk; Walk -> Stand
//   tables 0x2b, 0x2c, 0x2d, 0xa4, 0xa6, 0x8c, 0x06, 0x07, 0x09, 0x02: one start move (0x20) each, named after the id (bank 3 for 0x02)
//   table 0x65 "A_Jump": JumpA (message MDJUMP0A, 14 at +0x0C, link -> Pass); Pass (pass-through node, blend 6) -> Land
inline formats::CtlFile makeGraph() {
  formats::CtlFile ctl;
  ctl.banks = {makeBank(10, 0.0f), makeBank(6, 3.0f), makeBank(8, 0.0f), makeBank(5, 0.0f)};
  {
    formats::CtlTable t;
    t.id = 0x64;
    t.flags = 1;
    t.name = "A_Moves";
    formats::CtlMove stand = makeMove(10, "Stand", cf::Start | cf::QueueDriven, 0x20000, 0);
    formats::CtlMove walk = makeMove(11, "Walk", cf::QueueDriven | cf::Message | cf::PopOnEnter, 0x04, 1);
    walk.message = "MDWALK";
    stand.children = {1};
    walk.children = {0};
    t.moves = {stand, walk};
    ctl.tables.push_back(t);
  }
  for (uint32_t id : {0x2bu, 0x2cu, 0x2du, 0xa4u, 0xa6u, 0x8cu, 0x06u, 0x07u, 0x09u, 0x02u}) {
    formats::CtlTable t;
    t.id = id;
    t.name = "T" + std::to_string(id);
    t.moves = {makeMove(id * 16 + 1, "M" + std::to_string(id), cf::Start | cf::QueueDriven, 0, id == 2 ? 3 : 0)};
    ctl.tables.push_back(t);
  }
  {
    formats::CtlTable t;
    t.id = 0x65;
    t.name = "A_Jump";
    formats::CtlMove jump = makeMove(0x101, "JumpA", cf::Start | cf::Polled | cf::Message, 0, 2);
    jump.message = "MDJUMP0A";
    jump.combat = 14;
    jump.link = {static_cast<int>(ctl.tables.size()), 1};
    formats::CtlMove pass = makeMove(0x102, "", cf::Pass, 0, -1);
    pass.blend = 6;
    pass.link = {static_cast<int>(ctl.tables.size()), 2};
    formats::CtlMove land = makeMove(0x103, "Land", cf::Polled, 0, 3);
    t.moves = {jump, pass, land};
    ctl.tables.push_back(t);
  }
  return ctl;
}

// The world: no area loaded; characters go into entry 0's node pool.
struct PersoWorld {
  NoAreas areas;
  NoScx scx;
  SceneGraph graph;
  World world;
  vm::TagVm vm;
  SceneSlots scenes;
  AreaTransition transition;
  FakeModels models;
  PersoSystem persos;
  std::shared_ptr<const formats::CtlFile> ctl = std::make_shared<formats::CtlFile>(makeGraph());

  // `external`: a model source other than the synthetic models (e.g. the game files).
  explicit PersoWorld(PersoModelSource* external = nullptr)
      : graph(scx), world(makeScenarioState()), vm(world), scenes(areas, world.scenario(), vm, &graph), transition(vm, scenes), persos(graph, scenes, world.scenario(), external ? *external : models) {
    models.models["RIG.3DO"] = std::make_shared<formats::ThreeDoModel>(rigModel());
  }

  // Loads and attaches a character at `slot`.
  Perso& spawn(int slot, const formats::Vec3& position = {0, 0, 0}, float yaw = 0) {
    REQUIRE(persos.load(slot, "RIG.3DO", 0));
    persos.setPosition(slot, position, yaw);
    REQUIRE(persos.attach(slot));
    return persos.at(slot);
  }
};

}  // namespace persotest
