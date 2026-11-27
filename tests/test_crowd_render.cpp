#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <vector>

#include "formats/animation.h"
#include "formats/three_do.h"
#include "game/scene_nodes.h"
#include "game/skeleton_pose.h"
#include "render/cpu_pipeline.h"

using namespace omikron;
using namespace omikron::render;

namespace {

// Two top-level objects (two detail levels of one character) of one triangle each: A (track id 1), then B (track id 2 =
// 1 + node count of A, the offset `RenderObjectInstances` subtracts for the second level).
std::shared_ptr<formats::ThreeDoModel> twoLevels() {
  auto m = std::make_shared<formats::ThreeDoModel>();
  formats::TextureDescriptor d;
  d.width = d.height = 64;
  d.formatCode = 4;
  m->textures.push_back(d);
  for (int k = 0; k < 2; ++k) {
    for (int c = 0; c < 3; ++c) {
      formats::Vertex v;
      v.x = c == 1 ? 40.0f : 0.0f;
      v.y = c == 2 ? 40.0f : 0.0f;
      v.color = 0x00808080;
      m->vertices.push_back(v);
    }
    formats::Triangle t;
    t.v[0] = 0;  // vertex indices are node-local
    t.v[1] = 1;
    t.v[2] = 2;
    t.texture = 0;
    m->triangles.push_back(t);
    formats::Node n;
    n.id = static_cast<uint32_t>(k + 1);
    n.name = k == 0 ? "A" : "B";
    n.flags = 0x20000000;  // double-sided
    n.flagsAfterLoad = 0x20000000;
    n.trackId = static_cast<uint32_t>(k + 1);
    n.parent = n.firstChild = -1;
    n.nextSibling = k == 0 ? 1 : -1;
    n.vertexStart = static_cast<uint32_t>(3 * k);
    n.vertexCount = 3;
    n.triangleStart = static_cast<uint32_t>(k);
    n.triangleCount = 1;
    n.boundsRadius = 60.0f;
    m->nodes.push_back(n);
  }
  m->topNode = 0;
  return m;
}

// One-track bank (id 1): key 0 is identity, key 1 a 90-degree rotation around Z.
formats::AnimBank bank() {
  formats::AnimBank b;
  b.frameCount = 1;
  formats::AnimTrack t;
  t.trackId = 1;
  const float h = std::sqrt(0.5f);
  t.rotationKeys = {{1, 0, 0, 0}, {h, 0, 0, h}};
  b.tracks.push_back(t);
  return b;
}

struct Fixture {
  std::shared_ptr<formats::ThreeDoModel> model = twoLevels();
  game::SceneNodeTree tree{model};
  std::vector<SceneRasterList::ObjectInstance::Lod> chain = {{0, 100.0f}, {1, 500.0f}};
  formats::AnimBank animation = bank();
  game::Mat3 matrix = game::kIdentity3;
  std::vector<uint16_t> pages = {0};

  std::vector<QueuedTriangle> draw(float z, float time, int detail, bool withAnimation = true, SceneRasterList::Stats* stats = nullptr, float lodScale = 1.0f) {
    SceneView view;
    view.setClipDistances(7874.0f);
    PipelineSettings settings;
    SceneRasterList list(view, settings);
    SceneRasterList::ObjectInstance in;
    in.tree = &tree;
    in.model = 0;
    in.chain = chain;
    in.position = {0, 0, z};
    in.matrix = &matrix;
    in.animation = withAnimation ? &animation : nullptr;
    in.time = time;
    in.detailLevel = detail;
    in.lodScale = lodScale;
    list.submitInstance(in, [&](const formats::ThreeDoModel&) { return SceneRasterList::ModelMaterials{pages, nullptr}; });
    if (stats) *stats = list.stats;
    return list.triangles();
  }
};

}  // namespace

TEST_CASE("Crowd render: view depth picks the LOD, low game detail skips one level") {
  Fixture f;
  auto near = f.draw(50.0f, 1.0f, 2);
  REQUIRE(near.size() == 1);
  CHECK(near[0].node == 0);  // z < 100: first level
  auto mid = f.draw(300.0f, 1.0f, 2);
  REQUIRE(mid.size() == 1);
  CHECK(mid[0].node == 1);  // 100 <= z: next level (the last one while there is no other)
  auto far = f.draw(2000.0f, 1.0f, 2);
  REQUIRE(far.size() == 1);
  CHECK(far[0].node == 1);
  auto reduced = f.draw(50.0f, 1.0f, 0);  // low "Detail Level": `1 - level` = one level skipped up front
  REQUIRE(reduced.size() == 1);
  CHECK(reduced[0].node == 1);
}

