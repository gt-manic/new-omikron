#include <doctest/doctest.h>

#include <cmath>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "core/game_files.h"

#include "formats/scx.h"
#include "formats/three_do.h"
#include "game/animation_math.h"
#include "game/scene_graph.h"
#include "game/scene_nodes.h"
#include "game/scene_slots.h"

using namespace omikron;
using namespace omikron::game;

namespace {

bool near(float a, float b, float eps = 1e-5f) { return std::fabs(a - b) <= eps; }
bool nearVec(const formats::Vec3& a, const formats::Vec3& b, float eps = 1e-4f) { return near(a[0], b[0], eps) && near(a[1], b[1], eps) && near(a[2], b[2], eps); }
bool nearMat(const Mat3& a, const Mat3& b, float eps = 1e-4f) {
  for (size_t i = 0; i < 9; ++i)
    if (!near(a[i], b[i], eps)) return false;
  return true;
}

// A (B (D), C): walk order A B D C.
SceneNodeTree sample() {
  SceneNodeTree t;
  const int a = t.add("A");
  const int b = t.add("B", a);
  t.add("D", b);
  t.add("C", a);
  return t;
}

formats::ScxKey key(uint32_t time, formats::Vec3 p, formats::Quat q = {1, 0, 0, 0}) {
  formats::ScxKey k;
  k.time = time;
  for (size_t i = 0; i < 3; ++i) k.position[i] = p[i];
  for (size_t i = 0; i < 4; ++i) k.rotation[i] = q[i];
  return k;
}

}  // namespace

TEST_CASE("Scene nodes: tree walk and lookup by name") {
  SceneNodeTree t = sample();
  std::string order;
  t.walk([&](int i) { order += t.node(i).name; });
  CHECK(order == "ABDC");
  // B's subtree contains neither C nor B's siblings.
  order.clear();
  t.walkSubtree(t.find("B"), [&](int i) { order += t.node(i).name; });
  CHECK(order == "BD");
  order.clear();
  t.walkSubtree(t.find("D"), [&](int i) { order += t.node(i).name; });
  CHECK(order == "D");
  CHECK(t.find("absent") == -1);
  // The LAST node with that name in walk order wins (`MatchObjectNameExact` overwrites its match).
  const int second = t.add("C", t.find("B"));  // A B D C(under B) C: walk A, B, D, C(under B), C
  const int third = t.add("C", t.find("A"));
  order.clear();
  t.walk([&](int i) { order += t.node(i).name; });
  CHECK(order == "ABDCCC");
  CHECK(t.find("C") == third);
  CHECK(t.find("C") != second);
  // Exact comparison, case-sensitive.
  CHECK(t.find("c") == -1);
  // Empty tree.
  SceneNodeTree empty;
  CHECK(empty.find("A") == -1);
}

TEST_CASE("Scene nodes: WalkObjectTree visits siblings of the root") {
  SceneNodeTree t;
  t.add("R1");
  t.add("R2");  // sibling of the root
  t.add("R3");
  std::string order;
  t.walk([&](int i) { order += t.node(i).name; });
  CHECK(order == "R1R2R3");
  // WalkObjectSubtree stops at the requested root.
  order.clear();
  t.walkSubtree(0, [&](int i) { order += t.node(i).name; });
  CHECK(order == "R1");
}

TEST_CASE("Scene nodes: position, rotation, scale") {
  SceneNodeTree t = sample();
  const int a = t.find("A"), b = t.find("B"), d = t.find("D");
  t.setWorldPosition(a, {10, 20, 30});
  CHECK(t.position(a) == formats::Vec3{10, 20, 30});
  // A child stores the offset from its parent's position; its own position does not change before rendering.
  t.setWorldPosition(b, {11, 22, 33});
  CHECK(t.node(b).offset == formats::Vec3{1, 2, 3});
  CHECK(t.position(b) == formats::Vec3{0, 0, 0});
  t.propagatePositions();
  CHECK(t.position(b) == formats::Vec3{11, 22, 33});
  CHECK(t.position(d) == formats::Vec3{11, 22, 33});  // D has a zero offset
  t.setWorldPosition(d, {12, 22, 33});
  t.propagatePositions();
  CHECK(t.position(d) == formats::Vec3{12, 22, 33});

  // Matrix set by a script: bit 0x80000 and a copy; `ResetXForm` mode 4 clears it, mode 8 does so for the whole subtree.
  const Mat3 m = {0, 1, 0, -1, 0, 0, 0, 0, 1};
  t.setRotation(b, m);
  t.setRotation(d, m);
  CHECK((t.node(b).flags & kNodeRotationSetFlag) != 0);
  CHECK(nearMat(t.node(b).localRotation, m));
  CHECK(t.resetTransform(b, 4));
  CHECK((t.node(b).flags & kNodeRotationSetFlag) == 0);
  CHECK(nearMat(t.node(b).localRotation, kIdentity3));
  CHECK((t.node(d).flags & kNodeRotationSetFlag) != 0);  // mode 4: node only
  CHECK(t.resetTransform(b, 8));
  CHECK((t.node(d).flags & kNodeRotationSetFlag) == 0);
  CHECK_FALSE(t.resetTransform(b, 5));  // "Bad flag in function o3de ResetX"

  // Scale: mode 4 the node, mode 8 the subtree, other modes fail with no effect.
  CHECK(t.setScale(b, 'X', 2.0f, 4));
  CHECK(t.node(b).scale == formats::Vec3{2, 1, 1});
  CHECK(t.node(d).scale == formats::Vec3{1, 1, 1});
  CHECK(t.setScale(b, 'Y', 3.0f, 8));
  CHECK(t.node(b).scale == formats::Vec3{2, 3, 1});
  CHECK(t.node(d).scale == formats::Vec3{1, 3, 1});
  CHECK(t.node(t.find("C")).scale == formats::Vec3{1, 1, 1});
  CHECK_FALSE(t.setScale(b, 'Z', 5.0f, 0));
  CHECK(t.node(b).scale[2] == 1.0f);
}

