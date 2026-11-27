#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/three_do.h"

using namespace omikron;
using namespace omikron::formats;

namespace {

void put32(std::vector<uint8_t>& b, size_t off, uint32_t v) { std::memcpy(&b[off], &v, 4); }
void putF(std::vector<uint8_t>& b, size_t off, float v) { std::memcpy(&b[off], &v, 4); }
void put16(std::vector<uint8_t>& b, size_t off, uint16_t v) { std::memcpy(&b[off], &v, 2); }

// Minimal model: a root node (id 10) with 3 vertices and 1 triangle, a child (id 11) with 4 vertices and 1 quad.
// One material lists both nodes.
std::vector<uint8_t> makeModel() {
  const size_t rootOff = 0x2C, rootSize = 0x120;
  const size_t texOff = rootOff + rootSize;                 // no texture: empty table
  const size_t vertOff = texOff, triOff = vertOff + 7 * 0x20, quadOff = triOff + 0x1C;
  const size_t nodeOff = quadOff + 0x20, matOff = nodeOff + 2 * 0x8C, idsOff = matOff + 0x1C;
  std::vector<uint8_t> b(idsOff + 8, 0);

  put32(b, 0, kThreeDoMagic);
  put32(b, 4, kThreeDoVersion);
  put32(b, 8, static_cast<uint32_t>(rootOff));
  put32(b, 0x0C, static_cast<uint32_t>(texOff));
  put32(b, 0x10, static_cast<uint32_t>(vertOff));
  put32(b, 0x14, static_cast<uint32_t>(triOff));
  put32(b, 0x18, static_cast<uint32_t>(quadOff));
  put32(b, 0x1C, static_cast<uint32_t>(nodeOff));
  put32(b, 0x20, static_cast<uint32_t>(matOff));

  put32(b, rootOff + 0xB4, 10);       // root id
  putF(b, rootOff + 0xB8, 0.25f);     // minimum brightness
  put32(b, rootOff + 0xBC, 1);        // triangles
  put32(b, rootOff + 0xC0, 1);        // quads
  put32(b, rootOff + 0xC4, 7);        // vertices
  put32(b, rootOff + 0xD0, 0);        // textures
  put32(b, rootOff + 0xE0, 2);        // nodes
  put32(b, rootOff + 0xE4, 1);        // materials

  for (int i = 0; i < 7; ++i) {
    putF(b, vertOff + i * 0x20, static_cast<float>(i));  // x
    putF(b, vertOff + i * 0x20 + 0x18, 1.0f);
  }
  put16(b, triOff, 0);
  put16(b, triOff + 2, 1);
  put16(b, triOff + 4, 0x8002);  // linked-object vertex, not resolved by the loader
  b[triOff + 6] = 7;
  put32(b, triOff + 0x0C, kNoTexture);
  for (int k = 0; k < 4; ++k) put16(b, quadOff + 2 * k, static_cast<uint16_t>(k));

  auto node = [&](int i, uint32_t flags, uint32_t id, uint32_t parent, uint32_t child, uint32_t sib,
                  uint32_t nv, uint32_t nt, uint32_t nq, const char* name) {
    const size_t n = nodeOff + i * 0x8C;
    put32(b, n, flags);
    put32(b, n + 8, id);
    std::memcpy(&b[n + 0x10], name, std::strlen(name));
    put32(b, n + 0x30, parent);
    put32(b, n + 0x34, child);
    put32(b, n + 0x38, sib);
    put32(b, n + 0x40, nv);
    put32(b, n + 0x44, nt);
    put32(b, n + 0x48, nq);
  };
  node(0, 0x20000000, 10, 0xFFFFFFFF, 11, 0xFFFFFFFF, 3, 1, 0, "Racine");
  node(1, 0x1000, 11, 10, 0xFFFFFFFF, 0xFFFFFFFF, 4, 0, 1, "Enfant");

  std::memcpy(&b[matOff], "Mat", 3);
  put32(b, matOff + 0x14, 2);
  put32(b, matOff + 0x18, static_cast<uint32_t>(idsOff - matOff));
  put32(b, idsOff, 10);
  put32(b, idsOff + 4, 11);
  return b;
}

uint64_t fnv(uint64_t h, const std::vector<uint8_t>& data) {
  for (uint8_t b : data) h = (h ^ b) * 0x100000001B3ULL;
  return h;
}

template <class R>
std::string why(const R& r) {
  return r.ok() ? std::string() : r.error();
}

// Canonical model stream: same definition as tools/gen_three_do_golden.py.
class Stream {
 public:
  void u32(uint32_t v) { raw(&v, 4); }
  void i32(int v) { u32(static_cast<uint32_t>(v)); }
  void f32(float v) { raw(&v, 4); }
  void u8(uint8_t v) { bytes_.push_back(v); }
  void text(const std::string& s) {
    raw(s.data(), s.size());
    bytes_.push_back(0);
  }
  const std::vector<uint8_t>& bytes() const { return bytes_; }

