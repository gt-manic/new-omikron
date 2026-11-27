#include <doctest/doctest.h>

#include <cstring>
#include <map>
#include <vector>

#include "game/i2d.h"

using namespace omikron::game;

namespace {

constexpr uint32_t kLeft = 0x1, kRight = 0x2, kUp = 0x4, kDown = 0x8, kOk = 0x10, kBack = 0x20;
constexpr uint32_t kEsc = 1, kQ = 0x10, kEnter = 0x1c;
constexpr int kKeyboard = 1, kMouse = 2, kJoystick = 4;  // device masks of `GetFirstPressedButton`

// Key binding on the options screen (`game/options_screen`), checked against the decompilation. Simulated hardware: `pressed`
// gives the button held on each device (0: none).
struct Bindings {
  CharacterGlobals globals;
  struct TestHost : I2dScreens::Host {
    int resumed = 0;
    void resumeGame() override { ++resumed; }
  } host;
  struct Options : OptionsScreen::Host {
    std::map<int, uint32_t> pressed;
    std::vector<int> applied;
    int saved = 0;
    bool firstPressedButton(int mask, uint32_t& code) override {
      const auto it = pressed.find(mask);
      if (it == pressed.end() || it->second == 0) return false;
      code = it->second;
      return true;
    }
    void applyInputBindings(int family) override { applied.push_back(family); }
    void saveSettings() override { ++saved; }
  } options;
  I2dScreens ui{globals, host, nullptr, nullptr, &options};
  uint32_t now = 100000;

