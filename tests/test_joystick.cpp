#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <span>

#include "game/settings.h"
#include "game/input_flush.h"
#include "game/joystick.h"

// Joystick (`game/joystick`): `PollInputDevices` / `PollInputState` bits, `GetFirstPressedButton(4)`, the second result of
// `PollInputState`, and the SDL gamepad seen as the DirectInput one (dead zone, D-pad). No oracle trace has a joystick.

using namespace omikron::game;

namespace {

// Default bindings of one family (`InitializeSaveDefaults`): axes for actions 0 .. 3, buttons 0 .. 9 for actions 4 .. 13.
constexpr std::array<uint32_t, 14> kDefaults = {0x0, 0x0, 0x4, 0x4, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39};

JoystickState pressed(std::initializer_list<int> buttons, int x = 0, int y = 0) {
  JoystickState s;
  s.x = x;
  s.y = y;
  for (int b : buttons) s.buttons[static_cast<size_t>(b)] = 0x80;
  return s;
}

}  // namespace

TEST_CASE("Joystick: input bits are the axis signs, then the buttons bound to actions 4 to 13") {
  for (size_t i = 0; i < kDefaults.size(); ++i) CHECK(kDefaultJoystickBindings[i] == kDefaults[i]);
  CHECK(joystickInputMask({}, kDefaults) == 0);
  CHECK(joystickInputMask(pressed({}, -1, 0), kDefaults) == 1);       // zero threshold: any offset counts
  CHECK(joystickInputMask(pressed({}, 1000, 0), kDefaults) == 2);
  CHECK(joystickInputMask(pressed({}, 0, -500), kDefaults) == 4);
  CHECK(joystickInputMask(pressed({}, 0, 500), kDefaults) == 8);
  CHECK(joystickInputMask(pressed({0}), kDefaults) == 0x10);           // button 0 -> action 4
  CHECK(joystickInputMask(pressed({9}), kDefaults) == 0x2000);         // button 9 -> action 13
  CHECK(joystickInputMask(pressed({10}), kDefaults) == 0);             // no default binding for the triggers
  std::array<uint32_t, 14> trigger = kDefaults;
  trigger[7] = 0x3B;
  CHECK(joystickInputMask(pressed({11}), trigger) == 0x80);            // right trigger bound to action 7
  std::array<uint32_t, 14> swapped = kDefaults;
  swapped[4] = 0x35;
  swapped[9] = 0x30;
  CHECK(joystickInputMask(pressed({0}), swapped) == 0x200);            // the binding, not the button number
  swapped[5] = 0;
  CHECK(joystickInputMask(pressed({1}), swapped) == 0);                // zero binding: ignored
  swapped[6] = 0x4;                                                    // an axis bound to a button: low byte of `lY`
  CHECK(joystickInputMask(pressed({}, 0, 0x80), swapped) == (8u | 0x40u));
  CHECK(joystickInputMask(pressed({}, -1000, 0), kDefaults) == 1);     // bindings 0 .. 3 are not read
  CHECK(joystickInputMask(pressed({}, 0, 0), std::array<uint32_t, 14>{0x30, 0x30, 0x30, 0x30}) == 0);
}

TEST_CASE("Joystick: GetFirstPressedButton(4) returns the first button 0 to 9, else the dominant axis") {
  uint32_t code = 99;
  CHECK_FALSE(joystickFirstPressedButton({}, code));
  CHECK(joystickFirstPressedButton(pressed({3, 1}), code));
  CHECK(code == 0x31);
  CHECK(joystickFirstPressedButton(pressed({2}, 1000, 0), code));
  CHECK(code == 0x32);  // buttons come before axes
  CHECK(joystickFirstPressedButton(pressed({}, 600, -300), code));
  CHECK(code == 0);
  CHECK(joystickFirstPressedButton(pressed({}, 300, -300), code));
  CHECK(code == 4);     // on a tie: `lY`
  CHECK(joystickFirstPressedButton(pressed({11}), code));
  CHECK(code == 0x3B);  // Deviation: the triggers (buttons 10 and 11) too
  CHECK(joystickFirstPressedButton(pressed({10, 0}), code));
  CHECK(code == 0x30);  // after the original's ten buttons
  CHECK_FALSE(joystickFirstPressedButton(pressed({12}), code));
  CHECK(joystickAnyButton(pressed({31})));
  CHECK_FALSE(joystickAnyButton(pressed({}, 1000, 1000)));
}

