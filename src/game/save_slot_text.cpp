#include "game/save_slot_text.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

// Calendar: `DAT_004c2c14` = 41 days per month, `DAT_004c2c18` = 13 months, names at 0x4c2bd8, first year 0x1C30.
// Time divisors: `INT_004c2c1c` = 21, `INT_004c2c20` = 15, `INT_004c2c24` = 33.
constexpr int32_t kDaysPerMonth = 41, kMonthsPerYear = 13, kFirstYear = 0x1C30;
constexpr int32_t kUnitDivisors[3] = {21, 15, 33};
const char* const kMonthNames[kMonthsPerYear] = {"Aqed", "Nadim", "Andar", "Xenep", "Nevod", "Ganevat", "Osmydep", "Qomivo", "Taznevet", "Ustanevat", "Nivat", "Mozkanep", "Primevat"};

std::string printf2(const char* format, const std::string& a, const std::string& b) {
  std::string out(a.size() + b.size() + 16, '\0');
  const int n = std::snprintf(out.data(), out.size(), format, a.c_str(), b.c_str());
  out.resize(static_cast<size_t>(n));
  return out;
}

}  // namespace

std::string formatSaveDate(int32_t counter) {
  ORIG_ADDR(0x0041e690);  // FormatSaveDateString
  const int32_t days = counter / kDaysPerMonth;
  const int32_t month = days % kMonthsPerYear;
  char buffer[96];
  std::snprintf(buffer, sizeof buffer, "%d %s %d", counter % kDaysPerMonth + 1, kMonthNames[month < 0 ? month + kMonthsPerYear : month], days / kMonthsPerYear + kFirstYear);
  return buffer;
}

// A, B, C are `DAT_004e7e98`, `DAT_004e7e90`, `DAT_004e7e94`; they stay zero until `SetGameTimeMilliseconds` runs.
// Deviation: the original then divides by zero; we return "0:00:00".
std::string formatSaveTime(int32_t counter, int32_t unitsPerHour) {
  ORIG_ADDR(0x0041e6e0);  // FormatSaveTimeString
  const int32_t a = unitsPerHour / kUnitDivisors[0];
  const int32_t b = a / kUnitDivisors[1];
  const int32_t c = b / kUnitDivisors[2];
  if (a == 0 || b == 0 || c == 0) return "0:00:00";
  const int32_t hours = counter / a;
  const int32_t rest = counter - hours * a;
  const int32_t minutes = rest / b;
  const int32_t seconds = (rest - minutes * b) / c;
  char buffer[48];
  std::snprintf(buffer, sizeof buffer, "%d:%02d:%02d", hours, minutes, seconds);
  return buffer;
}

std::string formatUiListEntryText(const SlotListView& v) {
  ORIG_ADDR(0x0047bcb0);  // FormatUiListEntryText
  if (v.selected == -1) {
    std::string header;  // uninitialized local buffer in the original
    if (v.screen == 0x1D) header = v.textLine ? v.textLine(0xC) : std::string();
    else if (v.screen == 0x1E) header = v.textLine ? v.textLine(0xE) : std::string();
    return printf2("%s : %s", header, v.currentName);
  }
  if (v.selected == v.sameCount) return v.textLine ? v.textLine(0xF) : std::string();
  if (v.selected >= v.sameCount) return v.padding != 0 ? std::string(1, v.padding) : std::string();
  const SaveSlotDetails* slot = v.nthSlot ? v.nthSlot(v.currentName, v.selected) : nullptr;
  if (slot == nullptr) return {};  // Deviation: the original reads address 0x28 here.
  std::string label = slot->label.substr(0, 0x20);
  for (char& ch : label) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));  // `_strupr`
  std::string out = label + " - " + formatSaveDate(slot->date) + " - " + formatSaveTime(slot->time, v.unitsPerHour);
  return out;
}

// Formats at 0x4cf5c8 / 0x4cf5d0 are `"\" %s \""`. The original text is capped by the 0x80 buffer of `FormatUiListEntryText`.
std::string formatSaveSlotListText(const SlotListView& v) {
  ORIG_ADDR(0x0047bc30);  // FormatSaveSlotListText
  if (v.screen == 0x1D && v.overwritePage) return "\" " + v.typedName + " \"";
  return "\" " + formatUiListEntryText(v) + " \"";
}

}  // namespace omikron::game
