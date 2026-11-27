#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <memory>

#include "formats/three_do.h"
#include "game/scene_nodes.h"
#include "render/cpu_pipeline.h"
#include "render/draw_list.h"

using namespace omikron;
using namespace omikron::render;

namespace {

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::stringstream ss(s);
  std::string item;
  while (std::getline(ss, item, sep)) out.push_back(item);
  return out;
}

float ulpDistance(float a, float b) {
  if (a == b) return 0;
  const float scale = std::max({std::fabs(a), std::fabs(b), 1e-30f});
  return std::fabs(a - b) / (scale * 1.1920929e-7f);
}

}  // namespace

// Reference: the environment-map branch of `ProjectLitVertexList` (0x4947f0) and `ProjectScaledVertexList` (0x494e80, lit objects)
// run in the x86/x87 emulator (`tools/gen_env_projection_golden.py`) on 160 random nodes: matrices, scales, normals (some of
// length 1.04: `asin` out of domain, NaN), scroll, projection planes and colors, half with animated colors. View position, 1/z,
// z x 16384, screen position (with the environment-map path's UNscaled near-plane rejection), UV set 2 and color must match.
TEST_CASE("Environment map: vertex projection matches the original on 160 nodes") {
  std::ifstream golden(std::string(OMIKRON_TEST_DATA_DIR) + "/env_projection_golden.tsv");
  REQUIRE(golden.good());
  std::string line;
  size_t cases = 0, vertices = 0, clipped = 0, nans = 0, colorDiffs = 0;
  float worst = 0, worstUv = 0;
  while (std::getline(golden, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto cols = split(line, '\t');
    REQUIRE(cols.size() == 19);
    Projection projection;
    projection.nearClip = std::stof(cols[6]);
    projection.nearClipZ = static_cast<int32_t>(std::stof(cols[6]) * 16384.0f);
    projection.scaleX = std::stof(cols[7]);
    projection.scaleY = std::stof(cols[8]);
    projection.halfWidth = std::stof(cols[9]);
    projection.halfHeight = std::stof(cols[10]);
    PipelineSettings settings;
    settings.environmentMap = true;
    settings.envMapAngle = std::stof(cols[3]);
    settings.scrollU = std::stof(cols[4]);
    settings.scrollV = std::stof(cols[5]);
    settings.colorMin = static_cast<uint32_t>(std::stoul(cols[11]));
    settings.colorMax = static_cast<uint32_t>(std::stoul(cols[12]));
    settings.waveBase = std::stoi(cols[13]);
    const uint32_t flags = static_cast<uint32_t>(std::stoul(cols[2]));
    VertexProjectionParams params;
    params.lit = cols[1] == "1";
    params.animated = (flags & 0x08000000) != 0 && !params.lit;
    params.environment = true;
    const auto t = split(cols[14], ',');
    const auto s = split(cols[15], ',');
    const auto m = split(cols[16], ',');
    for (size_t k = 0; k < 3; ++k) {
      params.translation[k] = std::stof(t[k]);
      params.scale[k] = std::stof(s[k]);
    }
    for (size_t k = 0; k < 9; ++k) params.matrix[k] = std::stof(m[k]);
    std::vector<formats::Vertex> in;
    for (const std::string& v : split(cols[17], ';')) {
      const auto parts = split(v, ':');
      const auto p = split(parts[0], ',');
      const auto n = split(parts[1], ',');
      formats::Vertex vertex;
      vertex.x = std::stof(p[0]);
      vertex.y = std::stof(p[1]);
      vertex.z = std::stof(p[2]);
      vertex.nx = std::stof(n[0]);
      vertex.ny = std::stof(n[1]);
      vertex.nz = std::stof(n[2]);
      vertex.color = static_cast<uint32_t>(std::stoul(parts[2]));
      in.push_back(vertex);
    }
    std::vector<ProjectedVertex> out;
    projectVertices(projection, settings, params, in, out);
    const auto expected = split(cols[18], ';');
    REQUIRE(expected.size() == in.size());
    ++cases;
    for (size_t i = 0; i < in.size(); ++i) {
      const auto e = split(expected[i], ',');
      REQUIRE(e.size() == 10);
      const ProjectedVertex& p = out[i];
      ++vertices;
      const float view[3] = {std::stof(e[0]), std::stof(e[1]), std::stof(e[2])};
      for (int k = 0; k < 3; ++k) worst = std::max(worst, ulpDistance(p.view[k], view[k]));
      CHECK(p.zFixed == std::stoi(e[4]));
      const float rhw = std::stof(e[3]), sx = std::stof(e[5]), sy = std::stof(e[6]);
      if (rhw == 0.0f) ++clipped;
      worst = std::max({worst, ulpDistance(p.rhw, rhw), ulpDistance(p.sx, sx), ulpDistance(p.sy, sy)});
      const float u2 = std::stof(e[7]), v2 = std::stof(e[8]);
      if (std::isnan(u2) || std::isnan(v2)) {
        ++nans;
        CHECK(std::isnan(p.u2) == std::isnan(u2));
        CHECK(std::isnan(p.v2) == std::isnan(v2));
      } else {
        worstUv = std::max({worstUv, ulpDistance(p.u2, u2), ulpDistance(p.v2, v2)});
      }
      // Animated: bytes 0 to 2 only (the original does not write byte 3); otherwise the whole dword.
      const uint32_t color = static_cast<uint32_t>(std::stoul(e[9]));
      if ((params.animated ? (p.color & 0xFFFFFF) : p.color) != (params.animated ? (color & 0xFFFFFF) : color)) ++colorDiffs;
    }
  }
  CHECK(cases == 160);
  CHECK(vertices > 800);
  CHECK(clipped > 0);  // near-plane rejection is exercised
  CHECK(nans > 0);     // so is `asin` out of domain
  CHECK(colorDiffs == 0);
  CHECK(worst <= 4.0f);
  CHECK(worstUv <= 8.0f);
  MESSAGE(cases << " nodes, " << vertices << " vertices (" << clipped << " near-plane rejected, " << nans << " NaN UVs); max error "
                << worst << " ulp, UV " << worstUv << " ulp");
}

namespace {

// A triangle with distinct normals, in front of the camera, in a root node carrying `nodeFlags`.
std::shared_ptr<formats::ThreeDoModel> envTriangle(uint32_t nodeFlags) {
  auto m = std::make_shared<formats::ThreeDoModel>();
  formats::TextureDescriptor d;
  d.width = d.height = 64;
  d.formatCode = 4;
  m->textures.push_back(d);
  const float normals[3][3] = {{0, 0, -1}, {0.6f, 0, -0.8f}, {0, 0.6f, -0.8f}};
  for (int k = 0; k < 3; ++k) {
    formats::Vertex v;
    v.x = k == 1 ? 50.0f : 0.0f;
    v.y = k == 2 ? 50.0f : 0.0f;
    v.z = 0;
    v.nx = normals[k][0];
    v.ny = normals[k][1];
    v.nz = normals[k][2];
    v.color = 0x00808080;
    m->vertices.push_back(v);
  }
  formats::Triangle t;
  t.v[0] = 0;
  t.v[1] = 1;
  t.v[2] = 2;
  t.texture = 0;
  m->triangles.push_back(t);
  formats::Node n;
  n.id = 1;
  n.name = "chrome";
  n.flags = nodeFlags | 0x20000000;  // double-sided: winding does not matter here
  n.flagsAfterLoad = nodeFlags | 0x20000000;
  n.pivot[2] = 500.0f;
  n.parent = n.firstChild = n.nextSibling = -1;
  n.vertexCount = 3;
  n.triangleCount = 1;
  n.boundsRadius = 100.0f;
  m->nodes.push_back(n);
  m->topNode = 0;
  return m;
}

std::vector<DrawBatch> drawEnvTriangle(uint32_t nodeFlags, bool environmentMap) {
  const auto model = envTriangle(nodeFlags);
  game::SceneNodeTree tree(model);
  tree.applyTransforms(tree.top());
  SceneView view;
  view.setClipDistances(7874.0f);
  PipelineSettings settings;
  settings.environmentMap = environmentMap;
  settings.scrollU = 0.25f;
  settings.scrollV = 0.5f;
  SceneRasterList list(view, settings);
  const std::vector<uint16_t> pages = {3};
  list.submitScene(tree, 0, *model, pages);
  DrawListSettings dls;
  dls.screenWidth = 1280;
  return buildDrawBatches(list, view, dls);
}

}  // namespace

TEST_CASE("Environment map: bucket bit 0x40 and UV set 2 only when the map is enabled and the node flagged") {
  const auto on = drawEnvTriangle(0x04000000, true);
  REQUIRE(on.size() == 1);
  CHECK((on[0].bucket & 0x40) != 0);
  CHECK((on[0].bucket & 0x3F) == 3);
  REQUIRE(on[0].vertices.size() == 3);
  // The three corners, in any order (submission may swap two). The view matrix is identity, so the rotated normal is the normal:
  // u2 = asin(x) x 2/pi + 0.5 + 2.5 x scrollU, v2 = asin(y) x 2/pi + 0.5 + 2.5 x scrollV.
  const double k = 0.6366197723675814, a = std::asin(0.6) * k;
  const double expected[3][2] = {{0.5 + 2.5 * 0.25, 0.5 + 2.5 * 0.5}, {a + 0.5 + 2.5 * 0.25, 0.5 + 2.5 * 0.5}, {0.5 + 2.5 * 0.25, a + 0.5 + 2.5 * 0.5}};
  for (const auto& e : expected) {
    bool found = false;
    for (const auto& v : on[0].vertices) found = found || (std::fabs(v.u2 - e[0]) < 1e-5 && std::fabs(v.v2 - e[1]) < 1e-5);
    CHECK_MESSAGE(found, "expected UV 2 (", e[0], ", ", e[1], ")");
  }
  const auto off = drawEnvTriangle(0x04000000, false);
  REQUIRE(off.size() == 1);
  CHECK((off[0].bucket & 0x40) == 0);  // `IsEnvironmentMapEnabled` false: a single UV set
  const auto unmarked = drawEnvTriangle(0, true);
  REQUIRE(unmarked.size() == 1);
  CHECK((unmarked[0].bucket & 0x40) == 0);
  for (const auto& v : unmarked[0].vertices) CHECK(v.u2 == 0.0f);
}
