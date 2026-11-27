#include <doctest/doctest.h>

#include "game/i2d.h"

using namespace omikron::game;

namespace {

constexpr uint32_t kLeft = 0x1, kRight = 0x2, kUp = 0x4, kDown = 0x8, kValidate = 0x10, kBack = 0x20, kClose = 0x2000;
constexpr uint32_t kMainPage = 0x004e4108, kDetailPage = 0x004e4170;

// The terminal and its family (`game/terminal_screen`): no oracle trace opens screen 0x05 or 0x12, so tests follow the
// decompilation (one test per rule).
struct Screens {
  CharacterGlobals globals;
  struct TestHost : I2dScreens::Host {
    int resumed = 0;
    void resumeGame() override { ++resumed; }
  } host;
  I2dScreens ui{globals, host};
  uint32_t now = 100000;  // the first `UpdateObjectTimers` pass counts all time since 0: the 7000 ms wait is already over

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
  void press(uint32_t key) {  // a key pressed for one frame, released the next
    frame(key);
    frame(0);
  }
  void frames(int n) {
    for (int i = 0; i < n; ++i) frame(0);
  }
  // Counts empty frames until the freeze timers are off (at most `limit`); returns -1 if they still run.
  int waitUnfrozen(int limit = 400) {
    for (int i = 0; i <= limit; ++i) {
      if (!ui.frozen()) return i;
      frame(0);
    }
    return -1;
  }
  // Moves to row `row` from 0: rows 0 to 8 are three lines of three, 9 and 10 the last two.
  void select(int row) {
    switch (row) {
      case 0: break;
      case 1: press(kRight); break;
      case 2: press(kLeft); break;
      case 3: press(kDown); break;
      case 4: press(kDown); press(kRight); break;
      case 10: press(kDown); press(kDown); press(kDown); press(kDown); break;
      default: FAIL("unexpected row");
    }
    REQUIRE(ui.selection() == row);
  }
  // Validates the row and waits out the detail page (the page handler's first call arms a 500 ms freeze).
  void openDetail(int row) {
    select(row);
    press(kValidate);
    REQUIRE(ui.activeClassAddress() == kDetailPage);
    REQUIRE(waitUnfrozen() >= 0);
  }
};

}  // namespace

TEST_CASE("Terminal: the value returned to the script follows both flags (SetGlobalScriptStateFromMenuFlags)") {
  const struct { int first; int second; uint32_t step; int state; } cases[] = {
      {0, -1, 0, 0},           // a choice without a flag
      {4, -1, 0, 1},           // choice 4 sets `g_nMenuTaskFlag`
      {3, -1, 0, 2},           // choice 3 sets `g_dwMenuTaskInitialized`
      {3, 4, kRight, 3},       // both (selection stays on row 3 on return: right leads to 4)
      {4, 3, kLeft, 3},
  };
  for (const auto& c : cases) {
    Screens s;
    REQUIRE(s.ui.open(0x05));
    s.openDetail(c.first);
    if (c.second >= 0) {
      s.press(kBack);  // back to the main page for the next choice
      REQUIRE(s.ui.activeClassAddress() == kMainPage);
      s.press(c.step);
      REQUIRE(s.ui.selection() == c.second);
      s.press(kValidate);
      REQUIRE(s.ui.activeClassAddress() == kDetailPage);
      REQUIRE(s.waitUnfrozen() >= 0);
    }
    s.frame(kClose);
    CHECK_FALSE(s.ui.modelled());
    CHECK_MESSAGE(s.ui.lastClosing().screen == 0x05, "choice ", c.first);
    CHECK_MESSAGE(s.ui.lastClosing().state == c.state, "choice ", c.first, " then ", c.second);
    CHECK(s.host.resumed == 1);
  }
}

TEST_CASE("Terminal: closed without a choice, it returns 0, not -1") {
  for (const uint32_t key : {kClose, kBack}) {
    Screens s;
    REQUIRE(s.ui.open(0x05));
    s.frames(2);
    s.frame(key);
    CHECK_FALSE(s.ui.modelled());
    CHECK(s.ui.lastClosing().state == 0);  // `SetGlobalScriptStateFromMenuFlags` writes 0 (terminal release), not a script's -1
    CHECK(s.host.resumed == 1);
  }
  Screens last;  // row 10 is the "close" button (`RequestScreenClose`)
  REQUIRE(last.ui.open(0x05));
  last.select(10);
  last.frame(kValidate);
  CHECK_FALSE(last.ui.modelled());
  CHECK(last.ui.lastClosing().state == 0);
}

