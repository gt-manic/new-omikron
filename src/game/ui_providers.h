#pragma once

#include <cstdint>
#include <string>

namespace omikron::game::ui {

// Element text providers (`element + 0x20`, called by `DrawUiElement` when the element has no static string) whose
// state lives entirely in the engine.

// `FormatSneakClockText`: "<date> - <time>" (format "%s - %s") from `g_dwGameClockTime` and
// `g_dwGameTimeMilliseconds % g_dwGameTimeUnitsPerHour`.
std::string formatSneakClockText(uint32_t clockTime, uint32_t gameTimeMilliseconds, int32_t unitsPerHour);
// `FormatCharacterStatText`: "<label> <n>" (format "%s %d"); `stat` is `FetchCharacterStatValue(4)`.
std::string formatCharacterStatText(const std::string& label, int32_t stat);

// `GetMenuEntryHelpText` (0x4af5d0): string table line shown by the help element (-1: the original writes nothing).
// In the main-menu class (0x4e4108): timer 6 running gives line 0xB for mode 0, 4 for mode 1; timer 5 with mode 1 gives
// line 6; otherwise modes 0 to 6 give lines 0xC, 5, 6, 5, 1, 3, 2. Other classes: the 16-bit `+0x3c` of the selected
// entry of list 0x4e3fe0.
int menuEntryHelpLine(int mode, bool mainMenuClass, bool freezeTimerArmed, bool closeTimerArmed, int selectedListIndex);

}  // namespace omikron::game::ui
