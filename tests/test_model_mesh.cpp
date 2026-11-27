#include <doctest/doctest.h>

#include "formats/three_do.h"
#include "render/model_mesh.h"

using namespace omikron::formats;
using namespace omikron::render;

namespace {

Vertex vertex(float x, float y, float z) {
  Vertex v;
  v.x = x;
  v.y = y;
  v.z = z;
  v.nx = 0;
  v.ny = -1;  // "up" normal in the original frame (Y down)
  v.nz = 0;
  return v;
}

Node node(uint32_t id, int parent, uint32_t flags, uint32_t vStart, uint32_t vCount, uint32_t tStart,
          uint32_t tCount) {
  Node n;
  n.id = id;
  n.parent = parent;
  n.flags = flags;
  n.vertexStart = vStart;
  n.vertexCount = vCount;
  n.triangleStart = tStart;
  n.triangleCount = tCount;
  return n;
}

Triangle triangle(uint16_t a, uint16_t b, uint16_t c, uint32_t texture) {
  Triangle t;
  t.v[0] = a;
  t.v[1] = b;
  t.v[2] = c;
  t.texture = texture;
  t.uv[1][0] = 32;  // u = 32 on a 64-wide texture
  t.uv[2][1] = 16;
  return t;
}

TextureDescriptor texture64() {
  TextureDescriptor d;
  d.width = 64;
  d.height = 64;
  d.formatCode = 4;
  return d;
}

}  // namespace

TEST_CASE("Mesh: position is vertex plus pivot, converted to Y up, with normalized UVs") {
  ThreeDoModel m;
  m.textures.push_back(texture64());
  m.vertices = {vertex(1, 2, 3), vertex(2, 2, 3), vertex(1, 3, 3)};
  Node n = node(1, -1, 0, 0, 3, 0, 1);
  n.pivot[0] = 10;
  n.pivot[1] = 20;
  n.pivot[2] = 30;
  m.nodes = {n};
  m.triangles = {triangle(0, 1, 2, 0)};

  const ModelMesh mesh = buildRestPoseMesh(m);
  REQUIRE(mesh.vertices.size() == 3);
  REQUIRE(mesh.batches.size() == 1);
  CHECK(mesh.batches[0].vertexCount == 3);
  CHECK_FALSE(mesh.batches[0].doubleSided);

  // (1,2,3) + (10,20,30) = (11,22,33) -> (x, -y, -z)
  CHECK(mesh.vertices[0].position[0] == doctest::Approx(11));
  CHECK(mesh.vertices[0].position[1] == doctest::Approx(-22));
  CHECK(mesh.vertices[0].position[2] == doctest::Approx(-33));
  CHECK(mesh.vertices[0].normal[1] == doctest::Approx(1));  // the model's up stays up
  CHECK(mesh.vertices[1].uv[0] == doctest::Approx(0.5f));
  CHECK(mesh.vertices[2].uv[1] == doctest::Approx(0.25f));
  CHECK(mesh.boundsMin[0] == doctest::Approx(11));
  CHECK(mesh.boundsMax[0] == doctest::Approx(12));
}

TEST_CASE("Mesh: hidden nodes and untextured triangles are skipped") {
  ThreeDoModel m;
  m.textures.push_back(texture64());
  m.vertices = {vertex(0, 0, 0), vertex(1, 0, 0), vertex(0, 1, 0)};
  m.nodes = {node(1, -1, 0x01, 0, 3, 0, 1)};  // flags & 0x800043: not drawn
  m.triangles = {triangle(0, 1, 2, 0)};
  CHECK(buildRestPoseMesh(m).vertices.empty());

  m.nodes[0].flags = 0;
  m.triangles[0].texture = kNoTexture;
  const ModelMesh mesh = buildRestPoseMesh(m);
  CHECK(mesh.vertices.empty());
  CHECK(mesh.skippedTriangles == 1);
}

TEST_CASE("Mesh: a linked vertex comes from the parent, or the grandparent if the parent is hidden") {
  ThreeDoModel m;
  m.textures.push_back(texture64());
  // vertices: 0 = grandparent (x = 100), 1 = parent (x = 200), 2..4 = child
  m.vertices = {vertex(100, 0, 0), vertex(200, 0, 0), vertex(0, 0, 0), vertex(1, 0, 0), vertex(0, 1, 0)};
  Node grand = node(1, -1, 0, 0, 1, 0, 0);
  Node parent = node(2, 0, 0, 1, 1, 0, 0);
  Node child = node(3, 1, 0, 2, 3, 0, 1);
  m.nodes = {grand, parent, child};
  m.triangles = {triangle(0, 1, kLinkedVertexBit | 0, 0)};

  SUBCASE("visible parent: the linked object is the parent") {
    const ModelMesh mesh = buildRestPoseMesh(m);
    REQUIRE(mesh.vertices.size() == 3);
    CHECK(mesh.vertices[2].position[0] == doctest::Approx(200));
  }
  SUBCASE("hidden parent (flags & 1): one hop to the grandparent, not a chain") {
    m.nodes[1].flags = 0x01;
    const ModelMesh mesh = buildRestPoseMesh(m);
    REQUIRE(mesh.vertices.size() == 3);
    CHECK(mesh.vertices[2].position[0] == doctest::Approx(100));
  }
  SUBCASE("root without parent: linked vertex not found, triangle skipped") {
    m.nodes[2].parent = -1;
    const ModelMesh mesh = buildRestPoseMesh(m);
    CHECK(mesh.vertices.empty());
    CHECK(mesh.skippedTriangles == 1);
  }
}

