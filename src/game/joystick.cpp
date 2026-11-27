#include "game/joystick.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

// Byte `offset` of `DIJOYSTATE`: `lX` and `lY` (little-endian), the buttons; the rest (never filled by the engine) is zero.
uint8_t stateByte(const JoystickState& s, uint32_t offset) {
  if (offset < 4) return static_cast<uint8_t>(static_cast<uint32_t>(s.x) >> (8 * offset));
  if (offset < 8) return static_cast<uint8_t>(static_cast<uint32_t>(s.y) >> (8 * (offset - 4)));
  if (offset >= 0x30 && offset < 0x50) return s.buttons[offset - 0x30];
  return 0;
}

}  // namespace

// Joypad part of `PollInputState` (0x43e2ce-0x43e325: `lX` / `lY` compared to `INT_0052f498`, then `TEST [ESP + code + 0x10], 0x80`
// per binding) and of `PollInputDevices` (0x43d920, same bits).
// Deviation: `PollInputDevices` reads events (an axis change rewrites both bits of that axis, even when held by the keyboard);
// here the per-frame state, ORed with the keyboard's.
uint32_t joystickInputMask(const JoystickState& state, std::span<const uint32_t> familyBindings) {
  ORIG_ADDR(0x0043e0d0);  // PollInputState
  uint32_t mask = 0;
  if (state.x < 0) mask |= 1;
  if (state.x > 0) mask |= 2;
  if (state.y < 0) mask |= 4;
  if (state.y > 0) mask |= 8;
  for (size_t k = 4; k < 14 && k < familyBindings.size(); ++k) {
    const uint32_t code = familyBindings[k];
    if (code != 0 && (stateByte(state, code) & 0x80) != 0) mask |= 1u << k;
  }
  return mask;
}

// Joypad part (0x43e3e8-0x43e451: buttons at +0x30 .. +0x39, then `|lX| > |lY|` -> 0, else 4).
bool joystickFirstPressedButton(const JoystickState& state, uint32_t& code) {
  ORIG_ADDR(0x0043e360);  // GetFirstPressedButton
  for (uint32_t n = 0; n < 10 + kTriggerButtons; ++n) {  // 10 in the original, plus the triggers
    if ((state.buttons[n] & 0x80) != 0) {
      code = 0x30 + n;
      return true;
    }
  }
  if (state.x == 0 && state.y == 0) return false;
  code = std::abs(state.x) > std::abs(state.y) ? 0 : 4;
  return true;
}

// `PollInputState` (0x43e0d0), second joypad result (0x43e327-0x43e345: `MOV [ECX], 1` for each of the 32 buttons).
bool joystickAnyButton(const JoystickState& state) {
  return std::any_of(state.buttons.begin(), state.buttons.end(), [](uint8_t b) { return (b & 0x80) != 0; });
}

JoystickState joystickFromGamepad(int leftX, int leftY, bool dpadLeft, bool dpadRight, bool dpadUp, bool dpadDown, uint32_t buttonsMask, int leftTrigger, int rightTrigger, int leftDeadZone) {
  auto axis = [leftDeadZone](int raw) {
    if (std::abs(raw) < leftDeadZone) return 0;
    return std::clamp(raw * 1000 / 32767, -1000, 1000);
  };
  JoystickState s;
  s.x = axis(leftX);
  s.y = axis(leftY);
  if (dpadLeft != dpadRight) s.x = dpadLeft ? -1000 : 1000;
  if (dpadUp != dpadDown) s.y = dpadUp ? -1000 : 1000;
  for (size_t n = 0; n < s.buttons.size(); ++n)
    if ((buttonsMask >> n) & 1u) s.buttons[n] = 0x80;
  if (leftTrigger >= kGamepadTriggerThreshold) s.buttons[10] = 0x80;
  if (rightTrigger >= kGamepadTriggerThreshold) s.buttons[11] = 0x80;
  return s;
}

uint32_t joystickTwinStickMask(const JoystickState& state, std::span<const uint32_t> familyBindings) {
  JoystickState turnless = state;
  turnless.x = 0;
  uint32_t mask = joystickInputMask(turnless, familyBindings);
  if (state.x < 0) mask |= 1u << kShootStrafeLeftAction;
  if (state.x > 0) mask |= 1u << kShootStrafeRightAction;
  return mask;
}

int leftStickDeadZone(int sensitivity) { return 14000 - 120 * std::clamp(sensitivity, 0, 100); }

float rightStickGain(int sensitivity) { return std::exp2(static_cast<float>(std::clamp(sensitivity, 0, 100) - kStickSensitivityDefault) / 25.0f); }

StickLook stickLookDelta(int rightX, int rightY, float gain) {
  const float x = static_cast<float>(rightX), y = static_cast<float>(rightY);
  const float length = std::sqrt(x * x + y * y);
  if (length < static_cast<float>(kGamepadDeadZone)) return {};
  const float travel = std::min(1.0f, (length - static_cast<float>(kGamepadDeadZone)) / (32767.0f - static_cast<float>(kGamepadDeadZone)));
  const float scale = travel * travel / length;
  return {x * scale * kStickLookYaw * gain, y * scale * kStickLookPitch * gain};
}

}  // namespace omikron::game
