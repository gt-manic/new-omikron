#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "render/cpu_pipeline.h"
#include "render/projection.h"

// Animated colors of a lit node (`ApplyAnimatedVertexColor` (0x494180)) against the original machine code run in the emulator
// (`tools/gen_animated_color_golden.py`: `InitializeColorTables`, `SetupCameraProjection`, then the function): 120 nodes, varied
// cameras and viewports (red reads the 64 projection bytes below the saturation table), arbitrary wave phases and angles.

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

std::vector<uint32_t> hexes(const std::string& s) {
  std::vector<uint32_t> out;
  for (const std::string& h : split(s, ',')) out.push_back(static_cast<uint32_t>(std::strtoul(h.c_str(), nullptr, 16)));
  return out;
}

}  // namespace

TEST_CASE("Animated color: ApplyAnimatedVertexColor matches the original machine code on 120 nodes") {
  std::ifstream golden(std::string(OMIKRON_TEST_DATA_DIR) + "/animated_color_golden.tsv");
  REQUIRE(golden.good());
  static constexpr int kWave[32] = {0, 10, 13, 18, 28, 32, 48, 56, 64, 56, 48, 32, 28, 18, 13, 10, 0, -10, -13, -18, -28, -32, -48, -56, -64, -56, -48, -32, -28, -18, -13, -10};
  std::string line;
  int cases = 0, vertices = 0, belowTable = 0, mismatches = 0;
  while (std::getline(golden, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto cols = split(line, '\t');
    REQUIRE(cols.size() == 15);
    CAPTURE(cols[1]);
    SceneView v;
    v.fov = std::stof(cols[2]);
    const auto pos = split(cols[3], ','), target = split(cols[4], ',');
    for (int k = 0; k < 3; ++k) {
      v.cameraPosition[k] = std::stof(pos[static_cast<size_t>(k)]);
      v.cameraTarget[k] = std::stof(target[static_cast<size_t>(k)]);
    }
    v.roll = std::stof(cols[5]);
    v.viewportWidth = static_cast<uint16_t>(std::stoi(cols[6]));
    v.viewportHeight = static_cast<uint16_t>(std::stoi(cols[7]));
    v.nearClip = std::stof(cols[8]);
    v.setClipDistances(std::stof(cols[9]));
    const Projection p = setupCameraProjection(v);
    PipelineSettings settings;
    settings.waveBase = std::stoi(cols[10]);
    settings.envMapAngle = std::stof(cols[11]);
    const auto colors = hexes(cols[12]), lit = hexes(cols[13]), want = hexes(cols[14]);
    REQUIRE(colors.size() == lit.size());
    REQUIRE(colors.size() == want.size());
    std::vector<formats::Vertex> verts(colors.size());
    std::vector<ProjectedVertex> out(colors.size());
    for (size_t k = 0; k < colors.size(); ++k) {
      verts[k].color = colors[k];
      out[k].color = lit[k];
    }
    applyAnimatedVertexColor(p, settings, 0, verts, out);
    const int angle = static_cast<uint8_t>(static_cast<int>(settings.envMapAngle)) >> 2;
    for (size_t k = 0; k < colors.size(); ++k) {
      const int w = kWave[(2 * static_cast<int>(k) + settings.waveBase + angle) & 0x1f];
      if (static_cast<int>((colors[k] >> 16) & 0xff) + 3 * w - 128 < -256) ++belowTable;
      if (out[k].color != want[k]) ++mismatches;
      CHECK_MESSAGE(out[k].color == want[k], "vertex " << k << ": " << std::hex << out[k].color << " instead of " << want[k]);
      ++vertices;
    }
    ++cases;
  }
  MESSAGE(cases << " nodes, " << vertices << " vertices (" << belowTable << " with red below the table); " << mismatches << " mismatches");
  CHECK(cases == 120);
  CHECK(belowTable > 20);
}
