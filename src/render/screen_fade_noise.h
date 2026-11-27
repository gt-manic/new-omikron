#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace omikron::render {

// The game's second noise effect, applied to the world layer right after its 3D render (`RenderSceneLayerCommand`, 0x4812e0).
// For 2 s the original locks the 16-bit back buffer and shifts 32-bit double words (two neighbouring pixels, the first one's top
// bit carried into the second) left by one bit, every `rand() % (2 n)` pixels along two-line bands, `n` growing from 6 to 21;
// bands are `rand() % n` x 2 lines apart. The pattern depends only on `rand()` and the size, never on pixels, so it is computed
// on a surface of segments recording which bits of which source pixels each touched pixel is made of. The resulting
// `ShiftEffect` is applied to any image, by the software compositor (`applyShift`) or the GPU (`UiRenderer`).
//
// Assumes a linear 5-6-5 surface with pitch = width.
// Deviation: writes outside the surface are dropped (the original writes into neighbouring memory), and nothing is drawn when
// `n` is not positive (clock going back more than 800 ms), where the original divides unguarded.

// Part of a pixel: the bits of linear source pixel `source`, shifted by `shift` (positive = left) and masked by `mask`.
struct ShiftSegment {
  int32_t source = 0;
  int8_t shift = 0;
  uint16_t mask = 0;
};

// Every touched pixel with its segments (ORed together).
struct ShiftEffect {
  struct Entry {
    int32_t index = 0;
    uint32_t first = 0;  // into `segments`
    uint32_t count = 0;
  };
  int pitch = 0;
  std::vector<Entry> entries;  // by increasing index
  std::vector<ShiftSegment> segments;
};

// `g_dwScreenFadeNoiseActive` (0x52b930) and `g_dwFadeNoiseStartTime` (0x52b934).
class ScreenFadeNoise {
 public:
  using Rand = std::function<int(uint32_t caller)>;  // `caller`: return address of the `rand()` call

  static constexpr int kDurationMs = 2000;

  // `now` comes from `GetElapsedTime`.
  void start(uint32_t now);
  // Disarms the effect more than 2 s after the start; otherwise returns what it did to the surface (never null while active),
  // drawing `rand()` in the original order. Null when not armed or just disarmed.
  std::shared_ptr<const ShiftEffect> apply(uint32_t now, int width, int height, const Rand& rand);

  bool active() const { return active_; }
  uint32_t startTime() const { return start_; }

 private:
  bool active_ = false;
  uint32_t start_ = 0;
};

// Applies the effect to 0xAABBGGRR pixels: touched pixels are rebuilt in 5-6-5 from their segments (all sources read before any
// write), then expanded.
void applyShift(const ShiftEffect& effect, std::vector<uint32_t>& pixels, int width, int height);

uint16_t shiftSegmentValue(const ShiftSegment& segment, uint16_t pixel);

}  // namespace omikron::render
