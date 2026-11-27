#include "game/ui_timers.h"

#include "core/orig_addr.h"

namespace omikron::game::ui {

// Without flag bit 1 the slot disarms; otherwise the counter restarts and the value toggles between 0 and 1.
void UiTimers::toggle(Slot& s) {
  ORIG_ADDR(0x0042b7b0);  // ToggleTimerBlinkState
  if ((s.flags & 2) == 0) {
    s.flags &= ~1u;
    return;
  }
  s.elapsed = 0;
  if ((s.flags & 3) != 0) s.value = s.value == 0 ? 1 : 0;
}

// The pulse ramps the value from `minimum` to `maximum` over the first half of the period, then back down, in byte arithmetic
// like the original. The angle is counter x 360 / period.
void UiTimers::tick(int32_t dt) {
  ORIG_ADDR(0x0042b6d0);  // TickTimerCallback
  for (int n = kFirst; n <= kLast; ++n) {
    Slot& s = slots_[static_cast<size_t>(n)];
    if ((s.flags & 1) == 0) continue;
    s.elapsed += dt;
    if (s.period <= s.elapsed) toggle(s);
    if (s.kind == Kind::Pulse) {
      ORIG_ADDR(0x0042b700);  // TickTimerPulseValue
      const int32_t half = s.period / 2;
      const int32_t range = s.maximum - s.minimum;
      if (s.elapsed < half) s.value = static_cast<uint8_t>(static_cast<int8_t>(range * s.elapsed / half) + static_cast<int8_t>(s.minimum));
      else s.value = static_cast<uint8_t>(static_cast<int8_t>(s.maximum) - static_cast<int8_t>(range * (s.elapsed - half) / half));
    } else if (s.kind == Kind::Angle) {
      ORIG_ADDR(0x0042b770);  // TickTimerAngleValue
      s.value = static_cast<uint32_t>(s.elapsed * 0x168 / s.period);
    }
  }
}

void UiTimers::armAll() {
  ORIG_ADDR(0x0042b630);  // ArmTimerSlot
  for (int n = kFirst; n <= kLast; ++n) {
    Slot& s = slots_[static_cast<size_t>(n)];
    if ((s.flags & 2) == 0) continue;
    s.elapsed = 0;
    s.flags |= 1;
  }
}

}  // namespace omikron::game::ui
