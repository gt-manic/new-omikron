#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/result.h"
#include "core/trace_writer.h"

namespace omikron {

// Game recording (`--record`): every simulation input, frame by frame, to replay identically (`--replay`) in any `FrameTiming` mode.
// A folder: `trace.bin` (the `core/trace_writer` container with engine record kinds), `GAMES` (copy of `IAM\GAMES` at launch,
// absent if there was none) and `engine.ini` (engine settings: subtitles, for instance, change the dialogue flow).
// Per frame: `EngineFrame` plus any `EngineMouse`, `EngineChar`, `EngineButton`, written BEFORE the frame (so a crashing frame is
// kept), then `EngineDigest` after it.

// Inputs of one frame.
struct RecordedFrame {
  float delta = 1.0f;         // `dt` before the suspension
  uint32_t timeMs = 0;        // `timeGetTime`
  uint32_t polledInput = 0;   // `PollInputState`
  uint32_t polledDevices = 0; // `PollInputDevices` (keyboard, gamepad, mouse buttons)
  bool escape = false;
  bool startButton = false;
  int32_t mouseX = 0, mouseY = 0;                        // mouse motion since the previous frame
  std::vector<char> characters;                          // `WM_CHAR` since the previous frame
  std::vector<std::pair<uint32_t, uint32_t>> buttons;    // (device, code) of each `GetFirstPressedButton` that found one
  bool operator==(const RecordedFrame&) const = default;
};

// Simulation fingerprint at the end of a frame, to find the first frame where a replay diverges.
struct FrameDigest {
  uint32_t random = 0;               // simulation RNG state
  uint32_t area = 0;                 // first area of the chain
  std::array<uint32_t, 4> player{};  // player position and yaw (bits), zero without a player
  bool operator==(const FrameDigest&) const = default;
};

// State to restore before the first frame.
struct RecordHeader {
  std::string engineVersion;
  bool measured = false;          // measured `dt` (Original mode)
  bool finishOnExactEnd = false;
  uint32_t startTimeMs = 0;       // `timeGetTime` at start
  uint32_t seed = 0;              // seed passed to `srand`
  int slot = -1;                  // `--slot`
  bool operator==(const RecordHeader&) const = default;
};

class SessionRecorder {
 public:
  static constexpr const char* kTraceName = "trace.bin";
  static constexpr const char* kSaveName = "GAMES";
  static constexpr const char* kSettingsName = "engine.ini";

  // Never overwrites a folder that already holds a recording.
  static Result<SessionRecorder> create(const std::filesystem::path& directory, const RecordHeader& header);
  void beginFrame(uint32_t number, const RecordedFrame& frame);  // `number` starts at 1
  void button(uint32_t device, uint32_t code);                   // during the frame
  void endFrame(const FrameDigest& digest);
  bool ok() const { return trace_.ok(); }
  uint32_t frames() const { return trace_.frame(); }

 private:
  explicit SessionRecorder(TraceWriter trace) : trace_(std::move(trace)) {}
  TraceWriter trace_;
};

class SessionRecording {
 public:
  static bool isRecording(const std::filesystem::path& path);  // a folder holding a trace
  static Result<SessionRecording> load(const std::filesystem::path& directory);
  const RecordHeader& header() const { return header_; }
  uint32_t lastFrame() const { return static_cast<uint32_t>(frames_.size()); }
  // Frame `number` (from 1). Past the last one: no input, `dt` = 1 and the clock keeps running.
  RecordedFrame frame(uint32_t number) const;
  std::optional<FrameDigest> digest(uint32_t number) const;  // none for a frame the recording did not finish

 private:
  RecordHeader header_;
  std::vector<RecordedFrame> frames_;
  std::vector<std::optional<FrameDigest>> digests_;
};

}  // namespace omikron
