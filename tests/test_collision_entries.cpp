#include <doctest/doctest.h>

#include <cmath>

#include "game/collision_entries.h"
#include "game/collision_world.h"

using namespace omikron;
using namespace omikron::game;

namespace {

formats::ThreeDoModel sphereModel(float x, float y, float z, float r) {
  formats::ThreeDoModel m;
  m.touchSpheres.push_back({x, y, z, r});
  return m;
}

struct Pair {
  formats::ThreeDoModel moverModel = sphereModel(0, 0, 0, 10), otherModel = sphereModel(0, 0, 0, 10);
  Mat3 matrix = kIdentity3;
  CollisionEntries entries;
  CollisionEntries::BodyLookup lookup() {
    return [this](int id, bool, CollisionEntries::Body& b) {
      b.radius = 50.0f;
      b.matrix = &matrix;
      b.model = id == 1 ? &moverModel : &otherModel;
      return true;
    };
  }
};

}  // namespace

TEST_CASE("CollisionEntries: entries and objects take the first free slot") {
  CollisionEntries t(4, 2);
  CHECK(t.addStatic(7, {1, 2, 3}) == 0);
  CHECK(t.addStatic(8, {4, 5, 6}) == 1);
  CHECK(t.addDynamic(9) == 2);
  CHECK(t.entry(2).flags == 1);
  CHECK(t.count() == 3);
  t.remove(8);
  CHECK(t.count() == 2);
  CHECK(t.addStatic(10, {0, 0, 0}) == 1);
  t.setPosition(1, {7, 8, 9});
  CHECK(t.entry(1).position[2] == 9.0f);
  t.setPosition(-1, {0, 0, 0});  // no effect
  CHECK(t.addObject(5) == 0);
  CHECK(t.addObject(6) == 1);
  CHECK(t.addObject(7) == -1);
  t.removeObject(0);
  CHECK(t.addObject(8) == 0);
  CHECK(t.objectId(0) == 8);
}

TEST_CASE("CollisionEntries: overlapping spheres push apart along the line of centers") {
  Pair p;
  const int mover = p.entries.addObject(1);
  const int entry = p.entries.addStatic(2, {15, 0, 0});
  formats::Vec3 out = {99, 99, 99};
  p.entries.resolve(mover, {0, 0, 0}, p.lookup(), out);
  CHECK(out[0] == doctest::Approx(-5.0f));
  CHECK(out[1] == 0.0f);
  CHECK(out[2] == 0.0f);
  CHECK(p.entries.pushed(entry));
  // Far apart: no push, the "pushed" bit is cleared.
  p.entries.setPosition(entry, {500, 0, 0});
  p.entries.resolve(mover, {0, 0, 0}, p.lookup(), out);
  CHECK(out[0] == 0.0f);
  CHECK_FALSE(p.entries.pushed(entry));
  // No object: the output is left untouched.
  out = {1, 2, 3};
  p.entries.resolve(-1, {0, 0, 0}, p.lookup(), out);
  CHECK(out[2] == 3.0f);
}

TEST_CASE("CollisionEntries: an instance object pushes back by a quarter of the ellipse penetration") {
  Pair p;
  const int mover = p.entries.addObject(1);
  const int entry = p.entries.addDynamic(2);
  p.entries.setPosition(entry, {12, 0, 0});
  formats::Vec3 out;
  p.entries.resolve(mover, {0, 0, 0}, p.lookup(), out);
  CHECK(out[0] == doctest::Approx(-2.0f));
  CHECK(out[2] == doctest::Approx(0.0f));
  CHECK(p.entries.currentCollisionObject() == 2);
}

// `QueryObjectsInBox` (0x4430a0) restricted to one object (context +0x1B8, set by `ResolveCharacterCollision` for
// `MoveObjectOnPathWithCollision`): only that object is box-tested, whatever else the render list holds.
TEST_CASE("Collision: a box query restricted to one object only tests that object") {
  formats::ThreeDoModel m;
  formats::Node root, a, b;
  root.name = "racine";
  root.firstChild = 1;
  a.name = "A";
  a.parent = 0;
  a.nextSibling = 2;
  a.boundsRadius = 5;
  b.name = "B";
  b.parent = 0;
  b.boundsRadius = 5;
  b.pivot[0] = 20;
  m.nodes = {root, a, b};
  m.topNode = 0;
  SceneNodeTree tree(m);
  tree.setWorldPosition(2, {20, 0, 0});
  CollisionWorld world;
  SceneNodeTree other;  // a tree not in the render list
  world.addScene(&tree);
  CHECK(world.sceneRank(&tree) == 1);
  CHECK(world.sceneRank(&other) == 0);
  const float both[6] = {-10, 30, -10, 10, -10, 10};
  const float nearA[6] = {-10, 2, -10, 10, -10, 10};
  std::vector<int> seen;
  const auto visit = [&](const ObjectView& v) { seen.push_back(v.ref.node); };
  world.queryObjectsInBox(both, visit);
  CHECK(seen == std::vector<int>{0, 1, 2});
  seen.clear();
  const ObjectRef onlyB{&tree, 2, 1};
  world.queryObjectsInBox(both, visit, &onlyB);
  CHECK(seen == std::vector<int>{2});
  seen.clear();
  world.queryObjectsInBox(nearA, visit, &onlyB);  // B is outside the box: nothing
  CHECK(seen.empty());
  world.queryObjectsInBox(nearA, visit);
  CHECK(seen == std::vector<int>{0, 1});
}
