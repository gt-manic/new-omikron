#pragma once

#include <cstdint>

#include "formats/animation.h"
#include "formats/scx.h"
#include "game/skeleton_pose.h"

namespace omikron::game {

// `SlerpQuaternion` (0x4721f0): the engine's hybrid angle / axis interpolator, NOT a standard slerp. `a` and `b` are (w, x, y, z)
// quaternions; `t = factor / 256`, unbounded (extrapolates past 256), exact at 0 and 256. The original flips signs of its inputs in
// place, but every caller passes copies: this one takes them by value.
formats::Quat slerpQuaternion(formats::Quat a, formats::Quat b, uint32_t factor);

// `BuildRotationMatrix` (0x441eb0): radians, row-major 3x3, row-vector convention. Pure yaw `angleY = theta` gives
// `[[cos, 0, sin], [0, 1, 0], [-sin, 0, cos]]`: forward (0, 0, -1) becomes (sin theta, 0, -cos theta).
Mat3 buildRotationMatrix(float angleX, float angleY, float angleZ);

// `ComposeEulerMatrix` (0x442160): radians, row-major (m0 = cos a3 cos a2, m3 = sin a3 cos a2, m6 = -sin a2, ...). Sines and cosines
// are rounded to float; products with `sin a3` use the extended value.
Mat3 composeEulerMatrix(float a1, float a2, float a3);
// `TransformVectorByMatrix` (0x442d70): `(x, y, z)` times the matrix (row vector), each component rounded to float.
formats::Vec3 transformVectorByMatrix(float x, float y, float z, const Mat3& m);

// Character orientation matrix from its angles in degrees (`UpdateAllCharacters`: `flRotX`, `flYaw`, `flRotZ`).
Mat3 orientationMatrix(float rotXDegrees, float yawDegrees, float rotZDegrees);

// `InterpolateTrackPosition` (0x4711d0): root motion between fractional frames `lo <= hi` of a translation track. Key `k` is the
// displacement from frame `k - 1` to `k`: the sum takes the fraction of key `ceil(lo)` past `lo`, the whole keys up to `floor(hi)`,
// then the fraction of key `floor(hi) + 1`. With a `matrix` (orientation), the result is the character's world displacement.
// A key outside the track counts as zero (the original reads past its buffer).
formats::Vec3 interpolateTrackPosition(const formats::AnimTrack& track, const Mat3* matrix, float lo, float hi);

// `InterpolateQuaternion` (0x442c80): blends two (w, x, y, z) quaternions at `t` in [0, 1], without sign flip or normalization.
// Beyond 0.1 rad apart (acos of the dot product) the weights are `sin(a t) / sin(a)` and `sin(a (1 - t)) / sin(a)`, else `t` and
// `1 - t`. A dot product outside [-1, 1] gives a NaN angle, hence the linear blend (unordered x87 compare).
formats::Quat interpolateQuaternion(const formats::Quat& a, const formats::Quat& b, float t);

// `EulerToQuaternion` (0x442b50): Euler angles (x, y, z) in radians to (w, x, y, z). A y angle alone gives (cos(y/2), 0, sin(y/2), 0).
formats::Quat eulerToQuaternion(float x, float y, float z);
// `MultiplyQuaternion` (0x442940): Hamilton product `a * b` on (w, x, y, z), with the original's term order.
formats::Quat multiplyQuaternion(const formats::Quat& a, const formats::Quat& b);

// `InterpolateKeyframeTrack` (0x4b0c70): position (and matrix if non-null) of a 3DP path at `time` (frames). Returns false, outputs
// untouched, when no segment [key i, key i+1] contains `time` (a one-key path has none). Mode 1: linear position. Mode 2 (cubic
// spline, `CalculateSplineCoefficients`) is NOT ported, no path in the data uses it: like an unknown mode, only the matrix is written.
bool interpolateKeyframeTrack(const formats::ScxPath& path, float time, formats::Vec3* position, Mat3* matrix, int mode);

}  // namespace omikron::game
