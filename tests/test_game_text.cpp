#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/game_timer.h"
#include "game/text_message.h"

using namespace omikron;
using namespace omikron::game;

namespace {

std::vector<std::string> fields(const std::string& line) {
  std::vector<std::string> f;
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
  return f;
}

uint64_t hashOf(const std::vector<uint8_t>& s) {
  uint64_t h = 0xCBF29CE484222325ULL;
  for (uint8_t b : s) h = (h ^ b) * 0x100000001B3ULL;
  return h;
}

void put32(std::vector<uint8_t>& s, uint32_t v) {
  for (int k = 0; k < 4; ++k) s.push_back(static_cast<uint8_t>(v >> (8 * k)));
}

void putCalls(std::vector<uint8_t>& s, const std::vector<TextCall>& calls) {
  for (const TextCall& c : calls) {
    if (c.text.empty()) continue;
    put32(s, static_cast<uint32_t>(c.x));
    put32(s, static_cast<uint32_t>(c.y));
    s.push_back(c.r);
    s.push_back(c.g);
    s.push_back(c.b);
    s.push_back(0);
    put32(s, static_cast<uint32_t>(c.font));
    put32(s, c.priority);
    s.insert(s.end(), c.text.begin(), c.text.end());
    s.push_back(0);
  }
}

}  // namespace

TEST_CASE("Timer: DrawTimerText display and expiry") {
  GameTimer t;
  SUBCASE("stopped: neither display nor expiry") {
    t.flags = 1 | 8;
    t.duration = 1000;
    const auto f = t.frame(999999);
    CHECK_FALSE(f.visible);
    CHECK_FALSE(f.fireZone);
  }
  SUBCASE("elapsed time in minutes, seconds and hundredths") {
    t.flags = 8;
    t.reference = 1000;
    t.duration = 0x70000000;
    const auto f = t.frame(1000 + 61234);
    CHECK(f.visible);
    CHECK(f.minutes == 1);
    CHECK(f.seconds == 1);
    CHECK(f.hundredths == 23);
    CHECK(f.text() == " 1:01:23");
    CHECK_FALSE(f.fireZone);
  }
  SUBCASE("remaining time (bit 4); expiry fires the event once") {
    t.flags = 8 | 4;
    t.reference = 0;
    t.duration = 5000;
    auto f = t.frame(2000);
    CHECK(f.text() == " 0:03:00");
    f = t.frame(6000);  // 5000 < 6000: expired; the remaining time (-1000 ms) is negative and the divisions are signed
    CHECK(f.fireZone);
    CHECK(f.minutes == 0);
    CHECK(f.seconds == -1);
    CHECK(f.hundredths == 0);
    CHECK(f.text() == " 0:-1:00");
    CHECK((t.flags & 0x10) != 0);
    CHECK(t.reference == 6000);
    f = t.frame(7000);
    CHECK_FALSE(f.fireZone);
    CHECK(f.text() == " 0:05:00");  // bit 0x10: the duration
  }
  SUBCASE("without display (bit 8 clear) expiry still happens") {
    t.flags = 0;
    t.reference = 100;
    t.duration = 50;
    const auto f = t.frame(200);
    CHECK_FALSE(f.visible);
    CHECK(f.fireZone);
  }
  SUBCASE("reference + duration overflows negative: expired on the first frame") {
    t.flags = 8;
    t.reference = 1000;
    t.duration = 0x7FFFFFFF;
    CHECK(t.frame(62234).fireZone);
  }
  SUBCASE("expiry comparison is signed") {
    t.flags = 0;
    t.reference = 0;
    t.duration = 0xFFFFF000u;  // negative: always expired
    CHECK(t.frame(10).fireZone);
  }
}

// Golden cases: the machine code of `DrawTimerText` and `DisplayTextMessage` against the port.
TEST_CASE("Corpus: timer and message against the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game-data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto loaded = FontSet::load(files);
  REQUIRE(loaded.ok());
  const FontSet& fonts = loaded.value();

  const std::vector<std::string> texts = {"Hi", "A short message", "The door is locked. You need a key to open it.", std::string(25, 'x'), std::string(26, 'x'), [] {
                                            std::string s;
                                            for (int i = 0; i < 60; ++i) s += "word ";
                                            return s;
                                          }(),
                                          [] {
                                            std::string s;
                                            for (int i = 0; i < 3; ++i) s += "A message with several words that will need more than one line to be displayed on a small screen ";
                                            return s;
                                          }(),
                                          "{C}centered {I255000000}red text", "Line one\nLine two\nLine three"};

  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/game_text_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  size_t timers = 0, messages = 0, fired = 0, shown = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto f = fields(line);
    TextLayoutHost host;
    host.fonts = &fonts;
    std::vector<TextCall> calls;
    host.calls = &calls;
    if (f[0] == "T") {
      REQUIRE(f.size() == 10);
      GameTimer timer;
      timer.flags = static_cast<uint32_t>(std::stoull(f[2]));
      timer.duration = static_cast<uint32_t>(std::stoull(f[3]));
      timer.reference = static_cast<uint32_t>(std::stoull(f[4]));
      const uint32_t now = static_cast<uint32_t>(std::stoull(f[5]));
      host.screen.width = std::stoi(f[6]);
      host.screen.height = std::stoi(f[7]);
      const TimerFrame frame = timer.frame(now);
      if (frame.visible) drawTimerText(frame.text(), host);
      std::vector<uint8_t> stream;
      putCalls(stream, calls);
      if (frame.fireZone) put32(stream, 0x12);
      put32(stream, frame.fireZone ? 1u : 0u);
      put32(stream, timer.flags);
      put32(stream, timer.reference);
      CHECK_MESSAGE(hashOf(stream) == std::stoull(f[8], nullptr, 16),
                    "timer " << f[1] << ": flags " << f[2] << " duration " << f[3] << " reference " << f[4] << " time " << f[5]);
      CHECK(static_cast<size_t>(std::stoul(f[9])) == (frame.fireZone ? 1u : 0u));
      ++timers;
      if (frame.fireZone) ++fired;
      if (frame.visible) ++shown;
    } else {
      REQUIRE(f.size() == 8);
      TextMessage message;
      host.screen.width = std::stoi(f[4]);
      host.screen.height = std::stoi(f[5]);
      message.show(texts[static_cast<size_t>(std::stoul(f[2]))], static_cast<uint32_t>(std::stoull(f[3])), host);
      std::vector<uint8_t> stream;
      put32(stream, message.active() ? 1u : 0u);
      put32(stream, message.expiry());
      put32(stream, static_cast<uint32_t>(message.y()));
      putCalls(stream, calls);
      CHECK_MESSAGE(hashOf(stream) == std::stoull(f[6], nullptr, 16),
                    "message " << f[1] << ": text " << f[2] << " screen " << f[4] << "x" << f[5] << " time " << f[3]);
      ++messages;
    }
  }
  CHECK(timers > 300);
  CHECK(messages == 36);
  MESSAGE("timers " << timers << " (shown " << shown << ", expired " << fired << "), messages " << messages);
}