TEST_CASE("Terminal: opening resets the flags (InitializeTerminalScreen)") {
  Screens s;
  REQUIRE(s.ui.open(0x05));
  s.openDetail(4);
  s.frame(kClose);
  REQUIRE(s.ui.lastClosing().state == 1);
  REQUIRE(s.ui.open(0x05));  // the next visit starts from zero
  REQUIRE(s.waitUnfrozen() >= 0);
  s.frame(kClose);
  CHECK(s.ui.lastClosing().state == 0);
}

TEST_CASE("Terminal: rows 5 to 9 do nothing, rows 0 to 4 open the detail page") {
  Screens s;
  REQUIRE(s.ui.open(0x05));
  s.press(kDown);
  s.press(kDown);  // row 6
  REQUIRE(s.ui.selection() == 6);
  s.press(kValidate);
  CHECK(s.ui.activeClassAddress() == kMainPage);
  CHECK(s.ui.modelled());
  for (const int row : {0, 1, 2, 3, 4}) {
    Screens t;
    REQUIRE(t.ui.open(0x05));
    t.select(row);
    t.press(kValidate);
    CHECK_MESSAGE(t.ui.activeClassAddress() == kDetailPage, "row ", row);
  }
}

TEST_CASE("Terminal: the detail page freezes input 500 ms on its first call (AdjustUiElementWidthOnInput)") {
  Screens s;
  REQUIRE(s.ui.open(0x05));
  s.frames(2);
  REQUIRE_FALSE(s.ui.frozen());
  s.select(3);
  s.frame(kValidate);  // the page changes in this frame
  CHECK(s.ui.activeClassAddress() == kDetailPage);
  CHECK(s.globals.inputButtonMask == 0x203f);
  CHECK_FALSE(s.ui.frozen());
  s.frame(0);  // next frame: the widget handler clears the mask and arms timer 6
  CHECK(s.globals.inputButtonMask == 0);
  CHECK(s.ui.frozen());
  // 500 ms at 33 ms per frame: 16 passes (528 ms); 15 make 495
  for (int i = 0; i < 15; ++i) {
    CHECK_MESSAGE(s.ui.frozen(), "frame ", i);
    s.frame(kBack);  // neither back nor anything else gets through while frozen
  }
  CHECK(s.ui.activeClassAddress() == kDetailPage);
  s.frame(0);
  CHECK_FALSE(s.ui.frozen());
  CHECK(s.ui.activeClassAddress() == kDetailPage);
  s.press(kBack);  // once unfrozen, back returns to the main page and restores the menu mask
  CHECK(s.ui.activeClassAddress() == kMainPage);
  CHECK(s.globals.inputButtonMask == 0x203f);
  CHECK(s.ui.selection() == 3);  // the selection did not move
}

TEST_CASE("Terminal: back on the detail page's first frame is handled before the widget") {
  Screens s;
  REQUIRE(s.ui.open(0x05));
  s.frames(2);
  s.select(3);
  s.frame(kValidate);
  REQUIRE(s.ui.activeClassAddress() == kDetailPage);
  s.frame(kBack);  // `UpdateObjectClassState` checks back before the widget: no freeze
  CHECK(s.ui.activeClassAddress() == kMainPage);
  CHECK_FALSE(s.ui.frozen());
  CHECK(s.globals.inputButtonMask == 0x203f);
}

TEST_CASE("Terminal: on the detail page, up and down set the text width, validate returns to the main page") {
  Screens s;
  REQUIRE(s.ui.open(0x05));
  s.frames(2);
  s.openDetail(1);
  CHECK(s.ui.ui().elementMaxWidth == 0);
  s.press(kUp);
  CHECK(s.ui.ui().elementMaxWidth == -8);
  s.press(kDown);
  s.press(kDown);
  CHECK(s.ui.ui().elementMaxWidth == 8);
  s.press(kValidate);  // the widget element's child class is the main page
  CHECK(s.ui.activeClassAddress() == kMainPage);
  REQUIRE(s.ui.selection() == 1);  // the selection stayed on row 1
  s.press(kLeft);
  REQUIRE(s.ui.selection() == 0);
  s.press(kValidate);
  CHECK(s.ui.activeClassAddress() == kDetailPage);
  CHECK(s.ui.ui().elementMaxWidth == 0);  // reset on every entry
}

TEST_CASE("Terminal: the close key closes the screen from the detail page") {
  Screens s;
  REQUIRE(s.ui.open(0x05));
  s.frames(2);
  s.openDetail(3);
  s.frame(kClose);
  CHECK_FALSE(s.ui.modelled());
  CHECK(s.ui.lastClosing().state == 2);
  CHECK(s.globals.inputButtonMask == 0);
  CHECK(s.host.resumed == 1);
}

