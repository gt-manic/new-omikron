#include <doctest/doctest.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/animation.h"
#include "game/animation_math.h"

using namespace omikron;
using namespace omikron::formats;
using namespace omikron::game;

namespace {

bool near(float a, float b, float eps = 1e-5f) { return std::fabs(a - b) <= eps; }

Quat axisAngle(float x, float y, float z, float degrees) {
  const float h = degrees * 0.5f * 0.017453292519943295f;
  const float n = std::sqrt(x * x + y * y + z * z);
  const float s = std::sin(h) / n;
  return {std::cos(h), x * s, y * s, z * s};
}

float norm(const Quat& q) { return std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]); }

}  // namespace

TEST_CASE("Animation math: slerp has exact ends, handles identity, interpolates w linearly") {
  const Quat a = axisAngle(0, 0, 1, 20), b = axisAngle(0, 0, 1, 80);
  const Quat start = slerpQuaternion(a, b, 0), end = slerpQuaternion(a, b, 256);
  for (int i = 0; i < 4; ++i) {
    CHECK(near(start[i], a[i], 2e-6f));
    CHECK(near(end[i], b[i], 2e-6f));
  }
  // Not a standard slerp: the output w is the LINEAR interpolation of the input w; the vector part follows the axis (here Z)
  // with the norm that makes the quaternion unit. A standard slerp would give 50 degrees.
  const Quat mid = slerpQuaternion(a, b, 128);
  const float w = 0.5f * (a[0] + b[0]);
  CHECK(near(mid[0], w, 1e-6f));
  CHECK(near(mid[3], std::sqrt(1.0f - w * w), 2e-5f));
  CHECK(near(mid[1], 0.0f, 1e-6f));
  CHECK(near(norm(mid), 1.0f, 1e-5f));
  CHECK(std::fabs(2.0f * std::acos(mid[0]) * 57.29578f - 50.0f) > 5.0f);  // clearly differs from a standard slerp on a large arc

  // Two identical quaternions: the same quaternion (same axis, linear blend).
  const Quat same = slerpQuaternion(a, a, 77);
  for (int i = 0; i < 4; ++i) CHECK(near(same[i], a[i], 1e-5f));

  // Identity (w = 1: sin 0 = 0, "s1 == 0" branch) to a 90-degree rotation about X: w = (1 + cos 45) / 2; the axis is interpolated
  // from a null axis with phi = acos(0) = pi/2, hence a vector part sin(output theta) x sin(t pi/2): the quaternion is NOT unit
  // (a quirk of the original, shared by the reference decoder).
  const Quat id = {1, 0, 0, 0};
  const Quat q = slerpQuaternion(id, axisAngle(1, 0, 0, 90), 128);
  const float wq = 0.5f * (1.0f + std::cos(0.7853982f));
  CHECK(near(q[0], wq, 2e-6f));
  CHECK(near(q[1], std::sqrt(1.0f - wq * wq) * std::sin(0.7853982f), 2e-5f));
  CHECK(near(q[2], 0.0f, 1e-6f));
  CHECK(norm(q) < 0.99f);
}

TEST_CASE("Animation math: slerp factor is an integer, t = factor / 256, unclamped") {
  const Quat a = axisAngle(0, 0, 1, 20), b = axisAngle(0, 0, 1, 60);
  // factor 384: t = 1.5, w = 1.5 w2 - 0.5 w1 (linear extrapolation of w), axis unchanged
  const Quat x = slerpQuaternion(a, b, 384);
  const float w = 1.5f * b[0] - 0.5f * a[0];
  CHECK(near(x[0], w, 1e-5f));
  CHECK(near(x[3], std::sqrt(1.0f - w * w), 5e-5f));
  CHECK(near(norm(x), 1.0f, 1e-5f));
}

TEST_CASE("Animation math: slerp to a negated quaternion takes the shortest path") {
  const Quat a = axisAngle(0, 0, 1, 30), b = axisAngle(0, 0, 1, 50);
  const Quat nb = {-b[0], -b[1], -b[2], -b[3]};
  const Quat m1 = slerpQuaternion(a, b, 128), m2 = slerpQuaternion(a, nb, 128);
  // same rotation (up to sign)
  const float d = std::fabs(m1[0] * m2[0] + m1[1] * m2[1] + m1[2] * m2[2] + m1[3] * m2[3]);
  CHECK(d > 0.9999f);
}

TEST_CASE("Animation math: slerp produces no NaN on common degenerate inputs") {
  const Quat id = {1, 0, 0, 0};
  const Quat r = slerpQuaternion(id, id, 100);
  for (float c : r) CHECK(std::isfinite(c));
  // exact w = 1 on one input (sin 0 = 0): s1 == 0 / s2 == 0 branches
  const Quat t = axisAngle(1, 0, 0, 60);
  for (float c : slerpQuaternion(id, t, 100)) CHECK(std::isfinite(c));
  for (float c : slerpQuaternion(t, id, 100)) CHECK(std::isfinite(c));
}

