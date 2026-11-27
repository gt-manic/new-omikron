#pragma once

#include <cstdint>

#include "formats/animation.h"
#include "game/skeleton_pose.h"

namespace omikron::game::collision {

using formats::Vec3;

// Geometric primitives of collision detection. The original computes on the x87 stack (53 to 64 bits) and stores only some results
// as float: expressions are evaluated here in double and rounded where the original stores.

// `TransformVectorByMatrix` (0x442d70): `v * M` (row vectors, row-major matrix).
Vec3 transformVector(const Vec3& v, const Mat3& m);
// `RotateVectorByMatrix` (0x442df0): `M * v` (the transpose: for a rotation matrix, the inverse rotation).
Vec3 rotateVector(const Vec3& v, const Mat3& m);

// `IntersectRaySphere` (0x498860): ray `origin + t * dir` hits the sphere if the discriminant is >= 0; `t0 = -b - s`, `t1 = s - b`.
bool intersectRaySphere(const Vec3& origin, const Vec3& dir, const Vec3& center, float radius, float& t0, float& t1);

// `ComputeSegmentParam` (0x4ad2b0): where `p` projects on [a, b]: -1 before a, 1 after b, 0 inside (or degenerate segment).
int segmentParam(const Vec3& p, const Vec3& a, const Vec3& b);

// `CheckPointNearSegment` (0x4ab890): `p` is within `radius` of [a, b] (projection inside the segment). `t` gets the projection parameter.
bool pointNearSegment(const Vec3& p, const Vec3& a, const Vec3& b, float radius, float& t);

// `BuildSphereSweptSegment` (0x4ab710): offsets [a, b] by `radius` towards `towards` (its component perpendicular to the segment,
// normalized); `out` gets both ends. False if that offset is zero.
bool buildSphereSweptSegment(const Vec3& towards, const Vec3& a, const Vec3& b, float radius, Vec3 out[2]);

// `ComputeSegmentSphereIntersection` (0x4a98b0): ray (origin, dir) against the cylinder of radius `radius` around [a, b]; `t0 <= t1`.
bool segmentSphereIntersection(const Vec3& origin, const Vec3& dir, const Vec3& a, const Vec3& b, float radius, float& t0, float& t1);

// `ComputeCrossIntersection` (0x4abb60): intersection of two planes (normal and constant term each) as the line `point + t * dir`,
// `dir` normalized. False for parallel planes.
bool planeIntersection(const float p1[4], const float p2[4], Vec3& dir, Vec3& point);

// `ComputeLineIntersection` (0x4ab9a0): closest points of lines a0 + s * da and b0 + u * db; `point` is on the first line.
// Returns 0 for a null direction or parallel lines, 1 if `s` is in [0, 1], 2 otherwise.
int lineIntersection(const Vec3& a0, const Vec3& da, const Vec3& b0, const Vec3& db, Vec3& point, float& s, float& u);

// `MultiplyMatrix3x3` (0x442290): `a * b`, row-vector convention.
Mat3 multiplyMatrix(const Mat3& a, const Mat3& b);

// `ClampDirectionVector` (0x46a020): copies `v` zeroing the components `mask` forbids (bits 0..5, or 16..21 with `upperMask`), then
// normalizes. False (null vector) if the length is <= 0.01.
bool clampDirection(uint32_t mask, bool upperMask, const Vec3& v, Vec3& out);

// `PointInPolygonXY/XZ/YZ` (0x443fb0 / 0x4440d0 / 0x4441f0): parity test of the polygon (indices into `vertices`, 0x20-byte stride)
// against the projected point's half-line, on axes u, v.
struct VertexView {
  const float* base = nullptr;  // the node's first vertex; vertex i at base + 8 * i
  const float* at(unsigned i) const { return base + 8 * i; }
};
bool pointInPolygon(const VertexView& vertices, const uint16_t* indices, int count, int axisU, int axisV, float u, float v);

// `ClipLineToBounds` (0x4986b0): clips half-line (origin, dir) by box [boxMin, boxMax]; `entry` gets the entry point. False on a miss.
bool clipLineToBounds(const Vec3& boxMin, const Vec3& boxMax, const Vec3& origin, const Vec3& dir, Vec3& entry);

}  // namespace omikron::game::collision
