#include "game/animation_math.h"

#include <cmath>

#include "core/orig_addr.h"

namespace omikron::game {

using formats::AnimTrack;
using formats::Quat;
using formats::Vec3;

namespace {

// CRT `_CIacos`: NaN outside [-1, 1].
double acosC(double x) { return std::acos(x); }

}  // namespace

// x87 rounding is not bit-exact: computed in double, rounded to 32 bits at the original's stores. An `acos` outside [-1, 1] gives NaN,
// which makes `phi` "<= 0.1" (unordered x87 compare), hence the linear blend, and an output `theta` of zero (null vector).
Quat slerpQuaternion(Quat a, Quat b, uint32_t factor) {
  ORIG_ADDR(0x004721f0);  // SlerpQuaternion
  const float w1 = a[0];
  float w2 = b[0];
  const float theta1 = (w1 < 1.0f && w1 > -1.0f) ? static_cast<float>(acosC(w1)) : 0.0f;
  const double theta2 = (w2 < 1.0f && w2 > -1.0f) ? acosC(w2) : 0.0;  // stays in extended precision in the original
  const double sin2 = std::sin(theta2);
  float s1 = static_cast<float>(std::sin(static_cast<double>(theta1)));
  float s2 = static_cast<float>(sin2);
  const double prod = sin2 * static_cast<double>(s1);
  const float t = static_cast<float>(static_cast<double>(factor) * 0.00390625);
  const float u = static_cast<float>(1.0 - static_cast<double>(t));
  float dot = static_cast<float>(static_cast<double>(a[1]) * b[1] + (static_cast<double>(a[2]) * b[2] + static_cast<double>(a[3]) * b[3]));
  if (prod != 0.0) dot = static_cast<float>(static_cast<double>(dot) / prod);

  float ow;  // output w
  Quat q2 = b;
  constexpr double kHalfPi = 1.5707963267948966;
  constexpr float kHalfPiF = 1.5707963705062866f, kPiF = 3.1415927410125732f;
  float w1u = w1;  // w1, possibly negated
  if (dot >= 0.0f) {
    if (std::fabs(theta2 - static_cast<double>(theta1)) > kHalfPi) {
      if (w1 < 0.0f) {
        s1 = -s1;
        w1u = -w1u;
      } else {
        w2 = -w2;
        s2 = -s2;
      }
    }
    ow = static_cast<float>(static_cast<double>(t) * w2 + static_cast<double>(u) * w1u);
  } else {
    dot = -dot;  // 0x00472311: the original stores -dot
    if (static_cast<double>(w1) * w2 < 0.0) {
      if (w1 >= 0.0f) {
        w2 = -w2;
        s2 = -s2;
      } else {
        s1 = -s1;
        w1u = -w1u;
      }
      ow = static_cast<float>(static_cast<double>(t) * w2 + static_cast<double>(u) * w1u);
    } else {
      double theta;
      if (theta2 + static_cast<double>(theta1) <= static_cast<double>(kHalfPiF)) {
        theta = static_cast<double>(t) * theta2 + static_cast<double>(u) * theta1;
      } else {
        theta = ((static_cast<double>(kPiF) - theta2) - static_cast<double>(theta1)) * t + theta1;
        q2[1] = -q2[1];
        q2[2] = -q2[2];
        q2[3] = -q2[3];
      }
      ow = static_cast<float>(std::cos(theta));
    }
  }

  Quat out;
  out[0] = ow;
  const float thetaOut = static_cast<float>(acosC(ow));
  const double phiExt = acosC(dot);  // NaN if dot > 1 (rounding): treated as "<= 0.1" below
  const float so = static_cast<float>(std::sin(static_cast<double>(thetaOut)));
  const float phi = static_cast<float>(phiExt);
  if (thetaOut == 0.0f || std::isnan(thetaOut)) {  // unordered FCOMP sets C3, like equality
    out[1] = out[2] = out[3] = 0.0f;
    return out;
  }

  double c1, c2;
  if (s1 == 0.0f) {
    c1 = 0.0;
    c2 = ((static_cast<double>(so) / s2) * std::sin(static_cast<double>(t) * phi)) / std::sin(static_cast<double>(phi));
  } else if (s2 == 0.0f) {
    c2 = 0.0;
    c1 = ((static_cast<double>(so) / s1) * std::sin(static_cast<double>(u) * phi)) / std::sin(static_cast<double>(phi));
  } else if (!(phi > 0.1f)) {  // phi <= 0.1 or NaN: near-identical axes, linear blend
    c1 = (static_cast<double>(so) / s1) * u;
    c2 = static_cast<float>((static_cast<double>(so) / s2) * t);
  } else {
    const double sinPhi = std::sin(static_cast<double>(phi));
    const float k = static_cast<float>(sinPhi / so);
    const double sinU = static_cast<float>(std::sin(static_cast<double>(u) * phi));
    const double sinT = std::sin(static_cast<double>(t) * phi);
    c1 = sinU / (static_cast<double>(s1) * k);
    c2 = static_cast<float>(sinT / (static_cast<double>(s2) * k));
  }
  c2 = static_cast<float>(c2);  // `FSTP [esp+24]`: c2 goes through memory as 32 bits
  for (int i = 1; i < 4; ++i) out[i] = static_cast<float>(c1 * a[i] + c2 * q2[i]);
  return out;
}

Mat3 buildRotationMatrix(float angleX, float angleY, float angleZ) {
  ORIG_ADDR(0x00441eb0);  // BuildRotationMatrix
  const float sz = static_cast<float>(std::sin(static_cast<double>(angleZ)));
  const float sy = static_cast<float>(std::sin(static_cast<double>(angleY)));
  const float cz = static_cast<float>(std::cos(static_cast<double>(angleZ)));
  const float sx = static_cast<float>(std::sin(static_cast<double>(angleX)));
  const float cx = static_cast<float>(std::cos(static_cast<double>(angleX)));
  const float cy = static_cast<float>(std::cos(static_cast<double>(angleY)));
  Mat3 m;
  m[0] = cz * cy;
  m[3] = sz * cx + sy * sx * cz;
  m[6] = sz * sx - sy * cz * cx;
  m[1] = -(sz * cy);
  m[4] = cz * cx - sx * static_cast<float>(static_cast<double>(sz) * sy);
  m[7] = sx * cz + cx * static_cast<float>(static_cast<double>(sz) * sy);
  m[2] = sy;
  m[5] = -(sx * cy);
  m[8] = cy * cx;
  return m;
}

Mat3 orientationMatrix(float rotXDegrees, float yawDegrees, float rotZDegrees) {
  // `UpdateAllCharacters` (0x4681c0): the double constant at 0x004bc8c0.
  constexpr double kDegToRad = 0.017453292519943295;
  return buildRotationMatrix(static_cast<float>(rotXDegrees * kDegToRad), static_cast<float>(yawDegrees * kDegToRad),
                             static_cast<float>(rotZDegrees * kDegToRad));
}

// Intermediate products are rounded to 32 bits as in the original; sines and cosines are computed in double.
Quat eulerToQuaternion(float x, float y, float z) {
  ORIG_ADDR(0x00442b50);  // EulerToQuaternion
  const float cz = static_cast<float>(std::cos(static_cast<double>(z) * 0.5)), sz = static_cast<float>(std::sin(static_cast<double>(z) * 0.5));
  const float cy = static_cast<float>(std::cos(static_cast<double>(y) * 0.5)), sy = static_cast<float>(std::sin(static_cast<double>(y) * 0.5));
  const float cx = static_cast<float>(std::cos(static_cast<double>(x) * 0.5)), sx = static_cast<float>(std::sin(static_cast<double>(x) * 0.5));
  const float czcy = cz * cy, szsy = sz * sy, szcy = sz * cy, czsy = cz * sy;
  return {sx * szsy + cx * czcy, cx * szcy - sx * czsy, cx * czsy + sx * szcy, sx * czcy - cx * szsy};
}

Quat multiplyQuaternion(const Quat& a, const Quat& b) {
  ORIG_ADDR(0x00442940);  // MultiplyQuaternion
  return {((a[0] * b[0] - b[1] * a[1]) - b[2] * a[2]) - b[3] * a[3],
          b[3] * a[2] + ((a[0] * b[1] + b[0] * a[1]) - a[3] * b[2]),
          (a[3] * b[1] + a[0] * b[2] + b[0] * a[2]) - b[3] * a[1],
          b[2] * a[1] + a[0] * b[3] + (b[0] * a[3] - a[2] * b[1])};
}

// x87 rounding is not bit-exact: computed in double, with `sin(a)` and the weight of `b` rounded to 32 bits (the original's only
// intermediate stores).
Quat interpolateQuaternion(const Quat& a, const Quat& b, float t) {
  ORIG_ADDR(0x00442c80);  // InterpolateQuaternion
  const double dot = static_cast<double>(a[0]) * b[0] + static_cast<double>(a[1]) * b[1] + static_cast<double>(a[2]) * b[2] + static_cast<double>(a[3]) * b[3];
  const double angle = acosC(dot);
  double wa, wb;
  if (angle > 0.1) {
    const double sinAngle = static_cast<float>(std::sin(angle));
    wb = static_cast<float>(std::sin(angle * static_cast<double>(t)) / sinAngle);
    wa = std::sin(angle * (1.0 - static_cast<double>(t))) / sinAngle;
  } else {
    wb = t;
    wa = 1.0 - static_cast<double>(t);
  }
  Quat out;
  for (int i = 0; i < 4; ++i) out[static_cast<size_t>(i)] = static_cast<float>(wb * b[static_cast<size_t>(i)] + wa * a[static_cast<size_t>(i)]);
  return out;
}

// Key times are unsigned integers converted to float for every comparison.
bool interpolateKeyframeTrack(const formats::ScxPath& path, float time, Vec3* position, Mat3* matrix, int mode) {
  ORIG_ADDR(0x004b0c70);  // InterpolateKeyframeTrack
  const auto& keys = path.keys;
  int found = -1;
  for (size_t i = 0; i + 1 < keys.size(); ++i) {
    if (static_cast<float>(keys[i].time) <= time && time <= static_cast<float>(keys[i + 1].time)) {
      found = static_cast<int>(i);
      break;
    }
  }
  if (found < 0) return false;
  const formats::ScxKey& k0 = keys[static_cast<size_t>(found)];
  const formats::ScxKey& k1 = keys[static_cast<size_t>(found) + 1];
  const auto quat = [](const formats::ScxKey& k) { return Quat{k.rotation[0], k.rotation[1], k.rotation[2], k.rotation[3]}; };
  const float t0 = static_cast<float>(k0.time);
  if (time == t0) {
    *position = {k0.position[0], k0.position[1], k0.position[2]};
    if (matrix) *matrix = quaternionToMatrix(quat(k0));
    return true;
  }
  const float t1 = static_cast<float>(k1.time);
  if (time == t1) {
    *position = {k1.position[0], k1.position[1], k1.position[2]};
    if (matrix) *matrix = quaternionToMatrix(quat(k1));
    return true;
  }
  const float f = (time - t0) / (t1 - t0);
  if (mode == 1) {
    for (size_t i = 0; i < 3; ++i) (*position)[i] = (k1.position[i] - k0.position[i]) * f + k0.position[i];
  }
  if (matrix) *matrix = quaternionToMatrix(interpolateQuaternion(quat(k0), quat(k1), f));
  return true;
}

Vec3 interpolateTrackPosition(const AnimTrack& track, const Mat3* matrix, float lo, float hi) {
  ORIG_ADDR(0x004711d0);  // InterpolateTrackPosition
  // No bound in the original: past the array, the key comes from the bank buffer (`AnimTrack::positionKey`). The aim quad blend
  // (`InterpolateTrackQuadBlend`) goes there when a move's start step reads offsets left by the previous bank; they can land in the
  // next bank's pelvis rotation keys and move the player.
  auto key = [&](long k) -> Vec3 { return track.positionKey(k); };
  const float c = static_cast<float>(std::ceil(static_cast<double>(lo)));
  double acc[3] = {0, 0, 0};
  auto addScaled = [&](const Vec3& k, double f) {
    for (int i = 0; i < 3; ++i) acc[i] += f * k[i];
  };
  if (c > hi) {
    // lo and hi in the same interval ]c - 1, c]: a fraction of key c
    addScaled(key(static_cast<long>(c)), static_cast<double>(hi) - lo);
  } else {
    if (c > lo) {
      addScaled(key(static_cast<long>(c)), static_cast<double>(c) - lo);
      for (double& v : acc) v = static_cast<float>(v);  // first fraction stored as floats (0x00471285); the rest in extended precision
    }
    const float f = static_cast<float>(std::floor(static_cast<double>(hi)));
    float cur = c;
    if (cur < f) {
      do {
        const long j = static_cast<long>(cur);
        const Vec3 k = key(j + 1);
        for (int i = 0; i < 3; ++i) acc[i] += k[i];
        cur = static_cast<float>(static_cast<double>(cur) + 1.0);
      } while (cur < f);
    }
    if (hi > cur) addScaled(key(static_cast<long>(cur) + 1), static_cast<double>(hi) - cur);
  }
  const float x = static_cast<float>(acc[0]), y = static_cast<float>(acc[1]), z = static_cast<float>(acc[2]);
  if (!matrix) return {x, y, z};
  const Mat3& m = *matrix;
  const double dx = x, dy = y, dz = z;  // products and sums stay in extended precision, in the original's order
  return {static_cast<float>((m[0] * dx + m[3] * dy) + m[6] * dz), static_cast<float>((m[7] * dz + m[4] * dy) + m[1] * dx), static_cast<float>((m[5] * dy + m[8] * dz) + m[2] * dx)};
}

// x87 rounding is reproduced at the float stores.
Mat3 composeEulerMatrix(float a1, float a2, float a3) {
  ORIG_ADDR(0x00442160);  // ComposeEulerMatrix
  const double s3x = std::sin(static_cast<double>(a3));
  const float s3 = static_cast<float>(s3x);
  const float s2 = static_cast<float>(std::sin(static_cast<double>(a2)));
  const float c3 = static_cast<float>(std::cos(static_cast<double>(a3)));
  const float s1 = static_cast<float>(std::sin(static_cast<double>(a1)));
  const float c1 = static_cast<float>(std::cos(static_cast<double>(a1)));
  const float c2 = static_cast<float>(std::cos(static_cast<double>(a2)));
  Mat3 m;
  m[0] = static_cast<float>(static_cast<double>(c3) * c2);
  m[3] = static_cast<float>(static_cast<double>(s3) * c2);
  m[6] = -s2;
  m[1] = static_cast<float>(static_cast<double>(s2) * s1 * c3 - static_cast<double>(s3) * c1);
  const float s3s2 = static_cast<float>(s3x * s2);
  m[4] = static_cast<float>(static_cast<double>(c3) * c1 + static_cast<double>(s1) * s3s2);
  m[7] = static_cast<float>(static_cast<double>(s1) * c2);
  m[2] = static_cast<float>(static_cast<double>(s3) * s1 + static_cast<double>(s2) * c3 * c1);
  m[5] = static_cast<float>(static_cast<double>(c1) * s3s2 - static_cast<double>(s1) * c3);
  m[8] = static_cast<float>(static_cast<double>(c2) * c1);
  return m;
}

formats::Vec3 transformVectorByMatrix(float x, float y, float z, const Mat3& m) {
  ORIG_ADDR(0x00442d70);  // TransformVectorByMatrix
  return {static_cast<float>(static_cast<double>(m[0]) * x + static_cast<double>(m[3]) * y + static_cast<double>(m[6]) * z),
          static_cast<float>(static_cast<double>(m[1]) * x + static_cast<double>(m[4]) * y + static_cast<double>(m[7]) * z),
          static_cast<float>(static_cast<double>(m[2]) * x + static_cast<double>(m[5]) * y + static_cast<double>(m[8]) * z)};
}

}  // namespace omikron::game
