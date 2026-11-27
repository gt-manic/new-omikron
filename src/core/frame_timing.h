#pragma once

#include <cstdint>

#include "core/frame_clock.h"

namespace omikron {

// Game time in the window: when to run a frame, its `dt` (`FrameClock`) and the time timers read (`timeGetTime` via `GetElapsedTime`).
//  - Original: measured `dt`, smoothed and capped like `UpdateFrameClock`, real time (so `srand(GetElapsedTime())` differs per
//    launch). One game frame per iteration, no catch-up: `dt` absorbs delays, as in the original.
//    Deviation: the original has no frame cap; here 30 fps, or 60 (`setFrameRate`, "Frame Rate" option). At 60, `dt` (0.5) skips the
//    original's whole-millisecond truncation, which would slow the game by 4% (1.4% at 30).
//  - Deterministic: `dt` = 1.0, virtual time (frame n at n x 1000 / 30 ms), at most four catch-up frames; same inputs, same frames.
// During speech the Original `dt` is servoed to the voice position (`FrameClock::Speech`) so truncation does not drift the game
// from the voice; at 60 only beyond 1/30 s of drift.
class FrameTiming {
 public:
  enum class Mode { Original, Deterministic };
  static constexpr int kOriginalFrameRate = 30;  // simulation rate at `dt` = 1

  // `uptimeUs`: system uptime in microseconds (`timeGetTime` is milliseconds since boot).
  // Deviation: reduced below 2^24 ms (4 h 40) at launch. After 25 days of uptime, times the original compares signed
  // (`DrawHudBar`, `AdvanceTagContextState`...) would go negative, and after 49 days the counter wraps.
  void configure(Mode mode, uint64_t uptimeUs);
  Mode mode() const { return mode_; }
  bool deterministic() const { return mode_ == Mode::Deterministic; }

  // Original mode: 30 or 60 (deterministic stays at 30). May change mid-game.
  void setFrameRate(int framesPerSecond);
  int frameRate() const { return deterministic() ? kOriginalFrameRate : frameRate_; }

  // Frames to run after `elapsedMs` ms of display.
  int stepsDue(float elapsedMs);
  // `timeGetTime` for the frame after `frames` frames.
  uint32_t timeMs(uint32_t frames, uint64_t uptimeUs) const;
  // `g_flFrameDeltaTime` of the next frame, before suspension (applied by `GameSession::frame`).
  float delta() const { return clock_.deltaTimeUnsuspended; }
  // `UpdateFrameClock`. `suspended`: `g_nGameplaySuspended`.
  void endFrame(uint64_t uptimeUs, const FrameClock::Speech& speech = {}, bool suspended = false);
  // The loop was stopped (debug pause, intro videos): elapsed time is ignored (first `UpdateFrameClock` parameter, set by `MainLoop`
  // after an inactive window).
  void interrupt() { interrupted_ = true; }

  const FrameClock& clock() const { return clock_; }

 private:
  Mode mode_ = Mode::Deterministic;
  FrameClock clock_;
  int frameRate_ = kOriginalFrameRate;
  uint64_t origin_ = 0;      // uptime at launch
  uint64_t lastUs_ = 0;      // end of the previous frame
  double smoothedMs_ = 0;    // smoothed duration without truncation (above 30 fps)
  uint32_t base_ = 0;        // uptime at launch, reduced (ms)
  float accumulator_ = 0;    // in game frames
  bool interrupted_ = true;
};

}  // namespace omikron
