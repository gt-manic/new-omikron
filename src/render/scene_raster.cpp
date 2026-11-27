#include "render/scene_raster.h"

#include <algorithm>
#include <cmath>

#include "render/bucket_state.h"

namespace omikron::render {

namespace {

struct Texel {
  float r, g, b, a;
};

// Bilinear, wrapped.
Texel sample(const std::vector<uint8_t>& page, float u, float v) {
  const float fu = u * 256.0f - 0.5f, fv = v * 256.0f - 0.5f;
  const float x0 = std::floor(fu), y0 = std::floor(fv);
  const float tx = fu - x0, ty = fv - y0;
  const auto at = [&](int x, int y) {
    const size_t i = (static_cast<size_t>(y & 255) * 256 + static_cast<size_t>(x & 255)) * 4;
    return Texel{page[i] / 255.0f, page[i + 1] / 255.0f, page[i + 2] / 255.0f, page[i + 3] / 255.0f};
  };
  const int ix = static_cast<int>(x0), iy = static_cast<int>(y0);
  const Texel a = at(ix, iy), b = at(ix + 1, iy), c = at(ix, iy + 1), d = at(ix + 1, iy + 1);
  const auto mix = [&](float p, float q, float r, float s) { return (p * (1 - tx) + q * tx) * (1 - ty) + (r * (1 - tx) + s * tx) * ty; };
  return {mix(a.r, b.r, c.r, d.r), mix(a.g, b.g, c.g, d.g), mix(a.b, b.b, c.b, d.b), mix(a.a, b.a, c.a, d.a)};
}

}  // namespace

void rasterizeBatches(const std::vector<DrawBatch>& batches, RasterImage& target, const Ui2dRect& clip, const PageTextures& textures) {
  const int x0 = std::max(clip.left, 0), y0 = std::max(clip.top, 0);
  const int x1 = std::min(clip.left + clip.right, target.width), y1 = std::min(clip.top + clip.bottom, target.height);  // {x, y, width, height}
  if (x1 <= x0 || y1 <= y0) return;
  const int width = x1 - x0;
  std::vector<float> depth(static_cast<size_t>(width) * static_cast<size_t>(y1 - y0), 0.0f);  // 1 / z: 0 = infinitely far
  for (const DrawBatch& batch : batches) {
    const std::vector<uint8_t>* page = textures.page ? textures.page(batch.bucket & 0x3F) : nullptr;
    if (page == nullptr || page->size() < 256 * 256 * 4) continue;
    const BucketState state = bucketState(batch.bucket);
    for (size_t t = 0; t + 2 < batch.vertices.size(); t += 3) {
      const DrawVertex* v[3] = {&batch.vertices[t], &batch.vertices[t + 1], &batch.vertices[t + 2]};
      const float minX = std::min({v[0]->x, v[1]->x, v[2]->x}), maxX = std::max({v[0]->x, v[1]->x, v[2]->x});
      const float minY = std::min({v[0]->y, v[1]->y, v[2]->y}), maxY = std::max({v[0]->y, v[1]->y, v[2]->y});
      const int px0 = std::max(x0, static_cast<int>(std::floor(minX))), px1 = std::min(x1 - 1, static_cast<int>(std::ceil(maxX)));
      const int py0 = std::max(y0, static_cast<int>(std::floor(minY))), py1 = std::min(y1 - 1, static_cast<int>(std::ceil(maxY)));
      const double area = (static_cast<double>(v[1]->x) - v[0]->x) * (static_cast<double>(v[2]->y) - v[0]->y) - (static_cast<double>(v[2]->x) - v[0]->x) * (static_cast<double>(v[1]->y) - v[0]->y);
      if (area == 0) continue;
      for (int y = py0; y <= py1; ++y) {
        for (int x = px0; x <= px1; ++x) {
          const double px = x + 0.5, py = y + 0.5;
          const double w0 = ((v[1]->x - px) * (v[2]->y - py) - (v[2]->x - px) * (v[1]->y - py)) / area;
          const double w1 = ((v[2]->x - px) * (v[0]->y - py) - (v[0]->x - px) * (v[2]->y - py)) / area;
          const double w2 = 1.0 - w0 - w1;
          if (w0 < 0 || w1 < 0 || w2 < 0) continue;
          const float rhw = static_cast<float>(w0 * v[0]->rhw + w1 * v[1]->rhw + w2 * v[2]->rhw);
          float& z = depth[static_cast<size_t>(y - y0) * static_cast<size_t>(width) + static_cast<size_t>(x - x0)];
          if (rhw <= z) continue;  // `ZFUNC = GREATER` on 1 / z
          const double a0 = w0 * v[0]->rhw / rhw, a1 = w1 * v[1]->rhw / rhw, a2 = w2 * v[2]->rhw / rhw;
          const float u = static_cast<float>(a0 * v[0]->u + a1 * v[1]->u + a2 * v[2]->u), vv = static_cast<float>(a0 * v[0]->v + a1 * v[1]->v + a2 * v[2]->v);
          Texel texel = sample(*page, u, vv);
          if (state.alphaTest && texel.a < 0.5f) continue;
          if (textures.grayscale) texel.r = texel.g = texel.b = texel.r * 0.299f + texel.g * 0.587f + texel.b * 0.114f;  // `Create3DTextureSurfaceBackend1`
          const auto channel = [&](int shift) { return static_cast<float>(a0 * ((v[0]->diffuse >> shift) & 0xFF) + a1 * ((v[1]->diffuse >> shift) & 0xFF) + a2 * ((v[2]->diffuse >> shift) & 0xFF)) / 255.0f; };
          const float cr = channel(16), cg = channel(8), cb = channel(0), ca = channel(24);
          const float sr = texel.r * cr, sg = texel.g * cg, sb = texel.b * cb;
          const float alpha = state.textureAlpha ? texel.a * ca : ca;
          uint32_t& dst = target.pixels[static_cast<size_t>(y) * static_cast<size_t>(target.width) + static_cast<size_t>(x)];
          const float d[3] = {static_cast<float>(dst & 0xFF) / 255.0f, static_cast<float>((dst >> 8) & 0xFF) / 255.0f, static_cast<float>((dst >> 16) & 0xFF) / 255.0f};
          float out[3] = {sr, sg, sb};
          switch (state.blend) {
            case BlendMode::Opaque: break;
            case BlendMode::Alpha:
              for (int k = 0; k < 3; ++k) out[k] = out[k] * alpha + d[k] * (1 - alpha);
              break;
            case BlendMode::Additive:
              for (int k = 0; k < 3; ++k) out[k] = out[k] + d[k];
              break;
            case BlendMode::Subtractive:
              for (int k = 0; k < 3; ++k) out[k] = d[k] * (1 - out[k]);
              break;
          }
          const auto byte = [](float c) { return static_cast<uint32_t>(std::clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f); };
          dst = 0xFF000000u | byte(out[2]) << 16 | byte(out[1]) << 8 | byte(out[0]);
          if (state.depthWrite) z = rhw;
        }
      }
    }
  }
}

}  // namespace omikron::render
