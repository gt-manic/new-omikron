#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace omikron::game {

// Save list text of the start menu (I2D screen 0x1D) and the save screen (0x1E). Golden data: `tools/gen_save_text_golden.py`.

// `FormatSaveDateString` (0x41e690): Omikron calendar day counter (13 months of 41 days, year 7216 at day 0) as "day month year".
// Divisions are signed C divisions.
std::string formatSaveDate(int32_t counter);
// `FormatSaveTimeString` (0x41e6e0): "h:mm:ss". Units come from `g_dwGameTimeUnitsPerHour`
// (`SetGameTimeMilliseconds` 0x41e770: /21, /15, /33).
std::string formatSaveTime(int32_t counter, int32_t unitsPerHour);

// Slot table entry (`DAT_0069bdc0`, 0x48 bytes: name +0x00, date +0x20, time +0x24, label +0x28 copied from file slot +0x6c).
struct SaveSlotDetails {
  int32_t date = 0;
  int32_t time = 0;
  std::string label;  // at most 32 characters
};

// What the list reads outside the element.
struct SlotListView {
  int screen = 0;                    // `*instance`: screen id (0x1D or 0x1E)
  bool overwritePage = false;        // `instance->class == 0x004cf3b8`: overwrite confirmation page
  int selected = -1;                 // `g_nAnimationClassId` (0x4cebac): selected index (-1: list header)
  int sameCount = 0;                 // `INT_00657968`: number of saves with the current name
  std::string currentName;           // `DAT_00657970`
  std::string typedName;             // `INT_0069bda0`: typed name
  char padding = 0;                  // `DAT_00657998`: byte shown past the end (never written: 0)
  int32_t unitsPerHour = 3600000;    // `g_dwGameTimeUnitsPerHour`
  // `GetTextLineByIndex(instance, buffer, line, -1)`: line of the screen string table.
  std::function<std::string(int line)> textLine;
  // `FindNthSaveSlotByName` (0x408d20): `n`-th slot with this name, or null.
  std::function<const SaveSlotDetails*(const std::string& name, int n)> nthSlot;
};

// `FormatUiListEntryText` (0x47bcb0): header "<line> : <name>" for -1 (lines 0xc / 0xe), line 0xf for the free slot after the
// saves of that name, `padding` beyond, else "LABEL - date - time". On other screens the original header reads an
// uninitialized buffer (empty here).
std::string formatUiListEntryText(const SlotListView& view);
// `FormatSaveSlotListText` (0x47bc30): the typed name on the overwrite page of screen 0x1D, else the selected entry, as `" text "`.
std::string formatSaveSlotListText(const SlotListView& view);

}  // namespace omikron::game
