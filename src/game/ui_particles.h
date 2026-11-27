#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "render/ui_command_list.h"

namespace omikron::game::ui {

// Cursor sparks of the UI screens (`UpdateParticleElement`, called by `DrawUiElement` for the focused element with flags
// 0x40000200; the emitter is the global `DAT_006a4d20`): sixteen small translucent rectangles following the chosen element.
// Each frame: `InitializeParticleSystem` if target or size changed (four `rand()` per particle: angle, angular speed, radii),
// `UpdateParticlePositions` and `UpdateParticleSizes` (each particle covers a fraction of the remaining distance, at least one
// pixel), rotation on a circle of its own radii (flag 0x400), element color (red if it has a 0x42000000 flag) with timer 3 as
// alpha, then `DrawParticles`: one quad per particle (alpha, priority 8), or only the emitter's quad in display mode 2 or
// without alpha blending. Particles start at (0, 0) (the emitter is uninitialized memory), so on the first frame they fly in
// from the top-left corner.
//
// Deviation: the original draws `rand()` from the main thread stream; here the caller passes its own stream (`Frame::rand`),
// separate from the simulation's, since the sparks are display-only.
class ParticleEmitter {
 public:
  static constexpr int kCount = 16;

  struct Frame {
    int x = 0, y = 0, w = 0, h = 0;     // target (element center) and size, screen pixels
    uint8_t timer3 = 0;                  // `GetTimerSlot(3)` +0x18: alpha
    bool red = false;                    // element has a 0x42000000 flag
    uint8_t r = 0, g = 0, b = 0;         // element color
    bool alphaSupported = true;          // `GetD3DAlphaBlendSupported`
    int displayMode = 0;                 // `GetDisplayMode`
    float delta = 1.0f;                  // `DAT_004c30e0`: `dt` before pause
    uint32_t sprite = 0;                 // second argument of `InitializeParticleSystem` (`emitter[5]`): focused element data (unused here)
    std::function<int()> rand;           // `rand()`
  };

  // `UpdateParticleElement`: the quads to queue (alpha, priority 8), in order.
  std::vector<render::Ui2dQuad> update(const Frame& frame);

  // Emitter state, for tests.
  struct Particle {
    int32_t x = 0, y = 0;            // +0x00, +0x04
    int32_t drawX = 0, drawY = 0;    // +0x08, +0x0C: drawn position (position plus circle)
    float scale = 0;                 // +0x10
    int32_t sizeX = 0, sizeY = 0;    // +0x14, +0x18: current size
    float speed = 0;                 // +0x1C: fraction of the distance covered per frame
    int32_t radiusX = 0, radiusY = 0;  // +0x20, +0x24
    float angle = 0, angleSpeed = 0;   // +0x28, +0x2C
    uint32_t color = 0;              // +0x30
  };
  const std::array<Particle, kCount>& particles() const { return particles_; }
  uint32_t flags() const { return flags_; }
  // First 0x370 bytes of the emitter in the original layout (12-word header, then sixteen 13-word particles).
  std::vector<uint8_t> dump() const;

 private:
  void initialize(const Frame& frame);  // `InitializeParticleSystem`
  int32_t targetX_ = 0, targetY_ = 0, width_ = 0, height_ = 0;  // [0], [1], [2], [3]
  uint32_t color_ = 0;                                          // [4]
  uint32_t sprite_ = 0;                                         // [5]
  uint32_t flags_ = 0;                                          // [0xB]
  std::array<Particle, kCount> particles_{};
};

}  // namespace omikron::game::ui
