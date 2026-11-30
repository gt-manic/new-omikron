#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace omikron {

// Locating the original game when neither `--game-dir` nor `OMIKRON_GAME_DIR` gives it: only where the game is already played
// without this project, i.e. Windows (GOG, Steam) and the Steam library on Linux (Proton). On macOS the player picks the folder.

// An install folder holds the two files `GameSession::create` reads first (`IAM\START`, `IAM\GLOBAL`), case-insensitively.
bool isGameInstall(const std::filesystem::path& dir);
// `dir` itself, else the first direct subfolder in alphabetical order (the player picked "GOG Games" or the library folder).
std::optional<std::filesystem::path> findGameInstallIn(const std::filesystem::path& dir);

// The folders to try for an install next to the engine itself, in order: the folder holding the AppImage file (`appImage`, the
// `APPIMAGE` variable; the base path is then its read-only mount), the base path (`SDL_GetBasePath`: the executable's folder,
// or `Contents/Resources` in a macOS bundle), and the folder holding the `.app` bundle the base path is in.
std::vector<std::filesystem::path> executableGameDirCandidates(const std::filesystem::path& basePath, const std::filesystem::path& appImage);
// The first of these that holds an install (the folder itself, not its subfolders).
std::optional<std::filesystem::path> gameInstallNextToExecutable(const std::filesystem::path& basePath, const std::filesystem::path& appImage);

// Valid installs at this system's known locations, deduplicated, in search order (Windows: GOG then Steam; Linux: Steam; macOS: none).
std::vector<std::filesystem::path> knownGameInstalls();

// Library folders of `steamapps/libraryfolders.vdf` (KeyValues: `path` values, or numeric keys in the old format).
std::vector<std::filesystem::path> parseSteamLibraryFolders(std::string_view vdf);
// Game name and folder under `steamapps/common` from an `appmanifest_*.acf`.
struct SteamAppManifest {
  std::string name;
  std::string installDir;
};
std::optional<SteamAppManifest> parseSteamAppManifest(std::string_view acf);
// Game installs in the libraries of a Steam root (the folder holding `steamapps`): manifests whose name contains "Omikron".
std::vector<std::filesystem::path> steamGameInstalls(const std::filesystem::path& steamRoot);

// Paths in `engine.ini` and from SDL's file dialog are UTF-8; `std::filesystem::path(std::string)` would use the ANSI code page on Windows.
std::filesystem::path pathFromUtf8(std::string_view utf8);
std::string pathToUtf8(const std::filesystem::path& path);

}  // namespace omikron
