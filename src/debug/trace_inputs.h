#pragma once

// Per-frame inputs of an oracle trace for the game view's `--replay`: what `PollInputState` and `PollInputDevices` read, mouse
// deltas and Escape. Same records and numbering as `tests/test_game_start.cpp`.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace omikron::debug {

struct TraceInputFrame {
  bool hasPolledInput = false;
  uint32_t polledInput = 0;                                    // `PollInputState` state (`input` record, start of frame)
  std::vector<std::pair<uint32_t, uint32_t>> polls;            // (rank, mask) of each `PollInputDevices`
  std::vector<std::tuple<uint32_t, int32_t, int32_t>> mouse;   // (rank, dx, dy) of each `GetMouseDeltas`
  bool escape = false;                                         // `GetAsyncKeyState(VK_ESCAPE)` at loop entry
  std::vector<std::pair<uint32_t, int>> rands;                 // (caller, value) of each main-thread `rand()`, in order
};

class TraceInputs {
 public:
  // False (and sets `error`) if the file is not a v2 trace.
  bool load(const std::string& path, std::string* error);
  // Inputs of `frame` (1-based); nullptr if nothing was recorded for it.
  const TraceInputFrame* frame(uint32_t frame) const;
  uint32_t lastFrame() const { return last_; }
  // Seed used by the trace's first `srand` (the oracle's `seed=` ini value), if any.
  std::optional<uint32_t> seed() const { return seed_; }
  size_t frameCount() const { return frames_.size(); }

 private:
  std::map<uint32_t, TraceInputFrame> frames_;
  uint32_t last_ = 0;
  std::optional<uint32_t> seed_;
};

}  // namespace omikron::debug
