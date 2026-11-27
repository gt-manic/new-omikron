#include "game/game_timer.h"

#include <cstdio>

#include "core/orig_addr.h"

namespace omikron::game {

std::string TimerFrame::text() const {
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%2d:%02d:%02d", minutes, seconds, hundredths);
  return buffer;
}

TimerFrame GameTimer::frame(uint32_t now) {
  ORIG_ADDR(0x0041e480);  // DrawTimerText
  TimerFrame out;
  if (flags & 1) return out;
  if (flags & 8) {
    uint32_t value = duration;
    if ((flags & 0x10) == 0) {
      value = now - reference;
      if (flags & 4) value = duration - (now - reference);
    }
    const int32_t ms = static_cast<int32_t>(value);
    out.hundredths = (ms % 1000) / 10;
    out.seconds = (ms / 1000) % 60;
    out.minutes = ((ms / 1000) / 60) % 60;
    out.visible = true;
  }
  if ((flags & 0x10) == 0 && static_cast<int32_t>(reference + duration) < static_cast<int32_t>(now)) {
    out.fireZone = true;
    reference = now;
    flags |= 0x10;
  }
  return out;
}

}  // namespace omikron::game
