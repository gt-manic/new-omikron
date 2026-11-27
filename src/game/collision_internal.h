#pragma once

// Helpers shared by the collision detection files (internal).

#include <cmath>
#include <cstdint>

#include "game/collision_math.h"

namespace omikron::game::collision {

inline float f(double v) { return static_cast<float>(v); }
inline Vec3 sub(const Vec3& a, const Vec3& b) { return {f(static_cast<double>(a[0]) - b[0]), f(static_cast<double>(a[1]) - b[1]), f(static_cast<double>(a[2]) - b[2])}; }
inline Vec3 add(const Vec3& a, const Vec3& b) { return {f(static_cast<double>(a[0]) + b[0]), f(static_cast<double>(a[1]) + b[1]), f(static_cast<double>(a[2]) + b[2])}; }
inline Vec3 scaled(const Vec3& a, float s) { return {f(static_cast<double>(a[0]) * s), f(static_cast<double>(a[1]) * s), f(static_cast<double>(a[2]) * s)}; }
inline Vec3 neg(const Vec3& a) { return {-a[0], -a[1], -a[2]}; }
inline double dot3(const Vec3& a, const Vec3& b) { return static_cast<double>(a[0]) * b[0] + static_cast<double>(a[1]) * b[1] + static_cast<double>(a[2]) * b[2]; }
inline float length(const Vec3& a) { return f(std::sqrt(dot3(a, a))); }

// Zeroes the components the mask forbids (bits 1 / 2: positive / negative x, 4 / 8: y, 0x10 / 0x20: z), in the original's order.
inline void clampByMask(Vec3& v, uint32_t m) {
  if ((m & 1) && 0.0f < v[0]) v[0] = 0.0f;
  if ((m & 2) && v[0] < 0.0f) v[0] = 0.0f;
  if ((m & 4) && 0.0f < v[1]) v[1] = 0.0f;
  if ((m & 8) && v[1] < 0.0f) v[1] = 0.0f;
  if ((m & 0x10) && 0.0f < v[2]) v[2] = 0.0f;
  if ((m & 0x20) && v[2] < 0.0f) v[2] = 0.0f;
}

// Dominant axis of a polygon normal: 0 -> YZ plane, 1 -> XZ, 2 -> XY.
inline int dominantAxis(const Vec3& n) {
  const float ax = std::fabs(n[0]), ay = std::fabs(n[1]);
  float m = ax;
  if (ax < ay) m = ay;
  int c = ax < ay ? 1 : 0;
  if (m < std::fabs(n[2])) c = 2;
  return c;
}

// `PointInPolygonYZ / XZ / XY` picked by the dominant axis; the point is (x, y, z).
inline bool insidePolygon(const VertexView& verts, const uint16_t* idx, int count, int axis, const Vec3& p) {
  if (axis == 0) return pointInPolygon(verts, idx, count, 1, 2, p[1], p[2]);
  if (axis == 1) return pointInPolygon(verts, idx, count, 0, 2, p[0], p[2]);
  return pointInPolygon(verts, idx, count, 0, 1, p[0], p[1]);
}

}  // namespace omikron::game::collision
