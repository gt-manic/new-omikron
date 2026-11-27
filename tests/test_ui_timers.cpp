#include <doctest/doctest.h>

#include <cstdint>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "game/ui_timers.h"

using omikron::game::ui::UiTimers;

namespace {

struct Lcg {  // the generator of `tools/gen_ui_text_golden.py`
  uint32_t s;
  explicit Lcg(uint32_t seed) : s(seed) {}
  uint32_t next() {
    s = s * 1103515245u + 12345u;
    return (s >> 16) & 0x7FFF;
  }
};

}  // namespace

// Timers 1 to 4 against the original machine code (`ArmTimerSlot`, `TickTimerCallback`, `TickTimerPulseValue`,
// `TickTimerAngleValue`, `ToggleTimerBlinkState`) over 60 runs of 400 steps (tools/gen_ui_timers_golden.py).
TEST_CASE("UI timers: display timers match the original machine code") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/ui_timers_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  size_t cases = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string> f;
    {
      std::string cur;
      for (char c : line) {
        if (c == '\t') {
          f.push_back(cur);
          cur.clear();
        } else {
          cur.push_back(c);
        }
      }
      f.push_back(cur);
    }
    REQUIRE(f.size() == 6);
    const uint32_t id = static_cast<uint32_t>(std::stoul(f[0]));
    Lcg rng(id * 7919 + 5);
    constexpr int kSteps = 400;
    std::set<uint32_t> armAt;
    for (uint32_t i = 0; i < id % 4; ++i) armAt.insert(rng.next() % kSteps);
    UiTimers timers;
    if (f[1] == "1") timers.armAll();
    std::vector<uint8_t> stream;
    for (int step = 0; step < kSteps; ++step) {
      if (armAt.count(static_cast<uint32_t>(step))) timers.armAll();
      timers.tick(static_cast<int32_t>(1 + rng.next() % 120));
      for (int n = 1; n <= 4; ++n) {
        const uint32_t v = timers.value(n);
        for (int b = 0; b < 4; ++b) stream.push_back(static_cast<uint8_t>(v >> (8 * b)));
      }
    }
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint8_t b : stream) h = (h ^ b) * 0x100000001B3ull;
    char hex[32];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h));
    CHECK_MESSAGE(f[3] == hex, "case " << id);
    ++cases;
  }
  CHECK(cases == 60);
}
