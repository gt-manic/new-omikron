#pragma once

#include <SDL3/SDL.h>

#include "audio/sound_device.h"

namespace omikron::debug {

// Plays `audio::SoundDevice` through an SDL3 stream in the original primary buffer format (22050 Hz, stereo, 16-bit), converted by
// SDL for the device. Mixing happens on demand in SDL's audio thread.
class AudioOutput {
 public:
  AudioOutput() = default;
  AudioOutput(const AudioOutput&) = delete;
  AudioOutput& operator=(const AudioOutput&) = delete;
  ~AudioOutput() { close(); }

  // False (logged) without an output device: the game continues without sound.
  bool open(audio::SoundDevice& device);
  void close();
  bool isOpen() const { return stream_ != nullptr; }

 private:
  static void SDLCALL feed(void* user, SDL_AudioStream* stream, int additional, int total);

  SDL_AudioStream* stream_ = nullptr;
  audio::SoundDevice* device_ = nullptr;
  std::vector<int16_t> scratch_;
};

}  // namespace omikron::debug
