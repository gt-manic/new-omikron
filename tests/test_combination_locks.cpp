#include <doctest/doctest.h>

#include "game/i2d.h"

using namespace omikron::game;

namespace {

constexpr uint32_t kLeft = 0x1, kRight = 0x2, kUp = 0x4, kDown = 0x8, kValidate = 0x10, kBack = 0x20, kClose = 0x2000;
constexpr int kGandhar = 0x0C, kDen = 0x0D, kXachen = 0x0E;

// The three combination locks (`game/combination_locks`): no oracle trace covers them, the tests follow the decompilation.
struct Screens {
  CharacterGlobals globals;
  struct TestHost : I2dScreens::Host {
    int resumed = 0;
    void resumeGame() override { ++resumed; }
  } host;
  I2dScreens ui{globals, host};
  uint32_t now = 100000;

  Screens() {
    globals.gamePauseState = 2;
    globals.scriptStateValue = -1;
  }
  void frame(uint32_t polled) {  // one frame: input state, new keys, end of frame; 33 ms per frame
    globals.polledInput = polled;
    ui.pollInput();
    now += 33;
    ui.update(now);
  }
  void press(uint32_t key, int times = 1) {  // a key pressed for one frame, released the next
    for (int i = 0; i < times; ++i) {
      frame(key);
      frame(0);
    }
  }
  void frames(int n) {
    for (int i = 0; i < n; ++i) frame(0);
  }
  // Number of empty frames before the screen closes (at most `limit`), -1 if it stays open.
  int framesUntilClosed(int limit = 400) {
    for (int i = 0; i <= limit; ++i) {
      if (!ui.modelled()) return i;
      frame(0);
    }
    return -1;
  }
};

// The cycle of Xachen's fourteen symbols (`0x004e42e8`), copied by hand from the executable's data.
const int kCycle[14] = {7, 0xb, 1, 8, 3, 5, 0xc, 2, 4, 0xa, 0xe, 0xd, 6, 9};
int cyclePosition(int symbol) {
  for (int i = 0; i < 14; ++i) {
    if (kCycle[i] == symbol) return i;
  }
  return -1;
}

}  // namespace

TEST_CASE("Combination locks: only 0x0C, 0x0D and 0x0E open as locks, with the menu input mask") {
  for (const int id : {kGandhar, kDen, kXachen}) {
    Screens s;
    REQUIRE(s.ui.open(id));
    CHECK(s.ui.modelled());
    CHECK(s.globals.inputButtonMask == 0x203f);
    CHECK(s.ui.open(id));  // already loaded: nothing more
  }
}

TEST_CASE("Combination locks: close and back keys close without a choice, value stays -1") {
  for (const int id : {kGandhar, kDen, kXachen}) {
    for (const uint32_t key : {kClose, kBack}) {
      Screens s;
      REQUIRE(s.ui.open(id));
      s.frames(2);
      s.frame(key);
      CHECK_MESSAGE(!s.ui.modelled(), "screen ", id);
      CHECK(s.ui.lastClosing().screen == id);
      CHECK(s.ui.lastClosing().state == -1);
      CHECK(s.host.resumed == 1);
    }
  }
}

TEST_CASE("Xachen lock: dials start at 1, 2, 3, 4 and validate advances the selected dial in the cycle") {
  Screens s;
  REQUIRE(s.ui.open(kXachen));
  s.frames(2);
  for (int i = 0; i < 4; ++i) CHECK(s.ui.locks().dial(i) == i + 1);
  s.press(kValidate);
  CHECK(s.ui.locks().dial(0) == kCycle[(cyclePosition(1) + 1) % 14]);  // 1 -> 8
  CHECK(s.ui.locks().dial(0) == 8);
  CHECK(s.ui.locks().dial(1) == 2);
  s.press(kRight);
  s.press(kValidate);
  CHECK(s.ui.locks().dial(1) == 4);  // 2 -> 4
  s.press(kLeft);
  s.press(kLeft);  // the selector wraps: from 1 to 0 then to 3
  s.press(kValidate);
  CHECK(s.ui.locks().dial(3) == kCycle[(cyclePosition(4) + 1) % 14]);  // 4 -> 0xa
}

TEST_CASE("Xachen lock: the cycle returns to its start after fourteen validations") {
  Screens s;
  REQUIRE(s.ui.open(kXachen));
  s.frames(2);
  s.press(kValidate, 14);
  CHECK(s.ui.locks().dial(0) == 1);
  CHECK(s.ui.modelled());
}

