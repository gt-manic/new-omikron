#pragma once

#include <cstdint>
#include <functional>
#include <optional>

namespace omikron {

class TraceWriter;

// MSVCRT `rand()` / `srand()`: LCG `seed = seed * 214013 + 2531011`, output `(seed >> 16) & 0x7FFF` (at most 32767).
// Without `srand`, a thread's seed is 1.
class MsvcrtRandom {
 public:
  void seed(uint32_t value) { state_ = value; }
  int next() {
    state_ = state_ * 214013u + 2531011u;
    return static_cast<int>((state_ >> 16) & 0x7FFF);
  }
  uint32_t state() const { return state_; }

 private:
  uint32_t state_ = 1;
};

// Random stream of the main thread, the one the simulation depends on. MSVCRT keeps `rand` state per thread; other threads
// (audio, loading) get separate instances.
//
// Faithful mode: `srand(GetElapsedTime())` seeds with the argument. Test mode: every seed is replaced by a fixed value
// (`seedOverride`, as the trace recorder does) and a thread is seeded at its first `rand()` at the latest.
class GameRandom {
 public:
  explicit GameRandom(std::optional<uint32_t> seedOverride = std::nullopt) : seedOverride_(seedOverride) {}

  // Traces `srand` (type 2) and `rand` (type 3) events.
  void setTrace(TraceWriter* trace) { trace_ = trace; }
  // Switches to test mode later (replaying a trace in the window, with the seed forced at recording).
  void setSeedOverride(std::optional<uint32_t> seed) { seedOverride_ = seed; }

  // Seeds with `argument`, or with the forced seed in test mode. Trace: a = argument, b = seed used.
  void srand(uint32_t argument);
  // Replay: serves the traced value for some callers instead of the engine stream (nullopt: use the stream). Served values do
  // not advance the stream.
  void setSource(std::function<std::optional<int>(uint32_t caller)> source) { source_ = std::move(source); }
  // `caller`: address in `Runtime.exe` of the instruction after the call (stable caller id, as in traces). Trace: a = value, b = caller.
  int rand(uint32_t caller);
  uint32_t state() const { return rng_.state(); }  // generator state (fingerprint of a recording)

 private:
  MsvcrtRandom rng_;
  std::optional<uint32_t> seedOverride_;
  bool seeded_ = false;
  TraceWriter* trace_ = nullptr;
  std::function<std::optional<int>(uint32_t)> source_;
};

// `PickRandomValueNotEqual` (0x41d6b0): integer in [min, max] different from the previous pick (`last`, `g_nLastRandomPick`, shared by
// all callers). Returns false where the original would crash (zero divisor) or never terminate.
bool pickRandomValueNotEqual(GameRandom& random, int32_t& last, int32_t minValue, int32_t maxValue, int32_t& result);

}  // namespace omikron