TEST_CASE("Scene nodes: child kinematics (ApplyParentTransform)") {
  SceneNodeTree t = sample();
  const int a = t.find("A"), b = t.find("B"), d = t.find("D");
  t.setWorldPosition(a, {100, 0, 0});
  t.node(b).offset = {0, 5, 0};
  t.node(d).offset = {2, 0, 0};
  // A rotated 90° about Y: B's offset (0, 5, 0) stays, D's (2, 0, 0) becomes (0, 0, 2) (row vector: `v . M`).
  t.setRotation(a, buildRotationMatrix(0, 1.5707964f, 0));
  t.applyTransforms(a);
  CHECK(nearVec(t.node(a).renderPosition, {100, 0, 0}));
  CHECK(nearVec(t.node(b).renderPosition, {100, 5, 0}));
  CHECK(nearVec(t.node(d).renderPosition, {100, 5, 2}));  // D is B's child, whose world matrix is A's
  // The script "world" position (object+0x24) adds up without rotation.
  CHECK(nearVec(t.position(b), {100, 5, 0}));
  CHECK(nearVec(t.position(d), {102, 5, 0}));
  // A child's world matrix is its local matrix times its parent's.
  CHECK(nearMat(t.node(d).worldRotation, t.node(a).worldRotation));
}

TEST_CASE("Scene nodes: built from a 3DO model") {
  formats::ThreeDoModel m;
  formats::Node root, child;
  root.name = "root";
  root.pivot[0] = 1, root.pivot[1] = 2, root.pivot[2] = 3;
  root.firstChild = 1;
  root.flagsAfterLoad = 0x1000;
  child.name = "porte";
  child.parent = 0;
  child.restOffset[0] = 4, child.restOffset[1] = 5, child.restOffset[2] = 6;
  m.nodes = {root, child};
  m.topNode = 0;
  SceneNodeTree t(m);
  CHECK(t.size() == 2);
  CHECK(t.top() == 0);
  CHECK(t.find("porte") == 1);
  CHECK(t.position(0) == formats::Vec3{1, 2, 3});
  CHECK(t.node(1).offset == formats::Vec3{4, 5, 6});
  CHECK(t.node(0).flags == 0x1000);
  CHECK(nearMat(t.node(1).localRotation, kIdentity3));
}

TEST_CASE("Paths: keyframe track interpolation") {
  formats::ScxPath path;
  path.keys = {key(0, {0, 0, 0}), key(10, {10, 20, 30}), key(30, {10, 20, 50})};
  path.duration = 30;
  formats::Vec3 p{-1, -1, -1};
  Mat3 m{};
  // Exact keys: the key's position and matrix.
  CHECK(interpolateKeyframeTrack(path, 0.0f, &p, &m, 1));
  CHECK(p == formats::Vec3{0, 0, 0});
  CHECK(nearMat(m, kIdentity3));
  CHECK(interpolateKeyframeTrack(path, 10.0f, &p, &m, 1));
  CHECK(p == formats::Vec3{10, 20, 30});
  CHECK(interpolateKeyframeTrack(path, 30.0f, &p, nullptr, 1));
  CHECK(p == formats::Vec3{10, 20, 50});
  // Between two keys: linear.
  CHECK(interpolateKeyframeTrack(path, 5.0f, &p, nullptr, 1));
  CHECK(nearVec(p, {5, 10, 15}));
  CHECK(interpolateKeyframeTrack(path, 20.0f, &p, nullptr, 1));
  CHECK(nearVec(p, {10, 20, 40}));
  // Outside the path: false and outputs untouched.
  p = {7, 8, 9};
  CHECK_FALSE(interpolateKeyframeTrack(path, 31.0f, &p, &m, 1));
  CHECK_FALSE(interpolateKeyframeTrack(path, -1.0f, &p, &m, 1));
  CHECK(p == formats::Vec3{7, 8, 9});
  // A single-key path has no segment.
  formats::ScxPath single;
  single.keys = {key(0, {1, 2, 3})};
  CHECK_FALSE(interpolateKeyframeTrack(single, 0.0f, &p, &m, 1));
  // An unknown mode leaves the position alone but computes the matrix.
  p = {7, 8, 9};
  m = {};
  CHECK(interpolateKeyframeTrack(path, 5.0f, &p, &m, 0));
  CHECK(p == formats::Vec3{7, 8, 9});
  CHECK(nearMat(m, kIdentity3));
}

