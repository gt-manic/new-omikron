#include <doctest/doctest.h>

#include <cmath>
#include <vector>

#include "core/frame_timing.h"

using namespace omikron;
using Mode = FrameTiming::Mode;

namespace {

// A display at `hz` frames per second for `seconds`: the time of each game frame, and the sum of its `dt`.
struct Run {
  std::vector<double> times;
  double delta = 0;
  float lastDelta = 0;
};
Run display(FrameTiming& t, double hz, double seconds) {
  Run run;
  const double period = 1000.0 / hz;
  for (double now = 0; now < seconds * 1000.0; now += period) {
    const int steps = t.stepsDue(static_cast<float>(period));
    for (int i = 0; i < steps; ++i) {
      run.times.push_back(now);
      run.lastDelta = t.delta();
      run.delta += t.delta();
      t.endFrame(static_cast<uint64_t>(now * 1000.0) + 5'000'000'000);
    }
  }
  return run;
}

}  // namespace

TEST_CASE("FrameTiming: deterministic mode is the former fixed window step") {
  FrameTiming t;
  CHECK(t.deterministic());  // unconfigured
  t.configure(Mode::Deterministic, 123456789);
  CHECK(t.timeMs(0, 999) == 0);  // the startup seed
  for (uint32_t frame : {1u, 2u, 3u, 4u, 1000u, 5491u, 100000u}) CHECK(t.timeMs(frame, 777) == static_cast<uint32_t>(std::floor(static_cast<double>(frame) * 1000.0 / 30.0)));
  CHECK(t.stepsDue(20.0f) == 0);
  CHECK(t.stepsDue(20.0f) == 1);
  CHECK(t.stepsDue(100.0f) == 3);
  CHECK(t.stepsDue(140.0f) == 4);
  for (uint64_t now : {0ull, 5ull, 900ull, 901ull}) {
    CHECK(t.delta() == 1.0f);
    t.endFrame(now);
  }
  t.interrupt();
  t.endFrame(100000);
  CHECK(t.delta() == 1.0f);
  // Too far behind: four frames, the rest is dropped.
  FrameTiming late;
  CHECK(late.stepsDue(1000.0f) == 4);
  CHECK(late.stepsDue(1.0f) == 0);
}

TEST_CASE("FrameTiming: Original mode runs one measured frame at 30 frames per second") {
  for (const double hz : {30.0, 59.94, 60.0, 75.0, 120.0, 144.0, 240.0}) {
    CAPTURE(hz);
    FrameTiming t;
    t.configure(Mode::Original, 5'000'000'000);
    CHECK(t.delta() == 1.0f);  // the binary's value, kept until something is measured
    const Run run = display(t, hz, 20.0);
    CHECK(std::abs(static_cast<double>(run.times.size()) - 600.0) <= 3.0);
    // `dt` truncated like the original: 33 ms -> 0.99 (at 75 Hz frames alternate 27 and 40 ms).
    CHECK(run.delta / static_cast<double>(run.times.size()) > 0.93);
    CHECK(run.delta / static_cast<double>(run.times.size()) < 1.02);
    if (hz == 60.0 || hz == 30.0) {
      CHECK(run.lastDelta == static_cast<float>(30.0 / static_cast<double>(static_cast<float>(1000.0 / 33.0))));
      for (size_t i = 1; i < run.times.size(); ++i) CHECK(run.times[i] - run.times[i - 1] < 34.0);  // never 17 then 50 ms
    }
    for (size_t i = 1; i < run.times.size(); ++i) CHECK(run.times[i] - run.times[i - 1] < 1000.0 / 30.0 + 1000.0 / hz);
  }
}

TEST_CASE("FrameTiming: Original mode absorbs a delay in dt without catching up") {
  FrameTiming t;
  t.configure(Mode::Original, 0);
  uint64_t now = 0;
  for (int i = 0; i < 30; ++i) {
    CHECK(t.stepsDue(33.4f) == 1);
    t.endFrame(now += 33'000);
  }
  const float steady = t.delta();
  CHECK(steady == doctest::Approx(0.96f));  // 33 ms every frame: the truncated half-sum, starting at 0, settles at 32 (original's flaw)
  CHECK(t.stepsDue(500.0f) == 1);  // a half-second load: a single frame
  t.endFrame(now += 500'000);
  CHECK(t.delta() == 3.0f);  // (33 + 500) / 2 = 266 ms: capped
  CHECK(t.stepsDue(10.0f) == 0);  // the delay is dropped
  // An interruption (debug panel pause) is not measured.
  for (int i = 0; i < 10; ++i) t.endFrame(now += 33'000);
  t.interrupt();
  t.endFrame(now += 60'000'000);
  CHECK(t.delta() == doctest::Approx(0.99f));  // coming from above, it settles at 33
  t.endFrame(now += 33'000);
  CHECK(t.delta() == doctest::Approx(0.99f));
}

TEST_CASE("FrameTiming: Original mode time is system time, reduced at launch") {
  FrameTiming t;
  const uint64_t uptime = (49ull * 24 * 3600 * 1000 + 12345) * 1000;  // 49 days: `timeGetTime` is about to wrap
  t.configure(Mode::Original, uptime);
  const uint32_t start = t.timeMs(0, uptime);
  CHECK(start < (1u << 24));
  CHECK(t.timeMs(50, uptime + 1'000'000) == start + 1000);  // the frame number does not matter
  CHECK(t.timeMs(50, uptime + 86'400'000'000) == start + 86'400'000u);  // a one-day session does not go backwards
  FrameTiming other;
  other.configure(Mode::Original, uptime + 7000);
  CHECK(other.timeMs(0, uptime + 7000) != start);  // the startup seed changes between launches
}

TEST_CASE("FrameTiming: 60 frames per second gives exact dt and one frame per refresh") {
  for (const double hz : {59.94, 60.0, 60.06, 120.0, 144.0, 240.0}) {
    CAPTURE(hz);
    FrameTiming t;
    t.configure(Mode::Original, 5'000'000'000);
    t.setFrameRate(60);
    CHECK(t.frameRate() == 60);
    CHECK(t.delta() == 0.5f);
    const Run run = display(t, hz, 20.0);
    CHECK(std::abs(static_cast<double>(run.times.size()) - 1200.0) <= 6.0);
    // Game time follows real time within 0.5 percent (the original: 4 percent slower).
    CHECK(run.delta / 30.0 == doctest::Approx(20.0).epsilon(0.005));
    for (size_t i = 1; i < run.times.size(); ++i) CHECK(run.times[i] - run.times[i - 1] < 1000.0 / 60.0 + 1000.0 / hz);  // no skipped frame
  }
  // A 30 Hz display: one frame per refresh, at `dt` = 1.
  FrameTiming slow;
  slow.configure(Mode::Original, 5'000'000'000);
  slow.setFrameRate(60);
  const Run run = display(slow, 30.0, 10.0);
  CHECK(run.lastDelta == doctest::Approx(1.0f).epsilon(0.001));
  CHECK(std::abs(static_cast<double>(run.times.size()) - 300.0) <= 1.0);
}

TEST_CASE("FrameTiming: frame rate changes mid-game, except in deterministic mode") {
  FrameTiming t;
  t.configure(Mode::Original, 5'000'000'000);
  display(t, 60.0, 2.0);
  CHECK(t.delta() < 1.0f);
  t.setFrameRate(60);
  CHECK(t.delta() == 0.5f);  // the nominal value, until the first measurement
  t.setFrameRate(30);
  CHECK(t.delta() == 1.0f);
  t.setFrameRate(60);
  for (int i = 0; i < 4; ++i) t.endFrame(5'100'000'000 + static_cast<uint64_t>(i) * 900'000);
  CHECK(t.delta() == 3.0f);  // the same cap
  FrameTiming d;
  d.configure(Mode::Deterministic, 0);
  d.setFrameRate(60);
  CHECK(d.frameRate() == 30);
  CHECK(d.delta() == 1.0f);
  CHECK(d.stepsDue(33.4f) == 1);
}

namespace {

// Speech played on an irregular display: the sum of `dt` consumed between speech start and end, and the largest gap to its position.
struct SpeechRun {
  double consumed = 0, position = 0, worst = 0;
  float maximum = 0;
};
SpeechRun speak(FrameTiming& t, double frameMs, int frames, int hitchAt, double hitchMs) {
  SpeechRun run;
  double now = 1000.0;
  for (int i = 0; i < 40; ++i) t.endFrame(static_cast<uint64_t>((now += frameMs) * 1000.0));
  const double start = now;
  bool started = false;
  for (int i = 0; i < frames; ++i) {
    const double jitter = (i * 7919 % 11 - 5) * 0.4;  // plus or minus 2 ms
    now += (i == hitchAt ? hitchMs : frameMs) + jitter;
    if (started) {
      run.consumed += t.delta();
      run.maximum = std::max(run.maximum, t.delta());
    }
    const double position = (now - start) * 0.03;
    t.endFrame(static_cast<uint64_t>(now * 1000.0), {true, position});
    if (!started) run.consumed = position;  // the original starts from the stream position
    started = true;
    run.position = position;
    run.worst = std::max(run.worst, std::abs(run.position - run.consumed));
  }
  return run;
}

}  // namespace

TEST_CASE("FrameTiming: during speech, the game follows the voice") {
  for (const int rate : {30, 60}) {
    CAPTURE(rate);
    FrameTiming t;
    t.configure(Mode::Original, 0);
    t.setFrameRate(rate);
    const SpeechRun run = speak(t, 1000.0 / rate, rate * 20, -1, 0);
    CHECK(run.position == doctest::Approx(600.0).epsilon(0.01));
    CHECK(run.worst < 2.0);  // within 2/30 s over 20 s; without the servo, 1.4 percent of 600 at 30 fps
    CHECK(run.maximum < 2.0f);
    if (rate == 60) CHECK(run.maximum < 0.7f);  // the dead zone: `dt` stays steady
    // Once speech ends, `dt` is the measured one again.
    for (int i = 0; i < 40; ++i) t.endFrame(static_cast<uint64_t>((60000.0 + 1000.0 / rate * i) * 1000.0));
    CHECK(t.delta() == doctest::Approx(30.0 / rate).epsilon(0.05));
  }
  // A half-second hitch: the cap holds (intended gap), the delay is caught up over the next frames.
  FrameTiming t;
  t.configure(Mode::Original, 0);
  const SpeechRun run = speak(t, 1000.0 / 30.0, 300, 100, 500.0);
  CHECK(run.maximum == 3.0f);
  CHECK(std::abs(run.position - run.consumed) < 2.0);
  FrameTiming fast;
  fast.configure(Mode::Original, 0);
  fast.setFrameRate(60);
  const SpeechRun run60 = speak(fast, 1000.0 / 60.0, 600, 100, 500.0);
  CHECK(run60.maximum == 3.0f);
  CHECK(std::abs(run60.position - run60.consumed) < 2.0);
}

TEST_CASE("FrameTiming: speech ignores pause, interruption and deterministic mode") {
  FrameTiming t;
  t.configure(Mode::Original, 0);
  uint64_t now = 0;
  double position = 0;
  const auto frame = [&](bool suspended) {
    now += 33'333;
    if (!suspended) position += 1.0;
    t.endFrame(now, {true, position}, suspended);
  };
  for (int i = 0; i < 60; ++i) frame(false);
  const float before = t.delta();
  for (int i = 0; i < 90; ++i) frame(true);  // pause: the voice and the game clock are stopped
  frame(false);
  CHECK(t.delta() < 2.1f);  // no jump on resume
  for (int i = 0; i < 30; ++i) frame(false);
  CHECK(t.delta() == doctest::Approx(before).epsilon(0.06));
  // An interruption (debug panel pause): the voice went on for ten seconds, the game does not catch up.
  t.interrupt();
  now += 10'000'000;
  position += 300.0;
  frame(false);
  frame(false);
  frame(false);
  CHECK(t.delta() < 2.1f);
  FrameTiming d;
  d.configure(Mode::Deterministic, 0);
  for (int i = 0; i < 10; ++i) {
    d.endFrame(static_cast<uint64_t>(i) * 33'333, {true, i * 40.0});
    CHECK(d.delta() == 1.0f);
  }
  d.endFrame(1'000'000, {true, 3.0}, true);
  CHECK(d.delta() == 1.0f);  // the `dt` from before the suspension, which `GameSession::frame` cancels
}
