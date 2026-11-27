#include <doctest/doctest.h>

#include "game/i2d.h"

using namespace omikron::game;

namespace {

struct Screens {
  CharacterGlobals globals;
  struct TestHost : I2dScreens::Host {
    int resumed = 0;
    void resumeGame() override { ++resumed; }
  } host;
  I2dScreens ui{globals, host};
  // Game running for a while: the first `UpdateObjectTimers` pass counts all time since 0, so the 7000 ms wait of the
  // terminal and Fsim is already over.
  uint32_t now = 100000;

  // One frame: input state, new keys, end of frame (`UpdateObjectTimers`); 33 ms per frame.
  void frame(uint32_t polled) {
    globals.polledInput = polled;
    ui.pollInput();
    now += 33;
    ui.update(now);
  }
  void press(uint32_t key) {  // key pressed for one frame, released the next
    frame(key);
    frame(0);
  }
};

}  // namespace

TEST_CASE("i2d: only modelled screens open") {
  Screens s;
  CHECK(s.ui.open(0x0B));
  CHECK(s.globals.inputButtonMask == 0x203f);
  CHECK(s.ui.modelled());
  Screens other;
  CHECK_FALSE(other.ui.open(0x25));  // not in the screen table
  CHECK_FALSE(other.ui.modelled());
  CHECK(other.ui.open(0x05));        // the terminal: modelled (`game/terminal_screen`)
  Screens archives;
  CHECK(archives.ui.open(0x12));     // the archives too
  CHECK(archives.ui.modelled());
}

TEST_CASE("i2d: menu selection grid (MoveMenuListSelection)") {
  Screens s;
  REQUIRE(s.ui.open(0x0B));
  s.press(0x2);  // right: 0 -> 1
  CHECK(s.ui.selection() == 1);
  s.press(0x2);
  s.press(0x2);  // 2 -> 0: the row wraps
  CHECK(s.ui.selection() == 0);
  s.press(0x1);  // left: 0 -> 2
  CHECK(s.ui.selection() == 2);
  s.press(0x8);  // down: 2 -> 5
  CHECK(s.ui.selection() == 5);
  s.press(0x8);  // 5 -> 8
  CHECK(s.ui.selection() == 8);
  s.press(0x8);  // third row: row 9
  CHECK(s.ui.selection() == 9);
  s.press(0x8);  // 9 -> 10
  CHECK(s.ui.selection() == 10);
  s.press(0x8);  // end of the list
  CHECK(s.ui.selection() == 10);
  s.press(0x2);  // right outside the grid: nothing
  CHECK(s.ui.selection() == 10);
  s.press(0x4);  // up: 10 -> 9 -> 7
  CHECK(s.ui.selection() == 9);
  s.press(0x4);
  CHECK(s.ui.selection() == 7);
  s.press(0x4);  // 7 -> 4 -> 1
  s.press(0x4);
  CHECK(s.ui.selection() == 1);
  s.press(0x4);  // first row: nothing
  CHECK(s.ui.selection() == 1);
}

TEST_CASE("i2d: Fsim sets state to choice + 1 and closes 4500 ms later") {
  Screens s;
  s.globals.gamePauseState = 2;
  s.globals.scriptStateValue = -1;
  REQUIRE(s.ui.open(0x0B));
  s.press(0x2);  // choice 1
  s.press(0x10);  // validate
  CHECK(s.globals.scriptStateValue == 2);
  // 4500 ms at 33 ms per frame: 137 frames (4521 ms); 136 frames are 4488 ms
  for (int i = 0; i < 135; ++i) s.frame(0);
  CHECK(s.host.resumed == 0);
  CHECK(s.ui.modelled());
  s.frame(0);
  s.frame(0);
  CHECK(s.host.resumed == 1);
  CHECK_FALSE(s.ui.modelled());
  CHECK(s.ui.lastClosing().screen == 0x0B);
  CHECK(s.ui.lastClosing().state == 2);
  CHECK(s.globals.inputButtonMask == 0);
}

TEST_CASE("i2d: Fsim fourth choice validates nothing") {
  Screens s;
  s.globals.gamePauseState = 2;
  REQUIRE(s.ui.open(0x0B));
  s.press(0x8);  // choice 3
  s.press(0x10);
  CHECK(s.globals.scriptStateValue == -1);
  for (int i = 0; i < 200; ++i) s.frame(0);
  CHECK(s.ui.modelled());  // never closed
  CHECK(s.host.resumed == 0);
}