 private:
  void raw(const void* p, size_t n) {
    const auto* c = static_cast<const uint8_t*>(p);
    bytes_.insert(bytes_.end(), c, c + n);
  }
  std::vector<uint8_t> bytes_;
};

uint64_t modelHash(const ThreeDoModel& m) {
  Stream s;
  s.u32(static_cast<uint32_t>(m.nodes.size()));
  s.u32(static_cast<uint32_t>(m.vertices.size()));
  s.u32(static_cast<uint32_t>(m.triangles.size()));
  s.u32(static_cast<uint32_t>(m.quads.size()));
  s.u32(static_cast<uint32_t>(m.materials.size()));
  s.u32(static_cast<uint32_t>(m.textures.size()));
  s.i32(m.topNode);
  s.f32(m.minBrightness);
  s.u32(m.lightCount);
  s.u32(static_cast<uint32_t>(m.touchSpheres.size()));
  for (const auto& t : m.touchSpheres) {
    s.f32(t.x);
    s.f32(t.y);
    s.f32(t.z);
    s.f32(t.radius);
  }
  for (const Node& n : m.nodes) {
    s.u32(n.flags);
    s.u32(n.id);
    s.u32(n.trackId);
    s.i32(n.parent);
    s.i32(n.firstChild);
    s.i32(n.nextSibling);
    s.i32(n.material);
    s.u32(n.vertexStart);
    s.u32(n.vertexCount);
    s.u32(n.triangleStart);
    s.u32(n.triangleCount);
    s.u32(n.quadStart);
    s.u32(n.quadCount);
    for (float f : n.pivot) s.f32(f);
    for (float f : n.restOffset) s.f32(f);
    for (float f : n.boundsCenter) s.f32(f);
    s.f32(n.boundsRadius);
    s.f32(n.sizeFactor);
    s.u32(n.flagsAfterLoad);
    s.text(n.name);
  }
  for (const Vertex& v : m.vertices) {
    for (float f : {v.x, v.y, v.z, v.nx, v.ny, v.nz, v.w}) s.f32(f);
    s.u32(v.color);
  }
  for (const Triangle& t : m.triangles) {
    for (int k = 0; k < 3; ++k) s.u32(t.v[k]);
    for (int k = 0; k < 3; ++k) {
      s.u32(t.uv[k][0]);
      s.u32(t.uv[k][1]);
    }
    s.u32(t.texture);
    for (float f : t.normal) s.f32(f);
  }
  for (const Quad& q : m.quads) {
    for (int k = 0; k < 4; ++k) s.u32(q.v[k]);
    for (int k = 0; k < 4; ++k) {
      s.u32(q.uv[k][0]);
      s.u32(q.uv[k][1]);
    }
    s.u32(q.texture);
    for (float f : q.normal) s.f32(f);
  }
  for (const Material& mat : m.materials) {
    s.text(mat.name);
    s.u32(static_cast<uint32_t>(mat.nodeIds.size()));
    for (uint32_t id : mat.nodeIds) s.u32(id);
  }
  return fnv(0xCBF29CE484222325ULL, s.bytes());
}

}  // namespace