TEST_CASE("Paths: quaternion interpolation") {
  const formats::Quat id{1, 0, 0, 0};
  const float s = std::sqrt(0.5f);
  const formats::Quat quarterY{s, 0, s, 0};  // 90° about Y
  // Ends and midpoint (the angle between the quaternions exceeds 0.1: sine weights).
  const formats::Quat q0 = interpolateQuaternion(id, quarterY, 0.0f);
  CHECK(near(q0[0], 1.0f));
  CHECK(near(q0[2], 0.0f));
  const formats::Quat q1 = interpolateQuaternion(id, quarterY, 1.0f);
  CHECK(near(q1[0], s));
  CHECK(near(q1[2], s));
  // The midpoint of a 90° rotation about Y is the 45° rotation (half-angle 22.5°).
  const formats::Quat mid = interpolateQuaternion(id, quarterY, 0.5f);
  CHECK(near(mid[0], std::cos(0.39269908f), 1e-5f));
  CHECK(near(mid[2], std::sin(0.39269908f), 1e-5f));
  // Two nearly equal quaternions (angle <= 0.1): linear blend.
  const formats::Quat near1{std::cos(0.01f), 0, std::sin(0.01f), 0};
  const formats::Quat lin = interpolateQuaternion(id, near1, 0.5f);
  CHECK(near(lin[0], 0.5f * (1.0f + near1[0])));
  CHECK(near(lin[2], 0.5f * near1[2]));
  // Dot product outside [-1, 1] (non-unit quaternions): acos gives NaN, hence the linear blend, without normalization.
  const formats::Quat big{1.5f, 0, 0, 0};
  const formats::Quat outside = interpolateQuaternion(id, big, 0.5f);
  CHECK(near(outside[0], 1.25f));
}

// Corpus: on the decors of the 259 areas, the node tree exposes all the geometry rendering needs, and child kinematics
// (`applyTransforms`) give back each node's rest position: at rest (identity local matrices), a node's render position is its
// pivot in the `.3DO`.
TEST_CASE("Corpus: area decor node trees give the geometry and rest poses") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  GameSceneSource source(files);
  GameDecorSource decors(files);
  std::set<std::string> seen;
  size_t decorCount = 0, nodeCount = 0, withGeometry = 0, restMismatch = 0, walkMismatch = 0, noGeometry = 0, badRange = 0;
  float worstRest = 0;
  for (uint32_t id = 0; id < 259; ++id) {
    auto area = source.area(id);
    if (!area.ok() || area.value()->decor.empty()) continue;
    if (!seen.insert(area.value()->decor).second) continue;
    auto model = decors.decor(area.value()->decor + ".3DO");
    if (!model.ok()) continue;  // decors missing from the installation (4)
    ++decorCount;
    const formats::ThreeDoModel& m = *model.value();
    SceneNodeTree tree(model.value());
    std::vector<int> walked;
    tree.walk([&](int i) { walked.push_back(i); });
    if (walked.size() != m.nodes.size()) ++walkMismatch;  // the walk must visit each node once
    // Rendering applies kinematics to each top-level object (`CullAndRenderSceneObjects`: the roots are siblings).
    for (const int i : walked) {
      if (tree.node(i).parent < 0) tree.applyTransforms(i);
    }
    for (size_t i = 0; i < tree.size(); ++i) {
      ++nodeCount;
      const auto g = tree.geometry(static_cast<int>(i));
      if (!g.model || g.source != &m.nodes[i]) {
        ++noGeometry;
        continue;
      }
      if (g.source->triangleCount + g.source->quadCount > 0) ++withGeometry;
      if (g.source->triangleStart + g.source->triangleCount > m.triangles.size() || g.source->quadStart + g.source->quadCount > m.quads.size() ||
          g.source->vertexStart + g.source->vertexCount > m.vertices.size())
        ++badRange;
      const SceneNode& n = tree.node(static_cast<int>(i));
      float d = 0;
      for (int a = 0; a < 3; ++a) d = std::max(d, std::fabs(n.renderPosition[static_cast<size_t>(a)] - m.nodes[i].pivot[a]));
      worstRest = std::max(worstRest, d);
      if (d > 0.05f) ++restMismatch;
    }
  }
  MESSAGE(decorCount << " decors, " << nodeCount << " nodes (" << withGeometry << " with geometry), max rest gap " << worstRest << ", "
                     << restMismatch << " nodes out of tolerance");
  CHECK(decorCount > 200);
  CHECK(noGeometry == 0);
  CHECK(badRange == 0);
  CHECK(walkMismatch == 0);
  CHECK(restMismatch == 0);
}
