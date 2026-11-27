#pragma once

#include "game/sneak.h"
#include "game/ui_objects.h"

namespace omikron::game {

// The Multiplan (I2D screen `0x02`, "Multip"; task `InitializeMultiplanScreen`, 0x4b01f0), logic only: the chest where the
// player stores inventory objects (object list 1, 256 slots). Four buttons (a vertical widget) and a scrolling nine-row list
// showing the list chosen by the button; three classes: main page `0x004e5930`, object examine `0x004e5998`, delete
// confirmation `0x004e5a00`.
//
//   button 0, "Transfer to Multiplan" (text 1 of `IAM\Multip`, `SelectMultiplanStoreObjects`): lists the INVENTORY (list 0);
//            validating a row sends it to the chest (`MoveObjectBetweenLists` kind 7);
//   button 1, "Transfer to Sneak" (text 0, `SelectMultiplanTransferToSneak`): lists the CHEST (list 1); validating a row
//            returns it to the inventory (kind 8);
//   button 2 (`ActivateMultiplanExamineButton`): lists the chest; validating a row opens the examine page
//            (`LoadObjectIntoScene(object, 4)`);
//   button 3 (`ActivateMultiplanDeleteButton`): lists the chest (rows of unmovable objects grayed); validating a row opens
//            the confirmation ("Yes": kind 6).
// Up / down change button (and the shown list, reset to its first row); left / right move focus between buttons and a
// non-empty list (`HandleMultiplanScreenInput`). A transferred or deleted row redraws the list; when it empties, focus returns
// to the buttons. The screen closes on the main page's "close" (0x2000) and "back" (0x20) keys, via `DestroyScenarObjectSlot`
// (0x4b02d0: `ClearActiveObjectSlot` then `ReleaseObjectSlot`).
//
// The examine and delete pages have the main page as parent ("back"). Examine freezes 500 ms on its first call
// (`AdjustUiElementWidthOnInput`, see `ui::System`); leaving it restores the menu key mask (`HideScenarObjectPreview`).
class MultiplanScreen {
 public:
  MultiplanScreen(ui::System& system, Sneak::Host& host);

  // `InitializeMultiplanScreen`: main page, button 0, list 0 (inventory); activates the instance.
  void initialize(ui::Instance& inst);

  // For tests: the shown list (`INT_0068a610`) and its object count.
  int list() const { return list_; }
  int total() const;

 private:
  void bindHandlers();
  void showList(int list);                                      // shown object list and its display flags
  int selectInventory(ui::Instance& inst);                      // `SelectMultiplanStoreObjects` (0x4b0760)
  int selectChest(ui::Instance& inst);                          // `SelectMultiplanTransferToSneak` (0x4b07e0)
  int focusList(ui::Instance& inst);                            // `ActivateMultiplanExamineButton`, `ActivateMultiplanDeleteButton`
  int rowActivation(ui::Instance& inst, int elementIndex);      // `ActivateMultiplanObjectRow` (0x4b05c0)
  int confirmDelete(ui::Instance& inst);                        // `ConfirmMultiplanDeleteObject` (0x4b08c0)
  int buttonsInput(ui::Instance& inst, int widgetIndex);        // `HandleMultiplanMenuListInput` (0x4b09a0)
  int screenInput(ui::Instance& inst, int clsIndex);            // `HandleMultiplanScreenInput` (0x4b0b00)
  void afterTransfer();                                         // redraws the list; if empty, focus returns to the buttons

  ui::System& system_;
  Sneak::Host& host_;
  int clsMain_ = -1, clsExamine_ = -1, clsDelete_ = -1;
  int wButtons_ = -1, wList_ = -1, wListBar_ = -1;
  int elInventory_ = -1, elDelete_ = -1, elExamined_ = -1, elFirstRow_ = -1;
  int list_ = 0;  // `INT_0068a610`: 0 inventory, 1 chest
};

}  // namespace omikron::game
