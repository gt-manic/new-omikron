#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace omikron::game {

// The original joypad: an `IDirectInputDevice` read as `DIJOYSTATE` (0x50 bytes). `InitializeInput` (0x43d0b0) sets the range of
// the only two axes read, `lX` and `lY`, to -1000 .. 1000 (`DIPROP_RANGE`, 0x4c65ac); the rest (Z and rotation axes, sliders,
// POV hats) is never read, except by a button binding naming one of its bytes (see `joystickInputMask`).
struct JoystickState {
  int32_t x = 0, y = 0;                // `lX`, `lY`: negative left and up
  std::array<uint8_t, 32> buttons{};   // `rgbButtons` (+0x30): 0x80 pressed
  // Engine addition, outside `DIJOYSTATE`: right stick as SDL gives it (-32768 .. 32767), for right stick aiming only.
  int32_t rightX = 0, rightY = 0;
};

// Joypad bits of the original's two reads, `PollInputDevices` (0x43d920, gameplay input) and `PollInputState` (0x43e0d0, menus,
// `g_dwPolledInputState`): bit 0 if `lX` < 0, 1 if `lX` > 0, 2 if `lY` < 0, 3 if `lY` > 0 (threshold `INT_0052f498` is 0 and
// never written), then bit k (4 .. 13) if the `DIJOYSTATE` byte named by binding k of the family (`g_dwInputButtonMap`,
// `DIJOFS_BUTTON(n)` = 0x30 + n) has bit 0x80. Bindings 0 .. 3 (the axes, 0 and 4) are not read.
uint32_t joystickInputMask(const JoystickState& state, std::span<const uint32_t> familyBindings);
// `GetFirstPressedButton(&code, 4)` (0x43e360): the first pressed button 0 .. 9 (0x30 + n), else the dominant axis of an
// off-center stick (0: `lX`, 4: `lY`, `lY` on a tie).
// Deviation: the triggers, buttons 10 and 11 (`kTriggerButtons`), are also searched after the original ten, so they can be bound.
bool joystickFirstPressedButton(const JoystickState& state, uint32_t& code);
// Second result of `PollInputState`: set by any of the 32 buttons (stops a video, see `movieStopCode`).
bool joystickAnyButton(const JoystickState& state);

// A modern gamepad (SDL axes -32768 .. 32767) seen as the original DirectInput joypad. Buttons keep the order DirectInput gives
// an Xbox pad: A, B, X, Y, LB, RB, Back, Start, left click, right click (bit n of `buttonsMask` = button n).
// Deviation: a dead zone (`kGamepadDeadZone`; the original's zero threshold makes a resting stick drift), and the D-pad, which
// the original ignores (a `rgdwPOV` hat), doubles the left stick. Triggers (SDL 0 .. 32767), merged by DirectInput into the
// unread Z axis, become buttons 10 (left) and 11 (right) past half travel; no default binding uses them.
constexpr int kGamepadDeadZone = 8000;
constexpr int kGamepadTriggerThreshold = 16384;
constexpr uint32_t kTriggerButtons = 2;  // buttons 10 and 11: `DIJOFS_BUTTON(10)` = 0x3A, 0x3B
constexpr size_t kGamepadStartButton = 7;  // Start (Xbox Menu) in DirectInput order; see `GameSession::setStartButton`
// `leftDeadZone`: the left stick dead zone (`leftStickDeadZone`, from the Joypad Enhancement sensitivity).
JoystickState joystickFromGamepad(int leftX, int leftY, bool dpadLeft, bool dpadRight, bool dpadUp, bool dpadDown, uint32_t buttonsMask, int leftTrigger = 0, int rightTrigger = 0,
                                  int leftDeadZone = kGamepadDeadZone);
// Stick sensitivity (engine addition, `EngineSettings::leftStickSensitivity` / `rightStickSensitivity`, 0 .. 100, default 50).
// The left stick is read all-or-nothing, so its sensitivity is its dead zone: 14000 (0) to 2000 (100), `kGamepadDeadZone` at 50.
// The right stick keeps its dead zone and scales its motion by 2^((s - 50) / 25): 1/4 (0) to 4 (100).
constexpr int kStickSensitivityDefault = 50;
int leftStickDeadZone(int sensitivity);
float rightStickGain(int sensitivity);

// Right Stick Aiming (engine option), during first-person shooting (`GameSession::rightStickAimActive`). The left stick goes
// twin-stick: its horizontal axis (D-pad included) gives "Strafe left / right" (shoot family actions 10 and 11, labels 0x28 /
// 0x29 of `IAM\Options`) instead of "Turn left / right" (0 and 1); the rest is `joystickInputMask`.
constexpr uint32_t kShootStrafeLeftAction = 10, kShootStrafeRightAction = 11;
uint32_t joystickTwinStickMask(const JoystickState& state, std::span<const uint32_t> familyBindings);
// Right stick as this frame's mouse motion (`GetMouseDeltas` units, turned by `RotateCameraByMouse` with the options' sensitivity
// and inversion): radial dead zone (`kGamepadDeadZone`), quadratic curve, at full tilt `kStickLookYaw` units per frame in yaw
// (4° per frame, 120°/s at the default sensitivity of 20) and `kStickLookPitch` in pitch.
constexpr float kStickLookYaw = 20.0f, kStickLookPitch = 15.0f;
struct StickLook {
  float dx = 0, dy = 0;
};
StickLook stickLookDelta(int rightX, int rightY, float gain = 1.0f);  // `gain`: `rightStickGain`

}  // namespace omikron::game
