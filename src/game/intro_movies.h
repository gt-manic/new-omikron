#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace omikron::game {

// The `FLIS\*.mpg` videos (MPEG-1 system, 320 x 240, DirectShow, stretched over the back buffer): what plays and what
// stops it. Decoding and display belong to the host (`MoviePlayer`), a blocking loop like the original's.
// `OpenAndPlayMovieFile` (0x43b4e0) has two callers:
//   - `GameStartup`: EIDOS, QUANTIC, GAME, each only while `g_nIntroMoviePlayed` is zero, then the title screen;
//   - `RenderGameFrame`: GAME again after 1800 units idle on the start menu's main page (`StartMenuIdle`).
// The videophone plays no video (it shows a 3D scene). `NOFMV`, or a display that fails to initialize, sets
// `g_bSkipIntro`: no video plays.

// What the playback loop calls on each message (`g_pPsygnosisMovieFrameCallback`).
enum class MoviePoll {
  Intro,     // `PollIntroMovieInput` (0x439730): a key stops the video, left Alt (code 2) stops them all
  StopOnly,  // `PollInputAndStopMovie` (0x4209e0): a key stops the video
};

// Second result of `PollInputState` (0x43e0d0): 0 without a key, 1 for a keyboard key, 2 when the LAST pressed key in
// DirectInput code order is left Alt (0x38). Before scanning, the original mirrors left/right Shift onto each other,
// left Ctrl onto right Ctrl (so Ctrl + Alt gives 1), and clears Tab while left Alt is held. A joystick button gives 1.
int movieStopCode(std::array<bool, 256> dikDown, bool joystickButton = false);

// One playback (`OpenAndPlayMovieFile` -> `PlayPsygnosisMovieFile`). `introPlayed` is `g_nIntroMoviePlayed` (0x52dd54).
struct MovieRun {
  MovieRun(MoviePoll poll, bool windowed, bool& introPlayed) : poll(poll), windowed(windowed), introPlayed(introPlayed) {}

  // `code` is `movieStopCode`. A key stops the video (`AbortMovie`); with `MoviePoll::Intro`, only while `introPlayed`
  // is zero, and code 2 sets it.
  // Deviation: a code is only read after a first zero code, so a key held from the previous video does not stop the
  // next one on its first frame. The original's first callback comes after building the DirectShow graph.
  void input(int code);
  // `WM_ACTIVATE`: focus lost in fullscreen stops the video and sets `introPlayed`; windowed, the video pauses
  // (`IMediaControl::Pause`, no display) and resumes with the focus (`Run`).
  void focus(bool active);
  // End of stream (`StopPsygnosisMovieIfCompleted`: `EC_COMPLETE`, `EC_USERABORT` or `EC_ERRORABORT`).
  void ended() { playing = false; }

  MoviePoll poll;
  bool windowed;
  bool& introPlayed;
  bool playing = true;  // `g_nPsygnosisMoviePlaying`
  bool paused = false;  // `g_dwPsygnosisMovieRenderMode` != 0
  bool released = false;  // a zero code was read since playback started
};

// Plays a video to the end (blocking). `file` is relative to the install (`FLIS/GAME.mpg`). `clearFirst`: clear the
// screen twice to the background color first (the menu idle path does, startup does not). Unreadable file: nothing.
class MoviePlayer {
 public:
  virtual ~MoviePlayer() = default;
  virtual void play(const std::string& file, MoviePoll poll, bool& introPlayed, bool clearFirst) = 0;
  // `ShowSplashImage` (0x420a20): image copied over the whole target without color key, presented, then
  // `Sleep(milliseconds)` without reading input. An unreadable image shows nothing (the wait remains).
  // Deviation: in the window host a key or button cuts the wait short (`milliseconds` is a maximum).
  virtual void showImage(const std::string& file, int milliseconds) = 0;
};

// Title screen shown by `GameStartup` (`IMAGES\OMIKRON.BMP`, 640 x 480, 256 colors).
inline constexpr const char* kStartupSplashImage = "IMAGES/omikron.BMP";
inline constexpr int kStartupSplashMilliseconds = 5000;

// `GameStartup` (0x439470): intro videos, then the title screen (shown even with `NOFMV`). `splash` false: no title
// screen (automatic engine launches: loaded game, replay, capture, benchmark).
void playStartupMovies(MoviePlayer& player, bool skipIntro, bool& introPlayed, bool splash = true);

// `g_flStartMenuIdleTime` (0x4e9748): time on the start menu's main page (class 0x4cf218 of the screen 0x1D instance)
// without logical input (`g_dwPolledInputState` zero). Input resets it; another page, or no menu, leaves it unchanged.
struct StartMenuIdle {
  // True once the wait exceeds 1800 units: the counter restarts and the caller does the rest (clear, menu closed,
  // `RunScenarMode(3)`, the video, `aventure.scx`, `RunScenarMode(2)`). The frame's `dt` is added afterwards, firing frame included.
  bool update(bool onMainPage, uint32_t polledInput, float dt);
  float time = 0.0f;
};

// Where a video frame goes in the target. The original stretches it over the back buffer (`PresentMovieToScreen`).
// Deviation: with widescreen on a target wider than the video, it keeps its aspect ratio, centered at full height.
struct MovieRect {
  int x = 0, y = 0, width = 0, height = 0;
  bool operator==(const MovieRect&) const = default;
};
MovieRect movieDestination(int movieWidth, int movieHeight, int targetWidth, int targetHeight, bool widescreen);

}  // namespace omikron::game