  Bindings() {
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
  void frames(int n) {
    for (int i = 0; i < n; ++i) frame(0);
  }
  void waitUnfrozen() {
    for (int i = 0; i < 100 && ui.frozen(); ++i) frame(0);
    REQUIRE_FALSE(ui.frozen());
  }
  // Option of the selected row of the shared list.
  int currentOption() {
    ui::System& u = ui.ui();
    return u.element(u.selectedElement(u.widgetAt(0x004dd2a8))).listIndex;
  }
  // Moves to the row of `option` (going down, the list wraps); false if it is not on the page.
  bool goTo(int option) {
    for (int i = 0; i < 20; ++i) {
      if (currentOption() == option) return true;
      press(kDown);
    }
    return false;
  }
  // Sneak open, Options tab: the root, then the Controls page (fifth row, after the engine's "Video Enhancement").
  void openControls() {
    REQUIRE(ui.open(0x09));
    ui.activateSlot(0x23);
    frame(0);
    for (int i = 0; i < 4; ++i) press(kDown);
    REQUIRE(currentOption() == 0x13);
    press(kOk);
    frame(0);
  }
  // Controls page -> "Redefine Controls" of row `row` (1: keyboard and mouse, 2: gamepad) -> family `family`
  // (title option: 0x1C adventure, 0x27 swim, 0x2F shoot, 0x3D fight).
  void openFamily(int row, int family) {
    REQUIRE(goTo(row == 1 ? 0x14 : 0x15));
    press(kOk);
    REQUIRE(goTo(family));
    press(kOk);
    waitUnfrozen();
  }
  // Validates row `option` (capture starts, 500 ms freeze) then waits out the freeze.
  void startCapture(int option) {
    REQUIRE(goTo(option));
    press(kOk);
    REQUIRE(ui.options().capturing());
    waitUnfrozen();
  }
  GameSettings& settings() { return options.settings(); }
  int word(int option, int cell) { return ui.options().optionWord(option, static_cast<size_t>(cell)); }
};

}  // namespace

TEST_CASE("Key bindings: defaults are the executable's (keyboard, mouse, gamepad)") {
  GameSettings s;
  CHECK(s.keyboardBindings[0] == 0xcb);   // adventure, action 0: left arrow
  CHECK(s.keyboardBindings[4] == 0x1c);   // Enter
  CHECK(s.keyboardBindings[5] == 0x39);   // Space
  CHECK(s.mouseBindings[7] == 0xc);       // left mouse button
  CHECK(s.joystickBindings[4] == 0x30);   // gamepad button 0
  CHECK(s.keyboardBindings[14] == 0xcb);  // swim
  CHECK(s.keyboardBindings[28] == 0x4b);  // shoot: numpad 4
  CHECK(s.keyboardBindings[42] == 0xcb);  // fight
}

TEST_CASE("Key bindings: gamepad defaults to the Dreamcast controls (deviation)") {
  GameSettings s;
  for (size_t i = 0; i < GameSettings::kBindingCount; ++i) CHECK(s.joystickBindings[i] == kDreamcastJoystickBindings[i]);
  CHECK(s.joystickBindings[5] == 0x31);        // adventure, cancel / jump: B
  CHECK(s.joystickBindings[11] == 0x3b);       // adventure, run: right trigger
  CHECK(s.joystickBindings[13] == 0x33);       // adventure, Sneak: Y
  CHECK(s.joystickBindings[28 + 4] == 0x32);   // shoot, fire: X
  CHECK(s.joystickBindings[42 + 6] == 0x30);   // fight, kick 1: A
}

TEST_CASE("Key bindings: round-trip through the IAM\\GAMES header") {
  GameSettings s;
  s.keyboardBindings[3] = 0x11;
  s.mouseBindings[9] = 0xe;
  s.joystickBindings[55] = 0x39;
  const std::vector<uint8_t> header = s.toHeader();
  REQUIRE(header.size() == GameSettings::kHeaderSize);
  uint32_t word = 0;
  std::memcpy(&word, header.data() + GameSettings::kKeyboardBindings + 4 * 3, 4);
  CHECK(word == 0x11);
  std::memcpy(&word, header.data() + GameSettings::kMouseBindings + 4 * 9, 4);
  CHECK(word == 0xe);
  std::memcpy(&word, header.data() + GameSettings::kJoystickBindings + 4 * 55, 4);
  CHECK(word == 0x39);
  const auto back = GameSettings::fromHeader(header);
  REQUIRE(back.ok());
  CHECK(back.value().keyboardBindings[3] == 0x11);
  CHECK(back.value().mouseBindings[9] == 0xe);
  CHECK(back.value().joystickBindings[55] == 0x39);
}

TEST_CASE("Key bindings: adventure controls page reads the settings bindings") {
  Bindings b;
  b.settings().keyboardBindings[2] = 0x2c;
  b.settings().mouseBindings[2] = 0xd;
  b.openControls();
  b.openFamily(1, 0x1C);
  CHECK(b.ui.activeClassAddress() == 0x004dd6a8);
  CHECK(b.currentOption() == 0x1D);  // first usable row: action 2
  CHECK(b.word(0x1D, 24) == 0x2c);   // keyboard
  CHECK(b.word(0x1D, 26) == 0xd);    // mouse
  CHECK(b.word(0x1D, 25) == static_cast<int>(b.settings().joystickBindings[2]));
}

TEST_CASE("Key bindings: validating a row starts capture, the row stays put, the first key is bound") {
  Bindings b;
  b.openControls();
  b.openFamily(1, 0x1C);
  REQUIRE(b.goTo(0x1D));
  b.press(kOk);
  CHECK(b.ui.options().capturing());
  CHECK(b.ui.frozen());         // 500 ms freeze: the validation is not taken as the key
  b.waitUnfrozen();
  b.press(kDown);               // during capture the row does not move
  CHECK(b.currentOption() == 0x1D);
  CHECK(b.ui.options().capturing());
  b.options.pressed[kKeyboard] = kQ;
  b.press(0);
  CHECK_FALSE(b.ui.options().capturing());
  CHECK(b.word(0x1D, 24) == static_cast<int>(kQ));
  CHECK(b.settings().keyboardBindings[2] == kQ);  // `StoreInputBindingToSystem` immediately
  CHECK(b.ui.options().dirty());
  CHECK(b.ui.frozen());  // 500 ms freeze after binding
  b.options.pressed.clear();
  b.waitUnfrozen();
  b.press(kDown);        // the row moves again
  CHECK(b.currentOption() == 0x1E);
}

TEST_CASE("Key bindings: Esc, code 0 and code 4 are rejected, capture continues") {
  Bindings b;
  b.openControls();
  b.openFamily(1, 0x1C);
  b.startCapture(0x1D);
  const uint32_t before = b.settings().keyboardBindings[2];
  for (const uint32_t code : {kEsc, 0u, 4u}) {
    b.options.pressed[kKeyboard] = code;
    b.press(0);
    CHECK(b.ui.options().capturing());
    CHECK(b.settings().keyboardBindings[2] == before);
  }
}

TEST_CASE("Key bindings: a key already used by another action of the family is SWAPPED") {
  Bindings b;
  b.openControls();
  b.openFamily(1, 0x1C);
  const uint32_t first = b.settings().keyboardBindings[2];   // 0x1D: action 2
  const uint32_t second = b.settings().keyboardBindings[3];  // 0x1E: action 3
  REQUIRE(first != second);
  b.startCapture(0x1D);
  b.options.pressed[kKeyboard] = second;
  b.press(0);
  CHECK(b.settings().keyboardBindings[2] == second);
  CHECK(b.settings().keyboardBindings[3] == first);   // the other row got the old key
  CHECK(b.word(0x1E, 24) == static_cast<int>(first));
  CHECK(b.settings().keyboardBindings[14 + 3] == 0xd0);  // the swim family is untouched
}

TEST_CASE("Key bindings: keyboard is polled before the mouse") {
  Bindings b;
  b.openControls();
  b.openFamily(1, 0x1C);
  b.startCapture(0x1D);
  b.options.pressed[kMouse] = 0xd;
  b.press(0);
  CHECK_FALSE(b.ui.options().capturing());
  CHECK(b.settings().mouseBindings[2] == 0xd);
  CHECK(b.settings().keyboardBindings[2] == GameSettings().keyboardBindings[2]);  // keyboard unchanged
  b.options.pressed.clear();
  b.waitUnfrozen();
  b.startCapture(0x1D);
  b.options.pressed[kKeyboard] = kQ;
  b.options.pressed[kMouse] = 0xe;  // both: keyboard wins, the mouse is not polled
  b.press(0);
  CHECK(b.settings().keyboardBindings[2] == kQ);
  CHECK(b.settings().mouseBindings[2] == 0xd);
}

TEST_CASE("Key bindings: gamepad page hides four rows; a gamepad button binds, a keyboard key cancels") {
  Bindings b;
  b.openControls();
  b.openFamily(2, 0x1C);
  // In gamepad mode adventure rows 1 to 4 (options 0x1D to 0x20) are empty.
  CHECK_FALSE(b.goTo(0x1D));
  REQUIRE(b.goTo(0x21));
  b.press(kOk);
  REQUIRE(b.ui.options().capturing());
  b.waitUnfrozen();
  b.options.pressed[kKeyboard] = kQ;  // a keyboard key cancels capture without changing anything
  const uint32_t before = b.settings().joystickBindings[10];  // option 0x21 is action 10 of family 0
  b.press(0);
  CHECK_FALSE(b.ui.options().capturing());
  CHECK(b.settings().joystickBindings[10] == before);
  CHECK(b.settings().keyboardBindings[10] == GameSettings().keyboardBindings[10]);
  b.options.pressed.clear();
  b.waitUnfrozen();
  b.startCapture(0x21);
  b.options.pressed[kJoystick] = 0x33;
  b.press(0);
  CHECK(b.settings().joystickBindings[10] == 0x33);
  CHECK(b.word(0x21, 25) == 0x33);
}

TEST_CASE("Key bindings: back does not leave the page during capture, but does once capture ends") {
  Bindings b;
  b.openControls();
  b.openFamily(1, 0x1C);
  b.startCapture(0x1D);
  b.press(kBack);  // class flag 0x80: "back" does not go up
  CHECK(b.ui.activeClassAddress() == 0x004dd6a8);
  CHECK(b.ui.options().capturing());
  b.options.pressed[kKeyboard] = kQ;
  b.press(0);
  b.options.pressed.clear();
  b.waitUnfrozen();
  b.press(kBack);  // capture finished: "back" returns to "Redefine Controls"
  CHECK(b.ui.activeClassAddress() == 0x004dd640);
  CHECK(b.options.applied == std::vector<int>{0});  // leaving the adventure page: `ApplyInputBindings(0)`
}

TEST_CASE("Key bindings: defaults restore keyboard and mouse (row 1) or gamepad (row 2)") {
  for (const int row : {1, 2}) {
    Bindings b;
    const GameSettings defaults;
    // Arbitrary bindings BEFORE opening the page: its rows read them, and resetting to defaults must read them again.
    b.settings().keyboardBindings[2] = 0x70;
    b.settings().mouseBindings[2] = 0x71;
    b.settings().joystickBindings[2] = 0x72;
    b.settings().keyboardBindings[20] = 0x73;
    b.settings().joystickBindings[10] = 0x74;
    b.openControls();
    b.openFamily(row, 0x1C);
    if (row == 1) {
      REQUIRE(b.word(0x1D, 24) == 0x70);
    } else {
      REQUIRE(b.word(0x21, 25) == 0x74);
    }
    REQUIRE(b.goTo(0x49));
    b.press(kOk);
    if (row == 1) {
      CHECK(b.settings().keyboardBindings[2] == defaults.keyboardBindings[2]);
      CHECK(b.settings().mouseBindings[2] == defaults.mouseBindings[2]);
      CHECK(b.settings().keyboardBindings[20] == defaults.keyboardBindings[20]);  // all four families
      CHECK(b.settings().joystickBindings[2] == 0x72);
      CHECK(b.word(0x1D, 24) == static_cast<int>(defaults.keyboardBindings[2]));  // the page is reopened: its rows reread the bindings
      CHECK(b.word(0x1D, 26) == static_cast<int>(defaults.mouseBindings[2]));
    } else {
      CHECK(b.settings().joystickBindings[2] == defaults.joystickBindings[2]);
      CHECK(b.settings().keyboardBindings[2] == 0x70);
      CHECK(b.settings().mouseBindings[2] == 0x71);
      CHECK(b.word(0x21, 25) == static_cast<int>(defaults.joystickBindings[10]));
    }
    CHECK(b.ui.options().dirty());
    CHECK(b.ui.activeClassAddress() == 0x004dd6a8);
  }
}

TEST_CASE("Key bindings: each family has its rows; binding in one family does not affect the others") {
  Bindings b;
  b.openControls();
  b.openFamily(1, 0x27);  // swim
  CHECK(b.ui.activeClassAddress() == 0x004dd710);
  REQUIRE(b.goTo(0x28));
  b.startCapture(0x28);
  b.options.pressed[kKeyboard] = kQ;
  b.press(0);
  CHECK(b.settings().keyboardBindings[14 + 2] == kQ);  // family 1, action 2
  CHECK(b.settings().keyboardBindings[2] == GameSettings().keyboardBindings[2]);
  b.options.pressed.clear();
  b.waitUnfrozen();
  b.press(kBack);
  CHECK(b.ui.activeClassAddress() == 0x004dd640);
  CHECK(b.options.applied.empty());  // only the adventure page applies on exit
  REQUIRE(b.goTo(0x2F));
  b.press(kOk);
  b.waitUnfrozen();
  CHECK(b.ui.activeClassAddress() == 0x004dd778);  // shoot
  CHECK(b.goTo(0x30));
  CHECK(b.goTo(0x3C));
}

TEST_CASE("Key bindings: fight keyboard and gamepad rows") {
  Bindings kbd;
  kbd.openControls();
  kbd.openFamily(1, 0x3D);
  CHECK(kbd.ui.activeClassAddress() == 0x004dd7e0);
  CHECK(kbd.goTo(0x3E));
  CHECK(kbd.goTo(0x43));
  Bindings pad;
  pad.openControls();
  pad.openFamily(2, 0x3D);
  CHECK_FALSE(pad.goTo(0x3E));
  CHECK_FALSE(pad.goTo(0x43));
  CHECK(pad.goTo(0x40));
}
