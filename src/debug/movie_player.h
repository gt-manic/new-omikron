#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <functional>
#include <string>

#include "core/game_files.h"
#include "game/intro_movies.h"

namespace omikron::debug {

// Plays `FLIS` videos in the game window. Like `PlayPsygnosisMovieFile` (0x48f8e0), blocks until the end or a stop. The
// 320 x 240 image is stretched over the whole target (`PresentMovieToScreen` blits to the full back buffer); sound goes to its
// own SDL stream (DirectShow bypasses the game buffers and volume settings).
// Deviation: decoded at 8 bits per channel (the original gets 16-bit screen format); no wait cursor while opening the file.
class WindowMoviePlayer : public game::MoviePlayer {
 public:
  WindowMoviePlayer(SDL_GPUDevice* gpu, SDL_Window* window, const GameFiles& files) : gpu_(gpu), window_(window), files_(files) {}

  void play(const std::string& file, game::MoviePoll poll, bool& introPlayed, bool clearFirst) override;
  // Title screen, stretched like the original (letterboxed in widescreen, like videos).
  // Deviation: the original just `Sleep`s; here window events are handled, the image is presented each loop, and a key or
  // gamepad button skips it.
  void showImage(const std::string& file, int milliseconds) override;
  // The window was closed during a video.
  bool quitRequested() const { return quit_; }
  // `g_dwCurrentClearColor`, read when `clearFirst` is true.
  std::function<std::array<float, 3>()> clearColor;
  // `EngineSettings::widescreen`: keep the aspect ratio with side bars (`game::movieDestination`). Read every frame.
  std::function<bool()> widescreen;

 private:
  void clear(const std::array<float, 3>& rgb);

  SDL_GPUDevice* gpu_;
  SDL_Window* window_;
  const GameFiles& files_;
  bool quit_ = false;
};

}  // namespace omikron::debug