TEST_CASE("3DO: minimal model ranges, hierarchy, material and flags") {
  const auto result = parseThreeDo(makeModel());
  REQUIRE_MESSAGE(result.ok(), why(result));
  const ThreeDoModel& m = result.value();

  REQUIRE(m.nodes.size() == 2);
  CHECK(m.vertices.size() == 7);
  CHECK(m.minBrightness == doctest::Approx(0.25f));
  CHECK(m.topNode == 0);

  // Ranges follow node order.
  CHECK(m.nodes[0].vertexStart == 0);
  CHECK(m.nodes[0].vertexCount == 3);
  CHECK(m.nodes[1].vertexStart == 3);
  CHECK(m.nodes[1].vertexCount == 4);
  CHECK(m.nodes[0].triangleStart == 0);
  CHECK(m.nodes[1].triangleStart == 1);
  CHECK(m.nodes[1].quadStart == 0);
  CHECK(m.nodes[1].quadCount == 1);

  // Hierarchy by id comparison; the 0xFFFFFFFF sentinel matches nothing.
  CHECK(m.nodes[0].parent == -1);
  CHECK(m.nodes[0].firstChild == 1);
  CHECK(m.nodes[1].parent == 0);
  CHECK(m.nodes[1].firstChild == -1);
  CHECK(m.nodes[0].name == "Racine");

  // Material, and linked vertex index kept as is.
  CHECK(m.nodes[0].material == 0);
  CHECK(m.nodes[1].material == 0);
  CHECK(m.materials[0].name == "Mat");
  CHECK(m.triangles[0].v[2] == (kLinkedVertexBit | 2));
  CHECK(m.triangles[0].uv[0][0] == 7);
  CHECK(m.triangles[0].texture == kNoTexture);

  // Flag 0x20000000: factor 0.7 and 0x1000 set; flag 0x1000 alone: factor 0.5.
  CHECK(m.nodes[0].sizeFactor == doctest::Approx(0.7f));
  CHECK((m.nodes[0].flagsAfterLoad & 0x1000) != 0);
  CHECK(m.nodes[1].sizeFactor == doctest::Approx(0.5f));
}

TEST_CASE("3DO: inconsistent models are rejected") {
  SUBCASE("root node not found") {
    auto b = makeModel();
    put32(b, 0x2C + 0xB4, 999);
    CHECK_FALSE(parseThreeDo(b).ok());
  }
  SUBCASE("node counts differ from tables") {
    auto b = makeModel();
    put32(b, 0x2C + 0xC4, 8);  // 8 vertices declared, 7 in the nodes
    CHECK_FALSE(parseThreeDo(b).ok());
  }
  SUBCASE("node table outside the file") {
    auto b = makeModel();
    b.resize(b.size() - 0x100);
    CHECK_FALSE(parseThreeDo(b).ok());
  }
  SUBCASE("version 3") {
    auto b = makeModel();
    put32(b, 4, 3);
    CHECK_FALSE(parseThreeDo(b).ok());
  }
}

// Needs the game installation (OMIKRON_GAME_DIR). Reference hashes from tools/gen_three_do_golden.py.
TEST_CASE("Corpus: the 635 .3DO files decode like the reference decoder") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }

  struct Row {
    std::string status;
    size_t nodes;
    uint64_t hash;
  };
  std::map<std::string, Row> golden;
  {
    std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/three_do_golden.tsv");
    REQUIRE(in.good());
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      std::istringstream ls(line);
      std::string path, status, n, hash;
      std::getline(ls, path, '\t');
      std::getline(ls, status, '\t');
      std::getline(ls, n, '\t');
      std::getline(ls, hash, '\t');
      golden[path] = {status, std::stoull(n), status == "ok" ? std::stoull(hash, nullptr, 16) : 0};
    }
  }
  REQUIRE(golden.size() == 635);

  const GameFiles files(gameDir);
  size_t counted = 0, rejected = 0, nodes = 0;
  size_t checkedIndices = 0;
  for (const char* dir : {"DECORS", "OBJETS", "PERSOS", "MISC"}) {
    const auto names = files.list(std::string("MESHES/") + dir);
    REQUIRE(names.ok());
    for (const std::string& name : names.value()) {
      std::string lowerName = name;
      std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(), ::tolower);
      if (lowerName.size() < 4 || lowerName.substr(lowerName.size() - 4) != ".3do") continue;
      ++counted;

      const std::string key = std::string(dir) + "/" + name;
      const auto it = golden.find(key);
      REQUIRE_MESSAGE(it != golden.end(), "missing from hashes: " << key);

      const auto file = files.read("MESHES/" + key);
      REQUIRE(file.ok());
      const auto model = parseThreeDo(file.value());

      if (it->second.status == "bad_version") {
        CHECK_MESSAGE(!model.ok(), key);
        ++rejected;
        continue;
      }
      REQUIRE_MESSAGE(model.ok(), key << ": " << why(model));
      const ThreeDoModel& m = model.value();
      CHECK_MESSAGE(m.nodes.size() == it->second.nodes, key);
      CHECK_MESSAGE(modelHash(m) == it->second.hash, key << ": hash differs");
      nodes += m.nodes.size();

      // Local vertex indices stay within the node's block (bit 0x8000 means the linked object).
      for (const Node& n : m.nodes) {
        for (uint32_t t = 0; t < n.triangleCount; ++t) {
          for (uint16_t v : m.triangles[n.triangleStart + t].v) {
            ++checkedIndices;
            if ((v & kLinkedVertexBit) == 0) CHECK_MESSAGE(v < n.vertexCount, key << ": " << n.name);
          }
        }
        for (uint32_t q = 0; q < n.quadCount; ++q) {
          for (uint16_t v : m.quads[n.quadStart + q].v) {
            CHECK_MESSAGE(v < n.vertexCount, key << ": " << n.name);  // quads have no link
          }
        }
      }
    }
  }
  CHECK(counted == 635);
  CHECK(rejected == 1);
  CHECK(nodes > 0);
  CHECK(checkedIndices > 0);
}