TEST_CASE("i2d: a held key does not repeat while a menu is open") {
  Screens s;
  REQUIRE(s.ui.open(0x0B));
  s.frame(0x2);
  s.frame(0x2);
  s.frame(0x2);
  CHECK(s.ui.selection() == 1);  // once despite three frames
}

TEST_CASE("i2d: Morg has five choices, two seconds, and keeps the last selection") {
  Screens s;
  s.globals.gamePauseState = 2;
  REQUIRE(s.ui.open(0x13));
  s.press(0x1);  // 0 -> 2
  s.press(0x10);
  CHECK(s.globals.scriptStateValue == 3);
  for (int i = 0; i < 62; ++i) s.frame(0);  // 2000 ms: 61 frames of 33 ms
  CHECK(s.host.resumed == 1);
  // The next opening resumes the last visit's selection.
  REQUIRE(s.ui.open(0x13));
  CHECK(s.ui.selection() == 2);
}

TEST_CASE("i2d: Surv sets state 1 for the first choice of the error screen, not kit 2") {
  Screens s;
  s.globals.gamePauseState = 2;
  s.globals.scriptStateValue = -1;
  REQUIRE(s.ui.open(0x0F));
  s.press(0x10);  // choice 0
  CHECK(s.globals.scriptStateValue == 1);
  Screens kit;
  kit.globals.gamePauseState = 2;
  kit.globals.scriptStateValue = -1;
  REQUIRE(kit.ui.open(0x10));
  kit.press(0x10);
  CHECK(kit.globals.scriptStateValue == -1);  // screen 0x10 returns nothing: only the delay closes it
  for (int i = 0; i < 62; ++i) kit.frame(0);
  CHECK(kit.host.resumed == 1);
}

namespace {

// Reaches lift index `target` from index 0 (two rows of three, index 6 below them).
void reachFloor(Screens& s, int target) {
  switch (target) {
    case 1: s.press(0x2); break;
    case 2: s.press(0x2); s.press(0x2); break;
    case 3: s.press(0x8); break;
    case 4: s.press(0x8); s.press(0x2); break;
    case 5: s.press(0x8); s.press(0x2); s.press(0x2); break;
    case 6: s.press(0x4); break;
    default: break;
  }
  REQUIRE(s.ui.liftSelection() == target);
}

}  // namespace

TEST_CASE("i2d: lift seven-floor grid (HandleLiftFloorGridInput)") {
  // [key][index] -> index, written by hand from the decompilation (keys 4 up, 8 down, 1 left, 2 right).
  const int up[7] = {6, 6, 6, 0, 1, 2, 4};
  const int down[7] = {3, 4, 5, 6, 6, 6, 1};
  const int left[7] = {2, 0, 1, 5, 3, 4, 6};
  const int right[7] = {1, 2, 0, 4, 5, 3, 6};
  for (int from = 0; from < 7; ++from) {
    const struct { uint32_t key; const int* to; } moves[] = {{0x4, up}, {0x8, down}, {0x1, left}, {0x2, right}};
    for (const auto& m : moves) {
      Screens s;
      REQUIRE(s.ui.open(0x04));
      reachFloor(s, from);
      s.press(m.key);
      CHECK_MESSAGE(s.ui.liftSelection() == m.to[from], "key ", m.key, " from index ", from);
    }
  }
}

TEST_CASE("i2d: lift returns the floor on validation and is released at once") {
  for (int index = 0; index < 7; ++index) {
    Screens s;
    s.globals.gamePauseState = 2;
    s.globals.scriptStateValue = -1;
    REQUIRE(s.ui.open(0x04));
    reachFloor(s, index);
    CHECK(s.host.resumed == 0);
    s.frame(0x10);  // validation in the same frame releases the instance (no timer)
    CHECK(s.globals.scriptStateValue == (index == 0 ? 6 : index - 1));
    CHECK(s.host.resumed == 1);
    CHECK_FALSE(s.ui.modelled());
    CHECK(s.ui.lastClosing().screen == 0x04);
    CHECK(s.ui.lastClosing().state == (index == 0 ? 6 : index - 1));
  }
}