TEST_CASE("Terminal: the 7000 ms opening wait freezes input, minus time already counted") {
  // A screen closed just before: the last `UpdateObjectTimers` pass is recent, the terminal's first step counts only 33 ms.
  Screens s;
  REQUIRE(s.ui.open(0x04));
  s.frame(0);
  s.frame(kValidate);  // the lift closes
  REQUIRE_FALSE(s.ui.modelled());
  s.globals.gamePauseState = 2;
  REQUIRE(s.ui.open(0x05));
  REQUIRE(s.ui.frozen());
  int frames = 0;
  while (s.ui.frozen() && frames < 400) {
    s.frame(frames == 100 ? kDown : 0);  // a key during the wait is lost
    ++frames;
  }
  CHECK(frames == 213);  // 33 ms x 213 = 7029 ms >= 7000 ms; 212 frames make 6996 ms
  CHECK(s.ui.selection() == 0);
  s.press(kDown);
  CHECK(s.ui.selection() == 3);
}

TEST_CASE("Terminal: Fsim arms the same 7000 ms wait") {
  Screens s;
  REQUIRE(s.ui.open(0x04));
  s.frame(0);
  s.frame(kValidate);
  s.globals.gamePauseState = 2;
  REQUIRE(s.ui.open(0x0B));
  REQUIRE(s.ui.frozen());
  s.press(kRight);
  CHECK(s.ui.selection() == 0);
  CHECK(s.waitUnfrozen() > 150);
  s.press(kRight);
  CHECK(s.ui.selection() == 1);
}

TEST_CASE("Terminal: the family's other screens do not arm the wait") {
  for (const int id : {0x13, 0x12, 0x0F, 0x10, 0x11}) {
    Screens s;
    REQUIRE(s.ui.open(0x04));
    s.frame(0);
    s.frame(kValidate);
    s.globals.gamePauseState = 2;
    REQUIRE(s.ui.open(id));
    CHECK_FALSE(s.ui.frozen());
  }
}

TEST_CASE("Terminal: the close timer freezes the screen, a second validate does not rearm it") {
  Screens s;
  REQUIRE(s.ui.open(0x0B));
  s.frames(2);
  s.frame(kValidate);  // choice 0: state 1, closes in 4500 ms
  CHECK(s.globals.scriptStateValue == 1);
  CHECK(s.ui.frozen());
  s.frames(99);
  s.frame(kRight);     // frozen: neither selection nor choice moves
  s.frame(0);
  s.frame(kValidate);  // frozen: does not rearm
  CHECK(s.ui.selection() == 0);
  s.frames(34);
  // 136 frames after the first validate (4488 ms) the screen is still there; the 137th (4521 ms) closes it.
  CHECK(s.ui.modelled());
  s.frame(0);
  CHECK_FALSE(s.ui.modelled());
  CHECK(s.ui.lastClosing().state == 1);
}

TEST_CASE("Terminal: activating another instance stops the close timer (ActivateObjectInstance)") {
  Screens s;
  REQUIRE(s.ui.open(0x0B));
  s.frames(2);
  s.frame(kValidate);
  REQUIRE(s.ui.frozen());
  REQUIRE(s.ui.open(0x04));  // `g_dwObjectUpdateFlags &= ~1`
  CHECK_FALSE(s.ui.frozen());
}

TEST_CASE("Terminal: row 10 of Fsim, the morgue and Surv closes without a choice") {
  for (const int id : {0x0B, 0x13, 0x0F, 0x10, 0x11}) {
    Screens s;
    REQUIRE(s.ui.open(id));
    s.frames(2);
    s.select(10);
    s.frame(kValidate);
    CHECK_MESSAGE(!s.ui.modelled(), "screen ", id);
    CHECK_MESSAGE(s.ui.lastClosing().state == -1, "screen ", id);
    CHECK(s.host.resumed == 1);
  }
}

TEST_CASE("Terminal: in the archives, choice 2 gives state 1, choices 0 to 3 open the detail page, 4 does nothing") {
  const struct { int row; bool detail; int state; } cases[] = {{0, true, -1}, {1, true, -1}, {2, true, 1}, {3, true, -1}, {4, false, -1}};
  for (const auto& c : cases) {
    Screens s;
    REQUIRE(s.ui.open(0x12));
    s.frames(2);
    s.select(c.row);
    s.press(kValidate);
    CHECK_MESSAGE((s.ui.activeClassAddress() == kDetailPage) == c.detail, "row ", c.row);
    CHECK_MESSAGE(s.globals.scriptStateValue == c.state, "row ", c.row);
    s.frames(20);
    s.frame(kClose);
    CHECK_FALSE(s.ui.modelled());
    CHECK_MESSAGE(s.ui.lastClosing().screen == 0x12, "row ", c.row);
    CHECK_MESSAGE(s.ui.lastClosing().state == c.state, "row ", c.row);
  }
}
