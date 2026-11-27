#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "render/projection.h"

using namespace omikron::render;

namespace {

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::stringstream ss(s);
  std::string item;
  while (std::getline(ss, item, sep)) out.push_back(item);
  return out;
}

std::vector<double> numbers(const std::string& s) {
  std::vector<double> out;
  for (const std::string& t : split(s, ',')) out.push_back(std::stod(t));
  return out;
}

}  // namespace

TEST_CASE("Projection: Ry.Rx.Rz Euler and direction matrix, simple cases") {
  const auto m = buildEulerMatrixXYZ(0.3f, 0.4f, 0.5f);
  CHECK(m[0] == doctest::Approx(0.86348f).epsilon(1e-4));
  CHECK(m[1] == doctest::Approx(-0.34059f).epsilon(1e-4));
  CHECK(m[2] == doctest::Approx(0.37203f).epsilon(1e-4));
  CHECK(m[5] == doctest::Approx(-0.29552f).epsilon(1e-4));
  // Looking along +Z without roll: identity (yaw 0, pitch acos(1) = 0).
  const auto id = buildDirectionMatrix(0, 0, 100, 0);
  for (size_t i = 0; i < 9; ++i) CHECK(id[i] == doctest::Approx(i % 4 == 0 ? 1.0f : 0.0f).epsilon(1e-6));
  // Looking along +X: yaw is π/2; the camera's +Z lands on world +X, i.e. the Z column of the row-vector matrix.
  const auto east = buildDirectionMatrix(100, 0, 0, 0);
  CHECK(east[2] == doctest::Approx(1.0f).epsilon(1e-5));
}