TEST_CASE("Xachen lock: the right combination returns 1 and closes the screen 4000 ms later") {
  Screens s;
  REQUIRE(s.ui.open(kXachen));
  s.frames(2);
  const int target[4] = {0xa, 0xe, 7, 9};
  for (int d = 0; d < 4; ++d) {
    const int start = d + 1;
    const int presses = ((cyclePosition(target[d]) - cyclePosition(start)) % 14 + 14) % 14;
    REQUIRE(presses > 0);
    for (int i = 0; i < presses; ++i) {
      CHECK(s.globals.scriptStateValue == -1);  // nothing before the last validation
      s.frame(kValidate);
      if (d == 3 && i == presses - 1) break;
      s.frame(0);
    }
    if (d < 3) s.press(kRight);
  }
  CHECK(s.globals.scriptStateValue == 1);
  CHECK(s.ui.frozen());
  // 4000 ms at 33 ms per frame: 122 passes (4026 ms); 121 make 3993
  const int frames = s.framesUntilClosed();
  CHECK(frames == 122);
  CHECK(s.ui.lastClosing().screen == kXachen);
  CHECK(s.ui.lastClosing().state == 1);
  CHECK(s.host.resumed == 1);
}

TEST_CASE("Xachen lock: once solved, the lock is frozen") {
  Screens s;
  REQUIRE(s.ui.open(kXachen));
  s.frames(2);
  const int target[4] = {0xa, 0xe, 7, 9};
  for (int d = 0; d < 4; ++d) {
    const int presses = ((cyclePosition(target[d]) - cyclePosition(d + 1)) % 14 + 14) % 14;
    for (int i = 0; i < presses; ++i) s.frame(kValidate), s.frame(0);
    if (d < 3) s.press(kRight);
  }
  REQUIRE(s.ui.frozen());
  const int before = s.ui.locks().dial(3);
  s.press(kValidate);
  s.press(kClose);  // even the close key is lost while frozen
  CHECK(s.ui.locks().dial(3) == before);
  CHECK(s.ui.modelled());
}

TEST_CASE("Den lock: down raises the digit and up lowers it, wrapping from 0 to 9") {
  Screens s;
  REQUIRE(s.ui.open(kDen));
  s.frames(2);
  for (int i = 0; i < 4; ++i) CHECK(s.ui.locks().digit(i) == 0);
  s.press(kUp);
  CHECK(s.ui.locks().digit(0) == 9);  // 0 -> 9
  s.press(kDown);
  CHECK(s.ui.locks().digit(0) == 0);  // 9 -> 0
  s.press(kDown, 3);
  CHECK(s.ui.locks().digit(0) == 3);
  s.press(kUp);
  CHECK(s.ui.locks().digit(0) == 2);
  CHECK(s.ui.locks().digit(1) == 0);
}

TEST_CASE("Den lock: left and right change digit without wrapping, up wins over left") {
  Screens s;
  REQUIRE(s.ui.open(kDen));
  s.frames(2);
  s.press(kLeft);  // already on the first digit
  s.press(kDown);
  CHECK(s.ui.locks().digit(0) == 1);
  s.press(kRight, 5);  // stops at the fourth digit
  s.press(kDown);
  CHECK(s.ui.locks().digit(3) == 1);
  CHECK(s.ui.locks().digit(1) == 0);
  s.press(kLeft);
  s.press(kDown);
  CHECK(s.ui.locks().digit(2) == 1);
  s.press(kUp | kLeft);  // up only: digit 2 goes from 1 to 0, the selected digit stays
  CHECK(s.ui.locks().digit(2) == 0);
  s.press(kDown);
  CHECK(s.ui.locks().digit(2) == 1);
}

TEST_CASE("Den lock: 7, 2, 1, 3 returns 1 and closes the screen 2000 ms later") {
  Screens s;
  REQUIRE(s.ui.open(kDen));
  s.frames(2);
  const int code[4] = {7, 2, 1, 3};
  for (int d = 0; d < 4; ++d) {
    for (int i = 0; i < code[d]; ++i) {
      CHECK(s.globals.scriptStateValue == -1);
      s.frame(kDown);
      if (d == 3 && i == code[d] - 1) break;
      s.frame(0);
    }
    if (d < 3) s.press(kRight);
  }
  CHECK(s.globals.scriptStateValue == 1);
  CHECK(s.ui.frozen());
  // 2000 ms: 61 passes (2013 ms); 60 make 1980
  CHECK(s.framesUntilClosed() == 61);
  CHECK(s.ui.lastClosing().state == 1);
  CHECK(s.host.resumed == 1);
}

TEST_CASE("Den lock: a wrong combination closes nothing, the current digit survives between visits") {
  Screens s;
  REQUIRE(s.ui.open(kDen));
  s.frames(2);
  s.press(kRight, 2);
  s.press(kDown, 4);
  CHECK(s.ui.locks().digit(2) == 4);
  CHECK(s.ui.modelled());
  s.frame(kClose);
  REQUIRE_FALSE(s.ui.modelled());
  s.globals.gamePauseState = 2;
  REQUIRE(s.ui.open(kDen));  // digits restart at 0 but the current digit index stays
  s.frames(2);
  CHECK(s.ui.locks().digit(2) == 0);
  s.press(kDown);
  CHECK(s.ui.locks().digit(2) == 1);
  CHECK(s.ui.locks().digit(0) == 0);
}