TEST_CASE("Crowd render: key ftol(time) gives the matrix, track id is offset by skipped levels") {
  Fixture f;
  // Level 0: track 1, key 1 = 90 degrees around Z: vertex (40, 0) becomes (0, +-40), vertex (0, 40) becomes (-+40, 0).
  const auto rotated = f.draw(50.0f, 1.0f, 2);
  const auto rest = f.draw(50.0f, 0.5f, 2);  // ftol(0.5) = 0: key 0, identity
  REQUIRE(rotated.size() == 1);
  REQUIRE(rest.size() == 1);
  double dRest = 0, dRot = 0;
  for (int k = 0; k < 3; ++k) {
    dRest += std::fabs(rest[0].corner[k].sx - rotated[0].corner[k].sx) + std::fabs(rest[0].corner[k].sy - rotated[0].corner[k].sy);
  }
  CHECK(dRest > 10.0);  // the poses differ: the key is applied
  // Level 1 (z = 300): node B has track id 2; the original subtracts 1 level x 1 node = 1 and finds track 1, so the same
  // rotation (key 1) as level 0.
  const auto far = f.draw(300.0f, 1.0f, 2);
  const auto farRest = f.draw(300.0f, 0.5f, 2);
  REQUIRE(far.size() == 1);
  REQUIRE(farRest.size() == 1);
  for (int k = 0; k < 3; ++k) dRot += std::fabs(far[0].corner[k].sx - farRest[0].corner[k].sx) + std::fabs(far[0].corner[k].sy - farRest[0].corner[k].sy);
  CHECK(dRot > 1.0);
  // No animation (`instance+0x1C` null): local matrices are unchanged.
  const auto still = f.draw(50.0f, 1.0f, 2, false);
  REQUIRE(still.size() == 1);
  for (int k = 0; k < 3; ++k) CHECK(still[0].corner[k].sx == doctest::Approx(rest[0].corner[k].sx));
}

TEST_CASE("Crowd render: nothing drawn too far, outside the frustum or behind the camera; stats count") {
  Fixture f;
  SceneRasterList::Stats stats;
  CHECK(f.draw(50000.0f, 1.0f, 2, true, &stats).empty());
  CHECK(stats.objectsConsidered == 1);
  CHECK(stats.objectsVisible == 0);
  CHECK(f.draw(-500.0f, 1.0f, 2, true, &stats).empty());  // behind the camera
  CHECK(stats.objectsVisible == 0);
  CHECK(f.draw(50.0f, 1.0f, 2, true, &stats).size() == 1);
  CHECK(stats.objectsVisible == 1);
}

TEST_CASE("Crowd render: Crowd Detail scales the thresholds, Max always keeps the first level") {
  Fixture f;
  CHECK(f.draw(150.0f, 1.0f, 2, true, nullptr, 2.0f)[0].node == 0);  // threshold 100 x 2 = 200: still the first level
  CHECK(f.draw(250.0f, 1.0f, 2, true, nullptr, 2.0f)[0].node == 1);
  CHECK(f.draw(350.0f, 1.0f, 2, true, nullptr, 4.0f)[0].node == 0);
  CHECK(f.draw(2000.0f, 1.0f, 2, true, nullptr, 0.0f)[0].node == 0);  // Max: at any distance
  CHECK(f.draw(50.0f, 1.0f, 0, true, nullptr, 0.0f)[0].node == 0);    // and without the low Detail Level skip
  CHECK(f.draw(50.0f, 1.0f, 0, true, nullptr, 2.0f)[0].node == 1);    // which other settings keep
  // First level far from the camera: track not offset, same pose as the first level up close.
  const auto farMax = f.draw(2000.0f, 1.0f, 2, true, nullptr, 0.0f);
  const auto farMaxRest = f.draw(2000.0f, 0.5f, 2, true, nullptr, 0.0f);
  double d = 0;
  for (int k = 0; k < 3; ++k) d += std::fabs(farMax[0].corner[k].sx - farMaxRest[0].corner[k].sx) + std::fabs(farMax[0].corner[k].sy - farMaxRest[0].corner[k].sy);
  CHECK(d > 0.1);
}
