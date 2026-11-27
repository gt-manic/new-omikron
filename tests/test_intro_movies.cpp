#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/mpeg_movie.h"
#include "game/game_session.h"
#include "game/intro_movies.h"

// `FLIS` videos: what stops them (`PollInputState`, `PollIntroMovieInput`, `PollInputAndStopMovie`, `WM_ACTIVATE`), the
// `GameStartup` sequence, the start-menu idle wait of `RenderGameFrame` (alone and on a real session), and pl_mpeg
// decoding of the installed files.

using namespace omikron;
using namespace omikron::game;

namespace {

std::array<bool, 256> keys(std::initializer_list<int> down) {
  std::array<bool, 256> a{};
  for (const int k : down) a[static_cast<size_t>(k)] = true;
  return a;
}

struct Recorder : MoviePlayer {
  struct Call {
    std::string file;
    MoviePoll poll;
    bool clearFirst;
  };
  std::vector<Call> calls;
  std::string setsPlayedOn;  // the video during which the player presses left Alt
  std::function<void()> during;
  void play(const std::string& file, MoviePoll poll, bool& introPlayed, bool clearFirst) override {
    calls.push_back({file, poll, clearFirst});
    if (during) during();
    if (file == setsPlayedOn) {
      MovieRun run(poll, false, introPlayed);
      run.input(0);
      run.input(2);
    }
  }
  void showImage(const std::string& file, int milliseconds) override { images.push_back({file, milliseconds}); }
  std::vector<std::pair<std::string, int>> images;
};

}  // namespace

TEST_CASE("Videos: PollInputState stop code (left Alt, last key in DirectInput order)") {
  CHECK(movieStopCode(keys({})) == 0);
  CHECK(movieStopCode(keys({0x1E})) == 1);        // A
  CHECK(movieStopCode(keys({0x38})) == 2);        // left Alt
  CHECK(movieStopCode(keys({0x2C, 0x38})) == 2);  // Z (0x2C) comes before
  CHECK(movieStopCode(keys({0x38, 0x39})) == 1);  // Space (0x39) comes after
  CHECK(movieStopCode(keys({0xB8})) == 1);        // right Alt
  CHECK(movieStopCode(keys({0x1D, 0x38})) == 1);  // left Ctrl is copied to right Ctrl (0x9D)
  CHECK(movieStopCode(keys({0x2A, 0x38})) == 2);  // left Shift is copied to right Shift (0x36), which still comes before
  CHECK(movieStopCode(keys({}), true) == 1);      // a gamepad button
  CHECK(movieStopCode(keys({0x38}), true) == 1);  // read after the keyboard: replaces left Alt's 2
  CHECK(movieStopCode(keys({0x38, 0x47})) == 1);  // keypad 7 (0x47) comes after
  CHECK(movieStopCode(keys({0x0F, 0x38})) == 2);  // Alt + Tab: Tab is cleared
  CHECK(movieStopCode(keys({0x0F})) == 1);
}

TEST_CASE("Videos: effect of input and focus on playback") {
  SUBCASE("intro: a key stops the video, left Alt also the following ones") {
    bool played = false;
    MovieRun run(MoviePoll::Intro, false, played);
    run.input(0);
    CHECK(run.playing);
    run.input(1);
    CHECK_FALSE(run.playing);
    CHECK_FALSE(played);
    MovieRun next(MoviePoll::Intro, false, played);
    next.input(0);
    next.input(2);
    CHECK_FALSE(next.playing);
    CHECK(played);
  }
  SUBCASE("deviation: a key held when playback starts stops it only after release") {
    bool played = false;
    MovieRun run(MoviePoll::Intro, false, played);
    run.input(1);
    run.input(2);
    CHECK(run.playing);
    CHECK_FALSE(played);
    run.input(0);
    run.input(1);
    CHECK_FALSE(run.playing);
    MovieRun menu(MoviePoll::StopOnly, false, played);
    menu.input(1);
    CHECK(menu.playing);
  }
  SUBCASE("intro already skipped: PollIntroMovieInput reads nothing") {
    bool played = true;
    MovieRun run(MoviePoll::Intro, false, played);
    run.input(0);
    run.input(1);
    CHECK(run.playing);
  }
  SUBCASE("menu idle: any key stops, g_nIntroMoviePlayed untouched") {
    bool played = false;
    MovieRun run(MoviePoll::StopOnly, false, played);
    run.input(0);
    run.input(2);
    CHECK_FALSE(run.playing);
    CHECK_FALSE(played);
  }
  SUBCASE("focus lost in fullscreen: stop and intro skipped") {
    bool played = false;
    MovieRun run(MoviePoll::StopOnly, false, played);
    run.focus(false);
    CHECK_FALSE(run.playing);
    CHECK(played);
  }
  SUBCASE("focus lost in a window: pause, then resume") {
    bool played = false;
    MovieRun run(MoviePoll::Intro, true, played);
    run.focus(false);
    CHECK(run.playing);
    CHECK(run.paused);
    run.focus(true);
    CHECK_FALSE(run.paused);
    CHECK_FALSE(played);
  }
}

