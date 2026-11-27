#include <doctest/doctest.h>

#include <cmath>

#include "game/collision_math.h"

using namespace omikron;
using namespace omikron::game;
using doctest::Approx;

namespace {
bool near(const formats::Vec3& a, const formats::Vec3& b, double eps = 1e-5) { return std::fabs(a[0] - b[0]) < eps && std::fabs(a[1] - b[1]) < eps && std::fabs(a[2] - b[2]) < eps; }
}  // namespace

TEST_CASE("Collision math: TransformVectorByMatrix is v * M and RotateVectorByMatrix is M * v") {
  const Mat3 m = {0, 1, 0, -1, 0, 0, 0, 0, 1};  // 90° rotation about Z, row-major
  CHECK(near(collision::transformVector({1, 0, 0}, m), {0, 1, 0}));
  CHECK(near(collision::transformVector({0, 1, 0}, m), {-1, 0, 0}));
  CHECK(near(collision::rotateVector({1, 0, 0}, m), {0, -1, 0}));
  // The inverse rotation undoes the rotation.
  const formats::Vec3 v = {2, -3, 5};
  CHECK(near(collision::rotateVector(collision::transformVector(v, m), m), v));
}

TEST_CASE("Collision math: a ray hits a sphere at two parameters, or not at all") {
  float t0 = 0, t1 = 0;
  REQUIRE(collision::intersectRaySphere({0, 0, -10}, {0, 0, 1}, {0, 0, 0}, 2.0f, t0, t1));
  CHECK(t0 == Approx(8.0f));
  CHECK(t1 == Approx(12.0f));
  CHECK_FALSE(collision::intersectRaySphere({0, 5, -10}, {0, 0, 1}, {0, 0, 0}, 2.0f, t0, t1));
}

TEST_CASE("Collision math: position of a point relative to a segment") {
  const formats::Vec3 a = {0, 0, 0}, b = {10, 0, 0};
  CHECK(collision::segmentParam({-1, 0, 0}, a, b) == -1);
  CHECK(collision::segmentParam({5, 0, 0}, a, b) == 0);
  CHECK(collision::segmentParam({11, 0, 0}, a, b) == 1);
  float t = 0;
  CHECK(collision::pointNearSegment({5, 1, 0}, a, b, 2.0f, t));
  CHECK(t == Approx(0.5f));
  CHECK_FALSE(collision::pointNearSegment({5, 3, 0}, a, b, 2.0f, t));
  CHECK_FALSE(collision::pointNearSegment({-1, 0, 0}, a, b, 2.0f, t));  // the projection falls outside the segment
}

TEST_CASE("Collision math: closest points of two lines, intersection of two planes") {
  formats::Vec3 point;
  float s = 0, u = 0;
  CHECK(collision::lineIntersection({0, 0, 0}, {1, 0, 0}, {0.5f, 1, 0}, {0, -1, 0}, point, s, u) == 1);
  CHECK(near(point, {0.5f, 0, 0}));
  CHECK(s == Approx(0.5f));
  CHECK(u == Approx(1.0f));
  CHECK(collision::lineIntersection({0, 0, 0}, {1, 0, 0}, {2, 1, 0}, {0, -1, 0}, point, s, u) == 2);  // s = 2: outside the first segment
  CHECK(collision::lineIntersection({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {2, 0, 0}, point, s, u) == 0);  // parallel
  CHECK(collision::lineIntersection({0, 0, 0}, {0, 0, 0}, {0, 1, 0}, {1, 0, 0}, point, s, u) == 0);  // zero direction

  const float planeZ[4] = {0, 0, 1, 0}, planeY[4] = {0, 1, 0, 0}, planeZ2[4] = {0, 0, 1, 5};
  formats::Vec3 dir, origin;
  REQUIRE(collision::planeIntersection(planeZ, planeY, dir, origin));
  CHECK(std::fabs(dir[0]) == Approx(1.0f));
  CHECK(std::fabs(dir[1]) < 1e-6f);
  CHECK(std::fabs(dir[2]) < 1e-6f);
  CHECK_FALSE(collision::planeIntersection(planeZ, planeZ2, dir, origin));  // parallel
}

TEST_CASE("Collision math: ClampDirectionVector zeroes forbidden components then normalizes") {
  formats::Vec3 out;
  REQUIRE(collision::clampDirection(0x1, false, {1, 2, 2}, out));  // bit 0: positive x forbidden
  CHECK(near(out, {0, 1.0f / std::sqrt(2.0f), 1.0f / std::sqrt(2.0f)}));
  // High mask (bits 16 to 21).
  REQUIRE(collision::clampDirection(0x40000u << 0, true, {3, 0, 4}, out) == true);
  CHECK(out[0] == Approx(0.6f));
  CHECK_FALSE(collision::clampDirection(0x1, false, {1, 0, 0}, out));  // nothing left: zero vector
  CHECK(near(out, {0, 0, 0}));
}

TEST_CASE("Collision math: clipping a half-line to a box") {
  formats::Vec3 entry;
  REQUIRE(collision::clipLineToBounds({-1, -1, -1}, {1, 1, 1}, {-5, 0, 0}, {1, 0, 0}, entry));
  CHECK(near(entry, {-1, 0, 0}));
  // Origin below the box in Y, half-line rising faster than it advances: at the X entry plane, Y is already above the box.
  CHECK_FALSE(collision::clipLineToBounds({-1, -1, -1}, {1, 1, 1}, {-5, -3, 0}, {1, 2, 0}, entry));
  // Origin inside the box: it is its own entry point.
  REQUIRE(collision::clipLineToBounds({-1, -1, -1}, {1, 1, 1}, {0.5f, 0, 0}, {0, 0, 1}, entry));
  CHECK(near(entry, {0.5f, 0, 0}));
}
