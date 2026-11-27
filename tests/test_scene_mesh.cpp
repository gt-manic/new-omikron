#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <set>
#include <string>

#include "core/game_files.h"
#include "formats/three_do.h"
#include "game/scene_graph.h"
#include "game/scene_nodes.h"
#include "game/scene_slots.h"
#include "render/model_mesh.h"
#include "render/scene_mesh.h"

using namespace omikron;
using namespace omikron::formats;
using namespace omikron::render;

namespace {

// Two sibling root nodes of one triangle each, at different pivots; door B is the one a script moves.
std::shared_ptr<ThreeDoModel> twoDoors() {
  auto m = std::make_shared<ThreeDoModel>();
  TextureDescriptor d;
  d.width = d.height = 64;
  d.formatCode = 4;
  m->textures.push_back(d);
  for (int k = 0; k < 2; ++k) {
    Vertex v0, v1, v2;
    v1.x = 1;
    v2.y = 1;
    m->vertices.push_back(v0);
    m->vertices.push_back(v1);
    m->vertices.push_back(v2);
    Triangle t;
    t.v[0] = 0;
    t.v[1] = 1;
    t.v[2] = 2;
    t.texture = 0;
    m->triangles.push_back(t);
  }
  for (int k = 0; k < 2; ++k) {
    Node n;
    n.id = static_cast<uint32_t>(k + 1);
    n.name = k == 0 ? "A" : "B";
    n.parent = -1;
    n.nextSibling = k == 0 ? 1 : -1;
    n.pivot[0] = k == 0 ? 10.0f : 100.0f;
    n.vertexStart = static_cast<uint32_t>(k * 3);
    n.vertexCount = 3;
    n.triangleStart = static_cast<uint32_t>(k);
    n.triangleCount = 1;
    m->nodes.push_back(n);
  }
  m->topNode = 0;
  return m;
}

}  // namespace

TEST_CASE("Scene mesh: with no node moved it is the rest pose, sibling roots included") {
  const auto model = twoDoors();
  game::SceneNodeTree tree(model);
  const ModelMesh scene = buildSceneMesh(*model, tree);
  const ModelMesh rest = buildRestPoseMesh(*model);
  REQUIRE(scene.vertices.size() == 6);
  REQUIRE(rest.vertices.size() == 6);
  for (size_t i = 0; i < 6; ++i)
    for (int a = 0; a < 3; ++a) CHECK(scene.vertices[i].position[a] == doctest::Approx(rest.vertices[i].position[a]));
  CHECK(scene.vertices[3].position[0] == doctest::Approx(100));
}

TEST_CASE("Scene mesh: a door moved or rotated by a script appears at its new place") {
  const auto model = twoDoors();
  game::SceneNodeTree tree(model);
  const int b = tree.find("B");
  REQUIRE(b >= 0);
  tree.setWorldPosition(b, {100, 50, 0});
  // 90° around Y (column-major, as in the engine: x' = w[0] x + w[3] y + w[6] z).
  const float c = 0.0f, s = 1.0f;
  tree.setRotation(b, {c, 0, -s, 0, 1, 0, s, 0, c});
  const ModelMesh mesh = buildSceneMesh(*model, tree);
  REQUIRE(mesh.vertices.size() == 6);
  // Door A has not moved.
  CHECK(mesh.vertices[0].position[0] == doctest::Approx(10));
  // B's vertex (1,0,0) rotated then placed at (100,50,0); the output frame is (x, -y, -z).
  const game::Mat3 rot = {c, 0, -s, 0, 1, 0, s, 0, c};
  const Vec3 expected = game::transform({1, 0, 0}, rot);
  CHECK(mesh.vertices[4].position[0] == doctest::Approx(100 + expected[0]));
  CHECK(mesh.vertices[4].position[1] == doctest::Approx(-(50 + expected[1])));
  CHECK(mesh.vertices[4].position[2] == doctest::Approx(-(0 + expected[2])));
  // B's origin vertex (0,0,0) follows the move.
  CHECK(mesh.vertices[3].position[1] == doctest::Approx(-50));
}

TEST_CASE("Scene mesh: a model other than the scene's gives an empty mesh") {
  const auto model = twoDoors();
  game::SceneNodeTree tree(model);
  ThreeDoModel other;
  CHECK(buildSceneMesh(other, tree).vertices.empty());
  CHECK(buildSceneMesh(*model, tree, 7).vertices.empty());
}

// For every area decor, the scene mesh with nodes at rest matches the rest pose vertex for vertex.
TEST_CASE("Corpus: area decor scene meshes are the rest pose") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  game::GameSceneSource source(files);
  game::GameDecorSource decors(files);
  std::set<std::string> seen;
  size_t count = 0, vertices = 0, differing = 0;
  for (uint32_t id = 0; id < 259; ++id) {
    auto area = source.area(id);
    if (!area.ok() || area.value()->decor.empty() || !seen.insert(area.value()->decor).second) continue;
    auto model = decors.decor(area.value()->decor + ".3DO");
    if (!model.ok()) continue;
    game::SceneNodeTree tree(model.value());
    const ModelMesh scene = buildSceneMesh(*model.value(), tree);
    const ModelMesh rest = buildRestPoseMesh(*model.value());
    ++count;
    vertices += scene.vertices.size();
    if (scene.vertices.size() != rest.vertices.size()) {
      ++differing;
      continue;
    }
    for (size_t i = 0; i < scene.vertices.size(); ++i)
      for (int a = 0; a < 3; ++a)
        if (std::fabs(scene.vertices[i].position[a] - rest.vertices[i].position[a]) > 1e-3f) {
          ++differing;
          i = scene.vertices.size();
          break;
        }
  }
  MESSAGE(count << " decors, " << vertices << " vertices");
  CHECK(count > 200);
  CHECK(differing == 0);
}
