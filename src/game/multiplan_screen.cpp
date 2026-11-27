#include "game/multiplan_screen.h"

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

constexpr uint32_t kClsMain = 0x004e5930, kClsExamine = 0x004e5998, kClsDelete = 0x004e5a00;
constexpr uint32_t kWButtons = 0x004e53a0, kWList = 0x004e5670, kWListBar = 0x004e5910;
constexpr uint32_t kElInventory = 0x004e5270, kElDelete = 0x004e5348, kElExamined = 0x004e57e0, kElFirstRow = 0x004e53c0;
enum Fn : uint32_t {
  kSelectInventory = 0x004b0760, kSelectChest = 0x004b07e0, kExamineButton = 0x004b0860, kDeleteButton = 0x004b0890, kRow = 0x004b05c0, kConfirmDelete = 0x004b08c0,
  kBackToMain = 0x004b0980, kButtonsInput = 0x004b09a0, kScreenInput = 0x004b0b00, kShowPreview = 0x004b0510, kHidePreview = 0x004b0570,
};
constexpr uint32_t kKeyLeft = 0x1, kKeyRight = 0x2, kKeyUp = 0x4, kKeyDown = 0x8;
constexpr uint32_t kGroup20 = 0x20000004;  // "disabled" (widget)
constexpr uint32_t kListNotMovableGray = 0x20008000, kListStorableCheck = 0x20010000, kListArrows = 0x40300000;
constexpr int kKindDelete = 6, kKindToChest = 7, kKindToInventory = 8;
constexpr int kObjectPreviewZone = 4;  // `LoadObjectIntoScene(object, 4)`

}  // namespace

MultiplanScreen::MultiplanScreen(ui::System& system, Sneak::Host& host) : system_(system), host_(host) { bindHandlers(); }

int MultiplanScreen::total() const { return system_.widget(wList_).total; }

void MultiplanScreen::bindHandlers() {
  clsMain_ = system_.classAt(kClsMain);
  clsExamine_ = system_.classAt(kClsExamine);
  clsDelete_ = system_.classAt(kClsDelete);
  wButtons_ = system_.widgetAt(kWButtons);
  wList_ = system_.widgetAt(kWList);
  wListBar_ = system_.widgetAt(kWListBar);
  elInventory_ = system_.elementAt(kElInventory);
  elDelete_ = system_.elementAt(kElDelete);
  elExamined_ = system_.elementAt(kElExamined);
  elFirstRow_ = system_.elementAt(kElFirstRow);
  ui::System& u = system_;
  u.bind(kSelectInventory, [this](ui::Instance& i, int) { return selectInventory(i); });
  u.bind(kSelectChest, [this](ui::Instance& i, int) { return selectChest(i); });
  u.bind(kExamineButton, [this](ui::Instance& i, int) { return focusList(i); });
  u.bind(kDeleteButton, [this](ui::Instance& i, int) { return focusList(i); });
  u.bind(kRow, [this](ui::Instance& i, int e) { return rowActivation(i, e); });
  u.bind(kConfirmDelete, [this](ui::Instance& i, int) { return confirmDelete(i); });
  u.bind(kBackToMain, [this](ui::Instance& i, int) {
    ORIG_ADDR(0x004b0980);  // EnterScenarObjectScreen
    system_.switchClass(i, clsMain_);
    return 1;
  });
  u.bind(kButtonsInput, [this](ui::Instance& i, int w) { return buttonsInput(i, w); });
  u.bind(kScreenInput, [this](ui::Instance& i, int c) { return screenInput(i, c); });
  u.bind(kShowPreview, [this](ui::Instance& i, int) {
    ORIG_ADDR(0x004b0510);  // ShowScenarObjectPreview
    system_.elementMaxWidth = 0;
    system_.setObjectSecondaryFlags(wButtons_, kGroup20, true);
    if (const int selected = system_.selectedElement(wList_); selected >= 0) {  // type 5: row object's image (`LoadScenarObjectImage`)
      const int object = system_.element(selected).listIndex;
      if (host_.objectTypeCode(object) == 5) host_.loadScenarObjectImage(object);
    }
    i.silent = true;  // `SetInstanceRenderFlags(instance, 0x20002000, 1)`: text scrolling is silent
    return 0;
  });
  u.bind(kHidePreview, [this](ui::Instance& i, int) {
    ORIG_ADDR(0x004b0570);  // HideScenarObjectPreview
    system_.setObjectSecondaryFlags(wButtons_, kGroup20, false);
    host_.freeScenarObjectImage();
    system_.setInputButtons(true);
    i.silent = false;  // `SetInstanceRenderFlags(instance, 0x20002000, 0)`
    return 0;
  });
}

