#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace omikron::game {

// Key names of the options screen (`GetKeyNameFromScanCode`, called by `RenderUiElementText` 0x493380 for binding rows):
// the `Runtime.exe` label for a (kind, code) pair (`tools/gen_key_name_table.py`). For the keyboard (kind 1), an empty or
// one-character label is replaced by the key the system maps to that code (`MapVirtualKeyA(code, MAPVK_VSC_TO_VK)`), then by the
// character of the current keyboard layout if it lists that code (six layouts: 9 English, 0x10 Italian, 0xA Spanish, 3 Catalan,
// 0xC French, 7 German; the id is `(HKL >> 16) & 0x3FF`). Both system calls are machine-dependent: see `KeyNameHost`.
struct KeyNameEntry {
  uint32_t code;
  uint32_t kind;  // 1 keyboard, 2 joypad, 3 mouse
  const char* label;
};
extern const KeyNameEntry kKeyNames[];
extern const size_t kKeyNameCount;

struct KeyboardLayoutEntry {
  uint32_t id;
  std::vector<std::pair<uint8_t, uint8_t>> pairs;  // (character, DirectInput code)
};
extern const KeyboardLayoutEntry kKeyboardLayouts[];
extern const size_t kKeyboardLayoutCount;

// What `GetKeyNameFromScanCode` asks the system.
struct KeyNameHost {
  int layout = 9;                                        // `(GetKeyboardLayout(0) >> 16) & 0x3FF` (9: English)
  std::function<int(uint32_t scanCode)> virtualKey;      // `MapVirtualKeyA(scanCode, MAPVK_VSC_TO_VK)`; unset: `usVirtualKey`
};

// `MapVirtualKeyA(code, MAPVK_VSC_TO_VK)` of a US layout for keys with a one-character label (0: unknown key).
// Deviation: the original asks Windows, which answers for the current layout.
int usVirtualKey(uint32_t scanCode);

// `GetKeyNameFromScanCode(kind, code, out)`: empty when the pair is not in the table (the original then leaves its zeroed buffer).
std::string keyNameFromScanCode(int kind, uint32_t code, const KeyNameHost& host);

}  // namespace omikron::game
