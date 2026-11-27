#pragma once

#include "game/ui_objects.h"

namespace omikron::game {

// The three combination-lock I2D screens, without the drawing: 0x0C Gandhar (`InitializeGandharDoorScreen`), 0x0D Den
// (`InitializeDenScreen`) and 0x0E Xachen (`InitializeXachenScreen`). Each has a one-widget class (Xachen: two), flags
// 0x20000030 (the "close" 0x2000 and "back" 0x20 keys close without a choice: the value stays as before, -1 when a script opened
// the screen), and ends by returning 1 to the script; timer 5 then freezes and closes the screen.
//
//   Xachen:  four symbol dials (1 to 14); left / right change dial, validate advances the dial through the 14-symbol cycle.
//            Dials start at 1, 2, 3, 4; at (10, 14, 7, 9): value 1, close in 4000 ms.
//   Den:     four digits 0 to 9; left / right change digit (0 to 3, no wrap), up decrements (0 -> 9), down increments (9 -> 0).
//            Checked every frame; 7, 2, 1, 3: value 1, close in 2000 ms. The digit index is NOT reset on opening.
//   Gandhar: a 6 x 6 grid, a cursor (no wrap) and four pawns placed by validate. Target cells (row, column) are (0, 5), (1, 3),
//            (4, 2), (5, 4); the fourth pawn, right or wrong, closes in 1500 ms, and if all four cells are taken (the same cell
//            twice counts once but uses a pawn): value 1, close in 4000 ms.
class CombinationLocks {
 public:
  CombinationLocks(ui::System& system, int& scriptStateValue);

  static bool handles(int screenId) { return screenId == 0x0C || screenId == 0x0D || screenId == 0x0E; }
  // `Initialize*Screen`: resets the lock and activates the instance (`ActivateObjectInstance`).
  void initialize(ui::Instance& inst, int screenId);

  // For tests: Xachen dial symbol, Den digit, Gandhar cursor (row, column) and placed pawns / occupied cells.
  int dial(int index) const;
  int digit(int index) const;
  int cursorRow() const;
  int cursorColumn() const;
  int placed() const { return placed_; }
  int occupied() const { return occupied_; }

 private:
  void bindHandlers();
  int rotateDial(ui::Instance& inst, int elementIndex);   // `RotateCombinationDial`
  int denInput(ui::Instance& inst, int widgetIndex);      // `HandleDenCodeInput`
  int moveCursor(ui::Instance& inst, int widgetIndex);    // `MoveCombinationCursor`
  int placeSymbol(ui::Instance& inst, int elementIndex);  // `PlaceCombinationSymbol`
  void showSymbol(int dial, int symbol);                  // `SetDialSymbol`
  void showResultMarkers();                               // `ShowCombinationResultMarkers`

  ui::System& system_;
  int& scriptState_;
  int clsXachen_ = -1, clsDen_ = -1, clsGandhar_ = -1;
  int wXachen_ = -1, wDen_ = -1, wGandhar_ = -1;
  int dialElement_[4] = {-1, -1, -1, -1};     // shown symbols (`+0x3C` is the symbol)
  int selectorElement_[4] = {-1, -1, -1, -1}; // selectors (activation callback `RotateCombinationDial`)
  int digitElement_[4] = {-1, -1, -1, -1};    // Den digits (`+0x3C` is the digit)
  int pawnElement_[4] = {-1, -1, -1, -1};     // Gandhar pawns
  int arrowElement_[2] = {-1, -1};            // the two Den arrows
  int placed_ = 0;                            // `DAT_0068a608`: placed pawns
  int occupied_ = 0;                          // `DAT_0068a60c`: mask of occupied target cells
};

}  // namespace omikron::game
