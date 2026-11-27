#include "game/collision_math.h"

#include <cmath>

#include "core/orig_addr.h"

namespace omikron::game::collision {

namespace {
double dot(const Vec3& a, const Vec3& b) { return static_cast<double>(a[0]) * b[0] + static_cast<double>(a[1]) * b[1] + static_cast<double>(a[2]) * b[2]; }
float f(double v) { return static_cast<float>(v); }
}  // namespace

Vec3 transformVector(const Vec3& v, const Mat3& m) {
  ORIG_ADDR(0x00442d70);  // TransformVectorByMatrix
  return {f(static_cast<double>(m[3]) * v[1] + static_cast<double>(m[6]) * v[2] + static_cast<double>(m[0]) * v[0]),
          f(static_cast<double>(m[1]) * v[0] + static_cast<double>(m[4]) * v[1] + static_cast<double>(m[7]) * v[2]),
          f(static_cast<double>(m[2]) * v[0] + static_cast<double>(m[5]) * v[1] + static_cast<double>(m[8]) * v[2])};
}

Vec3 rotateVector(const Vec3& v, const Mat3& m) {
  ORIG_ADDR(0x00442df0);  // RotateVectorByMatrix
  return {f(static_cast<double>(m[1]) * v[1] + static_cast<double>(m[2]) * v[2] + static_cast<double>(m[0]) * v[0]),
          f(static_cast<double>(m[3]) * v[0] + static_cast<double>(m[4]) * v[1] + static_cast<double>(m[5]) * v[2]),
          f(static_cast<double>(m[7]) * v[1] + static_cast<double>(m[6]) * v[0] + static_cast<double>(m[8]) * v[2])};
}

// Returns 1 when the discriminant is >= 0 (the decompiler hides the return value).
bool intersectRaySphere(const Vec3& origin, const Vec3& dir, const Vec3& center, float radius, float& t0, float& t1) {
  ORIG_ADDR(0x00498860);  // IntersectRaySphere
  const Vec3 d = {f(static_cast<double>(origin[0]) - center[0]), f(static_cast<double>(origin[1]) - center[1]), f(static_cast<double>(origin[2]) - center[2])};
  const float b = f(dot(dir, d));
  const double disc = static_cast<double>(b) * b - (dot(d, d) - static_cast<double>(radius) * radius);
  if (!(0.0 <= disc)) return false;
  const float s = f(std::sqrt(disc));
  t1 = f(static_cast<double>(s) - b);
  t0 = f(-static_cast<double>(b) - s);
  return true;
}

int segmentParam(const Vec3& p, const Vec3& a, const Vec3& b) {
  ORIG_ADDR(0x004ad2b0);  // ComputeSegmentParam
  const Vec3 d = {f(static_cast<double>(b[0]) - a[0]), f(static_cast<double>(b[1]) - a[1]), f(static_cast<double>(b[2]) - a[2])};
  const float len2 = f(dot(d, d));
  if (0.0001f < len2) {
    const Vec3 pa = {f(static_cast<double>(p[0]) - a[0]), f(static_cast<double>(p[1]) - a[1]), f(static_cast<double>(p[2]) - a[2])};
    const float t = f(dot(pa, d) / len2);
    if (t < 0.0f) return -1;
    if (1.0f < t) return 1;
  }
  return 0;
}

bool pointNearSegment(const Vec3& p, const Vec3& a, const Vec3& b, float radius, float& t) {
  ORIG_ADDR(0x004ab890);  // CheckPointNearSegment
  const Vec3 d = {f(static_cast<double>(b[0]) - a[0]), f(static_cast<double>(b[1]) - a[1]), f(static_cast<double>(b[2]) - a[2])};
  const float len2 = f(dot(d, d));
  float s = 0.0f;
  if (!(len2 <= 0.0001f)) {
    const Vec3 pa = {f(static_cast<double>(p[0]) - a[0]), f(static_cast<double>(p[1]) - a[1]), f(static_cast<double>(p[2]) - a[2])};
    s = f(dot(pa, d) / len2);
  }
  t = s;
  if (0.0f <= s && s <= 1.0f) {
    const Vec3 r = {f(static_cast<double>(p[0]) - (static_cast<double>(s) * d[0] + a[0])), f(static_cast<double>(p[1]) - (static_cast<double>(s) * d[1] + a[1])),
                    f(static_cast<double>(p[2]) - (static_cast<double>(s) * d[2] + a[2]))};
    return dot(r, r) <= static_cast<double>(radius) * radius;
  }
  return false;
}

bool buildSphereSweptSegment(const Vec3& towards, const Vec3& a, const Vec3& b, float radius, Vec3 out[2]) {
  ORIG_ADDR(0x004ab710);  // BuildSphereSweptSegment
  const Vec3 d = {f(static_cast<double>(b[0]) - a[0]), f(static_cast<double>(b[1]) - a[1]), f(static_cast<double>(b[2]) - a[2])};
  const float len2 = f(dot(d, d));
  float t = 0.0f;
  if (!(len2 <= 0.0001f)) t = f(dot(towards, d) / len2);
  Vec3 v = {f((static_cast<double>(towards[0]) + a[0]) - (static_cast<double>(t) * d[0] + a[0])), f((static_cast<double>(towards[1]) + a[1]) - (static_cast<double>(t) * d[1] + a[1])),
            f((static_cast<double>(towards[2]) + a[2]) - (static_cast<double>(t) * d[2] + a[2]))};
  float len = f(std::sqrt(dot(v, v)));
  if (len <= 0.0001f) {
    len = 0.0f;
    v = {0, 0, 0};
  } else {
    v = {f(v[0] / len), f(v[1] / len), f(v[2] / len)};
  }
  out[0] = {f(a[0] + static_cast<double>(v[0]) * radius), f(static_cast<double>(v[1]) * radius + a[1]), f(static_cast<double>(v[2]) * radius + a[2])};
  out[1] = {f(b[0] + static_cast<double>(v[0]) * radius), f(static_cast<double>(v[1]) * radius + b[1]), f(static_cast<double>(v[2]) * radius + b[2])};
  return len != 0.0f;
}

// Misnamed: the ray is cut with a cylinder around [a, b] (vertical for all callers), solved in the plane perpendicular to the ray's
// horizontal direction, where the sphere is just a disc of radius `radius`.
bool segmentSphereIntersection(const Vec3& origin, const Vec3& dir, const Vec3& a, const Vec3& b, float radius, float& t0, float& t1) {
  ORIG_ADDR(0x004a98b0);  // ComputeSegmentSphereIntersection
  float nx = f(-static_cast<double>(dir[0]));
  float nz = f(-static_cast<double>(dir[2]));
  const float h = f(std::sqrt(static_cast<double>(nz) * nz + static_cast<double>(nx) * nx));
  if (!(0.0001f < h)) return false;
  nx = f(nx / h);
  nz = f(nz / h);
  const float ny = f(0.0 / h);
  float den = f(static_cast<double>(dir[0]) * nx + static_cast<double>(dir[2]) * nz + static_cast<double>(dir[1]) * ny);
  if (!(0.0001f < std::fabs(den))) return false;
  const double on = static_cast<double>(origin[0]) * nx + static_cast<double>(origin[1]) * ny + static_cast<double>(origin[2]) * nz;
  const double an = static_cast<double>(a[0]) * nx + static_cast<double>(a[1]) * ny + static_cast<double>(a[2]) * nz;
  const float tp = f(-(on + -an) / den);
  const Vec3 p = {f(static_cast<double>(dir[0]) * tp + origin[0]), f(static_cast<double>(dir[1]) * tp + origin[1]), f(static_cast<double>(dir[2]) * tp + origin[2])};
  const Vec3 seg = {f(static_cast<double>(b[0]) - a[0]), f(static_cast<double>(b[1]) - a[1]), f(static_cast<double>(b[2]) - a[2])};
  const float len2 = f(dot(seg, seg));
  float s = 0.0f;
  if (!(len2 <= 0.0001f)) {
    const Vec3 pa = {f(static_cast<double>(p[2]) - a[2]), f(static_cast<double>(p[1]) - a[1]), f(static_cast<double>(p[0]) - a[0])};
    s = f((static_cast<double>(pa[0]) * seg[2] + static_cast<double>(pa[1]) * seg[1] + static_cast<double>(pa[2]) * seg[0]) / len2);
  }
  const Vec3 r = {f(static_cast<double>(p[0]) - (static_cast<double>(s) * seg[0] + a[0])), f(static_cast<double>(p[1]) - (static_cast<double>(s) * seg[1] + a[1])),
                  f(static_cast<double>(p[2]) - (static_cast<double>(s) * seg[2] + a[2]))};
  const double disc = static_cast<double>(radius) * radius - dot(r, r);
  if (!(0.0 <= disc)) return false;
  const double q = static_cast<double>(f(-static_cast<double>(dir[1]) / h));
  const float tt = f(std::sqrt(disc) * std::sqrt(q * q - -1.0));
  t0 = f(static_cast<double>(tp) - tt);
  t1 = f(static_cast<double>(tt) + tp);
  return true;
}

bool planeIntersection(const float p1[4], const float p2[4], Vec3& dir, Vec3& point) {
  ORIG_ADDR(0x004abb60);  // ComputeCrossIntersection
  const float c0 = f(static_cast<double>(p2[2]) * p1[1] - static_cast<double>(p1[2]) * p2[1]);
  const float c1 = f(static_cast<double>(p1[2]) * p2[0] - static_cast<double>(p2[2]) * p1[0]);
  const float c2 = f(static_cast<double>(p2[1]) * p1[0] - static_cast<double>(p1[1]) * p2[0]);
  dir = {c0, c1, c2};
  const float s0 = f(static_cast<double>(c0) * c0), s1 = f(static_cast<double>(c1) * c1), s2 = f(static_cast<double>(c2) * c2);
  float scale;
  if (s2 <= s1 || s2 <= s0 || s2 <= 0.0001f) {
    if (s1 <= s0 || s1 <= 0.0001f) {
      if (s0 <= 0.0001f) return false;
      point[0] = 0.0f;
      point[1] = f(static_cast<double>(p2[3]) * p1[2] - static_cast<double>(p1[3]) * p2[2]);
      point[2] = f(static_cast<double>(p1[3]) * p2[1] - static_cast<double>(p2[3]) * p1[1]);
      scale = f(1.0 / c0);
    } else {
      point[1] = 0.0f;
      point[0] = f(static_cast<double>(p2[3]) * p1[2] - static_cast<double>(p1[3]) * p2[2]);
      point[2] = f(static_cast<double>(p1[3]) * p2[0] - static_cast<double>(p2[3]) * p1[0]);
      scale = f(-(1.0 / c1));
    }
  } else {
    point[2] = 0.0f;
    point[0] = f(static_cast<double>(p2[3]) * p1[1] - static_cast<double>(p1[3]) * p2[1]);
    point[1] = f(static_cast<double>(p1[3]) * p2[0] - static_cast<double>(p2[3]) * p1[0]);
    scale = f(1.0 / c2);
  }
  point = {f(static_cast<double>(point[0]) * scale), f(static_cast<double>(point[1]) * scale), f(static_cast<double>(point[2]) * scale)};
  const float inv = f(1.0 / std::sqrt(static_cast<double>(s0) + s1 + s2));
  dir = {f(static_cast<double>(dir[0]) * inv), f(static_cast<double>(dir[1]) * inv), f(static_cast<double>(dir[2]) * inv)};
  return true;
}

int lineIntersection(const Vec3& a0, const Vec3& da, const Vec3& b0, const Vec3& db, Vec3& point, float& s, float& u) {
  ORIG_ADDR(0x004ab9a0);  // ComputeLineIntersection
  if (std::fabs(db[0]) < 0.0001f && std::fabs(db[1]) < 0.0001f && std::fabs(db[2]) < 0.0001f) return 0;
  if (std::fabs(da[0]) < 0.0001f && std::fabs(da[1]) < 0.0001f && std::fabs(da[2]) < 0.0001f) return 0;
  // x87: the a0 - b0 differences stay on the stack (extended precision); only `dbab`, `dbda`, `dbdb` are stored as float (FSTP),
  // then `s`, the point and `u`.
  const double ab0 = static_cast<double>(a0[0]) - b0[0], ab1 = static_cast<double>(a0[1]) - b0[1], ab2 = static_cast<double>(a0[2]) - b0[2];
  const float dbab = f(static_cast<double>(db[2]) * ab2 + static_cast<double>(db[1]) * ab1 + static_cast<double>(db[0]) * ab0);
  const float dbda = f(static_cast<double>(da[2]) * db[2] + static_cast<double>(db[0]) * da[0] + static_cast<double>(db[1]) * da[1]);
  const float dbdb = f(static_cast<double>(db[1]) * db[1] + static_cast<double>(db[0]) * db[0] + static_cast<double>(db[2]) * db[2]);
  const double dada = static_cast<double>(da[0]) * da[0] + static_cast<double>(da[2]) * da[2] + static_cast<double>(da[1]) * da[1];
  const double den = dada * dbdb - static_cast<double>(dbda) * dbda;
  if (std::fabs(den) < 0.0001) return 0;
  const double daab = static_cast<double>(da[0]) * ab0 + static_cast<double>(da[2]) * ab2 + static_cast<double>(da[1]) * ab1;
  const float sv = f((static_cast<double>(dbda) * dbab - static_cast<double>(dbdb) * daab) / den);
  point = {f(static_cast<double>(da[0]) * sv + a0[0]), f(static_cast<double>(da[1]) * sv + a0[1]), f(static_cast<double>(da[2]) * sv + a0[2])};
  s = sv;
  u = f((static_cast<double>(sv) * dbda + dbab) / dbdb);
  return (sv < 0.0f || 1.0f < sv) ? 2 : 1;
}

bool clampDirection(uint32_t mask, bool upperMask, const Vec3& v, Vec3& out) {
  ORIG_ADDR(0x0046a020);  // ClampDirectionVector
  out = v;
  const uint32_t sh = upperMask ? 16 : 0;
  if (((mask >> sh) & 1) && 0.0f < v[0]) out[0] = 0.0f;
  if (((mask >> sh) & 2) && out[0] < 0.0f) out[0] = 0.0f;
  if (((mask >> sh) & 4) && 0.0f < v[1]) out[1] = 0.0f;
  if (((mask >> sh) & 8) && out[1] < 0.0f) out[1] = 0.0f;
  if (((mask >> sh) & 0x10) && 0.0f < v[2]) out[2] = 0.0f;
  if (((mask >> sh) & 0x20) && out[2] < 0.0f) out[2] = 0.0f;
  const float len = f(std::sqrt(dot(out, out)));
  if (0.01f < len) {
    out = {f(out[0] / len), f(out[1] / len), f(out[2] / len)};
    return true;
  }
  out = {0, 0, 0};
  return false;
}

Mat3 multiplyMatrix(const Mat3& a, const Mat3& b) {
  ORIG_ADDR(0x00442290);  // MultiplyMatrix3x3
  Mat3 o;
  for (size_t i = 0; i < 3; ++i)
    for (size_t j = 0; j < 3; ++j) o[3 * i + j] = f(static_cast<double>(a[3 * i]) * b[j] + static_cast<double>(a[3 * i + 1]) * b[3 + j] + static_cast<double>(a[3 * i + 2]) * b[6 + j]);
  return o;
}

// `PointInPolygonXZ` (0x4440d0) and `PointInPolygonYZ` (0x4441f0) are the same function on other axes.
bool pointInPolygon(const VertexView& vertices, const uint16_t* indices, int count, int axisU, int axisV, float u, float v) {
  ORIG_ADDR(0x00443fb0);  // PointInPolygonXY
  const float* last = vertices.at(indices[count - 1]);
  float prevU = last[axisU], prevV = last[axisV];
  bool inside = false;
  for (int i = 0; i < count; ++i) {
    const float* cur = vertices.at(indices[i]);
    const float curU = cur[axisU], curV = cur[axisV];
    float loU = curU, loV = curV, hiU = prevU, hiV = prevV;
    if (prevU < curU) {
      loU = prevU, loV = prevV;
      hiU = curU, hiV = curV;
    }
    if ((curU < u) == (u <= prevU) && (static_cast<double>(v) - loV) * (static_cast<double>(hiU) - loU) < (static_cast<double>(hiV) - loV) * (static_cast<double>(u) - loU))
      inside = !inside;
    prevU = curU;
    prevV = curV;
  }
  return inside;
}

// Axes where the origin is inside the box are never checked for exit; the final test only covers axes where the origin was past a plane.
bool clipLineToBounds(const Vec3& boxMin, const Vec3& boxMax, const Vec3& origin, const Vec3& dir, Vec3& entry) {
  ORIG_ADDR(0x004986b0);  // ClipLineToBounds
  int side[3];
  float target[3] = {0, 0, 0};
  bool inside = true;
  for (int k = 0; k < 3; ++k) {
    if (boxMin[static_cast<size_t>(k)] <= origin[static_cast<size_t>(k)]) {
      if (origin[static_cast<size_t>(k)] <= boxMax[static_cast<size_t>(k)]) {
        side[k] = 2;
      } else {
        side[k] = 0;
        target[k] = boxMax[static_cast<size_t>(k)];
        inside = false;
      }
    } else {
      side[k] = 1;
      target[k] = boxMin[static_cast<size_t>(k)];
      inside = false;
    }
  }
  if (inside) {
    entry = origin;
    return true;
  }
  float t[3];
  for (int k = 0; k < 3; ++k) {
    if (side[k] == 2 || dir[static_cast<size_t>(k)] == 0.0f)
      t[k] = -1.0f;
    else
      t[k] = f((static_cast<double>(target[k]) - origin[static_cast<size_t>(k)]) / dir[static_cast<size_t>(k)]);
  }
  int best = 0;
  for (int k = 1; k < 3; ++k) {
    if (t[best] < t[k]) best = k;
  }
  if (!(0.0f <= t[best])) return false;
  for (int k = 0; k < 3; ++k) {
    if (k == best) {
      entry[static_cast<size_t>(k)] = target[k];
    } else {
      const float e = f(static_cast<double>(dir[static_cast<size_t>(k)]) * t[best] + origin[static_cast<size_t>(k)]);
      entry[static_cast<size_t>(k)] = e;
      if ((side[k] == 0 && e < boxMin[static_cast<size_t>(k)]) || (side[k] == 1 && boxMax[static_cast<size_t>(k)] < e)) return false;
    }
  }
  return true;
}

}  // namespace omikron::game::collision