// Golden: the original machine code run in the x86/x87 emulator (`tools/gen_projection_golden.py`) on 160 random cameras
// (320 x 240 to 1280 x 720, fov 20 to 120 degrees, roll, vertical or axis-aligned views): scale, view matrix, translation,
// integer clip planes and frustum planes.
TEST_CASE("Projection: SetupCameraProjection and frustum match the original on 160 cameras") {
  std::ifstream golden(std::string(OMIKRON_TEST_DATA_DIR) + "/projection_golden.tsv");
  REQUIRE(golden.good());
  std::string line;
  size_t cases = 0;
  double worstScale = 0, worstView = 0, worstTranslation = 0, worstPlane = 0;
  size_t intMismatch = 0, viewBad = 0;
  while (std::getline(golden, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto cols = split(line, '\t');
    REQUIRE(cols.size() == 18);
    SceneView v;
    v.fov = std::stof(cols[2]);
    for (int k = 0; k < 3; ++k) {
      v.cameraPosition[k] = std::stof(cols[3 + static_cast<size_t>(k)]);
      v.cameraTarget[k] = std::stof(cols[6 + static_cast<size_t>(k)]);
    }
    v.roll = std::stof(cols[9]);
    v.viewportWidth = static_cast<uint16_t>(std::stoi(cols[10]));
    v.viewportHeight = static_cast<uint16_t>(std::stoi(cols[11]));
    v.nearClip = std::stof(cols[12]);
    v.setClipDistances(std::stof(cols[13]));
    const auto out = numbers(cols[14]);
    const auto ints = numbers(cols[15]);
    const auto floats = numbers(cols[16]);
    const auto planes = numbers(cols[17]);
    REQUIRE(out.size() == 14);
    REQUIRE(ints.size() == 4);
    REQUIRE(floats.size() == 5);
    REQUIRE(planes.size() == 16);

    const Projection p = setupCameraProjection(v);
    worstScale = std::max({worstScale, std::fabs(p.scaleX - out[0]) / std::fabs(out[0]), std::fabs(p.scaleY - out[1]) / std::fabs(out[1])});
    double viewError = 0;
    for (size_t k = 0; k < 9; ++k) viewError = std::max(viewError, std::fabs(p.view[k] - out[2 + k]));
    worstView = std::max(worstView, viewError);
    if (viewError > 1e-6) ++viewBad;
    for (size_t k = 0; k < 3; ++k) worstTranslation = std::max(worstTranslation, std::fabs(p.translation[k] - out[11 + k]) / (1.0 + std::fabs(out[11 + k])));
    if (p.nearBandZ != ints[0] || p.fadeZ != ints[1] || p.screenClipZ != ints[2] || p.nearClipZ != ints[3]) ++intMismatch;
    CHECK(p.halfWidth == doctest::Approx(floats[0]));
    CHECK(p.halfHeight == doctest::Approx(floats[1]));
    CHECK(p.nearScaleX == doctest::Approx(floats[2]).epsilon(1e-6));
    CHECK(p.nearScaleY == doctest::Approx(floats[3]).epsilon(1e-6));
    CHECK(p.invNearClip == doctest::Approx(floats[4]).epsilon(1e-6));

    const Frustum fr = computeFrustum(v, p);
    for (size_t k = 0; k < 4; ++k) {
      const double expected[4] = {planes[4 * k], planes[4 * k + 1], planes[4 * k + 2], planes[4 * k + 3]};
      const double got[4] = {fr[k].a, fr[k].b, fr[k].c, fr[k].d};
      for (int a = 0; a < 4; ++a) worstPlane = std::max(worstPlane, std::fabs(got[a] - expected[a]) / (1.0 + std::fabs(expected[a])));
    }
    ++cases;
  }
  MESSAGE(cases << " cameras; relative error of scale " << worstScale << ", view matrix " << worstView << " (" << viewBad << " above 1e-6), translation " << worstTranslation
                << ", planes " << worstPlane << ", integer mismatches: " << intMismatch);
  CHECK(cases == 160);
  CHECK(worstScale < 1e-6);
  CHECK(viewBad == 0);
  CHECK(worstTranslation < 1e-5);
  CHECK(worstPlane < 1e-4);
  CHECK(intMismatch == 0);
}

// Deviation (`SceneView::widescreen`): at 16:9, square pixels with the original vertical scale (same vertical fov, wider
// sides, frustum widened to match); at 4:3, exactly the original projection.
TEST_CASE("Projection: Hor+ widescreen keeps the vertical fov and widens the horizontal one") {
  SceneView v;
  v.cameraPosition[0] = 100;
  v.cameraTarget[0] = 100;
  v.cameraTarget[2] = 500;
  v.fov = 80;
  v.setClipDistances(7874);
  v.viewportWidth = 1280;
  v.viewportHeight = 720;
  const Projection stretched = setupCameraProjection(v);
  v.widescreen = true;
  const Projection wide = setupCameraProjection(v);
  CHECK(wide.scaleY == stretched.scaleY);
  CHECK(wide.scaleX == wide.scaleY);
  CHECK(stretched.scaleX == doctest::Approx(wide.scaleX * 4.0 / 3.0));
  const double horizontalFov = std::atan(wide.halfWidth / wide.scaleX) * 2 * 57.29577951308232;
  CHECK(horizontalFov == doctest::Approx(96.4).epsilon(1e-3));  // 2 atan(tan 40° x (16/9) / (4/3))
  const Frustum narrow = computeFrustum(v, stretched), broad = computeFrustum(v, wide);
  // A point 45° to the side (past the 40° of 4:3, within the 48.2° of widescreen): outside one side plane of the stretched
  // frustum, on the view axis side of every wide plane.
  const auto side = [&](const Frustum& fr, double x, double z) {
    int outside = 0;
    for (const Plane& pl : fr) {
      const double axis = pl.a * 100 + pl.c * 1000 + pl.d, point = pl.a * x + pl.c * z + pl.d;
      if ((axis < 0) != (point < 0)) ++outside;
    }
    return outside;
  };
  CHECK(side(narrow, 100 + 1000, 1000) == 1);
  CHECK(side(broad, 100 + 1000, 1000) == 0);
  CHECK(side(narrow, 100 - 1000, 1000) == 1);
  CHECK(side(broad, 100 - 1000, 1000) == 0);
  v.viewportWidth = 1024;
  v.viewportHeight = 768;
  const Projection square = setupCameraProjection(v);
  v.widescreen = false;
  const Projection original = setupCameraProjection(v);
  CHECK(square.scaleX == original.scaleX);
  CHECK(square.scaleY == original.scaleY);
}
