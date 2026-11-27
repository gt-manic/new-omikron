#pragma once

#include <cstdint>

namespace omikron {

class TraceWriter;

// Simulation clock (`UpdateFrameClock`, 0x41f740). `dt` is in 30 fps frames (1.0 = 1/30 s), computed at the end of frame N
// and consumed during frame N+1. Input reading and `RenderGameFrame` from the original function belong to the main loop.
//
// The original runs x87 at 53-bit precision (`InitializeFloatingPoint`), i.e. IEEE double, rounding at each `float` store;
// this code does the same.
class FrameClock {
 public:
  // `g_nFrameTimeMode`: 0 measured (smoothed, capped at 3.0), 1 -> 1.0, 2 -> 0.5, 3 -> 0.1, 4 -> 2.0. Any other value leaves `dt`
  // unchanged (no default case in the original).
  int16_t mode = 0;
  float deltaOverride = -1.0f;      // `g_flFrameDeltaOverride`: wins over all but suspension (-1: off)
  double preciseDelta = -1.0;       // Deviation: >= 0 replaces the mode-0 measurement (the original rounds the rate too coarsely)
  // Deviation: the 3.0 cap also applies to the speech-locked `dt`; the original catches up at once, here over several frames.
  bool capSpeech = false;
  double speechDeadZone = 0.0;      // Deviation: speech lock only acts beyond this game/voice gap (0: always, like the original)
  bool gameplaySuspended = false;   // `g_nGameplaySuspended`: game frozen, `deltaTime` is 0

  // Outputs.
  float deltaTime = 1.0f;           // `g_flFrameDeltaTime` (initially 1.0 in the binary's data)
  float deltaTimeUnsuspended = 1.0f;  // 0x004c30e0: `dt` before suspension (read by the UI and particles)
  uint32_t frameMs = 0;             // 0x004e9714: last frame duration, at least 1
  uint32_t smoothedFrameMs = 0;     // `g_dwSmoothedFrameTime`: running half-sum average, at least 1
  float framesPerSecond = 0;        // 0x0090e174: 1000 / frameMs
  float smoothedFramesPerSecond = 0;  // 0x0090e170: 1000 / smoothedFrameMs

  // Speech (the secondary stream, a `MORPH` `.3DM`): at the end of each frame `dt` is locked to its position while it plays.
  // Misleading names: `IsMusicPlaying` (0x42cc10) tests that the SECONDARY stream has frames (`+0x93c` = 0x004eb10c, the `.3DM`
  // header frame count, cleared on buffer flush and by `StopSecondaryAudioStream`; an `.ADP` has none), and
  // `CalculateStreamDuration(0)` (0x42bc30) is its position: bytes played * 30 * 0.25 / frequency, in 1/30 s.
  struct Speech {
    bool playing = false;
    double position = 0;  // in `dt` units
  };

  // Start of a loop iteration (nonzero first parameter in the original): the reference time is now.
  void startIteration(uint32_t nowMs) { lastFrameMs_ = nowMs; }
  // End of frame: updates `deltaTime`. `nowMs` is `timeGetTime()`.
  void endFrame(uint32_t nowMs, const Speech& speech);
  // The loop was stopped: speech resumes without catch-up, like a speech start (deviation).
  void interruptSpeech() { speechPlaying_ = false; }

 private:
  uint32_t lastFrameMs_ = 0;        // `g_dwLastFrameTime`
  bool speechPlaying_ = false;      // `g_dwMusicPlaying`
  bool prevSpeechPlaying_ = false;  // `g_dwPrevMusicPlayingState`
  float speechPosition_ = 0;        // 0x004e9704: game position, sum of `dt` since speech start
};

// Trace `frame` record (type 1), written by the main loop AFTER all events of frame N and before the `sim` records:
// a = dt (float bits), b = mode, c = player Perso* (heap address, not compared), d = player state (-1 if none), e/f = the two
// `UpdateFrameClock` parameters. The caller sets the frame number (`TraceWriter::setFrame`) BEFORE the frame's events (the
// original increments `g_frame` on entering `UpdateFrameClock`).
void emitFrameRecord(TraceWriter& trace, const FrameClock& clock, uint32_t persoAddress, uint32_t persoState, uint32_t param1, uint32_t param2);

}  // namespace omikron