TEST_CASE("Animation math: orientation matrix for pure yaw, forward is -Z, determinant 1") {
  const Mat3 m = orientationMatrix(0, 90, 0);
  // [[cos, 0, sin], [0, 1, 0], [-sin, 0, cos]] at 90 degrees: (0, 0, -1) . M = (sin, 0, -cos) = (1, 0, 0)
  const Vec3 f = transform({0, 0, -1}, m);
  CHECK(near(f[0], 1)); CHECK(near(f[1], 0)); CHECK(near(f[2], 0));
  const Mat3 id = orientationMatrix(0, 0, 0);
  for (int i = 0; i < 9; ++i) CHECK(near(id[i], kIdentity3[i]));
  const Mat3 g = orientationMatrix(12, 37, -20);
  const float det = g[0] * (g[4] * g[8] - g[5] * g[7]) - g[1] * (g[3] * g[8] - g[5] * g[6]) + g[2] * (g[3] * g[7] - g[4] * g[6]);
  CHECK(near(det, 1.0f, 1e-5f));
  // pure yaw of 180 degrees: forward becomes +Z
  const Vec3 back = transform({0, 0, -1}, orientationMatrix(0, 180, 0));
  CHECK(near(back[2], 1.0f));
}

namespace {

AnimTrack rootTrack(std::vector<Vec3> keys) {
  AnimTrack t;
  t.trackId = 2;
  t.positionKeys = std::move(keys);
  return t;
}

bool vnear(const Vec3& a, const Vec3& b, float eps = 1e-4f) { return near(a[0], b[0], eps) && near(a[1], b[1], eps) && near(a[2], b[2], eps); }

}  // namespace

TEST_CASE("Animation math: root key k is the displacement from frame k-1 to k") {
  // key 0 = start position (never integrated), then 1, 2, 4, 8 on Z
  const AnimTrack t = rootTrack({{100, 100, 100}, {0, 0, 1}, {0, 0, 2}, {0, 0, 4}, {0, 0, 8}});
  CHECK(vnear(interpolateTrackPosition(t, nullptr, 0, 1), {0, 0, 1}));
  CHECK(vnear(interpolateTrackPosition(t, nullptr, 0, 2), {0, 0, 3}));
  CHECK(vnear(interpolateTrackPosition(t, nullptr, 1, 4), {0, 0, 14}));
  CHECK(vnear(interpolateTrackPosition(t, nullptr, 0, 4), {0, 0, 15}));
  // fractions: (1, 2] weighs 2; from 1.25 to 1.75: 0.5 x 2
  CHECK(vnear(interpolateTrackPosition(t, nullptr, 1.25f, 1.75f), {0, 0, 1}));
  // from 0.5 to 2.5: 0.5 x 1 + 1 x 2 + 0.5 x 4
  CHECK(vnear(interpolateTrackPosition(t, nullptr, 0.5f, 2.5f), {0, 0, 4.5f}));
  // empty window
  CHECK(vnear(interpolateTrackPosition(t, nullptr, 2, 2), {0, 0, 0}));
  CHECK(vnear(interpolateTrackPosition(t, nullptr, 2.4f, 2.4f), {0, 0, 0}));
  // additive over an arbitrary split
  const Vec3 whole = interpolateTrackPosition(t, nullptr, 0.3f, 3.9f);
  const Vec3 p1 = interpolateTrackPosition(t, nullptr, 0.3f, 2.2f), p2 = interpolateTrackPosition(t, nullptr, 2.2f, 3.9f);
  CHECK(vnear(whole, {p1[0] + p2[0], p1[1] + p2[1], p1[2] + p2[2]}, 1e-3f));
}

TEST_CASE("Animation math: root motion through the row-vector orientation matrix gives world displacement") {
  const AnimTrack t = rootTrack({{0, 0, 0}, {0, 0, -3}, {0, 0, -3}});  // moves 3 per frame toward -Z
  const Mat3 yaw90 = orientationMatrix(0, 90, 0);
  const Vec3 d = interpolateTrackPosition(t, &yaw90, 0, 2);
  CHECK(vnear(d, {6, 0, 0}, 1e-3f));  // at 90 degrees forward is +X
  const Mat3 yaw180 = orientationMatrix(0, 180, 0);
  CHECK(vnear(interpolateTrackPosition(t, &yaw180, 0, 1), {0, 0, 3}, 1e-3f));
}

TEST_CASE("Animation math: a missing root key counts as zero") {
  const AnimTrack t = rootTrack({{0, 0, 0}, {0, 0, 1}});
  CHECK(vnear(interpolateTrackPosition(t, nullptr, 0, 5), {0, 0, 1}));
  CHECK(vnear(interpolateTrackPosition(rootTrack({}), nullptr, 0, 5), {0, 0, 0}));
}

