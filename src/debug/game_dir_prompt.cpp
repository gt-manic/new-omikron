#include "debug/game_dir_prompt.h"

#include <SDL3/SDL.h>
#include <spdlog/spdlog.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>

#include "core/game_locator.h"

namespace omikron::debug {

namespace {

constexpr const char* kTitle = "Omikron - The Nomad Soul";

// Dialog result; the callback may run on another thread (Windows), hence the lock.
struct FolderChoice {
  std::mutex mutex;
  std::atomic<bool> done{false};
  bool failed = false;
  std::optional<std::string> path;  // empty: cancelled
};

void SDLCALL onFolderChosen(void* userdata, const char* const* files, int /*filter*/) {
  const std::unique_ptr<std::shared_ptr<FolderChoice>> owner(static_cast<std::shared_ptr<FolderChoice>*>(userdata));
  FolderChoice* choice = owner->get();
  {
    const std::lock_guard lock(choice->mutex);
    if (!files) choice->failed = true;
    else if (files[0]) choice->path = files[0];
  }
  choice->done = true;
}

// Two buttons; true if the player picks the first.
bool ask(SDL_Window* window, const char* message, const char* yes, const char* no) {
  const SDL_MessageBoxButtonData buttons[] = {
      {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, yes},
      {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, no},
  };
  const SDL_MessageBoxData data{SDL_MESSAGEBOX_INFORMATION, window, kTitle, message, 2, buttons, nullptr};
  int pressed = 0;
  return SDL_ShowMessageBox(&data, &pressed) && pressed == 1;
}

}  // namespace

std::filesystem::path promptGameDir(SDL_Window* window, const std::filesystem::path& current) {
  const std::string currentUtf8 = pathToUtf8(current);
  const char* const giveUp = current.empty() ? "Quit" : "Keep current folder";
  const std::string message = (current.empty() ? std::string("The Omikron: The Nomad Soul installation folder was not found.")
                                               : "The current Omikron: The Nomad Soul installation folder is:\n" + currentUtf8) +
                              "\n\nPlease select the folder where the game is installed (the one that contains the IAM folder).";
  if (!ask(window, message.c_str(), "Select folder...", giveUp)) return {};
  // Start in the current folder if it exists (Windows rejects unknown paths and forward slashes); macOS opens a folder only
  // with a trailing slash, otherwise its parent.
  std::error_code ec;
  std::string start;
  if (std::filesystem::is_directory(current, ec)) {
    std::filesystem::path folder = current;
    start = pathToUtf8(folder.make_preferred());
#ifdef __APPLE__
    if (!start.ends_with('/')) start += '/';
#endif
  }
  for (;;) {
    const auto choice = std::make_shared<FolderChoice>();  // shared: the dialog may answer after the window closed
    SDL_ShowOpenFolderDialog(onFolderChosen, new std::shared_ptr<FolderChoice>(choice), window, start.empty() ? nullptr : start.c_str(), false);
    while (!choice->done) {
      SDL_Event event;
      if (SDL_WaitEventTimeout(&event, 50) && event.type == SDL_EVENT_QUIT) {
        SDL_PushEvent(&event);  // with a folder to keep, the game loop must see it too
        return {};
      }
    }
    std::optional<std::string> chosen;
    {
      const std::lock_guard lock(choice->mutex);
      if (choice->failed) {
        spdlog::error("Game folder: no folder dialog ({})", SDL_GetError());
        showFatalError(window, "No folder dialog is available on this system.\n\nStart the game with --game-dir <folder> or set OMIKRON_GAME_DIR.");
        return {};
      }
      chosen = choice->path;
    }
    if (!chosen) return {};
    if (const auto install = findGameInstallIn(pathFromUtf8(*chosen))) return *install;
    spdlog::warn("Game folder: {} contains no installation", *chosen);
    if (!ask(window, "This folder does not contain an Omikron: The Nomad Soul installation (no IAM\\START file).", "Select another folder...", giveUp)) return {};
  }
}

void showFatalError(SDL_Window* window, const char* message) { SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, kTitle, message, window); }

}  // namespace omikron::debug
