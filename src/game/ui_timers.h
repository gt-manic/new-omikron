#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace omikron::game::ui {

// UI display timers (0x28-byte slots at 0x004c3ea0, `GetTimerSlot` 0x42b5e0) whose value (+0x18) screens read to blink or pulse:
// slot 1 (500 ms, 0/1: text cursor, lit entries), 2 (1000 ms, 0x2D to 0xC8: selection frame alpha), 3 (500 ms, 0xE6 to 0xEB)
// and 4 (5000 ms, an angle 0 to 359). Slots 5 to 7 (close, key freeze, carousel brake) belong to `I2dScreens`.
class UiTimers {
 public:
  static constexpr int kFirst = 1, kLast = 4;

  // `UpdateObjectTimers` (0x429f40), slots 1 to 4: each armed slot (+0x0C bit 0) advances by `dt` ms and runs its callback.
  void tick(int32_t dt);
  // `ActivateObjectInstance` (0x42a050): slots with +0x0C bit 1 (all four) are armed (`ArmTimerSlot(slot, -1)`).
  void armAll();
  // +0x18
  uint32_t value(int slot) const { return slots_[static_cast<size_t>(slot)].value; }
  bool blink() const { return value(1) != 0; }

 private:
  enum class Kind { Plain, Pulse, Angle };
  struct Slot {
    int32_t elapsed = 0;   // +0x04
    int32_t period = 0;    // +0x08
    uint32_t flags = 0;    // +0x0C
    int32_t minimum = -1;  // +0x10
    int32_t maximum = -1;  // +0x14
    uint32_t value = 0;    // +0x18
    Kind kind = Kind::Plain;
  };
  static void toggle(Slot& s);  // `ToggleTimerBlinkState`
  std::array<Slot, 5> slots_ = {
      Slot{},                                                  // 0: unused here
      Slot{0, 500, 3, -1, -1, 1, Kind::Plain},                 // 1: blink, starts at 1
      Slot{0, 1000, 2, 0x2D, 0xC8, 0, Kind::Pulse},            // 2: pulse
      Slot{0, 500, 2, 0xE6, 0xEB, 0, Kind::Pulse},             // 3: pulse
      Slot{0, 5000, 2, -1, -1, 0, Kind::Angle},                // 4: angle
  };
};

}  // namespace omikron::game::ui
