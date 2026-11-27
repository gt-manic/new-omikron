#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "game/text_layout.h"
#include "render/ui_command_list.h"

namespace omikron::game {

// Text menu (`g_nTextMenuActive`): a dialogue line or its list of choices, at the bottom of the screen. Written by
// `UpdateTextMenu` (0x46a200, see game/dialogue), read every frame by `DrawTextMenuPanel`. Originals: `g_nTextMenuBaseY`
// (0x6a52c4), `g_nTextMenuSelectedItem` (0x6a52c0, the line's scroll), `g_nTextMenuLineHeight` (0x53ae24, max scroll),
// `g_dwTextMenuDisplayState` (0x6a50e8: bit 1 up arrow, bit 2 down arrow), `g_dwTextMenuItemCount` (0x907944) and
// `g_abTextMenuEntries` (0x907960, 0x1D-byte stride).
struct TextMenuItem {
  bool selected = false;  // +0, entry under the cursor
  uint32_t color = 0;     // +1, 0xRRGGBB: white when chosen, gray 0x808080 otherwise, 0x8080C0 for the follow-up line
  std::string text;       // +5, string pointer
  int x = 0, y = 0;       // +9, +0xD
  int w = 0, h = 0;       // +0x11, +0x15
};

// `PTR_DAT_004c71a8`: panel background color, which also selects the blend mode. Line: subtractive; choices: alpha.
constexpr uint32_t kTextMenuPaletteLine = 0x808080;
constexpr uint32_t kTextMenuPaletteChoices = 0x80002040;

struct TextMenu {
  bool active = false;
  int baseY = 0;
  int selectedItem = 0;
  int lineHeight = 0;
  uint32_t displayState = 0;
  uint32_t palette = 0;
  std::vector<TextMenuItem> items;
};

// Device caps `DrawTextMenuPanel` checks (`GetD3DAdditiveBlendSupported`, `GetD3DSubtractiveBlendSupported`, `GetD3DAlphaBlendSupported`).
struct TextMenuBlend {
  bool additive = true;
  bool subtractive = true;
  bool alpha = true;
};

// Called by `RenderGameFrame` with 0, `baseY`, `selectedItem`, screen height - 1, `displayState` while the menu is active and
// the game not paused. Background: priority-10 quad from (0x12, top - 8) to (width - 0x12, height - 0x12), top = baseY - 0x20
// for choices, - 4 for a line. Entries in font `D`, vertical offset = `selected`, stacked by their laid-out height. Arrows
// (displayState bits 1 and 2): priority-11 triangles whose alpha follows real-time milliseconds (`GetElapsedTime() % 1000`).
void drawTextMenuPanel(const TextMenu& menu, int x, int baseY, int selected, int bottom, uint8_t displayState, uint32_t elapsedMs, const TextLayoutHost& host, render::Ui2dList& list,
                       const TextMenuBlend& blend = {});

}  // namespace omikron::game
