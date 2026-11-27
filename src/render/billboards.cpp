#include "render/billboards.h"

#include <cmath>
#include <limits>

#include "core/orig_addr.h"

namespace omikron::render {

namespace {

float f(double v) { return static_cast<float>(v); }

int32_t ftol(double v) {
  if (std::isnan(v) || v >= 2147483648.0 || v < -2147483648.0) return std::numeric_limits<int32_t>::min();
  return static_cast<int32_t>(v);
}

}  // namespace

// Frame 0xFFFF is not drawn; the view depth must be between the near plane and the far distance. The quad is the rectangle of
// vertices 0 and 2 of model face `frame` (their offset x sprite scale), projected around the projected position and rotated by
// the sprite's roll; all four corners take the center's depth. UVs from face corners 0 and 2 (bytes / 256 + sprite offset),
// max alpha `ftol(alpha x 255)`. Bucket: the face texture's page, +0x1000 past the far fade start (except page 0x800), +0x80 inside
// the near band, plus the blend (1, 8: 0x400; 2: 0x2000; 3: 0x2400; 4: 0x2100; 5: 0x2500; 6: 0x2200; 7: 0x2600).
// Triangles (0, 1, 2) then (0, 2, 3).
void submitBillboards(SceneRasterList& list, std::span<const game::EffectSprite* const> sprites, const SceneRasterList::MaterialSource& materials) {
  ORIG_ADDR(0x004969c0);  // SubmitBillboardQuads
  const Projection& p = list.projection();
  const SceneView& view = list.view();
  const game::Mat3& m = p.view;
  for (const game::EffectSprite* sprite : sprites) {
    if (sprite->frame == 0xFFFF || !sprite->model || !sprite->model->model) continue;
    const formats::ThreeDoModel& model = *sprite->model->model;
    const double x = sprite->position[0], y = sprite->position[1], zz = sprite->position[2];
    const float z = f(m[8] * zz + m[5] * y + m[2] * x + p.translation[2]);
    if (!(p.nearClip < z)) continue;
    if (!(z < p.farClip)) continue;
    if (sprite->frame >= model.quads.size()) continue;
    const formats::Quad& quad = model.quads[sprite->frame];
    if (quad.v[0] >= model.vertices.size() || quad.v[2] >= model.vertices.size()) continue;
    const formats::Vertex& a = model.vertices[quad.v[0]];
    const formats::Vertex& c = model.vertices[quad.v[2]];
    const float rhw = f(1.0 / z);
    const float width = f(static_cast<double>(f(c.x - a.x)) * sprite->scaleX * rhw * p.scaleX);
    const float height = f(static_cast<double>(f(c.y - a.y)) * sprite->scaleY * rhw * p.scaleY);
    const float centerX = f((m[3] * y + m[6] * zz + x * m[0] + p.translation[0]) * rhw * p.scaleX);
    const float centerY = f((m[1] * x + m[7] * zz + m[4] * y + p.translation[1]) * rhw * p.scaleY);
    const float cosA = f(std::cos(static_cast<double>(sprite->roll)));
    const float sinA = f(std::sin(static_cast<double>(sprite->roll)));
    const float halfW = f(width * 0.5), halfH = f(height * -0.5), negHalfW = f(width * -0.5), posHalfH = f(height * 0.5);
    const float h = p.halfWidth, v = p.halfHeight;
    // Corners in the original's order: (+w/2, -h/2), (-w/2, -h/2), (-w/2, +h/2), (+w/2, +h/2), rotated.
    const float t13 = f(halfW * cosA), t14 = f(halfH * sinA), t17 = f(halfH * cosA), t5 = f(halfW * sinA);
    const float t15 = f(negHalfW * cosA), t7 = f(negHalfW * sinA);
    const float t22 = f(posHalfH * sinA), t8 = f(posHalfH * cosA);
    float sx[4], sy[4];
    sx[0] = f(static_cast<double>(centerX) + h + t13 + t14);
    sy[0] = f(static_cast<double>(f(static_cast<double>(t17) - t5)) + centerY + v);
    sx[1] = f(static_cast<double>(centerX) + h + t15 + t14);
    sy[1] = f(static_cast<double>(f(static_cast<double>(t17) - t7)) + centerY + v);
    sx[2] = f(static_cast<double>(centerX) + h + t22 + t15);
    sy[2] = f(static_cast<double>(f(static_cast<double>(t8) - t7)) + centerY + v);
    sx[3] = f(static_cast<double>(centerX) + h + t22 + t13);
    sy[3] = f(static_cast<double>(f(static_cast<double>(t8) - t5)) + centerY + v);
    const SceneRasterList::ModelMaterials mm = materials(model);
    uint8_t b[4] = {quad.uv[0][0], quad.uv[0][1], quad.uv[2][0], quad.uv[2][1]};
    if (mm.uvs && sprite->frame < mm.uvs->quads.size()) {
      const auto& adjusted = mm.uvs->quads[sprite->frame];
      b[0] = adjusted[0];
      b[1] = adjusted[1];
      b[2] = adjusted[4];
      b[3] = adjusted[5];
    }
    const float u0 = f(b[0] * 0.00390625 + sprite->uOffset), v0 = f(b[1] * 0.00390625 + sprite->vOffset);
    const float u2 = f(b[2] * 0.00390625 + sprite->uOffset), v2 = f(b[3] * 0.00390625 + sprite->vOffset);
    QueuedTriangle first, second;
    const auto corner = [&](int k, float u, float vv) { return QueuedCorner{sx[k], sy[k], u, vv, 0, 0, z, rhw, sprite->color, sprite->color}; };
    first.corner[0] = corner(0, u0, v0);
    first.corner[1] = corner(1, u2, v0);
    first.corner[2] = corner(2, u2, v2);
    second.corner[0] = corner(0, u0, v0);
    second.corner[1] = corner(2, u2, v2);
    second.corner[2] = corner(3, u0, v2);
    const uint32_t page = quad.texture != formats::kNoTexture && quad.texture < mm.pages.size() ? mm.pages[quad.texture] : 0u;
    first.material = second.material = static_cast<uint16_t>(page);
    first.alphaMax = second.alphaMax = ftol(static_cast<double>(sprite->alpha) * 255.0);
    uint32_t flags = page;
    if (!(z < view.fadeStart) && (page & 0x800) == 0) flags |= 0x1000;
    if (z < view.nearBand) flags |= 0x80;
    switch (sprite->blend) {
      case 1:
      case 8: flags |= 0x400; break;
      case 2: flags |= 0x2000; break;
      case 3: flags |= 0x2400; break;
      case 4: flags |= 0x2100; break;
      case 5: flags |= 0x2500; break;
      case 6: flags |= 0x2200; break;
      case 7: flags |= 0x2600; break;
      default: break;
    }
    if (!list.queueQuad(first, second, flags)) return;
  }
}

}  // namespace omikron::render
