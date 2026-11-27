#pragma once

#include <cstdint>

#include "core/orig_addr.h"

namespace omikron::game {

// The game's elapsed-time clock (globals `g_dwTimerStartTime` 0x4e77f4, `g_dwTimerRunning` 0x4e76d4). Everything that
// times the game reads it; only the pause menu calls `StartTimer` / `StopTimer`.
// Normally returns `timeGetTime() - start` (start is 0). While frozen it returns the start itself (the system time at
// pause); `StopTimer` replaces the start with the pause duration. Trap kept: `StartTimer` overwrites the start, so the
// first pause's duration is lost at the second one and the clock jumps by it at the next freeze.
class ElapsedClock {
 public:
  uint32_t get(uint32_t systemTime) const {
    ORIG_ADDR(0x00412100);  // GetElapsedTime
    return running_ ? start_ : systemTime - start_;
  }
  void startTimer(uint32_t systemTime) {
    ORIG_ADDR(0x00412120);  // StartTimer
    start_ = systemTime;
    running_ = true;
  }
  void stopTimer(uint32_t systemTime) {
    ORIG_ADDR(0x00412140);  // StopTimer
    running_ = false;
    start_ = systemTime - start_;
  }
  bool frozen() const { return running_; }
  uint32_t start() const { return start_; }

 private:
  uint32_t start_ = 0;
  bool running_ = false;
};

}  // namespace omikron::game
