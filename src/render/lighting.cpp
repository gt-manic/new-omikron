#include "render/lighting.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "core/orig_addr.h"

namespace omikron::render {

namespace {

int32_t ftol(double v) {
  if (std::isnan(v) || v >= 2147483648.0 || v < -2147483648.0) return std::numeric_limits<int32_t>::min();
  return static_cast<int32_t>(v);
}

}  // namespace

// The center (+0x30) is transformed as a point, the direction (+0x70, overwritten by `ComputeDirectionVector`) as a vector.
ViewLight transformLight(const formats::Light& l, const game::Mat3& m, const formats::Vec3& t) {
  ORIG_ADDR(0x00493ce0);  // TransformPointsByMatrix
  ViewLight v;
  const double cx = l.center[0], cy = l.center[1], cz = l.center[2];
  v.position[0] = static_cast<float>(m[0] * cx + cy * m[3] + cz * m[6] + t[0]);
  v.position[1] = static_cast<float>(m[1] * cx + cz * m[7] + cy * m[4] + t[1]);
  v.position[2] = static_cast<float>(m[2] * cx + cz * m[8] + cy * m[5] + t[2]);
  const double dx = l.direction[0], dy = l.direction[1], dz = l.direction[2];
  v.direction[0] = static_cast<float>(m[0] * dx + dy * m[3] + dz * m[6]);
  v.direction[1] = static_cast<float>(dx * m[1] + dz * m[7] + dy * m[4]);
  v.direction[2] = static_cast<float>(dy * m[5] + dz * m[8] + dx * m[2]);
  v.outerRadius = l.outerRadius;
  v.innerRadius = l.innerRadius;
  v.outerRadiusSquared = l.outerRadiusSquared;
  v.innerRadiusSquared = l.innerRadiusSquared;
  v.intensity = l.intensity;
  v.colorBlue = l.color[0];
  v.colorGreen = l.color[1];
  v.colorRed = l.color[2];
  return v;
}

// Range and attenuation use the distance from the node ORIGIN to the light, once per node: nothing beyond the outer radius,
// linear falloff between inner and outer, `factor = intensity x 256 x attenuation`. The light direction is brought into the
// node frame by the ROWS of its matrix; per vertex `I = ftol(-(normal . direction))` if positive, each channel gets
// `(I x color) >> 8`, saturated. The original's two branches (intensity >= 1: direct add; < 1: 8-bit multiply table) give the
// same sum, except the table is read one row too far when I = 256: reproduced. Golden cases: `tools/gen_lighting_golden.py`.
void computeVertexLighting(const ViewLight& light, const formats::Vec3& t, const game::Mat3& w, uint32_t nodeFlags, std::span<const formats::Vertex> normals, std::span<uint32_t> colors) {
  ORIG_ADDR(0x00493e40);  // ComputeVertexLighting
  if (nodeFlags & 0x3000000) return;
  const float dx0 = t[0] - light.position[0], dy0 = t[1] - light.position[1], dz0 = t[2] - light.position[2];
  const double dist2 = static_cast<double>(dz0) * dz0 + static_cast<double>(dy0) * dy0 + static_cast<double>(dx0) * dx0;
  if (!(dist2 <= light.outerRadiusSquared)) return;
  double factor = static_cast<double>(light.intensity) * 256.0;
  if (light.innerRadiusSquared < dist2) factor = (1.0 - (std::sqrt(dist2) - light.innerRadius) / (static_cast<double>(light.outerRadius) - light.innerRadius)) * factor;
  const double lx = light.direction[0], ly = light.direction[1], lz = light.direction[2];
  const float fx = static_cast<float>((w[1] * ly + w[0] * lx + w[2] * lz) * factor);
  const float fy = static_cast<float>((w[3] * lx + w[4] * ly + w[5] * lz) * factor);
  const float fz = static_cast<float>((w[6] * lx + w[7] * ly + w[8] * lz) * factor);
  const bool direct = 1.0f <= light.intensity;
  const size_t count = std::min(normals.size(), colors.size());
  for (size_t i = 0; i < count; ++i) {
    const formats::Vertex& n = normals[i];
    const double s = -(static_cast<double>(n.nz) * fz + static_cast<double>(n.nx) * fx + static_cast<double>(fy) * n.ny);
    if (!(0.0 < s)) continue;
    const int32_t intensity = ftol(s);
    uint32_t c = colors[i];
    const uint8_t cur[3] = {static_cast<uint8_t>(c >> 16), static_cast<uint8_t>(c >> 8), static_cast<uint8_t>(c)};  // R, G, B
    const uint8_t lc[3] = {light.colorRed, light.colorGreen, light.colorBlue};
    uint8_t out[3];
    for (int k = 0; k < 3; ++k) {
      int32_t add;
      if (direct) {
        add = (intensity * static_cast<int32_t>(lc[k])) >> 8;
      } else {
        // g_abVertexLightTable[I + color x 256]: row `color`, column I; a column >= 256 spills into the next row.
        const int32_t index = intensity + static_cast<int32_t>(lc[k]) * 256;
        const int32_t row = index >> 8, col = index & 0xff;
        add = row <= 255 ? (row * col) >> 8 : 0;
      }
      out[k] = static_cast<uint8_t>(std::min(255, cur[k] + add));
    }
    colors[i] = (c & 0xFF000000u) | (static_cast<uint32_t>(out[0]) << 16) | (static_cast<uint32_t>(out[1]) << 8) | out[2];
  }
}

}  // namespace omikron::render
