#include "debug/audio_output.h"

#include <spdlog/spdlog.h>

namespace omikron::debug {

bool AudioOutput::open(audio::SoundDevice& device) {
  close();
  if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0 && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    spdlog::warn("Audio: SDL_InitSubSystem(AUDIO): {}", SDL_GetError());
    return false;
  }
  device_ = &device;
  SDL_AudioSpec spec{SDL_AUDIO_S16LE, 2, static_cast<int>(audio::SoundDevice::kOutputRate)};
  stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &AudioOutput::feed, this);
  if (!stream_) {
    spdlog::warn("Audio: no output device ({})", SDL_GetError());
    device_ = nullptr;
    return false;
  }
  SDL_ResumeAudioStreamDevice(stream_);
  return true;
}

void AudioOutput::close() {
  if (stream_) {
    SDL_DestroyAudioStream(stream_);
    stream_ = nullptr;
  }
  device_ = nullptr;
}

void SDLCALL AudioOutput::feed(void* user, SDL_AudioStream* stream, int additional, int /*total*/) {
  auto* self = static_cast<AudioOutput*>(user);
  if (additional <= 0 || !self->device_) return;
  const size_t frames = static_cast<size_t>(additional) / 4;
  self->scratch_.resize(frames * 2);
  self->device_->render(self->scratch_.data(), frames);
  SDL_PutAudioStreamData(stream, self->scratch_.data(), static_cast<int>(frames * 4));
}

}  // namespace omikron::debug
