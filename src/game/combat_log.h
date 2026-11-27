#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>

namespace omikron::game {

// Combat action log of the mech shoot screen (I2D 0x21, class 0x004C4578, type `C` element 0x004C42B0 whose text provider
// is `BuildCombatActionLogText`): a ring of 11 entries (`DAT_004eb808`, head `DAT_004eb8c0`). Each draw consumes the shot
// event (`g_bCombatActionState`, 0x90e0b0), then builds one screen-text line per entry, oldest first. Event 3 (player hit)
// starts the screen noise (`StartScreenFadeNoise`, 0x432f20).
//
// Trap: a zero entry is a regular entry and shows line 0.
class CombatActionLog {
 public:
  static constexpr int kEntries = 11;

  // State part: a non-zero `state` is stored at the head (after `startNoise()` when it is 3), cleared, and the head advances.
  void consume(uint8_t& state, const std::function<void()>& startNoise);
  // Text part: the `{I255255255}` color header, then from the head around the ring, `textLine(entry)` for entries 0 to 4
  // (nothing for the others) followed by a newline. `textLine` is `GetTextLineByIndex(screen text, buffer, entry, -1)`.
  std::string text(const std::function<std::string(int line)>& textLine) const;
  // The whole of `BuildCombatActionLogText`.
  std::string build(uint8_t& state, const std::function<void()>& startNoise, const std::function<std::string(int line)>& textLine);

  // `InitializeShootMecaScreen` (0x42e3a0) clears the entries but not the head.
  void resetEntries() { entries_.fill(0); }
  // For tests.
  void restore(const std::array<uint8_t, kEntries>& entries, int head) {
    entries_ = entries;
    head_ = head;
  }

  const std::array<uint8_t, kEntries>& entries() const { return entries_; }
  int head() const { return head_; }

 private:
  std::array<uint8_t, kEntries> entries_{};
  int head_ = 0;
};

}  // namespace omikron::game
