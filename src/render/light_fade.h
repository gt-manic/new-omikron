#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <utility>
#include <vector>

namespace omikron::render {

// Deviation (`EngineSettings::smoothLightTransitions`): the original lights an object by exactly the lights whose box overlaps its own
// (`UpdateLightBounds`), so a light pops off when its box stops touching, even while still bright. Here each light's intensity is scaled
// by a weight that follows the overlap over `kDurationMs` (smoothstep).
class LightFade {
 public:
  static constexpr uint32_t kDurationMs = 500;
  // An object unseen for longer, or whose light set changed (another scene), restarts from the current overlaps without fading.
  static constexpr uint32_t kForgetMs = 250;

  // Weights of the `lightCount` lights of `lights` (identifies the light set) for object (`tree`, `id`) at game time `nowMs`; `overlaps(i)`
  // tells whether light `i` touches the object. Two calls at the same time (reflection, then normal pass) return the same weights.
  const std::vector<float>& weights(const void* tree, int id, const void* lights, size_t lightCount, const std::function<bool(size_t)>& overlaps, uint32_t nowMs);

  size_t objectCount() const { return objects_.size(); }

 private:
  struct Object {
    const void* lights = nullptr;
    uint32_t lastMs = 0;
    std::vector<float> progress;  // 0 (off) to 1 (on), linear in time
    std::vector<float> weights;   // smoothstep of `progress`
  };
  std::map<std::pair<const void*, int>, Object> objects_;
  uint32_t lastPruneMs_ = 0;
};

}  // namespace omikron::render
