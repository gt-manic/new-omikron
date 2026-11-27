#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "game/ui_objects.h"
#include "game/ui_text.h"

namespace omikron::game::ui {

// Text providers (`element + 0x20`) that give an object's name: `CopyObjectDisplayName` (list rows of the Sneak, shops and
// Multiplan), and the screen-title providers built on it, with the scenario commands they issue (`GetObjectName` and
// `GetObjectField` of `ExecuteScenarOpcode` 0x4067d0, `GetVisibleObjectName` 0x40e540).

// Entry of the current object list (0x38 bytes: short description, then the `IAM\OBJECT` record header).
struct ObjectEntry {
  std::string shortDescription;  // +0x00, 0x20 bytes (`aShortDesc`)
  int16_t type = 0;              // +0x22 (`wType`)
  int16_t flags = 0;             // +0x24 (`wFlags`)
  int16_t quantity = 0;          // +0x2C (`wQuantity`)
  int16_t value = 0;             // +0x2A (`wValue`)
};

// What `GetObjectName`, `GetObjectField` and `GetVisibleObjectName` read outside the UI.
struct ObjectTextSource {
  int list = -1;   // `g_pCurrentObjectList` (0x4c0b64), -1: none
  int count = 0;   // `GetObjectListCount(list)`
  std::function<ObjectEntry(int index)> entry;                       
  std::function<int(int type)> ammo;                                  // `*(short *)(g_pActiveScenario + type * 2 + 0x100)`
  std::function<std::optional<std::string>(int rank)> visibleName;   // `GetVisibleObjectName`: none if no visible destination of that rank
};

// `ExecuteScenarCommand(GetObjectName)`: without a current list nothing is written (status 3); an index out of the list
// writes a null byte; otherwise the short description (at most 0x20 bytes), and for flag 0x20 "<name> - <n>": the ammo of
// inventory weapons (list 0, types 2 to 6, ammo >= 0) or the quantity of types 7 to 11. `buffer` is the provider's buffer.
void getObjectName(const ObjectTextSource& source, int index, std::string& buffer);
// `wValue` of the object; without a list or out of it, the index itself (the argument array is not written).
int getObjectFieldValue(const ObjectTextSource& source, int index);
// `ExecuteScenarCommand(GetObjectType)` `args[1]`: 3 without a current list; 4 for type 0xF (text), 5 for 0x10 (image),
// otherwise 2 (model). `index` -1: 0.
// Deviation: out of the list, the original leaves the field as is (stack value); 0 here.
int getObjectTypeCode(const ObjectTextSource& source, int index);
// `listIndex` = `element + 0x3c`, `flags30` = `element + 0x30` (flag 0x1000: name of the visible destination of that rank).
void copyObjectDisplayName(const ObjectTextSource& source, int listIndex, uint32_t flags30, std::string& buffer);

// Screen state read by the title providers.
struct ObjectTextScreen {
  const System* ui = nullptr;
  int cls = -1;                   // `instance + 0x1c`: current class (-1: none)
  int mode = 0;                   // `instance + 4`
  const TextObject* text = nullptr;
  bool messageArmed = false;      // `GetTimerSlot(0)->+0xc & 1`: a message is shown
  std::string message;            // `DAT_006a4ca0`: message text (`InitializeObjectEntry`)
  const ObjectTextSource* source = nullptr;
  std::function<int(int stat)> characterStat;  // `FetchCharacterStatValue`
};

// The current message.
std::string copyCurrentObjectEntryName(const ObjectTextScreen& screen);
// Sneak help line (element 0x4debc0): the message if any; else by the selected element: money (stat 4) or rings (stat 5)
// after the label, the label alone, section 1 (description) of Use / Combine / Examine, or the selected tab's label, with
// "(n / 18)" for the Identity tab (0x4de040).
std::string formatUiElementDisplayText(const ObjectTextScreen& screen);
// The message, else the selected shop tab's label (the object name the original also builds is never used).
std::string formatShopTitleText(const ObjectTextScreen& screen);
// "<label> <value>" of the selected shop object (half in a selling shop, `mode` 0).
std::string formatSelectedObjectValue(const ObjectTextScreen& screen, const UiElementView& element);
// Name of the selected object of the shop list (0x4e3640) / Multiplan list (0x4e5670).
std::string displaySelectedObjectName(const ObjectTextScreen& screen);
std::string copySelectedObjectName(const ObjectTextScreen& screen);
// `FormatAdviceRingsText`, advice rings line (element 0x4e2cf0): without advice, table line 5; with, the element's line
// (6: "{C}<line 6> <rings>", 8: "not enough rings"). `FormatAdviceCostText`: "{C}<element text> <cost>", empty without advice.
std::string formatAdviceRingsText(const TextObject* text, const UiElementView& element, int adviceCount, int rings);
std::string formatAdviceCostText(const TextObject* text, const UiElementView& element, int adviceCount, int cost);
// The message, else the selected Multiplan button's label.
std::string formatMultiplanTitleText(const ObjectTextScreen& screen);

}  // namespace omikron::game::ui