TEST_CASE("i2d: lift checks validation after the same frame's move") {
  Screens s;
  s.globals.gamePauseState = 2;
  REQUIRE(s.ui.open(0x04));
  s.frame(0x2 | 0x10);  // right and validate: index 1, floor 0
  CHECK(s.globals.scriptStateValue == 0);
  CHECK(s.host.resumed == 1);
}

TEST_CASE("i2d: lift highlighted floor persists across visits") {
  Screens s;
  s.globals.gamePauseState = 2;
  REQUIRE(s.ui.open(0x04));
  reachFloor(s, 4);
  s.press(0x10);
  REQUIRE_FALSE(s.ui.modelled());
  s.globals.gamePauseState = 2;
  REQUIRE(s.ui.open(0x04));
  CHECK(s.ui.liftSelection() == 4);  // the class has no entry that resets it
  s.press(0x10);
  CHECK(s.globals.scriptStateValue == 3);
}

TEST_CASE("i2d: back and close keys release the screen without a choice") {
  for (const uint32_t key : {0x20u, 0x2000u}) {
    Screens lift;
    lift.globals.gamePauseState = 2;
    lift.globals.scriptStateValue = -1;
    REQUIRE(lift.ui.open(0x04));
    lift.press(0x2);
    lift.frame(key);
    CHECK(lift.host.resumed == 1);
    CHECK(lift.globals.scriptStateValue == -1);  // closed without a choice
    CHECK(lift.ui.lastClosing().state == -1);
    Screens menu;
    menu.globals.gamePauseState = 2;
    menu.globals.scriptStateValue = -1;
    REQUIRE(menu.ui.open(0x0B));
    menu.frame(key);
    CHECK(menu.host.resumed == 1);
    CHECK(menu.ui.lastClosing().screen == 0x0B);
    CHECK(menu.ui.lastClosing().state == -1);
  }
}

TEST_CASE("i2d: back key wins over validation in the same frame") {
  Screens s;
  s.globals.gamePauseState = 2;
  s.globals.scriptStateValue = -1;
  REQUIRE(s.ui.open(0x04));
  s.frame(0x20 | 0x10);
  CHECK(s.globals.scriptStateValue == -1);
  CHECK(s.host.resumed == 1);
}

// Timer 0 (`InvokeTimerCallback(0, -1, text)` = `InitializeObjectEntry` (0x42b660), period 0x1388): the armed message lasts
// 5,000 ms (it advances with `UpdateObjectTimers`, so only while a screen exists); the text is cut to 127 bytes.
TEST_CASE("i2d: on-screen message lasts five seconds and is cut to 127 bytes") {
  Screens s;
  REQUIRE(s.ui.open(0x0B));
  s.frame(0);  // the first pass counts all time since 0
  CHECK_FALSE(s.ui.messageArmed());
  s.ui.showMessage(std::string(200, 'x'));
  CHECK(s.ui.messageArmed());
  CHECK(s.ui.message().size() == 127);
  for (int i = 0; i < 150; ++i) s.frame(0);  // 150 x 33 ms = 4 950 ms
  CHECK(s.ui.messageArmed());
  for (int i = 0; i < 3; ++i) s.frame(0);
  CHECK_FALSE(s.ui.messageArmed());
  s.ui.showMessage("again");  // rearmed: the counter restarts from 0
  for (int i = 0; i < 100; ++i) s.frame(0);
  CHECK(s.ui.messageArmed());
  CHECK(s.ui.message() == "again");
}

TEST_CASE("i2d: shoot screen is an instance that DispatchObjectTick releases") {
  Screens s;
  CHECK(s.ui.open(0x22));
  CHECK(s.ui.shootScreen() == 0x22);
  CHECK(s.ui.slotPresent(0x22));  // read by the videophone
  CHECK(s.globals.inputButtonMask == 0x203f);  // `ActivateObjectInstance`
  CHECK(s.ui.activeClassAddress() == 0x004c4618);
  CHECK(s.ui.open(0x22));  // already loaded: no second instance
  s.ui.dispatchObjectTick();
  CHECK(s.ui.shootScreen() == 0);
  CHECK_FALSE(s.ui.modelled());
  CHECK(s.globals.inputButtonMask == 0);  // the last instance released
}
