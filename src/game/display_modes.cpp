#include "game/display_modes.h"

#include <algorithm>

#include "core/orig_addr.h"

namespace omikron::game {

// Only the size filters of the original; the depth is that of current displays (32 bits).
std::vector<OptionsScreen::Host::DisplayMode> selectDisplayModes(const std::vector<std::pair<int, int>>& sizes, int desktopWidth, int desktopHeight) {
  ORIG_ADDR(0x0043ae70);  // EnumDisplayModeCallback
  constexpr int kMinWidth = 640, kMinHeight = 480;
  static const std::vector<std::pair<int, int>> kUsual = {{640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1280, 960}, {1600, 900}, {1920, 1080}};
  const auto usable = [&](const std::pair<int, int>& s) {
    if (s.first < kMinWidth || s.second < kMinHeight) return false;
    return desktopWidth <= 0 || desktopHeight <= 0 || (s.first <= desktopWidth && s.second <= desktopHeight);
  };
  std::vector<std::pair<int, int>> kept;
  for (const auto& s : sizes) {
    if (usable(s) && std::find(kept.begin(), kept.end(), s) == kept.end()) kept.push_back(s);
  }
  if (kept.empty()) {
    for (const auto& s : kUsual) {
      if (usable(s)) kept.push_back(s);
    }
  }
  std::sort(kept.begin(), kept.end(), [](const auto& a, const auto& b) { return a.first * a.second != b.first * b.second ? a.first * a.second < b.first * b.second : a.first < b.first; });
  std::vector<OptionsScreen::Host::DisplayMode> modes;
  for (const auto& s : kept) modes.push_back({s.first, s.second, 32});
  return modes;
}

}  // namespace omikron::game
