#include "game/key_names.h"

#include <cstring>

#include "core/orig_addr.h"

namespace omikron::game {

int usVirtualKey(uint32_t scanCode) {
  static constexpr char kTopRow[] = "QWERTYUIOP", kHomeRow[] = "ASDFGHJKL", kBottomRow[] = "ZXCVBNM";
  if (scanCode >= 2 && scanCode <= 10) return '1' + static_cast<int>(scanCode - 2);
  if (scanCode == 11) return '0';
  if (scanCode >= 16 && scanCode <= 25) return kTopRow[scanCode - 16];
  if (scanCode >= 30 && scanCode <= 38) return kHomeRow[scanCode - 30];
  if (scanCode >= 44 && scanCode <= 50) return kBottomRow[scanCode - 44];
  switch (scanCode) {
    case 12: return 0xBD;  // VK_OEM_MINUS
    case 13: return 0xBB;  // VK_OEM_PLUS
    case 26: return 0xDB;  // VK_OEM_4
    case 27: return 0xDD;  // VK_OEM_6
    case 51: return 0xBC;  // VK_OEM_COMMA
    case 53: return 0xBF;  // VK_OEM_2
    case 55: return 0x6A;  // VK_MULTIPLY
    case 74: return 0x6D;  // VK_SUBTRACT
    case 78: return 0x6B;  // VK_ADD
    case 83: return 0x6E;  // VK_DECIMAL
    case 86: return 0xE2;  // VK_OEM_102
    default: return 0;
  }
}

// For the keyboard, a label under two bytes becomes the low byte of the virtual key (empty if it is zero); then the first layout
// whose id matches the current keyboard AND lists the code gives its character.
std::string keyNameFromScanCode(int kind, uint32_t code, const KeyNameHost& host) {
  ORIG_ADDR(0x00490bb0);  // GetKeyNameFromScanCode
  size_t found = kKeyNameCount;
  for (size_t i = 0; i < kKeyNameCount; ++i) {
    if (kKeyNames[i].code == code && static_cast<int>(kKeyNames[i].kind) == kind) {
      found = i;
      break;
    }
  }
  if (found == kKeyNameCount) {
    // Deviation: joypad triggers, buttons 10 and 11 (`game/joystick`), are missing from the original table.
    if (kind == 2 && code == 0x3A) return "JoyPad LT";
    if (kind == 2 && code == 0x3B) return "JoyPad RT";
    return {};
  }
  std::string name = kKeyNames[found].label;
  if (kind != 1) return name;
  if (name.size() < 2) {
    const int vk = host.virtualKey ? host.virtualKey(code) : usVirtualKey(code);
    name.assign(1, static_cast<char>(vk & 0xFF));
    if (name[0] == '\0') name.clear();
  }
  for (size_t i = 0; i < kKeyboardLayoutCount; ++i) {
    if (static_cast<int>(kKeyboardLayouts[i].id) != host.layout) continue;
    for (const auto& [ch, scan] : kKeyboardLayouts[i].pairs) {
      if (static_cast<int>(static_cast<int8_t>(scan)) == static_cast<int>(code)) return std::string(1, static_cast<char>(ch));
    }
  }
  return name;
}

}  // namespace omikron::game
