#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

#include "game/effect_system.h"

// Smoothed tangent and angle of effect paths (flags 0x40, 0x80, 0x100) against the original machine code run in the emulator
// (`tools/gen_path_tangent_golden.py`): `GetPathTangent`, `ComputeInterpolatedPathAngle` (hence `CalculatePathAngle`),
// `ComputePathNodeOrientationMatrix(1, path)`, on 400 synthetic paths (open and closed, forward and reverse, null segments,
// nodes in another path's frame).

using namespace omikron;
using namespace omikron::game;

namespace {

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::stringstream ss(s);
  std::string item;
  while (std::getline(ss, item, sep)) out.push_back(item);
  return out;
}

float num(const std::string& s) { return static_cast<float>(std::strtod(s.c_str(), nullptr)); }

uint32_t bitsOf(float v) {
  uint32_t b;
  std::memcpy(&b, &v, 4);
  return b;
}

// Bit-identical, or both NaN.
bool same(float a, float b) { return (std::isnan(a) && std::isnan(b)) || bitsOf(a) == bitsOf(b); }

EffectSystem::PathProbe parsePath(const std::string& text) {
  const auto parts = split(text, '|');
  const auto head = split(parts[0], ',');
  EffectSystem::PathProbe p;
  p.def.id = std::atoi(head[0].c_str());
  p.def.flags = static_cast<uint32_t>(std::strtoul(head[1].c_str(), nullptr, 10));
  p.node = std::atoi(head[2].c_str());
  p.position = {num(head[3]), num(head[4]), num(head[5])};
  p.def.parentType = std::atoi(head[6].c_str());
  p.def.parentId = std::atoi(head[7].c_str());
  for (size_t i = 1; i < parts.size(); ++i) {
    const auto n = split(parts[i], ',');
    formats::SfxNode node;
    node.index = std::atoi(n[0].c_str());
    node.position = {num(n[1]), num(n[2]), num(n[3])};
    node.parentType = std::atoi(n[4].c_str());
    node.parentId = std::atoi(n[5].c_str());
    p.nodes.push_back(node);
  }
  return p;
}

}  // namespace

TEST_CASE("Effect paths: smoothed tangent, angle and matrix match the original machine code (400 paths)") {
  std::ifstream golden(std::string(OMIKRON_TEST_DATA_DIR) + "/path_tangent_golden.tsv");
  REQUIRE(golden.good());
  EffectSystem effects;
  std::string line;
  int cases = 0, smoothed = 0, angled = 0, blended = 0, nested = 0, tangentDiff = 0, angleDiff = 0, matrixDiff = 0;
  while (std::getline(golden, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto cols = split(line, '\t');
    REQUIRE(cols.size() == 7);
    CAPTURE(cols[1]);
    std::vector<EffectSystem::PathProbe> paths;
    for (const std::string& p : split(cols[3], ';')) paths.push_back(parsePath(p));
    const size_t index = static_cast<size_t>(std::atoi(cols[2].c_str()));
    const uint32_t flags = paths[index].def.flags;
    smoothed += (flags & 0x40) != 0;
    angled += (flags & 0x80) != 0;
    blended += (flags & 0x100) != 0;
    nested += paths.size() > 1;
    const auto want = split(cols[4], ',');
    const auto wantMatrix = split(cols[6], ',');
    const EffectSystem::PathProbeResult got = effects.probePath(paths, index);
    // Bit-exact for a path in world frame; in another path's frame, positions go through its matrix (`BuildEulerMatrixXYZ`, 1e-6
    // in the emulator), whose error scales with the coordinates: 1e-4 of the vector's scale (these cases test node choice, not rounding).
    const bool exact = paths.size() == 1;
    auto close = [&](float g, float w, float scale) {
      if (exact || std::isnan(w) || std::isnan(g)) return same(g, w);
      return std::fabs(g - w) <= 1e-4f * std::max(1.0f, scale);
    };
    float scale = 0;
    for (size_t c = 0; c < 3; ++c) scale = std::max(scale, std::fabs(num(want[c])));
    bool ok = true;
    for (size_t c = 0; c < 3; ++c) ok = ok && close(got.tangent[c], num(want[c]), scale);
    if (!ok) ++tangentDiff;
    CHECK_MESSAGE(ok, "tangent (" << got.tangent[0] << ", " << got.tangent[1] << ", " << got.tangent[2] << ") instead of " << cols[4]);
    const bool angleOk = close(got.angle, num(cols[5]), 1.0f);
    if (!angleOk) ++angleDiff;
    CHECK_MESSAGE(angleOk, "angle " << got.angle << " instead of " << cols[5]);
    bool matrixOk = true;
    for (size_t c = 0; c < 9; ++c) {  // 1e-6: the emulator is not ulp-exact on `BuildEulerMatrixXYZ` (as in `test_projection.cpp`)
      const float w = num(wantMatrix[c]);
      matrixOk = matrixOk && ((std::isnan(w) && std::isnan(got.matrix[c])) || std::fabs(got.matrix[c] - w) <= (exact ? 1e-6f : 1e-4f));
    }
    if (!matrixOk) ++matrixDiff;
    CHECK_MESSAGE(matrixOk, std::setprecision(9) << "matrix " << got.matrix[0] << "," << got.matrix[1] << "," << got.matrix[2] << "," << got.matrix[3] << "," << got.matrix[4] << "," << got.matrix[5] << "," << got.matrix[6] << "," << got.matrix[7] << "," << got.matrix[8] << " instead of " << cols[6]);
    ++cases;
  }
  MESSAGE(cases << " cases: " << smoothed << " smoothed, " << angled << " with angle, " << blended << " with blended angle, " << nested << " in another path's frame; diffs: " << tangentDiff
                << " tangents, " << angleDiff << " angles, " << matrixDiff << " matrices");
  CHECK(cases == 400);
  CHECK(smoothed > 50);
  CHECK(angled > 50);
  CHECK(blended > 50);
  CHECK(nested > 50);
}