// Main page, focus on buttons, button 0, first list row empty (`-1`), list 0 (inventory) with type-1 object rows grayed
// (flag 0x10000), then activates the instance.
void MultiplanScreen::initialize(ui::Instance& inst) {
  ORIG_ADDR(0x004b01f0);  // InitializeMultiplanScreen
  inst.cls = clsMain_;
  system_.cls(clsMain_).current = 0;
  system_.widget(wButtons_).index = 0;
  system_.widget(wList_).index = 0;
  system_.element(elFirstRow_).listIndex = -1;
  // List and bar take the chosen button's color (`SetObjectListColor` with element bytes `+8..+0xA`).
  system_.copyListColor(wList_, elInventory_);
  system_.copyListColor(wListBar_, elInventory_);
  list_ = 0;
  system_.setObjectSecondaryFlags(wList_, kListNotMovableGray, false);
  system_.setObjectSecondaryFlags(wList_, kListStorableCheck, true);
  system_.applyObjectListSelectionRender(wList_, 0, list_);
  system_.applyObjectFlagsToList(wList_, kListArrows, false);
  system_.activate(inst);
}

// Widget flags: 0x8000 grays unmovable objects (delete), 0x10000 objects that cannot be stored (type 1, transfer to chest).
void MultiplanScreen::showList(int list) {
  list_ = list;
  system_.setObjectSecondaryFlags(wList_, kListNotMovableGray, false);
  system_.setObjectSecondaryFlags(wList_, kListStorableCheck, list == 0);
}

// The "Transfer to Multiplan" button (text 1). Main page only: shows the inventory, then focuses the list if it has objects.
int MultiplanScreen::selectInventory(ui::Instance& inst) {
  ORIG_ADDR(0x004b0760);  // SelectMultiplanStoreObjects
  if (inst.cls != clsMain_) return 0;
  if (list_ != 0) {
    showList(0);
    system_.applyObjectListSelectionRender(wList_, 0, list_);
  }
  if (total() > 0) {
    system_.cls(inst.cls).current = 1;
    return 1;
  }
  return 0;
}

// The "Transfer to Sneak" button (text 0): like button 0, for the chest (list 1).
int MultiplanScreen::selectChest(ui::Instance& inst) {
  ORIG_ADDR(0x004b07e0);  // SelectMultiplanTransferToSneak
  if (inst.cls != clsMain_) return 0;
  if (list_ != 1) {
    showList(1);
    system_.applyObjectListSelectionRender(wList_, 0, list_);
  }
  if (total() > 0) {
    system_.cls(inst.cls).current = 1;
    return 1;
  }
  return 0;
}

// Also `ActivateMultiplanDeleteButton` (0x4b0890), same code: focuses the list if it has objects.
int MultiplanScreen::focusList(ui::Instance& inst) {
  ORIG_ADDR(0x004b0860);  // ActivateMultiplanExamineButton
  if (inst.cls == clsMain_ && total() > 0) {
    system_.cls(clsMain_).current = 1;
    return 1;
  }
  return 0;
}

// After a successful transfer or delete; an empty list returns the main page's focus to the buttons (`_DAT_004e5948` = 0).
void MultiplanScreen::afterTransfer() {
  system_.applyObjectListSelectionRender(wList_, -1, -1);
  if (total() == 0) system_.cls(clsMain_).current = 0;
}

