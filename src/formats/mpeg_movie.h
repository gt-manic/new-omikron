#pragma once

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "core/result.h"

namespace omikron::formats {

// MPEG-1 system stream (`FLIS\*.mpg`: 320 x 240, 29.97 fps, MPEG layer II audio), decoded by pl_mpeg.
// The original plays it through DirectShow (`PlayPsygnosisMovieFile`, 0x48f8e0); here playback is up to the host
// (`game::MoviePlayer`).
class MpegMovie {
 public:
  // Takes the whole file; fails if it is not a readable MPEG-1 stream (no video sequence header).
  static Result<std::unique_ptr<MpegMovie>> open(std::vector<uint8_t> bytes);
  ~MpegMovie();
  MpegMovie(const MpegMovie&) = delete;
  MpegMovie& operator=(const MpegMovie&) = delete;

  int width() const { return width_; }
  int height() const { return height_; }
  double frameRate() const { return frameRate_; }
  int sampleRate() const { return sampleRate_; }  // 0: no sound
  // Decodes `seconds` worth of frames and samples. True if a new frame is ready in `rgba`.
  bool advance(double seconds);
  // Last decoded frame, `width` x `height` x 4 bytes (R, G, B, A = 255), top-down.
  const std::vector<uint8_t>& rgba() const { return rgba_; }
  // Samples decoded since the last call: interleaved stereo floats in [-1, 1] at `sampleRate`.
  std::vector<float> takeAudio() { return std::exchange(audio_, {}); }
  bool ended() const;
  // Frames decoded since the start.
  uint32_t frames() const { return frames_; }

 private:
  MpegMovie() = default;
  static void onVideo(void* plm, void* frame, void* user);
  static void onAudio(void* plm, void* samples, void* user);

  std::vector<uint8_t> bytes_;
  void* plm_ = nullptr;
  int width_ = 0, height_ = 0, sampleRate_ = 0;
  double frameRate_ = 0.0;
  std::vector<uint8_t> rgba_;
  std::vector<float> audio_;
  uint32_t frames_ = 0;
  bool fresh_ = false;
};

}  // namespace omikron::formats
