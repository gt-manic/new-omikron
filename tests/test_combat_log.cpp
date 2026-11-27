#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "game/combat_log.h"

using namespace omikron::game;

namespace {

uint64_t fnv(const std::string& data) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (unsigned char b : data) h = (h ^ b) * 0x100000001B3ull;
  return h;
}

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == sep) {
      out.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  out.push_back(cur);
  return out;
}

// Same as `tools/gen_combat_log_golden.py`.
std::string fakeLine(int index) { return "L" + std::to_string(index) + std::string("abcde").substr(0, static_cast<size_t>(index % 5)); }

std::string hex(uint64_t v) {
  char buf[17];
  std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
  return buf;
}

}  // namespace

// Golden from executing the machine code of `BuildCombatActionLogText` (`tools/gen_combat_log_golden.py`): 40 scenarios of 30
// events (none, 1 to 4, and 5 / 7, never written by the game and ignored by the original) from arbitrary history and head. Each
// call checks the remaining event, history and head, noise armings, requested lines (index and section) and the text written.
TEST_CASE("Combat log: scenarios match the BuildCombatActionLogText machine code") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/combat_log_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  CombatActionLog log;
  size_t steps = 0, armed = 0, skipped = 0;
  int scenario = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    if (f[0] == "S") {
      scenario = std::stoi(f[1]);
      std::array<uint8_t, CombatActionLog::kEntries> ring{};
      const std::vector<std::string> values = split(f[3], ',');
      for (size_t i = 0; i < ring.size(); ++i) ring[i] = static_cast<uint8_t>(std::stoi(values[i]));
      log.restore(ring, std::stoi(f[2]));
      continue;
    }
    INFO("scenario " << scenario << " step " << f[1]);
    uint8_t state = static_cast<uint8_t>(std::stoi(f[2]));
    int noises = 0;
    std::string asked;
    const std::string text = log.build(state, [&] { ++noises; }, [&](int index) {
      asked += (asked.empty() ? "" : ";") + std::to_string(index) + ":-1";
      return fakeLine(index);
    });
    CHECK(static_cast<int>(state) == std::stoi(f[3]));
    std::string ring;
    for (size_t i = 0; i < log.entries().size(); ++i) ring += (i ? "," : "") + std::to_string(log.entries()[i]);
    CHECK(ring + "/" + std::to_string(log.head()) == f[4]);
    CHECK(noises == std::stoi(f[5]));
    CHECK(asked == f[6]);
    CHECK(hex(fnv(text)) + ":" + std::to_string(text.size()) == f[7]);
    ++steps;
    armed += static_cast<size_t>(noises);
    if (f[2] == "5" || f[2] == "7") ++skipped;
  }
  CHECK(steps == 40u * 30u);
  CHECK(armed > 50);
  CHECK(skipped > 50);
}

// History starts zeroed (line 0 entries), an event is stored at the head; only event 3 arms the noise; no event changes nothing.
TEST_CASE("Combat log: circular history and noise arming") {
  CombatActionLog log;
  uint8_t state = 0;
  int noises = 0;
  const auto arm = [&] { ++noises; };
  log.consume(state, arm);
  CHECK(log.head() == 0);
  state = 1;
  log.consume(state, arm);
  CHECK(state == 0);
  CHECK(noises == 0);
  state = 3;
  log.consume(state, arm);
  CHECK(noises == 1);
  CHECK(log.entries()[0] == 1);
  CHECK(log.entries()[1] == 3);
  CHECK(log.head() == 2);
  for (int i = 0; i < 9; ++i) {  // full wrap
    state = 4;
    log.consume(state, arm);
  }
  CHECK(log.head() == 0);
  state = 2;
  log.consume(state, arm);
  CHECK(log.entries()[0] == 2);
  CHECK(log.text([](int index) { return std::to_string(index); }).substr(0, 12) == "{I255255255}");
}