TEST_CASE("Joystick: SDL gamepad maps to DirectInput (dead zone, D-pad, buttons)") {
  JoystickState s = joystickFromGamepad(kGamepadDeadZone - 1, -(kGamepadDeadZone - 1), false, false, false, false, 0);
  CHECK(s.x == 0);
  CHECK(s.y == 0);
  s = joystickFromGamepad(32767, -32768, false, false, false, false, 0);
  CHECK(s.x == 1000);
  CHECK(s.y == -1000);
  s = joystickFromGamepad(kGamepadDeadZone, 0, false, false, false, false, 0);
  CHECK(s.x == kGamepadDeadZone * 1000 / 32767);
  s = joystickFromGamepad(20000, 0, true, false, false, true, 0);  // the D-pad wins over the stick
  CHECK(s.x == -1000);
  CHECK(s.y == 1000);
  s = joystickFromGamepad(0, 20000, true, true, false, false, 0);  // left and right together: the stick stays
  CHECK(s.x == 0);
  CHECK(s.y == 20000 * 1000 / 32767);
  s = joystickFromGamepad(0, 0, false, false, false, false, 0x201);
  CHECK(s.buttons[0] == 0x80);
  CHECK(s.buttons[9] == 0x80);
  CHECK(s.buttons[1] == 0);
  s = joystickFromGamepad(0, 0, false, false, false, false, 0, kGamepadTriggerThreshold - 1, 0);
  CHECK(s.buttons[10] == 0);
  s = joystickFromGamepad(0, 0, false, false, false, false, 0, kGamepadTriggerThreshold, 32767);
  CHECK(s.buttons[10] == 0x80);
  CHECK(s.buttons[11] == 0x80);
}

TEST_CASE("Joystick: with right-stick aiming the left stick strafes in shoot mode") {
  const std::span<const uint32_t> shoot(kDreamcastJoystickBindings + 2 * GameSettings::kActionsPerFamily, GameSettings::kActionsPerFamily);
  CHECK(shoot[kShootStrafeLeftAction] == 0x3A);  // "Strafe left / right": the triggers (Dreamcast manual)
  CHECK(shoot[kShootStrafeRightAction] == 0x3B);
  CHECK(joystickTwinStickMask(pressed({}, -1000, 0), shoot) == 1u << kShootStrafeLeftAction);  // instead of "Turn left" (bit 0)
  CHECK(joystickTwinStickMask(pressed({}, 500, 0), shoot) == 1u << kShootStrafeRightAction);
  CHECK(joystickTwinStickMask(pressed({}, 0, -1000), shoot) == 4);                                // forward: unchanged
  CHECK(joystickTwinStickMask(pressed({}, 1000, 1000), shoot) == ((1u << kShootStrafeRightAction) | 8u));
  CHECK(joystickTwinStickMask(pressed({2, 10}), shoot) == ((1u << 4) | (1u << kShootStrafeLeftAction)));  // fire (X) and left trigger
  CHECK(joystickTwinStickMask({}, shoot) == 0);
}