TEST_CASE("Mesh: quads split into two triangles, batched by texture and double-sidedness") {
  ThreeDoModel m;
  m.textures = {texture64(), texture64()};
  m.vertices = {vertex(0, 0, 0), vertex(1, 0, 0), vertex(1, 1, 0), vertex(0, 1, 0)};
  Node a = node(1, -1, 0, 0, 4, 0, 0);
  a.quadStart = 0;
  a.quadCount = 1;
  Node b = node(2, -1, 0x20000000, 0, 0, 0, 0);  // double-sided
  b.vertexStart = 0;
  b.vertexCount = 4;
  b.quadStart = 1;
  b.quadCount = 1;
  m.nodes = {a, b};
  Quad q;
  for (int k = 0; k < 4; ++k) q.v[k] = static_cast<uint16_t>(k);
  q.texture = 0;
  Quad q2 = q;
  q2.texture = 1;
  m.quads = {q, q2};

  const ModelMesh mesh = buildRestPoseMesh(m);
  CHECK(mesh.vertices.size() == 12);  // 2 quads = 4 triangles
  REQUIRE(mesh.batches.size() == 2);
  CHECK(mesh.batches[0].texture == 0);
  CHECK_FALSE(mesh.batches[0].doubleSided);
  CHECK(mesh.batches[1].texture == 1);
  CHECK(mesh.batches[1].doubleSided);
  CHECK(mesh.batches[1].firstVertex == 6);
}

// Corpus: every model's rest-pose mesh builds consistently. Needs the game installation (OMIKRON_GAME_DIR).
#include <cmath>
#include <cstdlib>

#include "core/game_files.h"
#include "core/game_models.h"

TEST_CASE("Corpus: rest-pose mesh of every game model") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const omikron::GameFiles files(gameDir);
  size_t models = 0, triangles = 0, skippedLinked = 0;
  for (const std::string& name : omikron::listThreeDoModels(files)) {
    const auto file = files.read("MESHES/" + name);
    REQUIRE(file.ok());
    const auto model = parseThreeDo(file.value());
    if (!model.ok()) continue;  // GUNBL2: version 3
    ++models;

    const ModelMesh mesh = buildRestPoseMesh(model.value());
    CHECK_MESSAGE(mesh.vertices.size() % 3 == 0, name);
    uint32_t covered = 0;
    for (const MeshBatch& b : mesh.batches) {
      CHECK_MESSAGE(b.texture < model.value().textures.size(), name);
      CHECK_MESSAGE(b.firstVertex == covered, name);
      CHECK_MESSAGE(b.vertexCount % 3 == 0, name);
      covered += b.vertexCount;
    }
    CHECK_MESSAGE(covered == mesh.vertices.size(), name);
    for (const MeshVertex& v : mesh.vertices) {
      for (float c : v.position) {
        if (!std::isfinite(c)) {
          FAIL_CHECK(name << ": non-finite position");
          break;
        }
      }
    }
    triangles += mesh.vertices.size() / 3;
    skippedLinked += mesh.skippedTriangles;
  }
  CHECK(models == 634);
  CHECK(triangles > 100000);
  MESSAGE(triangles << " drawable triangles, " << skippedLinked << " skipped");
}

TEST_CASE("Posed mesh: a rest bone gives the rest pose, a turned bone turns vertices around the pivot") {
  ThreeDoModel m;
  m.textures.push_back(texture64());
  m.vertices = {vertex(1, 0, 0), vertex(0, 1, 0), vertex(0, 0, 1)};
  Node n = node(1, -1, 0, 0, 3, 0, 1);
  n.pivot[0] = 10;
  n.pivot[1] = 20;
  n.pivot[2] = 30;
  m.nodes = {n};
  m.triangles = {triangle(0, 1, 2, 0)};
  const ModelMesh rest = buildRestPoseMesh(m);

  omikron::game::SkeletonPose::Bone bone;
  bone.position = {10, 20, 30};  // identity at its pivot
  const ModelMesh same = buildPosedMesh(m, {bone});
  REQUIRE(same.vertices.size() == rest.vertices.size());
  for (size_t i = 0; i < rest.vertices.size(); ++i)
    for (int a = 0; a < 3; ++a) {
      CHECK(same.vertices[i].position[a] == doctest::Approx(rest.vertices[i].position[a]));
      CHECK(same.vertices[i].normal[a] == doctest::Approx(rest.vertices[i].normal[a]));
    }

  // Rz(90°) as row vector: (1, 0, 0) -> (0, -1, 0); the bone moved by (1, 2, 3).
  bone.rotation = omikron::game::quaternionToMatrix({0.70710678f, 0, 0, 0.70710678f});
  bone.position = {11, 22, 33};
  const ModelMesh turned = buildPosedMesh(m, {bone});
  // vertex 0: (1, 0, 0) . Rz = (0, -1, 0), + (11, 22, 33) = (11, 21, 33) -> (x, -y, -z)
  CHECK(turned.vertices[0].position[0] == doctest::Approx(11).epsilon(1e-5));
  CHECK(turned.vertices[0].position[1] == doctest::Approx(-21).epsilon(1e-5));
  CHECK(turned.vertices[0].position[2] == doctest::Approx(-33).epsilon(1e-5));
  // normal (0, -1, 0) becomes (0, -1, 0) . Rz = (-1, 0, 0); the (x, -y, -z) conversion keeps it in x
  CHECK(turned.vertices[0].normal[0] == doctest::Approx(-1).epsilon(1e-5));
  CHECK(turned.vertices[0].normal[1] == doctest::Approx(0).epsilon(1e-5));

  // A bone array of the wrong size is ignored: back to the rest pose.
  const ModelMesh wrong = buildPosedMesh(m, {});
  CHECK(wrong.vertices[0].position[0] == doctest::Approx(rest.vertices[0].position[0]));
}
