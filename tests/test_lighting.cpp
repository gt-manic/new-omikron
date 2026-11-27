#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "render/lighting.h"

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

}  // namespace

// Golden: `ComputeVertexLighting` machine code run in the x86/x87 emulator (`tools/gen_lighting_golden.py`). 120 nodes with
// random matrices and normals, one light each (intensity 0.05 to 3, both branches), one node in 17 flagged 0x3000000 (unlit).
TEST_CASE("Lighting: ComputeVertexLighting matches the original on 120 cases") {
  std::ifstream golden(std::string(OMIKRON_TEST_DATA_DIR) + "/lighting_golden.tsv");
  REQUIRE(golden.good());
  std::string line;
  size_t cases = 0, vertices = 0, differing = 0, lit = 0;
  int worst = 0;
  while (std::getline(golden, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto cols = split(line, '\t');
    REQUIRE(cols.size() == 12);
    const uint32_t flags = static_cast<uint32_t>(std::stoul(cols[1]));
    const auto t = split(cols[2], ',');
    const auto mat = split(cols[3], ',');
    formats::Vec3 node = {std::stof(t[0]), std::stof(t[1]), std::stof(t[2])};
    game::Mat3 m;
    for (size_t k = 0; k < 9; ++k) m[k] = std::stof(mat[k]);
    std::vector<formats::Vertex> verts;
    std::vector<uint32_t> colors, base;
    for (const std::string& v : split(cols[4], ';')) {
      const auto parts = split(v, ':');
      const auto n = split(parts[0], ',');
      const auto c = split(parts[1], ',');
      formats::Vertex vx;
      vx.nx = std::stof(n[0]);
      vx.ny = std::stof(n[1]);
      vx.nz = std::stof(n[2]);
      verts.push_back(vx);
      colors.push_back((static_cast<uint32_t>(std::stoi(c[0])) << 16) | (static_cast<uint32_t>(std::stoi(c[1])) << 8) | static_cast<uint32_t>(std::stoi(c[2])));
    }
    base = colors;
    formats::Light l;
    l.outerRadius = std::stof(cols[5]);
    l.innerRadius = std::stof(cols[6]);
    l.intensity = std::stof(cols[7]);
    l.outerRadiusSquared = static_cast<float>(static_cast<double>(l.outerRadius) * l.outerRadius);
    l.innerRadiusSquared = static_cast<float>(static_cast<double>(l.innerRadius) * l.innerRadius);
    const auto lc = split(cols[8], ',');
    l.color[0] = static_cast<uint8_t>(std::stoi(lc[0]));
    l.color[1] = static_cast<uint8_t>(std::stoi(lc[1]));
    l.color[2] = static_cast<uint8_t>(std::stoi(lc[2]));
    ViewLight vl;
    const auto lp = split(cols[9], ',');
    const auto ld = split(cols[10], ',');
    for (size_t k = 0; k < 3; ++k) {
      vl.position[k] = std::stof(lp[k]);
      vl.direction[k] = std::stof(ld[k]);
    }
    vl.outerRadius = l.outerRadius;
    vl.innerRadius = l.innerRadius;
    vl.outerRadiusSquared = l.outerRadiusSquared;
    vl.innerRadiusSquared = l.innerRadiusSquared;
    vl.intensity = l.intensity;
    vl.colorBlue = l.color[0];
    vl.colorGreen = l.color[1];
    vl.colorRed = l.color[2];
    computeVertexLighting(vl, node, m, flags, verts, colors);
    const auto expected = split(cols[11], ',');
    REQUIRE(expected.size() == colors.size());
    for (size_t i = 0; i < colors.size(); ++i) {
      ++vertices;
      const uint32_t want = static_cast<uint32_t>(std::stoul(expected[i]));
      if (want != base[i]) ++lit;
      if (colors[i] != want) {
        ++differing;
        for (int shift = 0; shift < 24; shift += 8) worst = std::max(worst, std::abs(static_cast<int>((colors[i] >> shift) & 0xff) - static_cast<int>((want >> shift) & 0xff)));
      }
    }
    ++cases;
  }
  MESSAGE(cases << " cases, " << vertices << " vertices, " << lit << " lit; differing: " << differing << " (max channel gap " << worst << ")");
  CHECK(cases == 120);
  CHECK(lit > 100);
  CHECK(differing == 0);
}