TEST_CASE("Joystick: right-stick aiming has a radial dead zone, quadratic curve and full travel") {
  CHECK(stickLookDelta(0, 0).dx == 0.0f);
  const StickLook dead = stickLookDelta(kGamepadDeadZone - 1, 0);
  CHECK(dead.dx == 0.0f);
  CHECK(dead.dy == 0.0f);
  CHECK(stickLookDelta(5000, 5000).dx == 0.0f);  // 7071 < 8000: the dead zone is a disc
  const StickLook right = stickLookDelta(32767, 0);
  CHECK(right.dx == doctest::Approx(kStickLookYaw));
  CHECK(right.dy == 0.0f);
  const StickLook down = stickLookDelta(0, 32767);
  CHECK(down.dx == 0.0f);
  CHECK(down.dy == doctest::Approx(kStickLookPitch));  // down: like the mouse moving down
  const StickLook left = stickLookDelta(-32768, 0);
  CHECK(left.dx == doctest::Approx(-kStickLookYaw));
  const int half = kGamepadDeadZone + (32767 - kGamepadDeadZone) / 2;
  CHECK(stickLookDelta(half, 0).dx == doctest::Approx(kStickLookYaw * 0.25f).epsilon(0.001));  // half travel: a quarter
  const StickLook corner = stickLookDelta(32767, -32768);  // beyond full travel: clamped
  CHECK(corner.dx == doctest::Approx(kStickLookYaw / std::sqrt(2.0f)).epsilon(0.001));
  CHECK(corner.dy == doctest::Approx(-kStickLookPitch / std::sqrt(2.0f)).epsilon(0.001));
}

TEST_CASE("Joystick: stick sensitivity sets the left dead zone and the right gain") {
  CHECK(leftStickDeadZone(kStickSensitivityDefault) == kGamepadDeadZone);  // 50: as without the option
  CHECK(leftStickDeadZone(0) == 14000);
  CHECK(leftStickDeadZone(100) == 2000);
  CHECK(leftStickDeadZone(250) == 2000);  // clamped
  CHECK(joystickFromGamepad(5000, 0, false, false, false, false, 0).x == 0);
  CHECK(joystickFromGamepad(5000, 0, false, false, false, false, 0, 0, 0, leftStickDeadZone(100)).x == 5000 * 1000 / 32767);
  CHECK(joystickFromGamepad(10000, 0, false, false, false, false, 0, 0, 0, leftStickDeadZone(0)).x == 0);
  CHECK(rightStickGain(kStickSensitivityDefault) == 1.0f);
  CHECK(rightStickGain(0) == doctest::Approx(0.25f));
  CHECK(rightStickGain(100) == doctest::Approx(4.0f));
  CHECK(rightStickGain(75) == doctest::Approx(2.0f));
  const StickLook fast = stickLookDelta(32767, 32767, rightStickGain(100));
  const StickLook normal = stickLookDelta(32767, 32767);
  CHECK(fast.dx == doctest::Approx(normal.dx * 4.0f));
  CHECK(fast.dy == doctest::Approx(normal.dy * 4.0f));
  CHECK(stickLookDelta(kGamepadDeadZone - 1, 0, rightStickGain(100)).dx == 0.0f);  // the right dead zone does not move
}

TEST_CASE("Input flush: what is held at the flush is ignored until released") {
  HeldInputFilter f;
  CHECK(f.apply(0, 0x10) == 0x10);         // without a flush, everything counts
  CHECK(f.apply(1, 0x10 | 0x4) == 0);      // the flush: held A and "forward" are ignored
  CHECK(f.apply(1, 0x10 | 0x4) == 0);      // still held
  CHECK(f.apply(1, 0x10) == 0);            // "forward" released, A still held
  CHECK(f.apply(1, 0x10 | 0x4) == 0x4);    // "forward" pressed again: it counts
  CHECK(f.apply(1, 0x4) == 0x4);           // A released...
  CHECK(f.apply(1, 0x14) == 0x14);         // ...then pressed again: it counts
  CHECK(f.apply(2, 0x20) == 0);            // a new flush
  CHECK(f.apply(2, 0x30) == 0x10);         // an action pressed after the flush counts
}
