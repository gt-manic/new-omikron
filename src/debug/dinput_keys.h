#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstdint>

namespace omikron::debug {

// SDL key for a DirectInput code (`DIK_*`, used by saved key bindings and the 256-byte array `PollInputState` reads).
// `SDL_SCANCODE_UNKNOWN` when there is none.
SDL_Scancode scancodeOfDik(uint32_t dik);
// SDL keyboard state as the `IDirectInputDevice::GetDeviceState` array: entry `dik` is true while the key is down.
std::array<bool, 256> dikKeyboardState();

}  // namespace omikron::debug
