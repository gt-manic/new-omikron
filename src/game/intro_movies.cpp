#include "game/intro_movies.h"

#include "core/orig_addr.h"

namespace omikron::game {

int movieStopCode(std::array<bool, 256> down, bool joystickButton) {
  ORIG_ADDR(0x0043e0d0);  // PollInputState, second result
  if (down[0x2A]) down[0x36] = true;
  if (down[0x36]) down[0x2A] = true;
  if (down[0x1D]) down[0x9D] = true;
  if (down[0x0F] && down[0x38]) down[0x0F] = false;  // `g_dwInputEdgeFlag` = left Alt
  int code = 0;
  for (int k = 0; k < 256; ++k) {
    if (!down[k]) continue;
    code = k == 0x38 ? 2 : 1;
  }
  if (joystickButton) code = 1;  // joystick buttons, read after the keyboard
  return code;
}

// `AbortMovie` (0x43b7d0) clears `g_nPsygnosisMoviePlaying`, which ends the message loop.
void MovieRun::input(int code) {
  if (!released) {  // the deviation: the key that stopped the previous video must be released first
    released = code == 0;
    return;
  }
  if (poll == MoviePoll::Intro) {
    ORIG_ADDR(0x00439730);  // PollIntroMovieInput
    if (introPlayed || code == 0) return;
    playing = false;
    if (code == 2) introPlayed = true;
    return;
  }
  ORIG_ADDR(0x004209e0);  // PollInputAndStopMovie
  if (code != 0) playing = false;
}

// `HandleGameWindowMessage` (0x438a30) handles this message the same way. `g_bSkipIntro` is zero during playback.
void MovieRun::focus(bool active) {
  ORIG_ADDR(0x00410e80);  // GameWindowProc, WM_ACTIVATE
  if (active) {
    paused = false;
    return;
  }
  if (windowed) {
    paused = true;
    return;
  }
  playing = false;
  introPlayed = true;
}

// GAME is only tried if QUANTIC was (nested test). The title screen follows `LoadScptDataScene("aventure.scx")`,
// outside the `g_bSkipIntro` test; the engine has already loaded `aventure.SCX` (`GameSession::start`).
void playStartupMovies(MoviePlayer& player, bool skipIntro, bool& introPlayed, bool splash) {
  ORIG_ADDR(0x00439470);  // GameStartup
  if (!skipIntro && !introPlayed) player.play("FLIS/EIDOS.mpg", MoviePoll::Intro, introPlayed, false);
  if (!skipIntro && !introPlayed) {
    player.play("FLIS/QUANTIC.mpg", MoviePoll::Intro, introPlayed, false);
    if (!introPlayed) player.play("FLIS/GAME.mpg", MoviePoll::Intro, introPlayed, false);
  }
  if (!splash) return;
  ORIG_ADDR(0x00420a20);  // ShowSplashImage: full-target blit, then Sleep(5000)
  player.showImage(kStartupSplashImage, kStartupSplashMilliseconds);
}

// Start-menu idle wait at the top of `RenderGameFrame` (0x4200f0).
bool StartMenuIdle::update(bool onMainPage, uint32_t polledInput, float dt) {
  if (polledInput != 0) {
    time = 0.0f;
    return false;
  }
  if (!onMainPage) return false;
  const bool fire = 1800.0f < time;
  if (fire) time = 0.0f;
  time = time + dt;
  return fire;
}

MovieRect movieDestination(int movieWidth, int movieHeight, int targetWidth, int targetHeight, bool widescreen) {
  if (!widescreen || movieWidth <= 0 || movieHeight <= 0 || static_cast<int64_t>(targetWidth) * movieHeight <= static_cast<int64_t>(targetHeight) * movieWidth)
    return {0, 0, targetWidth, targetHeight};
  const int width = static_cast<int>(static_cast<int64_t>(targetHeight) * movieWidth / movieHeight);
  return {(targetWidth - width) / 2, 0, width, targetHeight};
}

}  // namespace omikron::game