// --- Lights, named cameras and the AAPKAYL patch -----------------------------------------------

namespace {

// `makeModel()` plus two lights (header table +0x28) and two cameras (header +0x24).
std::vector<uint8_t> makeModelWithExtras() {
  std::vector<uint8_t> b = makeModel();
  const size_t rootOff = 0x2C;
  const size_t cameraOff = b.size();
  const size_t lightOff = cameraOff + 2 * 0x34;
  b.resize(lightOff + 2 * 0x130, 0);
  put32(b, 0x24, static_cast<uint32_t>(cameraOff));
  put32(b, 0x28, static_cast<uint32_t>(lightOff));
  put32(b, rootOff + 0xDC, 2);
  put32(b, rootOff + 0xE8, 99);  // the original overwrites it with root+0xF0: only +0xF0 counts
  put32(b, rootOff + 0xF0, 2);

  auto camera = [&](int i, const char* name, float px, float py, float pz, float tx, float ty, float tz, float roll,
                    float fov) {
    const size_t at = cameraOff + i * 0x34;
    std::memcpy(&b[at], name, std::strlen(name));
    putF(b, at + 0x14, px);
    putF(b, at + 0x18, py);
    putF(b, at + 0x1C, pz);
    putF(b, at + 0x20, tx);
    putF(b, at + 0x24, ty);
    putF(b, at + 0x28, tz);
    putF(b, at + 0x2C, roll);
    putF(b, at + 0x30, fov);
  };
  camera(0, "CAMERA", 1, 2, 3, 4, 5, 6, 0.5f, 80.0f);
  camera(1, "Camera01", -1, -2, -3, 0, 0, 0, 0, 60.0f);

  auto light = [&](int i, uint32_t flags, const char* name, float outer, float inner, float intensity) {
    const size_t at = lightOff + i * 0x130;
    put32(b, at, flags);
    std::memcpy(&b[at + 4], name, std::strlen(name));
    putF(b, at + 0x18, outer);
    putF(b, at + 0x1C, inner);
    putF(b, at + 0x20, intensity);
    putF(b, at + 0x24, 1.5f);
    putF(b, at + 0x28, 2.5f);
    b[at + 0x2C] = 0x11;  // blue
    b[at + 0x2D] = 0x22;  // green
    b[at + 0x2E] = 0x33;  // red
    return at;
  };
  size_t at = light(0, 0x40000002, "LIGHT0", 10, 4, 2.5f);
  putF(b, at + 0x30, 1);  // center
  putF(b, at + 0x34, 2);
  putF(b, at + 0x38, 3);
  putF(b, at + 0x50, 1);  // base point: straight above the center
  putF(b, at + 0x54, 12);
  putF(b, at + 0x58, 3);
  const float corners[4][3] = {{-5, 7, 0}, {6, 8, 1}, {-4, 9, -2}, {3, 6, 5}};
  for (int c = 0; c < 4; ++c)
    for (int k = 0; k < 3; ++k) putF(b, at + 0x70 + 0x20 * c + 4 * k, corners[c][k]);
  at = light(1, 0x12, "LIGHT1", 3, 1, 0.5f);
  putF(b, at + 0x50, 3);  // direction (3, 0, 4) / 5
  putF(b, at + 0x58, 4);
  return b;
}

}  // namespace

