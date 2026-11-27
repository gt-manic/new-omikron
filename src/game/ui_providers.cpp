#include "game/ui_providers.h"

#include <cstdio>

#include "core/orig_addr.h"
#include "game/save_slot_text.h"

namespace omikron::game::ui {

std::string formatSneakClockText(uint32_t clockTime, uint32_t gameTimeMilliseconds, int32_t unitsPerHour) {
  ORIG_ADDR(0x0049e090);  // FormatSneakClockText
  const int32_t offset = unitsPerHour != 0 ? static_cast<int32_t>(gameTimeMilliseconds) % unitsPerHour : 0;
  return formatSaveDate(static_cast<int32_t>(clockTime)) + " - " + formatSaveTime(offset, unitsPerHour);
}

std::string formatCharacterStatText(const std::string& label, int32_t stat) {
  ORIG_ADDR(0x004aef10);  // FormatCharacterStatText
  char value[16];
  std::snprintf(value, sizeof value, " %d", stat);
  return label + value;
}

// A timer is "running" when `GetTimerSlot(6/5)` + `FetchTimerSlotFlags(..., 1)` say so.
int menuEntryHelpLine(int mode, bool mainMenuClass, bool freezeTimerArmed, bool closeTimerArmed, int selectedListIndex) {
  ORIG_ADDR(0x004af5d0);  // GetMenuEntryHelpText
  if (freezeTimerArmed && mainMenuClass) {
    if (mode == 0) return 0xB;
    if (mode == 1) return 4;
  }
  if (closeTimerArmed && mode == 1) return 6;
  if (mainMenuClass) {
    static constexpr int kLines[7] = {0xC, 5, 6, 5, 1, 3, 2};
    return mode >= 0 && mode <= 6 ? kLines[mode] : -1;
  }
  return static_cast<int16_t>(selectedListIndex);
}

}  // namespace omikron::game::ui
