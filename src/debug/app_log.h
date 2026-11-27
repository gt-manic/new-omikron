#pragma once

#include <filesystem>
#include <string_view>

namespace omikron::debug {

// User preferences folder (`SDL_GetPrefPath`: `~/Library/Application Support/Omikron/new-omikron/` on macOS,
// `%APPDATA%\Omikron\new-omikron\` on Windows); empty if unavailable.
std::filesystem::path preferencesDir();

// Game log: the console (on Windows, the parent terminal's or the inherited redirected handles) and `fileName` in the preferences
// folder, truncated at each launch (the only trace when the game is started by double-click).
void initGameLog(std::string_view fileName);

}  // namespace omikron::debug
