#include "debug/gamepad.h"

#include <SDL3/SDL.h>
#include <spdlog/spdlog.h>

namespace omikron::debug {

namespace {

SDL_Gamepad* g_gamepad = nullptr;

// Xbox gamepad buttons in DirectInput order (button n of `DIJOYSTATE`).
constexpr SDL_GamepadButton kButtons[] = {
    SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST,  SDL_GAMEPAD_BUTTON_WEST,  SDL_GAMEPAD_BUTTON_NORTH,      SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
    SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK,
};

SDL_Gamepad* openGamepad() {
  if (g_gamepad != nullptr && SDL_GamepadConnected(g_gamepad)) return g_gamepad;
  if (g_gamepad != nullptr) {
    spdlog::info("Gamepad: disconnected {}", SDL_GetGamepadName(g_gamepad) ? SDL_GetGamepadName(g_gamepad) : "?");
    SDL_CloseGamepad(g_gamepad);
    g_gamepad = nullptr;
  }
  if (!SDL_HasGamepad()) return nullptr;
  int count = 0;
  SDL_JoystickID* ids = SDL_GetGamepads(&count);
  if (ids != nullptr && count > 0) {
    g_gamepad = SDL_OpenGamepad(ids[0]);
    if (g_gamepad != nullptr) spdlog::info("Gamepad: {}", SDL_GetGamepadName(g_gamepad) ? SDL_GetGamepadName(g_gamepad) : "?");
  }
  SDL_free(ids);
  return g_gamepad;
}

}  // namespace

game::JoystickState gamepadState(int leftDeadZone) {
  SDL_Gamepad* pad = openGamepad();
  if (pad == nullptr) return {};
  uint32_t buttons = 0;
  for (size_t n = 0; n < std::size(kButtons); ++n)
    if (SDL_GetGamepadButton(pad, kButtons[n])) buttons |= 1u << n;
  game::JoystickState state = game::joystickFromGamepad(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX), SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY), SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT),
                                   SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT), SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP), SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN),
                                   buttons, SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER), SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER), leftDeadZone);
  state.rightX = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX);
  state.rightY = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY);
  return state;
}

}  // namespace omikron::debug
