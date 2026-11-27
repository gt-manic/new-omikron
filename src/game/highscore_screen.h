#pragma once

#include <functional>

#include "game/sneak.h"
#include "game/ui_objects.h"

namespace omikron::game {

// High score screen (I2D screen `0x24` "HScore", `InitializeHighScoreScreen` 0x4ad9a0). The ranking itself is drawn by
// `drawSceneTimerPage` (`DrawSceneTimerPage` 0x4adad0) from `GameSettings::bestTimes`. Class `0x004e22f0` has one widget
// ("close") and a class handler: left / right cycle through the four ranking pages (the instance's default value,
// `instance + 4`, is the page). Close (0x2000), back (0x20) and validate close the screen; the value returned to the
// script stays -1.
//
// Two ways in: `ShowTagI2DBitmap 0x24` (page -1, so 0, keys active, player paused as for any screen), or opcode
// `InsertTagBestTimeAndShowScores` (0x8E), which inserts the score (`InsertSortedTagStat` 0x409370) then calls
// `LoadI2DBitmap(0x24, page, -1)`. Pages 1 to 3 are display-only: no keys (instance flag 8), the game resumes at once and
// the screen closes after 10 s (timer 5, which also freezes `UpdateObjectInstance`).
// Screen table flag `0x100000` closes it as soon as another screen loads (`ProcessPoolSlot`).
class HighScoreScreen {
 public:
  HighScoreScreen(ui::System& system, Sneak::Host& host);

  // `inst.mode` is the requested page (-1: 0). `resume`: `ResumeGame(g_pPlayerPerso)` if the game is paused.
  // `arg`: the third argument of `LoadI2DBitmap`.
  void initialize(ui::Instance& inst, int arg, const std::function<void()>& resume);

 private:
  int input(ui::Instance& inst);  // `HandleHighScoreScreenInput` @ 0x004ada80

  ui::System& system_;
  Sneak::Host& host_;
  int cls_ = -1;
};

}  // namespace omikron::game