TEST_CASE("Gandhar lock: the cursor moves over the 6 x 6 grid without wrapping") {
  Screens s;
  REQUIRE(s.ui.open(kGandhar));
  s.frames(2);
  CHECK(s.ui.locks().cursorRow() == 0);
  CHECK(s.ui.locks().cursorColumn() == 0);
  s.press(kUp);
  s.press(kLeft);
  CHECK(s.ui.locks().cursorRow() == 0);
  CHECK(s.ui.locks().cursorColumn() == 0);
  s.press(kDown, 7);
  CHECK(s.ui.locks().cursorRow() == 5);
  s.press(kRight, 7);
  CHECK(s.ui.locks().cursorColumn() == 5);
  s.press(kUp);
  s.press(kLeft);
  CHECK(s.ui.locks().cursorRow() == 4);
  CHECK(s.ui.locks().cursorColumn() == 4);
  s.press(kDown | kRight);  // priority: down before right
  CHECK(s.ui.locks().cursorRow() == 5);
  CHECK(s.ui.locks().cursorColumn() == 4);
}

namespace {

// Places a token on (row, column) from the current cursor (at most 20 steps: a frozen screen no longer moves).
void placeAt(Screens& s, int row, int column) {
  for (int guard = 0; guard < 20 && s.ui.locks().cursorRow() < row; ++guard) s.press(kDown);
  for (int guard = 0; guard < 20 && s.ui.locks().cursorRow() > row; ++guard) s.press(kUp);
  for (int guard = 0; guard < 20 && s.ui.locks().cursorColumn() < column; ++guard) s.press(kRight);
  for (int guard = 0; guard < 20 && s.ui.locks().cursorColumn() > column; ++guard) s.press(kLeft);
  s.press(kValidate);
}

}  // namespace

TEST_CASE("Gandhar lock: the four right cells return 1 and close the screen 4000 ms after the fourth token") {
  Screens s;
  REQUIRE(s.ui.open(kGandhar));
  s.frames(2);
  placeAt(s, 0, 5);
  placeAt(s, 1, 3);
  placeAt(s, 4, 2);
  CHECK(s.ui.locks().placed() == 3);
  CHECK(s.globals.scriptStateValue == -1);
  s.press(kDown);
  s.press(kRight, 2);
  CHECK(s.ui.locks().cursorRow() == 5);
  CHECK(s.ui.locks().cursorColumn() == 4);
  s.frame(kValidate);  // the fourth token
  CHECK(s.ui.locks().placed() == 4);
  CHECK(s.ui.locks().occupied() == 0xf);
  CHECK(s.globals.scriptStateValue == 1);
  CHECK(s.ui.frozen());
  // 4000 ms (the fourth token's 1500 ms timer is rearmed): 122 passes; the screen is not closed at 1500 ms
  s.frames(50);
  CHECK(s.ui.modelled());
  CHECK(s.framesUntilClosed() == 122 - 50);
  CHECK(s.ui.lastClosing().state == 1);
  CHECK(s.host.resumed == 1);
}

TEST_CASE("Gandhar lock: the fourth token closes the screen after 1500 ms even if wrong, with no value") {
  Screens s;
  REQUIRE(s.ui.open(kGandhar));
  s.frames(2);
  placeAt(s, 0, 5);
  placeAt(s, 0, 5);  // the same cell twice counts once but uses up a token
  placeAt(s, 1, 3);
  CHECK(s.ui.locks().placed() == 3);
  CHECK_FALSE(s.ui.frozen());
  placeAt(s, 4, 2);
  CHECK(s.ui.locks().placed() == 4);
  CHECK(s.ui.locks().occupied() == 0x7);
  CHECK(s.ui.frozen());
  // 1500 ms: 46 passes (1518 ms); 45 make 1485; `placeAt` already consumed the release pass
  CHECK(s.framesUntilClosed() == 45);
  CHECK(s.ui.lastClosing().screen == kGandhar);
  CHECK(s.ui.lastClosing().state == -1);
  CHECK(s.host.resumed == 1);
}

TEST_CASE("Gandhar lock: once the fourth token is placed, the screen is frozen") {
  Screens s;
  REQUIRE(s.ui.open(kGandhar));
  s.frames(2);
  for (int i = 0; i < 4; ++i) s.press(kValidate);
  REQUIRE(s.ui.frozen());
  s.press(kDown, 3);
  s.press(kValidate, 3);
  CHECK(s.ui.locks().placed() == 4);
  CHECK(s.ui.locks().cursorRow() == 0);
}