TEST_CASE("Videos: GameStartup intro") {
  SUBCASE("all three, in order") {
    Recorder r;
    bool played = false;
    playStartupMovies(r, false, played);
    REQUIRE(r.calls.size() == 3);
    CHECK(r.calls[0].file == "FLIS/EIDOS.mpg");
    CHECK(r.calls[1].file == "FLIS/QUANTIC.mpg");
    CHECK(r.calls[2].file == "FLIS/GAME.mpg");
    for (const auto& c : r.calls) {
      CHECK(c.poll == MoviePoll::Intro);
      CHECK_FALSE(c.clearFirst);
    }
    REQUIRE(r.images.size() == 1);  // `ShowSplashImage` after the videos
    CHECK(r.images[0].first == "IMAGES/omikron.BMP");
    CHECK(r.images[0].second == 5000);
  }
  SUBCASE("left Alt during EIDOS") {
    Recorder r;
    r.setsPlayedOn = "FLIS/EIDOS.mpg";
    bool played = false;
    playStartupMovies(r, false, played);
    CHECK(r.calls.size() == 1);
    CHECK(r.images.size() == 1);  // the title screen stays
  }
  SUBCASE("left Alt during QUANTIC") {
    Recorder r;
    r.setsPlayedOn = "FLIS/QUANTIC.mpg";
    bool played = false;
    playStartupMovies(r, false, played);
    CHECK(r.calls.size() == 2);
  }
  SUBCASE("NOFMV") {
    Recorder r;
    bool played = false;
    playStartupMovies(r, true, played);
    CHECK(r.calls.empty());
    CHECK(r.images.size() == 1);  // the title screen is outside the `g_bSkipIntro` test
  }
  SUBCASE("automatic engine launch: no videos, no title screen") {
    Recorder r;
    bool played = false;
    playStartupMovies(r, true, played, false);
    CHECK(r.calls.empty());
    CHECK(r.images.empty());
  }
}

TEST_CASE("Videos: start-menu idle wait (g_flStartMenuIdleTime)") {
  StartMenuIdle idle;
  int fired = -1;
  for (int frame = 1; frame <= 1803 && fired < 0; ++frame)
    if (idle.update(true, 0, 1.0f)) fired = frame;
  CHECK(fired == 1802);  // frame 1802: the counter is 1801 > 1800
  CHECK(idle.time == doctest::Approx(1.0f));  // reset, then the dt of the firing frame
  idle.time = 500.0f;
  CHECK_FALSE(idle.update(false, 0, 1.0f));  // another page: the counter stays
  CHECK(idle.time == doctest::Approx(500.0f));
  CHECK_FALSE(idle.update(false, 0x10, 1.0f));  // an input: reset, even on another page
  CHECK(idle.time == 0.0f);
  idle.time = 1800.5f;
  CHECK(idle.update(true, 0, 0.0f));  // also while suspended (zero dt)
  CHECK_FALSE(idle.update(true, 0x4, 1.0f));
  CHECK(idle.time == 0.0f);
}

TEST_CASE("Videos: a minute idle on the start menu replays GAME and restarts the scenario (real session)") {
  const char* dir = std::getenv("OMIKRON_GAME_DIR");
  if (dir == nullptr) return;
  for (const bool skip : {false, true}) {
    CAPTURE(skip);
    GameFiles files(dir);
    auto created = GameSession::create(files);
    REQUIRE(created.ok());
    std::unique_ptr<GameSession> session = std::move(created.value());
    Recorder recorder;
    bool menuOpenDuring = true;
    recorder.during = [&] { menuOpenDuring = session->i2d().slotPresent(0x1D); };
    session->setMoviePlayer(&recorder);
    session->setSkipIntro(skip);
    session->start();
    uint32_t ms = 0;
    int firstMain = -1, fired = -1;
    size_t callsBefore = 0;
    for (int frame = 1; frame <= 2100; ++frame) {
      if (firstMain < 0 && session->i2d().slotClassAddress(0x1D) == 0x004cf218) firstMain = frame;
      const float before = session->startMenuIdleTime();
      callsBefore = recorder.calls.size();
      ms += 1000 / 30 + 1;
      session->world().elapsedMs = ms;
      session->characters().globals.polledInput = 0;
      session->frame(1.0f);
      session->buildUiFrame();
      if (fired < 0 && session->startMenuIdleTime() < before) fired = frame;
      if (fired == frame) CHECK(recorder.calls.size() == callsBefore + (skip ? 0u : 1u));
    }
    REQUIRE(firstMain > 0);
    CHECK(fired == firstMain + 1801);
    if (!skip) {
      REQUIRE(recorder.calls.size() == 1);
      CHECK(recorder.calls[0].file == "FLIS/GAME.mpg");
      CHECK(recorder.calls[0].poll == MoviePoll::StopOnly);
      CHECK(recorder.calls[0].clearFirst);
      CHECK_FALSE(menuOpenDuring);  // `ProcessPoolSlot(0x1d)` before the video
    } else {
      CHECK(recorder.calls.empty());
    }
    // The scenario restarts: the menu is back on its main page and the wait starts over.
    CHECK(session->i2d().slotClassAddress(0x1D) == 0x004cf218);
    CHECK(session->startMenuIdleTime() < 400.0f);
    CHECK(session->errors().empty());
    // A key resets the wait.
    session->characters().globals.polledInput = 0x4;
    session->frame(1.0f);
    CHECK(session->startMenuIdleTime() == 0.0f);
  }
}

