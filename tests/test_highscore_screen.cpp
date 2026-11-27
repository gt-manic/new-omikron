#include <doctest/doctest.h>

#include <vector>

#include "game/i2d.h"

using namespace omikron::game;

namespace {

constexpr uint32_t kLeft = 0x1, kRight = 0x2, kOk = 0x10, kBack = 0x20, kClose = 0x2000;

// High score screen (`game/highscore_screen`): no recorded run opens it; the expectations follow the decompilation.
struct Scores {
  CharacterGlobals globals;
  struct TestHost : I2dScreens::Host {
    int resumed = 0;
    std::vector<int> messages;
    void resumeGame() override {  // `ResumeGame` hands the game back: the pause state drops
      ++resumed;
      if (globals != nullptr) globals->gamePauseState = 0;
    }
    void message(int line) override { messages.push_back(line); }
  } host;
  I2dScreens ui{globals, host};
  uint32_t now = 100000;

  Scores() {
    globals.gamePauseState = 2;
    globals.scriptStateValue = -1;
  }
  void frame(uint32_t polled) {
    globals.polledInput = polled;
    ui.pollInput();
    now += 33;
    ui.update(now);
  }
  void press(uint32_t key) {
    frame(key);
    frame(0);
  }
  // One `UpdateObjectTimers` pass with a recent instance, so the next one does not count all the time since 0 (the lift opens and closes).
  void settleClock() {
    REQUIRE(ui.open(0x04));
    frame(0);
    frame(kOk);
    REQUIRE_FALSE(ui.modelled());
    globals.gamePauseState = 2;
  }
  int framesUntilClosed(int limit = 500) {
    for (int i = 0; i <= limit; ++i) {
      if (!ui.modelled()) return i;
      frame(0);
    }
    return -1;
  }
};

}  // namespace

TEST_CASE("High scores: opened by a script, page 0, keys active, player paused") {
  Scores s;
  REQUIRE(s.ui.open(0x24));
  CHECK(s.ui.modelled());
  CHECK(s.globals.inputButtonMask == 0x203f);
  CHECK(s.ui.activeMode() == 0);
  CHECK(s.host.resumed == 0);
  CHECK(s.host.messages.empty());
}

TEST_CASE("High scores: left and right cycle through the four pages, left wins over right") {
  Scores s;
  REQUIRE(s.ui.open(0x24));
  s.frame(0);
  s.press(kRight);
  CHECK(s.ui.activeMode() == 1);
  s.press(kRight);
  s.press(kRight);
  CHECK(s.ui.activeMode() == 3);
  s.press(kRight);
  CHECK(s.ui.activeMode() == 0);
  s.press(kLeft);
  CHECK(s.ui.activeMode() == 3);
  s.press(kLeft);
  CHECK(s.ui.activeMode() == 2);
  s.press(kLeft | kRight);
  CHECK(s.ui.activeMode() == 1);
  CHECK(s.ui.modelled());
}

TEST_CASE("High scores: OK, close and back close the screen without a value and resume the game") {
  for (const uint32_t key : {kOk, kClose, kBack}) {
    Scores s;
    REQUIRE(s.ui.open(0x24));
    s.frame(0);
    s.frame(key);
    CHECK_FALSE(s.ui.modelled());
    CHECK(s.ui.lastClosing().screen == 0x24);
    CHECK(s.ui.lastClosing().state == -1);
    CHECK(s.host.resumed == 1);
    CHECK(s.globals.inputButtonMask == 0);
  }
}

TEST_CASE("High scores: display-only pages 1 to 3 resume the game at once, ignore keys and close after 10 s") {
  for (const int page : {1, 2, 3}) {
    Scores s;
    s.settleClock();
    const int base = s.host.resumed;  // the lift's resume
    REQUIRE(s.ui.open(0x24, -1, page));
    CHECK(s.host.resumed == base + 1);  // `ResumeGame` on opening
    CHECK(s.ui.activeMode() == page);
    REQUIRE_FALSE(s.host.messages.empty());
    CHECK(s.host.messages.back() == 0);  // third argument -1: line 0
    CHECK(s.ui.frozen());
    s.frame(kRight);
    s.frame(kClose);
    s.frame(kOk);
    CHECK(s.ui.modelled());
    CHECK(s.ui.activeMode() == page);
    // 10,000 ms at 33 ms per frame: 304 passes (10,032 ms); 303 make 9,999. Three passes are already spent.
    const int frames = s.framesUntilClosed();
    CHECK(frames == 304 - 3);
    CHECK(s.host.resumed == base + 1);  // a single resume: the game is no longer paused on closing
  }
}

TEST_CASE("High scores: third argument 0 selects text line 1") {
  Scores s;
  s.settleClock();
  REQUIRE(s.ui.open(0x24, 0, 1));
  REQUIRE_FALSE(s.host.messages.empty());
  CHECK(s.host.messages.back() == 1);
}

TEST_CASE("High scores: a page outside 0 to 3 changes nothing (keys active, no timer)") {
  Scores s;
  s.settleClock();
  const int base = s.host.resumed;
  REQUIRE(s.ui.open(0x24, -1, 7));
  CHECK(s.host.resumed == base);
  CHECK_FALSE(s.ui.frozen());
  s.frame(0);
  s.frame(kClose);
  CHECK_FALSE(s.ui.modelled());
}

TEST_CASE("High scores: loading another screen closes it at once") {
  Scores s;
  REQUIRE(s.ui.open(0x24));
  s.frame(0);
  REQUIRE(s.ui.slotPresent(0x24));
  REQUIRE(s.ui.open(0x04));
  CHECK_FALSE(s.ui.slotPresent(0x24));
  CHECK(s.ui.slotPresent(0x04));
  CHECK(s.host.resumed == 0);  // the new screen keeps the game paused
  CHECK(s.ui.activeClassAddress() == 0x004e50e8);  // the lift page (`InitializeLiftScreen`)
  s.frame(0);
  s.frame(kOk);
  CHECK_FALSE(s.ui.modelled());
  CHECK(s.host.resumed == 1);
}

TEST_CASE("High scores: an already loaded screen is not reloaded") {
  Scores s;
  REQUIRE(s.ui.open(0x24));
  s.frame(0);
  s.press(kRight);
  REQUIRE(s.ui.open(0x24, -1, 3));
  CHECK(s.ui.activeMode() == 1);
}
