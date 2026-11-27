#include "game/highscore_screen.h"

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

constexpr uint32_t kCls = 0x004e22f0, kHandler = 0x004ada80;
constexpr uint32_t kKeyLeft = 0x1, kKeyRight = 0x2;
constexpr int kPages = 4;
constexpr uint32_t kDisplayOnlyCloseMs = 10000;  // `InvokeTimerCallback(5, 10000, instance)`

}  // namespace

HighScoreScreen::HighScoreScreen(ui::System& system, Sneak::Host& host) : system_(system), host_(host) {
  cls_ = system_.classAt(kCls);
  system_.bind(kHandler, [this](ui::Instance& i, int) { return input(i); });
}

// Left (checked first) steps back a page, right forward, both wrapping; returns 1 so the widget does not see the key.
int HighScoreScreen::input(ui::Instance& inst) {
  ORIG_ADDR(0x004ada80);  // HandleHighScoreScreenInput
  if ((inst.keys & kKeyLeft) != 0) {
    if (--inst.mode < 0) inst.mode = kPages - 1;
    return 1;
  }
  if ((inst.keys & kKeyRight) != 0) {
    if (++inst.mode == kPages) inst.mode = 0;
    return 1;
  }
  return 0;
}

// Page 0: keys active. Pages 1 to 3: display only (no keys, game resumed, closes after 10 s). Other pages: nothing.
void HighScoreScreen::initialize(ui::Instance& inst, int arg, const std::function<void()>& resume) {
  ORIG_ADDR(0x004ad9a0);  // InitializeHighScoreScreen
  inst.cls = cls_;
  system_.activate(inst);
  if (inst.mode == -1) inst.mode = 0;
  if (inst.mode == 0) {
    inst.noKeys = false;
  } else if (inst.mode > 0 && inst.mode < kPages) {
    inst.noKeys = true;
    host_.screenMessage(inst.screen, arg == 0 ? 1 : 0);  // the screen table's line (`IAM\\HScore`), not the Sneak's
    if (resume) resume();
    system_.invokeTimer(5, kDisplayOnlyCloseMs, inst);
  }
}

}  // namespace omikron::game
