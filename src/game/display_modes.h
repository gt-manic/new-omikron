#pragma once

#include <utility>
#include <vector>

#include "game/options_screen.h"

namespace omikron::game {

// Resolutions for the options screen "Resolution" row, from the sizes the display offers (`SDL_GetFullscreenDisplayModes`).
// Keeps the filters of `EnumDisplayModeCallback` (0x43ae70): at least 640 x 480, no larger than the desktop, no other upper bound.
// Each size once (refresh rates ignored), smallest to largest (area, then width), no count limit. With no usable size, a list of
// common sizes.
std::vector<OptionsScreen::Host::DisplayMode> selectDisplayModes(const std::vector<std::pair<int, int>>& sizes, int desktopWidth, int desktopHeight);

}  // namespace omikron::game
