#include "render/projection.h"

#include <cmath>
#include <limits>

#include "core/orig_addr.h"

namespace omikron::render {

namespace {

// Truncation like `_ftol`, with the x87 "integer indefinite" for out-of-range values.
int32_t ftol(double v) {
  if (std::isnan(v) || v >= 2147483648.0 || v < -2147483648.0) return std::numeric_limits<int32_t>::min();
  return static_cast<int32_t>(v);
}

float f(double v) { return static_cast<float>(v); }

}  // namespace

game::Mat3 buildEulerMatrixXYZ(float ax, float ay, float az) {
  ORIG_ADDR(0x00441ff0);  // BuildEulerMatrixXYZ
  const double sx = std::sin(static_cast<double>(ax)), cx = std::cos(static_cast<double>(ax));
  const double sy = std::sin(static_cast<double>(ay)), cy = std::cos(static_cast<double>(ay));
  const double sz = std::sin(static_cast<double>(az)), cz = std::cos(static_cast<double>(az));
  return {f(cy * cz + sy * sx * sz), f(-cy * sz + sy * sx * cz), f(sy * cx),
          f(cx * sz),                f(cx * cz),                 f(-sx),
          f(-sy * cz + cy * sx * sz), f(sy * sz + cy * sx * cz), f(cy * cx)};
}

// Yaw φ = ±acos(f32(dz / hypot(dx, dz))) (sign of dx; 0 below 1e-5); X = cos φ . dx - sin φ . dz, H = sin φ . dx + cos φ . dz;
// pitch θ = acos(H / sqrt(X² + dy² + H²)), negative if dy > 0; result is the Euler matrix (θ, φ, roll in radians).
// Errors near ±1 reach ~1e-6: `acos` amplifies the x87 vs `double` difference.
game::Mat3 buildDirectionMatrix(float dx, float dy, float dz, float rollDegrees) {
  ORIG_ADDR(0x00442400);  // BuildDirectionMatrix
  double yaw = 0;
  const double horizontal = std::sqrt(static_cast<double>(dx) * dx + static_cast<double>(dz) * dz);
  if (horizontal >= 1e-5) {
    const float ratio = f(static_cast<double>(dz) / horizontal);
    yaw = f(std::fabs(ratio) <= 1.0f ? std::acos(static_cast<double>(ratio)) : std::nan(""));
    if (dx < 0.0f) yaw = -yaw;
  }
  const double s = std::sin(yaw), c = std::cos(yaw);
  const double x = c * dx + (-s) * static_cast<double>(dz);
  const double h = static_cast<double>(f(s)) * dx + c * dz;
  const float xf = f(x), hf = f(h);
  const float length = f(std::sqrt(static_cast<double>(xf) * xf + static_cast<double>(dy) * dy + static_cast<double>(hf) * hf));
  // `FDIV` then `FST` without pop: this `acos` takes the extended value, unlike the first one, reloaded from the stack as float.
  const double ratio = static_cast<double>(hf) / length;
  double pitch = f(std::fabs(ratio) <= 1.0 ? std::acos(ratio) : std::nan(""));
  if (dy > 0.0f) pitch = -pitch;
  return buildEulerMatrixXYZ(static_cast<float>(pitch), static_cast<float>(yaw), f(static_cast<double>(rollDegrees) * 0.017453292519943295));
}

Projection setupCameraProjection(const SceneView& v) {
  ORIG_ADDR(0x004943d0);  // SetupCameraProjection
  Projection p;
  const double tangent = std::tan(static_cast<double>(v.fov * 0.5f) * 0.017453292519943295);
  const float halfW = static_cast<float>(v.viewportWidth >> 1);
  const float halfHExtended = static_cast<float>(v.viewportHeight >> 1);
  double sy = static_cast<double>(halfHExtended) * static_cast<double>(1.3333333730697632f);
  // Widescreen: square pixels. At exact 4:3 keep the original scale (the float 4/3 does not give exactly halfW).
  double sx = v.widescreen && v.viewportWidth * 3 != v.viewportHeight * 4 ? sy : halfW;
  if (!(tangent < 0.0001)) {  // compared in extended precision, before rounding to float
    const double tf = static_cast<double>(f(tangent));
    sx /= tf;
    sy /= tf;
  }
  p.scaleX = f(sx);
  p.scaleY = f(sy);
  p.screenWidth = static_cast<float>(v.viewportWidth);
  p.screenHeight = static_cast<float>(v.viewportHeight);
  p.nearBand = v.nearBand;
  p.nearBandZ = ftol(static_cast<double>(v.nearBand) * kZFixedScale);
  p.fadeZ = ftol(static_cast<double>(v.fadeStart) * kZFixedScale);
  p.farClip = v.farClip;
  p.screenClipZ = ftol(static_cast<double>(v.farClip) * kZFixedScale);
  p.nearClip = v.nearClip;
  p.nearClipZ = ftol(static_cast<double>(v.nearClip) * kZFixedScale);
  p.invNearClip = f(1.0 / static_cast<double>(v.nearClip));
  p.halfWidth = halfW;
  p.halfHeight = halfHExtended;
  p.nearScaleX = f(static_cast<double>(p.invNearClip) * p.scaleX);
  p.nearScaleY = f(static_cast<double>(p.invNearClip) * p.scaleY);
  p.view = buildDirectionMatrix(v.cameraTarget[0] - v.cameraPosition[0], v.cameraTarget[1] - v.cameraPosition[1], v.cameraTarget[2] - v.cameraPosition[2], v.roll);
  const game::Mat3& m = p.view;
  const double px = v.cameraPosition[0], py = v.cameraPosition[1], pz = v.cameraPosition[2];
  p.translation = {f(-(m[3] * py + m[0] * px + m[6] * pz)), f(-(m[1] * px + m[7] * pz + m[4] * py)), f(-(m[2] * px + m[5] * py + m[8] * pz))};
  p.cameraPosition = {v.cameraPosition[0], v.cameraPosition[1], v.cameraPosition[2]};
  return p;
}

namespace {

// Normal = normalized u x w (zero below 1e-4), d = -(n . origin).
Plane planeThrough(const double u[3], const double w[3], const double origin[3]) {
  ORIG_ADDR(0x00442fb0);  // ComputePlaneFromPoints
  const float nx = f(u[1] * w[2] - w[1] * u[2]);
  const float ny = f(w[0] * u[2] - w[2] * u[0]);
  const float nz = f(w[1] * u[0] - w[0] * u[1]);
  const double length = std::sqrt(static_cast<double>(nz) * nz + static_cast<double>(ny) * ny + static_cast<double>(nx) * nx);
  Plane plane;
  if (0.0001 <= length) {
    plane.a = f(nx / length);
    plane.b = f(ny / length);
    plane.c = f(nz / length);
  }
  plane.d = f(-(static_cast<double>(plane.c) * origin[2] + static_cast<double>(plane.b) * origin[1] + static_cast<double>(plane.a) * origin[0]));
  return plane;
}

}  // namespace

// Planes through the camera and the four far-plane corners (half extents far x tan(fov/2) and x 3/4;
// `RotateVectorByMatrix`: world direction = M . vector).
Frustum computeFrustum(const SceneView& v, const Projection& p) {
  ORIG_ADDR(0x0048d0d0);  // CalculateBillboardQuad
  const double far = p.farClip;
  const double ex = static_cast<double>(p.scaleX) / v.viewportWidth, ey = static_cast<double>(p.scaleY) / v.viewportHeight;
  const double lx = f(far / (ex + ex)), ly = f(far / (ey + ey));
  const auto rotate = [&](double x, double y, double z, double out[3]) {
    out[0] = f(p.view[1] * y + p.view[2] * z + p.view[0] * x);
    out[1] = f(p.view[3] * x + p.view[4] * y + p.view[5] * z);
    out[2] = f(p.view[7] * y + p.view[6] * x + p.view[8] * z);
  };
  double a[3], b[3], c[3], d[3];
  const double farF = f(far);
  rotate(-lx, -ly, farF, a);
  rotate(lx, -ly, farF, b);
  rotate(-lx, ly, farF, c);
  rotate(lx, ly, farF, d);
  const double origin[3] = {v.cameraPosition[0], v.cameraPosition[1], v.cameraPosition[2]};
  return {planeThrough(b, a, origin), planeThrough(c, d, origin), planeThrough(a, c, origin), planeThrough(d, b, origin)};
}

bool outsideFrustum(const Frustum& fr, float x, float y, float z, float radius) {
  for (const Plane& pl : fr)
    if (!(static_cast<double>(z) * pl.c + static_cast<double>(y) * pl.b + static_cast<double>(x) * pl.a + pl.d <= radius)) return true;
  return false;
}

}  // namespace omikron::render
