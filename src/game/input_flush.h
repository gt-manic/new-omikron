#pragma once

#include <cstdint>

namespace omikron::game {

// Device side of `FlushInputBuffers` (0x43e4f0): the original clears action state and drops pending events, so a key held during the
// flush does not count until released and pressed again. The engine polls input each frame, so this filter masks actions held at the
// last flush (`CharacterGlobals::inputFlushes` changed) until released. For the gamepad this stands in for the `Sleep(500)` on unpause.
struct HeldInputFilter {
  uint32_t flushesSeen = 0;  // flush counter at the last frame
  uint32_t held = 0;         // actions held at the last flush, not yet released

  // `pressed`: actions down this frame; returns those that count.
  uint32_t apply(uint32_t flushes, uint32_t pressed) {
    if (flushes != flushesSeen) {
      flushesSeen = flushes;
      held = pressed;
    }
    held &= pressed;
    return pressed & ~held;
  }
};

}  // namespace omikron::game