TEST_CASE("Videos: installed FLIS files decode (pl_mpeg)") {
  const char* dir = std::getenv("OMIKRON_GAME_DIR");
  if (dir == nullptr) return;
  const GameFiles files(dir);
  for (const char* name : {"FLIS/EIDOS.mpg", "FLIS/QUANTIC.mpg", "FLIS/GAME.mpg"}) {
    CAPTURE(name);
    auto bytes = files.read(name);
    REQUIRE(bytes.ok());
    auto opened = formats::MpegMovie::open(std::move(bytes.value()));
    REQUIRE(opened.ok());
    formats::MpegMovie& movie = *opened.value();
    CHECK(movie.width() == 320);
    CHECK(movie.height() == 240);
    CHECK(movie.frameRate() == doctest::Approx(29.97).epsilon(0.001));
    CHECK(movie.sampleRate() > 0);
    // Two seconds: about sixty frames, and their audio.
    uint32_t fresh = 0;
    for (int i = 0; i < 60; ++i) fresh += movie.advance(1.0 / 30.0) ? 1u : 0u;
    CHECK(movie.frames() >= 58);
    CHECK(movie.frames() <= 61);
    CHECK(fresh >= 55);
    const std::vector<float> audio = movie.takeAudio();
    CHECK(audio.size() >= static_cast<size_t>(movie.sampleRate()) * 2 * 19 / 10);
    CHECK(movie.takeAudio().empty());
    CHECK_FALSE(movie.ended());
    // The frame is not uniform (a real decoded opaque frame).
    const std::vector<uint8_t>& rgba = movie.rgba();
    REQUIRE(rgba.size() == 320u * 240u * 4u);
    bool varied = false;
    for (size_t i = 4; i < rgba.size() && !varied; i += 4) varied = rgba[i] != rgba[0] || rgba[i + 1] != rgba[1] || rgba[i + 2] != rgba[2];
    CHECK(rgba[3] == 255);
    if (std::string(name) != "FLIS/EIDOS.mpg") CHECK(varied);  // EIDOS starts black
  }
}

TEST_CASE("Videos: EIDOS plays to the end") {
  const char* dir = std::getenv("OMIKRON_GAME_DIR");
  if (dir == nullptr) return;
  const GameFiles files(dir);
  auto bytes = files.read("FLIS/EIDOS.mpg");
  REQUIRE(bytes.ok());
  auto opened = formats::MpegMovie::open(std::move(bytes.value()));
  REQUIRE(opened.ok());
  formats::MpegMovie& movie = *opened.value();
  int steps = 0;
  while (!movie.ended() && steps < 30 * 600) {
    movie.advance(1.0 / 30.0);
    movie.takeAudio();
    ++steps;
  }
  CHECK(movie.ended());
  MESSAGE("EIDOS: " << movie.frames() << " frames, " << steps / 30.0 << " s");
  CHECK(movie.frames() > 100);
}

TEST_CASE("Videos: a non-MPEG file is rejected") {
  std::vector<uint8_t> junk(4096, 0x5A);
  CHECK_FALSE(formats::MpegMovie::open(junk).ok());
  CHECK_FALSE(formats::MpegMovie::open({}).ok());
}

// Widescreen: the 320 x 240 video keeps its aspect, centered in a wider target; otherwise (option off, 4:3 or taller
// target) it covers the whole target, as in the original.
TEST_CASE("Videos: movieDestination centers the 4:3 frame in widescreen") {
  CHECK(game::movieDestination(320, 240, 1920, 1080, false) == game::MovieRect{0, 0, 1920, 1080});
  CHECK(game::movieDestination(320, 240, 1920, 1080, true) == game::MovieRect{240, 0, 1440, 1080});
  CHECK(game::movieDestination(320, 240, 1280, 720, true) == game::MovieRect{160, 0, 960, 720});
  CHECK(game::movieDestination(320, 240, 1024, 768, true) == game::MovieRect{0, 0, 1024, 768});
  CHECK(game::movieDestination(320, 240, 1280, 1024, true) == game::MovieRect{0, 0, 1280, 1024});
  CHECK(game::movieDestination(0, 0, 1280, 720, true) == game::MovieRect{0, 0, 1280, 720});
}
