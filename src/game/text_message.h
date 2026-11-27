#pragma once

#include <cstdint>
#include <string>

#include "game/text_layout.h"

namespace omikron::game {

// Bottom-of-screen text message (`DisplayTextMessage`, drawn each frame by `RenderGameFrame` until it expires): tag-script
// opcode 0x5C (`DisplayTagMessage`) and picked-up object names. Time is `GetElapsedTime` (real elapsed time, not the game clock).
class TextMessage {
 public:
  // Expiry is `now + max(2000, 80 x chars)` ms; y is screen bottom - 16 - laid-out text height (font `V`, box 16..width-16).
  void show(const std::string& text, uint32_t elapsedMs, const TextLayoutHost& host);

  // The `RenderGameFrame` part: draws the message unless the player is in `ScriptPause`, then clears it once expired.
  // Returns true if drawn.
  // Deviation: `visible` false (Subtitles option) draws nothing; expiry runs the same. The original always draws.
  bool frame(uint32_t elapsedMs, bool playerInScriptPause, const TextLayoutHost& host, bool visible = true);

  bool active() const { return active_; }
  // `g_szDisplayTextMessage = 0` in `ResetEngineAndReloadAdventureScene` (0x4193e0); text and expiry are kept.
  void clear() { active_ = false; }
  const std::string& text() const { return text_; }
  int y() const { return y_; }
  uint32_t expiry() const { return expiry_; }

 private:
  std::string text_;
  bool active_ = false;
  uint32_t expiry_ = 0;
  int y_ = 0;
};

// `DrawTimerText` (0x41e480), after `GameTimer::frame`: centered, font `C`, box (0, 20)-(width, 50).
void drawTimerText(const std::string& text, const TextLayoutHost& host);

}  // namespace omikron::game