// By chosen button: 0 moves the row from inventory to chest (kind 7), 1 from chest to inventory (kind 8), showing message 8
// "Object Transferred!" on success, else 7 "Transfer not authorized!!" (chest full / type-1 object) or 6 "Transfer impossible:
// Sneak full!!" (inventory full); 2 examines the row (`LoadObjectIntoScene`); 3 opens the delete confirmation.
// Returns 1 when the page changes.
int MultiplanScreen::rowActivation(ui::Instance& inst, int elementIndex) {
  ORIG_ADDR(0x004b05c0);  // ActivateMultiplanObjectRow
  const int row = system_.element(elementIndex).listIndex;
  switch (system_.widget(wButtons_).index) {
    case 0:
    case 1: {
      if (row == -1) return 0;
      const bool toChest = system_.widget(wButtons_).index == 0;
      const ui::Host::Reply r = host_.moveObjectBetweenLists(row, toChest ? kKindToChest : kKindToInventory);
      if (r.status == 1) {
        afterTransfer();
        host_.message(8);
      } else {
        host_.message(toChest ? 7 : 6);
      }
      return 0;
    }
    case 2:
      if (row == -1) return 0;
      system_.element(elExamined_).listIndex = row;
      system_.switchClass(inst, clsExamine_);
      host_.loadObjectIntoScene(row, kObjectPreviewZone);
      return 1;
    case 3:
      system_.switchClass(inst, clsDelete_);
      return 1;
    default:
      return 0;
  }
}

// "Yes": only chest rows can be deleted (else message 4); the selected row goes (kind 6) and the list is redrawn; a refusal
// (unmovable object) shows message 4. Always returns to the main page.
int MultiplanScreen::confirmDelete(ui::Instance& inst) {
  ORIG_ADDR(0x004b08c0);  // ConfirmMultiplanDeleteObject
  const int row = system_.element(system_.selectedElement(wList_)).listIndex;
  if (list_ == 1) {
    if (row != -1) {
      if (host_.moveObjectBetweenLists(row, kKindDelete).status == 1) afterTransfer();
      else host_.message(4);
    }
  } else {
    host_.message(4);
  }
  system_.switchClass(inst, clsMain_);
  return 0;
}

// Button handler: up / down change button (`MoveMenuElementSelection`); on change, the list follows the button (0: inventory;
// 1-3: chest, unmovable rows grayed for delete), returns to its first row and is redrawn.
int MultiplanScreen::buttonsInput(ui::Instance& inst, int widgetIndex) {
  ORIG_ADDR(0x004b09a0);  // HandleMultiplanMenuListInput
  if (system_.moveMenuElementSelection(inst, widgetIndex, kKeyUp, kKeyDown) != 1) return 0;
  const int selected = system_.selectedElement(wButtons_);
  system_.copyListColor(wList_, selected);  // color of the reached button
  system_.copyListColor(wListBar_, selected);
  system_.applyObjectFlagsToList(wList_, kListArrows, false);
  if (selected == elInventory_) {
    list_ = 0;
    system_.setObjectSecondaryFlags(wList_, kListNotMovableGray, false);
    system_.setObjectSecondaryFlags(wList_, kListStorableCheck, true);
  } else {
    list_ = 1;
    const bool deleting = selected == elDelete_;
    system_.setObjectSecondaryFlags(wList_, kListNotMovableGray, deleting);
    system_.setObjectSecondaryFlags(wList_, kListStorableCheck, false);
  }
  system_.applyObjectListSelectionRender(wList_, 0, list_);
  return 1;
}

// Main page handler: left or right moves focus from buttons to a non-empty list, and from the list back to buttons.
int MultiplanScreen::screenInput(ui::Instance& inst, int clsIndex) {
  ORIG_ADDR(0x004b0b00);  // HandleMultiplanScreenInput
  if ((inst.keys & (kKeyLeft | kKeyRight)) == 0) return 0;
  ui::Class& c = system_.cls(clsIndex);
  if (c.current < 0 || c.widgets.empty()) return 0;
  const int focused = c.widgets[static_cast<size_t>(c.current)];
  if (focused == wButtons_) {
    if (total() != 0) {
      c.current = 1;
      return 1;
    }
  } else if (focused == wList_) {
    c.current = 0;
    return 1;
  }
  return 0;
}

}  // namespace omikron::game
