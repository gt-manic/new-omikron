#include "debug/app_log.h"

#include <SDL3/SDL.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "core/game_locator.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace omikron::debug {

namespace {

#ifdef _WIN32
// WINDOWS subsystem: no console of our own. Redirected handles are kept; otherwise attach to the parent terminal's console, if any.
void attachParentConsole() {
  const HANDLE current = GetStdHandle(STD_OUTPUT_HANDLE);
  if (current != nullptr && current != INVALID_HANDLE_VALUE) return;
  if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
  FILE* stream = nullptr;
  freopen_s(&stream, "CONOUT$", "w", stdout);
  freopen_s(&stream, "CONOUT$", "w", stderr);
  const HANDLE console = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  SetStdHandle(STD_OUTPUT_HANDLE, console);
  SetStdHandle(STD_ERROR_HANDLE, console);
}
#endif

}  // namespace

std::filesystem::path preferencesDir() {
  char* prefs = SDL_GetPrefPath("Omikron", "new-omikron");
  if (!prefs) return {};
  const std::filesystem::path dir = pathFromUtf8(prefs);
  SDL_free(prefs);
  return dir;
}

void initGameLog(std::string_view fileName) {
#ifdef _WIN32
  attachParentConsole();
#endif
  std::vector<spdlog::sink_ptr> sinks{std::make_shared<spdlog::sinks::stdout_color_sink_mt>()};
  std::string fileError;
  if (const std::filesystem::path dir = preferencesDir(); !dir.empty()) {
    try {
      sinks.push_back(std::make_shared<spdlog::sinks::basic_file_sink_mt>((dir / std::filesystem::path(fileName)).string(), true));
    } catch (const std::exception& e) {
      fileError = e.what();
    }
  }
  spdlog::set_default_logger(std::make_shared<spdlog::logger>("", sinks.begin(), sinks.end()));
  spdlog::flush_on(spdlog::level::warn);
  spdlog::flush_every(std::chrono::seconds(1));
  if (!fileError.empty()) spdlog::warn("Log: could not open file ({})", fileError);
}

}  // namespace omikron::debug
