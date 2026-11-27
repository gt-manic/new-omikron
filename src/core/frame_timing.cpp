#include "core/frame_timing.h"

#include <algorithm>

namespace omikron {

void FrameTiming::configure(Mode mode, uint64_t uptimeUs) {
  mode_ = mode;
  clock_ = FrameClock{};
  clock_.mode = mode == Mode::Deterministic ? 1 : 0;
  if (mode == Mode::Deterministic) clock_.deltaOverride = 1.0f;  // the speech servo has no effect
  clock_.capSpeech = true;
  origin_ = uptimeUs;
  base_ = static_cast<uint32_t>((uptimeUs / 1000u) & 0x00FFFFFFu);
  accumulator_ = 0;
  interrupted_ = true;
}

void FrameTiming::setFrameRate(int framesPerSecond) {
  if (framesPerSecond == frameRate_) return;
  frameRate_ = framesPerSecond;
  smoothedMs_ = 1000.0 / framesPerSecond;  // first frame at this rate gets the nominal `dt`
  if (mode_ == Mode::Original) clock_.deltaTime = clock_.deltaTimeUnsuspended = static_cast<float>(30.0 / framesPerSecond);
  accumulator_ = 0;
}

int FrameTiming::stepsDue(float elapsedMs) {
  const float increment = elapsedMs * 0.001f * static_cast<float>(frameRate());
  accumulator_ += increment;
  if (mode_ == Mode::Deterministic) {
    int steps = 0;
    while (accumulator_ >= 1.0f && steps < 4) {
      accumulator_ -= 1.0f;
      ++steps;
    }
    if (accumulator_ > 4.0f) accumulator_ = 0;  // too far behind: drop it
    return steps;
  }
  if (increment > 0.9f) {  // display at about this rate or slower: one frame per display (59.9 Hz neither skips nor doubles)
    accumulator_ = 0;
    return 1;
  }
  // Due at the display closest to its time: without this half-display tolerance a slightly fast 60 Hz screen
  // alternates 17 and 50 ms frames.
  if (accumulator_ < 1.0f - std::min(0.25f, increment * 0.5f)) return 0;
  accumulator_ -= 1.0f;
  if (accumulator_ >= 1.0f) accumulator_ = 0;  // the delay goes into `dt`
  return 1;
}

uint32_t FrameTiming::timeMs(uint32_t frames, uint64_t uptimeUs) const {
  // Virtual clock: 1000 / 30 ms per frame, rounded down.
  if (mode_ == Mode::Deterministic) return static_cast<uint32_t>(static_cast<uint64_t>(frames) * 1000u / 30u);
  return base_ + static_cast<uint32_t>((uptimeUs - origin_) / 1000u);
}

void FrameTiming::endFrame(uint64_t uptimeUs, const FrameClock::Speech& speech, bool suspended) {
  const uint32_t now = timeMs(0, uptimeUs);
  const uint64_t last = lastUs_;
  lastUs_ = uptimeUs;
  clock_.gameplaySuspended = suspended;
  if (interrupted_) {  // first frame after a stop is not measured: `dt` keeps its value (1.0 at launch, as in the binary's data)
    interrupted_ = false;
    clock_.startIteration(now);
    clock_.interruptSpeech();
    return;
  }
  // Above 30 fps: the `UpdateFrameClock` half-sum in microseconds without truncation (`FrameClock` keeps the cap and the servo).
  smoothedMs_ = (smoothedMs_ + static_cast<double>(uptimeUs - last) / 1000.0) * 0.5;
  clock_.preciseDelta = frameRate() == kOriginalFrameRate ? -1.0 : smoothedMs_ * 0.03;
  clock_.speechDeadZone = frameRate() == kOriginalFrameRate ? 0.0 : 1.0;  // `dt` already tracks real time: servo only real stalls
  clock_.endFrame(now, speech);
}

}  // namespace omikron
