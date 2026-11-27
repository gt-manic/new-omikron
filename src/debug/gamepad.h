#pragma once

#include "game/joystick.h"

namespace omikron::debug {

// The SDL gamepad as the `DIJOYSTATE` the original reads (`game::joystickFromGamepad`: dead zone, D-pad, button order).
// Opens the first connected gamepad on first read and reopens after unplugging (like `EnumerateInputDevice` /
// `InitializeInput`, which take the first only). No gamepad: rest state. Needs `SDL_INIT_GAMEPAD`.
// `leftDeadZone`: left stick dead zone (`game::leftStickDeadZone`).
game::JoystickState gamepadState(int leftDeadZone = game::kGamepadDeadZone);

}  // namespace omikron::debug
