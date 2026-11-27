#include "render/draw_list.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

#include "core/orig_addr.h"
#include "render/grayscale.h"

namespace omikron::render {

namespace {

int32_t ftol(double v) {
  if (std::isnan(v) || v >= 2147483648.0 || v < -2147483648.0) return std::numeric_limits<int32_t>::min();
  return static_cast<int32_t>(v);
}

}  // namespace

// Outside near buckets (0x80): alpha = clamp(ftol((far - z') / (far - fade start) x 255), 0, alphaMax), z' = z, or z / 2 in
// 0x800 buckets; near buckets keep the node's max alpha. Specular (no table fog, not 0x2000) = fog factor x fog color, factor =
// clamp(ftol((z' - near) x 256 / (far - near)), 0, 256), near = scene+0x148. The specular path is never exercised (table fog).
//
// `Render3DSceneBackend1` (0x42ff80) uses the same buckets and vertices; it reduces the fog color (0x00BBGGRR) and each vertex
// color (alpha kept) to luminance, and adds no wireframe white. Its `ConfigureOpaqueRenderStates` (0x45fbf0) sets the same states
// as the start of `Render3DScene`.
std::vector<DrawBatch> buildDrawBatches(const SceneRasterList& list, const SceneView& view, const DrawListSettings& settings) {
  ORIG_ADDR(0x00460060);  // Render3DScene
  std::vector<DrawBatch> out;
  uint32_t fogRed = settings.fogRed, fogGreen = settings.fogGreen, fogBlue = settings.fogBlue;
  if (settings.grayscale) fogRed = fogGreen = fogBlue = luminance(fogRed, fogGreen, fogBlue);
  const double far = view.farClip, fadeStart = view.fadeStart, nearBand = view.nearBand;
  const double fadeWidth = static_cast<double>(static_cast<float>(far - fadeStart));
  const double fogScale = 256.0 / (far - nearBand);
  for (const uint32_t bucket : list.usedBuckets()) {
    DrawBatch batch;
    batch.bucket = bucket;
    const bool nearBucket = (bucket & 0x80) != 0;
    const bool extended = (bucket & 0x800) != 0;
    const bool transparent = (bucket & 0x2000) != 0;
    const bool dual = (bucket & 0x40) != 0;
    std::unordered_map<int, uint32_t> setFirst;  // enhanced lighting: where each light set starts in `batch.lights`
    for (const int index : list.bucket(bucket)) {
      const QueuedTriangle& t = list.triangles()[static_cast<size_t>(index)];
      for (int k = 0; k < 3; ++k) {
        const QueuedCorner& c = t.corner[k];
        DrawVertex v;
        v.x = settings.mirrorX ? static_cast<float>(settings.screenWidth - settings.viewportLeft) - c.sx : c.sx + settings.viewportLeft;
        v.y = c.sy + settings.viewportTop;
        v.z = v.rhw = c.rhw;
        v.viewZ = c.z;
        v.source = c.source;
        v.u = c.u;
        v.v = c.v;
        if (dual) {
          v.u2 = c.u2;
          v.v2 = c.v2;
        }
        int32_t alpha = t.alphaMax;
        const double zPrime = extended ? static_cast<double>(c.z) * 0.5 : static_cast<double>(c.z);
        if (!nearBucket) {
          alpha = ftol((far - zPrime) / fadeWidth * 255.0);
          if (alpha < 0) alpha = 0;
          if (t.alphaMax < alpha) alpha = t.alphaMax;
        }
        if (settings.grayscale)
          v.diffuse = (static_cast<uint32_t>(alpha) << 24) | grayRgb(c.color & 0x00FFFFFFu);
        else
          v.diffuse = (static_cast<uint32_t>(alpha) << 24) | c.color | (settings.wireframe ? 0xFFFFFFu : 0u);
        if (!nearBucket && !transparent && !settings.tableFog) {
          int32_t factor = ftol((zPrime - nearBand) * fogScale);
          factor = std::clamp(factor, 0, 256);
          v.specular = static_cast<uint32_t>((factor * static_cast<int32_t>(fogBlue) >> 8) | ((factor * static_cast<int32_t>(fogGreen)) & 0xffffff00) |
                                             ((factor * static_cast<int32_t>(fogRed) >> 8) << 16));
        }
        if (c.lightSet >= 0 && static_cast<size_t>(c.lightSet) < list.lightSets().size()) {
          const LightSet& set = list.lightSets()[static_cast<size_t>(c.lightSet)];
          auto [it, added] = setFirst.try_emplace(c.lightSet, static_cast<uint32_t>(batch.lights.size()));
          if (added) batch.lights.insert(batch.lights.end(), list.setLights().begin() + set.first, list.setLights().begin() + set.first + set.count);
          v.viewX = c.viewX;
          v.viewY = c.viewY;
          std::copy(c.normal, c.normal + 3, v.normal);
          v.ambient = c.ambient & 0x00FFFFFFu;
          v.lightFirst = it->second;
          v.lightCount = set.count;
        }
        batch.vertices.push_back(v);
      }
    }
    if (!batch.vertices.empty()) out.push_back(std::move(batch));
  }
  return out;
}

}  // namespace omikron::render