TEST_CASE("3DO: lights and named cameras of the minimal model") {
  const auto result = parseThreeDo(makeModelWithExtras());
  REQUIRE_MESSAGE(result.ok(), why(result));
  const ThreeDoModel& m = result.value();

  REQUIRE(m.lights.size() == 2);
  CHECK(m.lightCount == 2);  // root+0xF0, not root+0xE8
  const Light& l = m.lights[0];
  CHECK(l.flags == 0x40000002);
  CHECK(l.name == "LIGHT0");
  CHECK(l.outerRadius == 10);
  CHECK(l.innerRadius == 4);
  CHECK(l.intensity == 2.5f);
  CHECK(l.extent[0] == 1.5f);
  CHECK(l.extent[1] == 2.5f);
  CHECK(l.color[0] == 0x11);
  CHECK(l.color[1] == 0x22);
  CHECK(l.color[2] == 0x33);
  CHECK(l.corners[0][0] == -5);  // on disk, corner 0 is the file's
  CHECK(l.corners[3][2] == 5);

  // `ComputeDirectionVector`: normalized (base - center), squared radii.
  CHECK(l.direction[0] == 0);
  CHECK(l.direction[1] == 1);
  CHECK(l.direction[2] == 0);
  CHECK(l.outerRadiusSquared == 100);
  CHECK(l.innerRadiusSquared == 16);
  CHECK(m.lights[1].direction[0] == doctest::Approx(0.6f));
  CHECK(m.lights[1].direction[2] == doctest::Approx(0.8f));

  // `AllocateObjectLight`: the box holds the center, the base, the DIRECTION (in place of corner 0) and corners 1 to 3.
  float lo[3], hi[3];
  l.bounds(lo, hi);
  CHECK(lo[0] == -4);  // corner 2; corner 0 (-5) is overwritten by the direction
  CHECK(hi[0] == 6);
  CHECK(lo[1] == 1);   // direction (0, 1, 0) is lowest in Y: without overwriting corner 0 (7) it would be 2
  CHECK(hi[1] == 12);
  CHECK(lo[2] == -2);
  CHECK(hi[2] == 5);

  REQUIRE(m.cameras.size() == 2);
  CHECK(m.cameras[0].name == "CAMERA");
  CHECK(m.cameras[0].position[2] == 3);
  CHECK(m.cameras[0].target[0] == 4);
  CHECK(m.cameras[0].roll == 0.5f);
  CHECK(m.cameras[0].fov == 80.0f);
  CHECK(m.cameras[1].name == "Camera01");
  CHECK(m.cameras[1].fov == 60.0f);
}

TEST_CASE("3DO: no count means no light or camera; tables outside the file are rejected") {
  CHECK(parseThreeDo(makeModel()).value().lights.empty());
  CHECK(parseThreeDo(makeModel()).value().cameras.empty());
  SUBCASE("lights outside the file") {
    auto b = makeModelWithExtras();
    b.resize(b.size() - 0x130);
    CHECK_FALSE(parseThreeDo(b).ok());
  }
  SUBCASE("cameras outside the file") {
    auto b = makeModelWithExtras();
    put32(b, 0x24, static_cast<uint32_t>(b.size() - 0x34));
    CHECK_FALSE(parseThreeDo(b).ok());
  }
}

TEST_CASE("3DO: the AAPKAYL patch lists exact names, with a space") {
  CHECK(isAapkaylPath("MESHES\\DECORS\\AAPKAYL.3DO"));
  CHECK(isAapkaylPath("meshes\\decors\\aapkayl.3do"));  // `_stricmp`
  CHECK_FALSE(isAapkaylPath("MESHES\\DECORS\\AAPKAYL2.3DO"));
  CHECK_FALSE(isAapkaylPath("MESHES/DECORS/AAPKAYL.3DO"));

  ThreeDoModel m;
  for (const char* name : {"eclair c01", "Eclair c01", "eclair_c01", "lum ext0", "cent med", "lum fx30", "sol", "lum fx4"}) {
    Node n;
    n.name = name;
    m.nodes.push_back(n);
  }
  // Case-sensitive; "eclair_c01" (underscore) and "lum fx4" are not in the list.
  CHECK(aapkaylHiddenNodes(m) == std::vector<int>{0, 3, 4, 5});
}

