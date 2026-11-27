#pragma once

#include "game/ui_objects.h"

namespace omikron::game {

// The "main menu" class family (`0x004e4108`): terminal `0x05` ("Term"), Fsim `0x0B`, morgue `0x13`, archives `0x12` and the
// three Surv screens `0x0F` to `0x11`, logic only. They share an eleven-row page (widget `0x004e3fe0`: three rows of three
// entries, then rows 9 and 10; `MoveMenuListSelection`), a DETAIL page (class `0x004e4170`, child of the first) and one
// validation, `HandleMenuEntryAction`, whose action depends on the screen table's "default value" (`instance + 4`):
//   0 Term     : choices 0-4 open the detail page; choice 3 sets `g_dwMenuTaskInitialized`, 4 sets `g_nMenuTaskFlag`.
//   1 Fsim     : choices 0-2 set state choice + 1 and arm closing in 4500 ms (timer 5).
//   2 Morg     : choices 0-4 set state choice + 1 (remembered in `DAT_0068a604` as the next visit's start), close in 2000 ms.
//   3 Arch     : choices 0-3 open the detail page; choice 2 sets state 1.
//   4, 5, 6 Surv : close in 2000 ms; the first choice of modes 4 and 6 sets state 1.
// The last row (10) is a close button (`RequestScreenClose`, state 3). The close (0x2000) and back (0x20) keys also close the
// screen (page flags `0x20000030`).
//
// The DETAIL page (`EnterMenuSubScreen`, exit `LeaveTerminalDetailPage`) focuses widget `0x004e40e8`, handled by
// `AdjustUiElementWidthOnInput` (0x42a9a0, in `ui::System`). On the FIRST call (key mask still 0x203f) it clears the mask and
// arms timer 6 for 500 ms, returning 0; while that timer runs `UpdateObjectInstance` does nothing (input frozen while the
// original shows the page text). Then up / down adjust the text display width (`g_nUiElementMaxWidth`, ±8) and validation
// examines the widget's only element (`0x004e4000`), whose child class is the main page: it goes back there, like the back key
// (exiting restores mask 0x203f). The close key closes the whole screen.
//
// Timers 5 and 6 both FREEZE `UpdateObjectInstance` (running flag `g_dwObjectUpdateFlags` for 5, `DAT_004c3f9c` for 6). Timer 5
// also closes the instance when it expires (`FUN_0042b7e0`); 6 only goes off (`ToggleTimerBlinkState`). Term and Fsim arm 6
// for 7000 ms on init (a wait message); since `UpdateObjectTimers` counts all time elapsed since its last pass with an instance,
// that timer is in practice already off on the first pass when the screen opens long after the previous one.
//
// The terminal is released by `SetGlobalScriptStateFromMenuFlags`, not `ReleaseObjectSlot`: the value returned to the script is
// 0 with nothing, 1 after choice 4, 2 after choice 3, 3 after both (variable 19 "Interface" of area 179 branches on 1, 2, 3).
class TerminalScreen {
 public:
  // `scriptStateValue`: `g_nGlobalScriptStateValue`, the value the screen returns to the script.
  TerminalScreen(ui::System& system, int& scriptStateValue);

  // Screen table "default value" (`instance + 4`) of a family screen; -1 if not in the family.
  static int modeOf(int screenId);
  // `Initialize*Screen`: resets the selection, arms timer 6 (Term, Fsim) and activates the instance (`ActivateObjectInstance`).
  void initialize(ui::Instance& inst, int screenId);
  // Screen table release function (`+0x1C`): `SetGlobalScriptStateFromMenuFlags` for Term, `ReleaseObjectSlot` (nothing here) otherwise.
  void release(const ui::Instance& inst);

  // `g_wMenuSelectionIndex`: the highlighted row.
  int selection() const;

 private:
  void bindHandlers();
  int moveSelection(ui::Instance& inst, int widgetIndex);  // `MoveMenuListSelection` @ 0x004af300
  int entryAction(ui::Instance& inst);                     // `HandleMenuEntryAction` @ 0x004af410

  ui::System& system_;
  int& scriptState_;
  int clsMain_ = -1, clsDetail_ = -1, wList_ = -1, elDetail_ = -1;
  bool menuTaskInitialized_ = false;  // `g_dwMenuTaskInitialized` @ 0x0068a600
  bool menuTaskFlag_ = false;         // `g_nMenuTaskFlag` @ 0x0068a5fc
  int lastMorgueChoice_ = 0;          // `DAT_0068a604`
};

}  // namespace omikron::game
