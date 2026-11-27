#include "core/game_random.h"

#include "core/orig_addr.h"
#include "core/trace_writer.h"

namespace omikron {

// MSVCRT `rand` (import thunk at 0x4bbbee) and `srand`, seeded per thread.
void GameRandom::srand(uint32_t argument) {
  const uint32_t used = seedOverride_.value_or(argument);
  if (trace_) trace_->emit(TraceKind::Srand, argument, used);
  rng_.seed(used);
  seeded_ = true;
}

int GameRandom::rand(uint32_t caller) {
  if (source_) {
    if (const std::optional<int> served = source_(caller)) return *served;
  }
  if (!seeded_ && seedOverride_) {  // test mode seeds a thread before its first rand()
    rng_.seed(*seedOverride_);
    seeded_ = true;
  }
  const int value = rng_.next();
  if (trace_) trace_->emit(TraceKind::Rand, static_cast<uint32_t>(value), caller);
  return value;
}

// Signed IDIV; the only caller is opcode 0x78.
bool pickRandomValueNotEqual(GameRandom& random, int32_t& last, int32_t minValue, int32_t maxValue, int32_t& result) {
  ORIG_ADDR(0x0041d6b0);  // PickRandomValueNotEqual
  constexpr uint32_t kCallerAfterRand = 0x0041d6d1;  // rand is called at 0x41d6cc
  if (minValue == maxValue) {
    last = minValue;
    result = minValue;
    return true;
  }
  const int32_t divisor = maxValue - minValue + 1;
  if (divisor == 0) return false;  // IDIV by zero: the original crashes
  // A negative or ±1 divisor always gives the same remainder: if that equals the previous pick, the original loops forever.
  for (int attempts = 0; attempts < 100000; ++attempts) {
    const int32_t value = random.rand(kCallerAfterRand) % divisor + minValue;
    if (value != last) {
      last = value;
      result = value;
      return true;
    }
  }
  return false;
}

}  // namespace omikron
