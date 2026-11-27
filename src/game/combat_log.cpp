#include "game/combat_log.h"

#include "core/orig_addr.h"

namespace omikron::game {

// Never calls `rand()`. The text is built by `strcat` into the element buffer; a line ending is added even for entries
// above 4, and the whole ends with `DAT_004c4874` (a newline).
void CombatActionLog::consume(uint8_t& state, const std::function<void()>& startNoise) {
  ORIG_ADDR(0x0042e730);  // BuildCombatActionLogText
  if (state == 0) return;
  const uint8_t value = state;
  if (value == 3 && startNoise) startNoise();
  state = 0;
  entries_[static_cast<size_t>(head_)] = value;
  head_ = (head_ + 1) % kEntries;
}

std::string CombatActionLog::text(const std::function<std::string(int line)>& textLine) const {
  std::string out = "{I255255255}";
  int index = head_;
  for (int i = 0; i < kEntries; ++i) {
    const uint8_t value = entries_[static_cast<size_t>(index)];
    if (value <= 4 && textLine) out += textLine(value);
    out += '\n';
    index = (index + 1) % kEntries;
  }
  return out;
}

std::string CombatActionLog::build(uint8_t& state, const std::function<void()>& startNoise, const std::function<std::string(int line)>& textLine) {
  consume(state, startNoise);
  return text(textLine);
}

}  // namespace omikron::game