TEST_CASE("Animation math: slerp and root motion match the reference decoder on game data") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  std::ifstream golden(std::string(OMIKRON_TEST_DATA_DIR) + "/anim_math_golden.tsv");
  REQUIRE(golden.good());
  const GameFiles files(gameDir);

  std::map<std::string, AnimBank> banks;
  auto bankOf = [&](const std::string& source) -> const AnimBank* {
    const auto found = banks.find(source);
    if (found != banks.end()) return &found->second;
    const size_t hash = source.find('#');
    const auto bytes = files.read("ANIMS/" + source.substr(0, hash));
    if (!bytes.ok()) return nullptr;
    if (hash == std::string::npos) {
      auto bank = parse3da(bytes.value());
      return bank.ok() ? &(banks[source] = std::move(bank.value())) : nullptr;
    }
    const auto ani = parseAni(bytes.value());
    if (!ani.ok()) return nullptr;
    const AniClass* cls = ani.value().findClass(static_cast<uint32_t>(std::stoul(source.substr(hash + 1))));
    if (!cls) return nullptr;
    for (const AniAnimation& a : cls->animations)
      if (a.hasBank) return &(banks[source] = a.bank);
    return nullptr;
  };

  static constexpr uint32_t kFactors[] = {0, 37, 64, 128, 200, 255, 256};
  static constexpr float kWindows[][2] = {{0.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, 0.5f}, {0.25f, 0.75f}, {1.0f, 2.0f},
                                          {1.5f, 4.25f}, {2.0f, 7.0f}, {3.3f, 3.3f}, {0.7f, 9.4f}};
  std::string line;
  size_t slerpLines = 0, rootLines = 0, samples = 0, movingRoots = 0;
  double worstSlerp = 0, worstRoot = 0;
  while (std::getline(golden, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream in(line);
    std::string kind, source, a, s1, s2, s3;
    std::getline(in, kind, '\t');
    std::getline(in, source, '\t');
    std::getline(in, a, '\t');
    std::getline(in, s1, '\t');
    std::getline(in, s2, '\t');
    std::getline(in, s3, '\t');
    const AnimBank* bank = bankOf(source);
    REQUIRE_MESSAGE(bank != nullptr, source);

    if (kind == "slerp") {
      double total = 0;
      size_t n = 0;
      for (size_t ti = 0; ti < bank->tracks.size(); ++ti) {
        const AnimTrack& t = bank->tracks[ti];
        if (t.trackId == kAnimNoTrackId) continue;
        for (size_t i = 0; i + 1 < t.rotationKeys.size(); i += 3)
          for (uint32_t f : kFactors) {
            const Quat q = slerpQuaternion(t.rotationKeys[i], t.rotationKeys[i + 1], f);
            total += static_cast<double>(((ti + 1) * (i + 1) * (f + 1)) % 97) * (q[0] + 2.0 * q[1] + 3.0 * q[2] + 5.0 * q[3]);
            ++n;
          }
      }
      const double expected = std::stod(s1);
      CHECK_MESSAGE(n == std::stoul(a), source);
      worstSlerp = std::max(worstSlerp, std::fabs(total - expected));
      CHECK_MESSAGE(std::fabs(total - expected) <= 2e-4 * std::max(1.0, std::fabs(expected)), source << " slerp: " << total << " instead of " << expected);
      ++slerpLines;
      samples += n;
    } else {
      const AnimTrack* root = nullptr;
      for (const AnimTrack& t : bank->tracks)
        if (!t.positionKeys.empty()) {
          root = &t;
          break;
        }
      REQUIRE_MESSAGE(root != nullptr, source);
      Mat3 matrix = kIdentity3;
      const bool hasMatrix = a != "none";
      if (hasMatrix) matrix = orientationMatrix(0, std::stof(a), 0);
      double sum[3] = {0, 0, 0};
      for (size_t w = 0; w < std::size(kWindows); ++w) {
        if (kWindows[w][1] > static_cast<float>(root->positionKeys.size())) continue;
        const Vec3 d = interpolateTrackPosition(*root, hasMatrix ? &matrix : nullptr, kWindows[w][0], kWindows[w][1]);
        for (int c = 0; c < 3; ++c) sum[c] += static_cast<double>(w + 1) * d[c];
      }
      const double expected[3] = {std::stod(s1), std::stod(s2), std::stod(s3)};
      for (int c = 0; c < 3; ++c) {
        worstRoot = std::max(worstRoot, std::fabs(sum[c] - expected[c]));
        CHECK_MESSAGE(std::fabs(sum[c] - expected[c]) <= 1e-4 * std::max(1.0, std::fabs(expected[c])), source << " yaw " << a << " axis " << c << ": " << sum[c] << " instead of " << expected[c]);
      }
      movingRoots += (std::fabs(expected[0]) + std::fabs(expected[1]) + std::fabs(expected[2])) > 1.0;
      ++rootLines;
    }
  }
  MESSAGE(slerpLines << " slerp banks (" << samples << " interpolations), " << rootLines << " root motion lines (" << movingRoots
                     << " non-zero); worst errors " << worstSlerp << " and " << worstRoot);
  CHECK(slerpLines > 20);
  CHECK(movingRoots > 20);
}
