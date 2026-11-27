#include "game/text_message.h"

#include <cmath>

#include "core/orig_addr.h"

namespace omikron::game {

void TextMessage::show(const std::string& text, uint32_t elapsedMs, const TextLayoutHost& host) {
  ORIG_ADDR(0x0041e040);  // DisplayTextMessage
  text_ = text;
  active_ = true;
  int duration = static_cast<int>(text.size()) * 0x50;
  if (duration < 2000) duration = 2000;
  expiry_ = elapsedMs + static_cast<uint32_t>(duration);
  TextRenderParams params;
  params.flags = 0x60;  // font (0x20), measure only (0x40)
  params.font = 0x56;
  TextRenderState state;
  const int height = configureTextRenderer(state, host, 0x10, 0, host.screen.width - 0x10, host.screen.height, text_, &params);
  y_ = (host.screen.height - height) - 0x10;
}

// Message part of `RenderGameFrame` (0x4200f0).
bool TextMessage::frame(uint32_t elapsedMs, bool playerInScriptPause, const TextLayoutHost& host, bool visible) {
  if (!active_ || playerInScriptPause) return false;
  if (!visible) {
    if (expiry_ <= elapsedMs) active_ = false;
    return false;
  }
  TextRenderParams params;
  params.flags = 0x20;
  params.font = 0x56;
  TextRenderState state;
  configureTextRenderer(state, host, 0x10, y_, host.screen.width - 0x10, host.screen.height, text_, &params);
  if (expiry_ <= elapsedMs) active_ = false;
  return true;
}

void drawTimerText(const std::string& text, const TextLayoutHost& host) {
  TextRenderParams params;
  params.flags = 0x28;  // centered (0x8), font (0x20)
  params.font = 0x43;
  TextRenderState state;
  // The box is 30 px high, unscaled: with Font Scaling its bottom moves by the font factor so the line is not cut
  // (factor 1 gives the original 0x32).
  const int bottom = 0x14 + static_cast<int>(std::lround(0x1E * (host.fonts != nullptr ? host.fonts->scale() : 1.0)));
  configureTextRenderer(state, host, 0, 0x14, host.screen.width, bottom, text, &params);
}

}  // namespace omikron::game