// The 4179 lights and 666 cameras of the 634 version-4 models, against `tools/gen_three_do_extras_golden.py`.
TEST_CASE("Corpus: .3DO lights and cameras decode like the reference decoder") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  struct Row {
    std::string status;
    size_t lights, cameras;
    uint64_t hash;
  };
  std::map<std::string, Row> golden;
  {
    std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/three_do_extras_golden.tsv");
    REQUIRE(in.good());
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      std::istringstream ls(line);
      std::string path, status, l, c, hash;
      std::getline(ls, path, '\t');
      std::getline(ls, status, '\t');
      std::getline(ls, l, '\t');
      std::getline(ls, c, '\t');
      std::getline(ls, hash, '\t');
      golden[path] = {status, std::stoull(l), std::stoull(c), status == "ok" ? std::stoull(hash, nullptr, 16) : 0};
    }
  }
  REQUIRE(golden.size() == 635);

  const GameFiles files(gameDir);
  size_t lights = 0, cameras = 0, models = 0, degenerate = 0;
  double worstDirection = 0, worstRadius = 0;
  for (const char* dir : {"DECORS", "OBJETS", "PERSOS", "MISC"}) {
    const auto names = files.list(std::string("MESHES/") + dir);
    REQUIRE(names.ok());
    for (const std::string& name : names.value()) {
      std::string lowerName = name;
      std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(), ::tolower);
      if (lowerName.size() < 4 || lowerName.substr(lowerName.size() - 4) != ".3do") continue;
      const std::string key = std::string(dir) + "/" + name;
      const auto it = golden.find(key);
      REQUIRE_MESSAGE(it != golden.end(), key);
      if (it->second.status == "bad_version") continue;

      const auto file = files.read("MESHES/" + key);
      REQUIRE(file.ok());
      const auto parsed = parseThreeDo(file.value());
      REQUIRE_MESSAGE(parsed.ok(), key << ": " << why(parsed));
      const ThreeDoModel& m = parsed.value();
      ++models;
      CHECK_MESSAGE(m.lights.size() == it->second.lights, key);
      CHECK_MESSAGE(m.cameras.size() == it->second.cameras, key);

      Stream s;
      s.u32(static_cast<uint32_t>(m.lights.size()));
      s.u32(static_cast<uint32_t>(m.cameras.size()));
      for (const Light& l : m.lights) {
        s.u32(l.flags);
        s.text(l.name);
        for (float f : {l.outerRadius, l.innerRadius, l.intensity, l.extent[0], l.extent[1]}) s.f32(f);
        for (uint8_t c : l.color) s.u8(c);
        for (float f : l.center) s.f32(f);
        for (float f : l.base) s.f32(f);
        for (const auto& corner : l.corners)
          for (float f : corner) s.f32(f);
      }
      for (const SceneCamera& c : m.cameras) {
        s.text(c.name);
        s.u32(c.word10);
        for (float f : c.position) s.f32(f);
        for (float f : c.target) s.f32(f);
        s.f32(c.roll);
        s.f32(c.fov);
      }
      CHECK_MESSAGE(fnv(0xCBF29CE484222325ULL, s.bytes()) == it->second.hash, key << ": hash differs");

      // `ComputeDirectionVector` results, recomputed in double precision.
      for (const Light& l : m.lights) {
        const double d[3] = {double{l.base[0]} - l.center[0], double{l.base[1]} - l.center[1],
                             double{l.base[2]} - l.center[2]};
        const double length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (length == 0) {
          ++degenerate;  // base == center: the original divides by zero too
          continue;
        }
        for (int k = 0; k < 3; ++k) worstDirection = std::max(worstDirection, std::abs(l.direction[k] - d[k] / length));
        for (const auto& [squared, radius] : {std::pair{l.outerRadiusSquared, l.outerRadius}, std::pair{l.innerRadiusSquared, l.innerRadius}}) {
          const double exact = double{radius} * radius;
          if (exact != 0) worstRadius = std::max(worstRadius, std::abs(double{squared} - exact) / exact);
        }
      }
      lights += m.lights.size();
      cameras += m.cameras.size();
    }
  }
  CHECK(models == 634);
  CHECK(lights == 4179);
  CHECK(cameras == 666);
  CHECK(worstDirection < 1e-6);
  CHECK(worstRadius < 1e-7);  // the square is rounded once in single precision (half ulp: 6e-8)
  MESSAGE("lights " << lights << ", cameras " << cameras << ", degenerate " << degenerate << ", direction error "
                      << worstDirection << ", relative radius² error " << worstRadius);
}
