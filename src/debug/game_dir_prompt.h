#pragma once

#include <filesystem>

struct SDL_Window;

namespace omikron::debug {

// Asks the player for the game installation folder (SDL folder dialog), again until it holds one (`findGameInstallIn`: the
// folder or a direct subfolder). Empty if the player gives up, closes the window, or the system has no folder dialog.
// `current`: the folder the player asked to change (Shift at startup), shown and used as the dialog start; giving up keeps it
// (still returns empty). Empty `current`: the game was not found.
std::filesystem::path promptGameDir(SDL_Window* window, const std::filesystem::path& current = {});

// Startup-blocking error as a message box, since a player who double-clicked the game sees no console.
void showFatalError(SDL_Window* window, const char* message);

}  // namespace omikron::debug
