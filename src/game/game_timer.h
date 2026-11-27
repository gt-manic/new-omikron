#pragma once

#include <cstdint>
#include <string>

namespace omikron::game {

// What `DrawTimerText` (0x41e480) produces for one frame: the "minutes:seconds:hundredths" text (when bit 8 is set) and the deadline.
struct TimerFrame {
  bool visible = false;
  int minutes = 0, seconds = 0, hundredths = 0;
  bool fireZone = false;  // zone event 0x12 (`ExecuteScenarCommand(AddZoneToScene, {0x12})`) must be emitted now
  // `sprintf("%2d:%02d:%02d", minutes, seconds, hundredths)`
  std::string text() const;
};

// Scenario timer (`g_dwTimerStateFlags` 0x930768, `g_dwTimerDuration` 0x930764, `g_dwTimerReferenceTime` 0x930760), driven by
// tag opcodes 0x6E to 0x73. Bit 0 of the flags means stopped: settings (duration, flags) only apply while stopped. Bit 0x10 (set
// by scripts through `SetGameTimerStateFlags`) reports the duration instead of the elapsed time. Time is
// `g_dwGameTimeMilliseconds` (`CharacterGlobals::gameTimeMs`). Initial values are zero (uninitialized segment).
class GameTimer {
 public:
  uint32_t flags = 0;
  uint32_t duration = 0;
  uint32_t reference = 0;

  // `ResetGameTimerState` (0x41e260).
  void reset() { flags = 1; }
  // `HaltGameTimer` (0x41e2b0): false if already stopped.
  bool halt() {
    if ((flags & 1) != 0) return false;
    flags |= 1;
    return true;
  }
  // `ContinueGameTimer` (0x41e2d0): reference becomes `now`, bits 0 and 4 cleared; false if it was not stopped.
  bool resume(uint32_t now) {
    if ((flags & 1) == 0) return false;
    reference = now;
    flags &= 0xffffffeeu;
    return true;
  }
  // `SetGameTimerDuration` (0x41e270): false if the timer is not stopped.
  bool setDuration(uint32_t milliseconds) {
    if ((flags & 1) == 0) return false;
    duration = milliseconds;
    return true;
  }
  // `SetGameTimerStateFlags` (0x41e290): sets the flags with bit 0 forced; false if the timer is not stopped.
  bool setFlags(uint32_t value) {
    if ((flags & 1) == 0) return false;
    flags = value | 1;
    return true;
  }
  // `DrawTimerText`, called at the end of each frame by `RenderGameFrame`. Stopped: nothing. Bit 8: shows the duration if bit
  // 0x10 is set, else the elapsed time (or with bit 4 the remaining time, negative past the deadline: divisions are signed).
  // Without bit 0x10 and with `reference + duration < now` (signed): deadline, reference takes the time, bit 0x10 is set and
  // the caller must emit zone event 0x12.
  TimerFrame frame(uint32_t now);

  // `GetGameTimerElapsedMillis` (0x41e430): elapsed time (the duration with bit 0x10, 0 when the flags are exactly 1); true
  // while the timer is counting.
  bool elapsed(uint32_t now, uint32_t& out) const {
    if ((flags & 0x10) != 0) {
      out = duration;
      return false;
    }
    if (flags == 1) {
      out = 0;
      return false;
    }
    out = now - reference;
    return true;
  }
};

}  // namespace omikron::game
