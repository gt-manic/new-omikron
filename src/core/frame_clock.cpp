#include "core/frame_clock.h"

#include <cmath>
#include <cstring>

#include "core/orig_addr.h"
#include "core/trace_writer.h"

namespace omikron {

// Counter 0x004c30e4 (starts at -1.0, reset to -1.0 past 10000.0) is only touched here and never leaves -1.0: dead, not ported.
void FrameClock::endFrame(uint32_t nowMs, const Speech& speech) {
  ORIG_ADDR(0x0041f740);  // UpdateFrameClock

  prevSpeechPlaying_ = speechPlaying_;
  speechPlaying_ = speech.playing;
  if (!prevSpeechPlaying_ && speechPlaying_) speechPosition_ = static_cast<float>(speech.position);
  if (prevSpeechPlaying_ && speechPlaying_) {
    speechPosition_ = static_cast<float>(static_cast<double>(speechPosition_) + static_cast<double>(deltaTime));
  }

  frameMs = nowMs - lastFrameMs_;
  smoothedFrameMs = (smoothedFrameMs + frameMs) >> 1;
  if (smoothedFrameMs == 0) smoothedFrameMs = 1;
  if (frameMs == 0) frameMs = 1;
  framesPerSecond = static_cast<float>(1000.0 / static_cast<double>(static_cast<float>(frameMs)));
  smoothedFramesPerSecond = static_cast<float>(1000.0 / static_cast<double>(static_cast<float>(smoothedFrameMs)));

  switch (mode) {
    case 0:
      if (smoothedFramesPerSecond == 0.0f) smoothedFramesPerSecond = 1.0f;
      deltaTime = preciseDelta >= 0.0 ? static_cast<float>(preciseDelta) : static_cast<float>(30.0 / static_cast<double>(smoothedFramesPerSecond));
      if (3.0f < deltaTime) deltaTime = 3.0f;
      break;
    case 1: deltaTime = 1.0f; break;
    case 2: deltaTime = 0.5f; break;
    case 3: deltaTime = 0.1f; break;
    case 4: deltaTime = 2.0f; break;
    default: break;
  }
  lastFrameMs_ = nowMs;

  if (prevSpeechPlaying_ && speechPlaying_ && (speechDeadZone == 0.0 || std::abs(speech.position - static_cast<double>(speechPosition_)) > speechDeadZone)) {
    const double adjusted = (speech.position - static_cast<double>(speechPosition_)) + static_cast<double>(deltaTime);
    deltaTime = static_cast<float>(adjusted);
    if (adjusted <= 0.0) deltaTime = 0.0f;
    if (capSpeech && 3.0f < deltaTime) deltaTime = 3.0f;
  }
  if (deltaOverride != -1.0f) deltaTime = deltaOverride;
  deltaTimeUnsuspended = deltaTime;
  if (gameplaySuspended) deltaTime = 0.0f;
}

void emitFrameRecord(TraceWriter& trace, const FrameClock& clock, uint32_t persoAddress, uint32_t persoState, uint32_t param1, uint32_t param2) {
  uint32_t dt;
  std::memcpy(&dt, &clock.deltaTime, 4);
  trace.emit(TraceKind::Frame, dt, static_cast<uint32_t>(static_cast<uint16_t>(clock.mode)), persoAddress, persoState, param1, param2);
}

}  // namespace omikron
