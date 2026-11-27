#include "render/light_fade.h"

#include <algorithm>

namespace omikron::render {

const std::vector<float>& LightFade::weights(const void* tree, int id, const void* lights, size_t lightCount, const std::function<bool(size_t)>& overlaps, uint32_t nowMs) {
  // Periodically drop objects not seen for a while.
  if (nowMs < lastPruneMs_ || nowMs - lastPruneMs_ > 1000) {
    std::erase_if(objects_, [&](const auto& e) { return nowMs < e.second.lastMs || nowMs - e.second.lastMs > kForgetMs; });
    lastPruneMs_ = nowMs;
  }
  Object& o = objects_[{tree, id}];
  const bool fresh = o.lights != lights || o.progress.size() != lightCount || nowMs < o.lastMs || nowMs - o.lastMs > kForgetMs;
  if (fresh) {
    o.lights = lights;
    o.progress.assign(lightCount, 0.0f);
    for (size_t i = 0; i < lightCount; ++i) o.progress[i] = overlaps(i) ? 1.0f : 0.0f;
  } else if (nowMs != o.lastMs) {
    const float step = static_cast<float>(nowMs - o.lastMs) / static_cast<float>(kDurationMs);
    for (size_t i = 0; i < lightCount; ++i) {
      float& p = o.progress[i];
      p = overlaps(i) ? std::min(1.0f, p + step) : std::max(0.0f, p - step);
    }
  }
  o.lastMs = nowMs;
  o.weights.resize(lightCount);
  for (size_t i = 0; i < lightCount; ++i) {
    const float p = o.progress[i];
    o.weights[i] = p * p * (3.0f - 2.0f * p);
  }
  return o.weights;
}

}  // namespace omikron::render
