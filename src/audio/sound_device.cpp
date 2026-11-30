#include "audio/sound_device.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/orig_addr.h"

namespace omikron::audio {

namespace {

// DirectSound limits (`DSBVOLUME_MIN/MAX`, `DSBPAN_LEFT/RIGHT`, `DSBFREQUENCY_MIN/MAX`): out-of-range values are rejected.
constexpr int32_t kVolumeMin = -10000, kVolumeMax = 0;
constexpr int32_t kPanMin = -10000, kPanMax = 10000;
constexpr uint32_t kFrequencyMin = 100, kFrequencyMax = 100000;

float dbGain(int32_t hundredthsOfDb) { return std::pow(10.0f, static_cast<float>(hundredthsOfDb) / 2000.0f); }

// `ftol` (0x4115a0): truncation toward zero.
int32_t ftol(double v) {
  if (!(v > -2147483648.0 && v < 2147483648.0)) return INT32_MIN;
  return static_cast<int32_t>(v);
}

}  // namespace

uint16_t SoundDevice::addBuffer(Buffer b) {
  for (size_t i = 0; i < kBufferCount; ++i) {
    if (!buffers_[i]) {
      buffers_[i] = std::move(b);
      return static_cast<uint16_t>(i);
    }
  }
  return kNone;
}

uint16_t SoundDevice::createBuffer(const formats::Wav& wav) {
  Pcm pcm;
  pcm.channels = wav.channels;
  pcm.bitsPerSample = wav.bitsPerSample;
  pcm.sampleRate = wav.samplesPerSec;
  pcm.bytes.assign(wav.data.begin(), wav.data.end());
  return createBuffer(std::move(pcm));
}

uint16_t SoundDevice::createBuffer(Pcm pcm) { return createBuffer(std::make_shared<const Pcm>(std::move(pcm))); }

uint16_t SoundDevice::createBuffer(std::shared_ptr<const Pcm> pcm) {
  ORIG_ADDR(0x0046c740);  // CreateVoiceBuffer
  if (!pcm || pcm->channels < 1 || pcm->channels > 2 || (pcm->bitsPerSample != 8 && pcm->bitsPerSample != 16) || pcm->sampleRate == 0) return kNone;
  std::lock_guard lock(mutex_);
  Buffer b;
  b.pcm = std::move(pcm);
  return addBuffer(std::move(b));
}

uint16_t SoundDevice::createStream(AdpStream stream, bool looping) {
  ORIG_ADDR(0x0042cc40);  // ServiceAudioStreamBuffer (end of stream only; the 15 ms refill is not ported)
  std::lock_guard lock(mutex_);
  Buffer b;
  auto pcm = std::make_shared<Pcm>();
  pcm->channels = 2;
  pcm->bitsPerSample = 16;
  pcm->sampleRate = stream.outputRate();
  b.pcm = pcm;
  b.stream = std::make_shared<AdpStream>(std::move(stream));
  b.streamLooping = looping;
  return addBuffer(std::move(b));
}

bool SoundDevice::releaseBuffer(uint16_t index) {
  ORIG_ADDR(0x0046c8b0);  // ReleaseSoundBuffer
  std::lock_guard lock(mutex_);
  if (index >= kBufferCount || !buffers_[index]) return false;
  for (auto& v : voices_)
    if (v.buffer && v.sound == index) freeVoiceLocked(v);
  buffers_[index].reset();
  return true;
}

bool SoundDevice::play(uint16_t index, bool looping, bool restart) {
  ORIG_ADDR(0x0046ca40);  // PlaySoundBuffer
  std::lock_guard lock(mutex_);
  if (index >= kBufferCount || !buffers_[index]) return false;
  Buffer& b = *buffers_[index];
  if (restart) b.cursor = 0;
  b.playing = true;
  b.looping = looping;
  return true;
}

bool SoundDevice::stop(uint16_t index) {
  std::lock_guard lock(mutex_);
  if (index >= kBufferCount || !buffers_[index]) return false;
  buffers_[index]->playing = false;
  return true;
}

bool SoundDevice::setVolumeOf(Buffer& b, int32_t volume) {
  if (volume < kVolumeMin || volume > kVolumeMax) return false;
  b.volume = volume;
  return true;
}

bool SoundDevice::setPanOf(Buffer& b, int32_t pan) {
  if (pan < kPanMin || pan > kPanMax) return false;
  b.pan = pan;
  return true;
}

bool SoundDevice::setFrequencyOf(Buffer& b, uint32_t hz) {
  if (hz != 0 && (hz < kFrequencyMin || hz > kFrequencyMax)) return false;
  b.frequency = hz;
  return true;
}

bool SoundDevice::setVolume(uint16_t index, int32_t volume) {
  std::lock_guard lock(mutex_);
  if (index >= kBufferCount || !buffers_[index]) return false;
  return setVolumeOf(*buffers_[index], volume);
}

bool SoundDevice::setPan(uint16_t index, int32_t pan) {
  std::lock_guard lock(mutex_);
  if (index >= kBufferCount || !buffers_[index]) return false;
  return setPanOf(*buffers_[index], pan);
}

bool SoundDevice::setFrequency(uint16_t index, uint32_t hz) {
  std::lock_guard lock(mutex_);
  if (index >= kBufferCount || !buffers_[index]) return false;
  return setFrequencyOf(*buffers_[index], hz);
}

uint32_t SoundDevice::frequency(uint16_t index) const {
  std::lock_guard lock(mutex_);
  if (index >= kBufferCount || !buffers_[index]) return 0;
  const Buffer& b = *buffers_[index];
  return b.frequency ? b.frequency : b.pcm->sampleRate;
}

bool SoundDevice::isPlaying(uint16_t index) const {
  std::lock_guard lock(mutex_);
  return index < kBufferCount && buffers_[index] && buffers_[index]->playing;
}

uint32_t SoundDevice::durationMs(uint16_t index) const {
  std::lock_guard lock(mutex_);
  if (index >= kBufferCount || !buffers_[index]) return 0;
  const Pcm& p = *buffers_[index]->pcm;
  const uint64_t frameBytes = uint64_t{p.channels} * (p.bitsPerSample / 8);
  return static_cast<uint32_t>(p.bytes.size() / frameBytes * 1000 / p.sampleRate);
}

size_t SoundDevice::bufferCount() const {
  std::lock_guard lock(mutex_);
  return static_cast<size_t>(std::count_if(buffers_.begin(), buffers_.end(), [](const auto& b) { return b.has_value(); }));
}

// --- 3D voices ----------------------------------------------------------------------------------

int SoundDevice::playSound3D(uint16_t sound, bool looping, const Voice3dParams* params, uint32_t owner) {
  ORIG_ADDR(0x0046cdc0);  // PlaySound3D
  std::lock_guard lock(mutex_);
  int slot = -1;
  for (size_t i = 0; i < kVoiceCount; ++i) {
    if (!voices_[i].buffer) {
      slot = static_cast<int>(i);
      break;
    }
  }
  if (slot < 0 || sound >= kBufferCount || !buffers_[sound]) return -1;
  VoiceRecord& v = voices_[static_cast<size_t>(slot)];
  // `DuplicateSoundBuffer`: same PCM, cursor at start, fresh playback state (volume 0, pan 0, the sound's rate).
  Buffer copy;
  copy.pcm = buffers_[sound]->pcm;
  v.buffer = std::move(copy);
  v.flags = 0;
  if (!params) {
    v.flags = 4;
  } else {
    v.params = *params;
    v.previousDistance = -1.0f;
    const Buffer& src = *buffers_[sound];
    v.frequency = static_cast<float>(src.frequency ? src.frequency : src.pcm->sampleRate);
  }
  v.buffer->spatial = params != nullptr;
  v.flags |= looping ? 3 : 1;
  v.sound = sound;
  v.owner = owner;
  return slot;
}

void SoundDevice::setVoice3dParams(int voice, const Voice3dParams& params) {
  ORIG_ADDR(0x0046cfc0);  // SetSoundVoice3DParameters
  std::lock_guard lock(mutex_);
  if (voice < 0 || static_cast<size_t>(voice) >= kVoiceCount) return;
  voices_[static_cast<size_t>(voice)].params = params;
}

void SoundDevice::setListener(const Listener& listener) {
  // The original also sets distance factor 0.0254 and rolloff 1.
  ORIG_ADDR(0x0046d080);  // Set3DListenerPosition
  std::lock_guard lock(mutex_);
  listener_ = listener;
  const float fx = listener.front[0], fy = listener.front[1], fz = listener.front[2];
  const float n = std::sqrt(fz * fz + fy * fy + fx * fx);
  if (n <= 0.0001f) {
    listenerFront_[0] = listenerFront_[1] = listenerFront_[2] = 0;
  } else {
    listenerFront_[0] = fx / n;
    listenerFront_[1] = fy / n;
    listenerFront_[2] = fz / n;
  }
}

std::array<float, 3> SoundDevice::listenerPosition() const {
  std::lock_guard lock(mutex_);
  return {listener_.position[0], listener_.position[1], listener_.position[2]};
}

void SoundDevice::spatialize(VoiceRecord& v) {
  // DirectSound3D `DS3DMODE_NORMAL`: distance attenuation (rolloff 1) and direction from the listener. Approximates DirectSound's software
  // implementation (no HRTF): the far ear drops to half gain at 90°.
  Buffer& b = *v.buffer;
  const float dx = v.params.position[0] - listener_.position[0];
  const float dy = v.params.position[1] - listener_.position[1];
  const float dz = v.params.position[2] - listener_.position[2];
  const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
  // A NaN position is real: effect paths whose type-3 node has no parent path emit at NaN (`EffectSystem::pointAndMatrix`, as in
  // the original), e.g. effect 14 of area 222 when Kay'l comes out of the vortex. DirectSound mixes each buffer on its own, so such
  // a voice cannot silence the others; here a NaN gain would poison the shared mix (music included) until the voice ends.
  // Deviation (DirectSound's handling of a NaN position is unverified): the voice is inaudible.
  if (!std::isfinite(d)) {
    b.gain3d = 0;
    b.balance3d = 0;
    return;
  }
  const float minD = v.params.minDistance > 0 ? v.params.minDistance : 1.0f;
  const float maxD = std::max(v.params.maxDistance, minD);
  b.gain3d = d <= minD ? 1.0f : minD / std::min(d, maxD);
  const float* t = listener_.top;
  const float* f = listener_.front;
  float rx = t[1] * f[2] - t[2] * f[1], ry = t[2] * f[0] - t[0] * f[2], rz = t[0] * f[1] - t[1] * f[0];  // right = up x front (left-handed)
  const float rn = std::sqrt(rx * rx + ry * ry + rz * rz);
  b.balance3d = 0;
  if (rn > 1e-6f && d > 1e-4f) b.balance3d = std::clamp((dx * rx + dy * ry + dz * rz) / (rn * d), -1.0f, 1.0f);
}

void SoundDevice::update3DVoices() {
  ORIG_ADDR(0x0046d250);  // Update3DSoundVoices
  std::lock_guard lock(mutex_);
  for (auto& v : voices_) {
    if (!v.buffer) continue;
    Buffer& b = *v.buffer;
    const uint32_t flags = v.flags;
    if (!mode3d_ && (flags & 4) == 0) {
      // The game's own computation (constants 0x4bc960..0x4bc98c): 32-bit floats where the original stores to memory, extended
      // precision elsewhere. `dx` stays on the x87 stack; `dy` is stored as 32 bits but squared as `extended dy x stored dy`; `dz` is
      // stored before squaring. The root takes the extended sum; the stored sum is used later.
      const double dx = static_cast<double>(v.params.position[0]) - listener_.position[0];
      const double dyWide = static_cast<double>(v.params.position[1]) - listener_.position[1];
      const float dy = static_cast<float>(dyWide);
      const float dz = static_cast<float>(static_cast<double>(v.params.position[2]) - listener_.position[2]);
      const float minD = v.params.minDistance, maxD = v.params.maxDistance;
      const double sum = (dx * dx + dyWide * dy) + static_cast<double>(dz) * dz;
      const float d2 = static_cast<float>(sum);
      const float dist = static_cast<float>(std::sqrt(sum));
      const float min2 = static_cast<float>(static_cast<double>(minD) * minD);
      const double max2 = static_cast<double>(maxD) * maxD;
      const float k = static_cast<float>(-10000.0 / (max2 - min2));
      double nx = 0, ny = 0;
      float nz = 0;
      if (dist > 0.0001) {
        nx = dx / static_cast<double>(dist);
        ny = dy / static_cast<double>(dist);
        nz = static_cast<float>(dz / static_cast<double>(dist));
      }
      const float a = static_cast<float>(static_cast<double>(d2) - min2);
      const float* o = listenerFront_;
      const float lateral = static_cast<float>(nx * o[2] - static_cast<double>(nz) * o[0]);
      const float forward = static_cast<float>(ny * o[1] + static_cast<double>(nz) * o[2] + nx * o[0]);
      double volume = 0;
      if (!(a < 0)) {
        volume = forward * 1000.0 - (std::fabs(static_cast<double>(lateral)) - -1.0) * k * a * -0.5;
        if (volume < -10000.0) volume = -10000.0;
      }
      const float delta = v.previousDistance == -1.0f ? 0.0f : v.previousDistance - dist;
      v.previousDistance = dist;
      float total = static_cast<float>(volume + voiceVolume_);
      if (total < -10000.0f) total = -10000.0f;
      // The original's "speed of sound": -428.99997 at 0x4bc984 (not -429) and its rounded inverse at 0x4bc988.
      constexpr float kSoundSpeed = -428.9999694824219f, kInverseSpeed = 0.0023310023825615644f;
      setFrequencyOf(b, static_cast<uint32_t>(ftol((static_cast<double>(delta) - kSoundSpeed) * v.frequency * kInverseSpeed)));
      setPanOf(b, ftol(static_cast<double>(lateral) * 4000.0));
      setVolumeOf(b, ftol(total));
    } else if (mode3d_ && b.spatial) {
      spatialize(v);
    }
    if (!b.playing) {
      if (flags & 1) {
        setVolumeOf(b, voiceVolume_);
        b.playing = true;
        b.looping = (flags & 2) != 0;
        v.flags &= ~1u;
      } else if ((flags & 8) == 0) {
        freeVoiceLocked(v);
      }
    }
  }
}

void SoundDevice::freeVoiceLocked(VoiceRecord& v) {
  v.buffer.reset();
  v.flags = 0;
  v.sound = -1;
  v.owner = 0;
}

int SoundDevice::findVoice(uint16_t sound, uint32_t owner) const {
  ORIG_ADDR(0x0046cd10);  // FindActiveSoundVoice
  std::lock_guard lock(mutex_);
  for (size_t i = 0; i < kVoiceCount; ++i)
    if (voices_[i].buffer && voices_[i].owner == owner && voices_[i].sound == static_cast<int32_t>(sound)) return static_cast<int>(i);
  return -1;
}

bool SoundDevice::freeVoice(int voice) {
  std::lock_guard lock(mutex_);
  if (voice < 0 || static_cast<size_t>(voice) >= kVoiceCount) return false;
  VoiceRecord& v = voices_[static_cast<size_t>(voice)];
  if (!v.buffer) {
    v.sound = -1;
    v.owner = 0;
    return false;
  }
  freeVoiceLocked(v);
  return true;
}

void SoundDevice::releaseVoicesOf(uint16_t sound) {
  std::lock_guard lock(mutex_);
  for (auto& v : voices_)
    if (v.buffer && v.sound == static_cast<int32_t>(sound)) freeVoiceLocked(v);
}

int SoundDevice::activeVoiceCount() const {
  std::lock_guard lock(mutex_);
  return static_cast<int>(std::count_if(voices_.begin(), voices_.end(), [](const VoiceRecord& v) { return v.buffer.has_value(); }));
}

void SoundDevice::pauseAllVoices() {
  std::lock_guard lock(mutex_);
  for (auto& v : voices_) {
    if (!v.buffer) continue;
    v.buffer->playing = false;
    v.flags |= 8;
  }
}

void SoundDevice::resumeAllVoices() {
  std::lock_guard lock(mutex_);
  for (auto& v : voices_) {
    if (!v.buffer || (v.flags & 8) == 0) continue;
    setVolumeOf(*v.buffer, voiceVolume_);
    v.flags &= ~8u;
    v.buffer->playing = true;
    v.buffer->looping = (v.flags & 2) != 0;
  }
}

void SoundDevice::setAllVoiceVolume(uint32_t percent) {
  ORIG_ADDR(0x0046c1c0);  // SetAllVoiceVolume
  std::lock_guard lock(mutex_);
  if (percent > 100) percent = 100;
  voiceVolume_ = static_cast<int32_t>(percent) * -10000 / 100;
  for (auto& v : voices_)
    if (v.buffer) setVolumeOf(*v.buffer, voiceVolume_);
}

int32_t SoundDevice::voiceVolume() const {
  std::lock_guard lock(mutex_);
  return voiceVolume_;
}

void SoundDevice::set3dMode(bool enabled) {
  std::lock_guard lock(mutex_);
  mode3d_ = enabled;
  for (auto& v : voices_) {
    if (!v.buffer) continue;
    v.buffer->gain3d = 1;
    v.buffer->balance3d = 0;
  }
}

bool SoundDevice::mode3d() const {
  std::lock_guard lock(mutex_);
  return mode3d_;
}

SoundDevice::VoiceState SoundDevice::voiceState(int voice) const {
  std::lock_guard lock(mutex_);
  VoiceState s;
  if (voice < 0 || static_cast<size_t>(voice) >= kVoiceCount) return s;
  const VoiceRecord& v = voices_[static_cast<size_t>(voice)];
  s.previousDistance = v.previousDistance;
  s.flags = v.flags;
  if (!v.buffer) return s;
  s.active = true;
  s.playing = v.buffer->playing;
  s.volume = v.buffer->volume;
  s.pan = v.buffer->pan;
  s.frequency = v.buffer->frequency;
  return s;
}

uint64_t SoundDevice::streamPlayedBytes(uint16_t index) const {
  std::lock_guard lock(mutex_);
  if (index >= kBufferCount || !buffers_[index]) return 0;
  return buffers_[index]->streamPlayed;
}

bool SoundDevice::streamEnded(uint16_t index) const {
  std::lock_guard lock(mutex_);
  return index < kBufferCount && buffers_[index] && buffers_[index]->streamEnded;
}

// --- mixing -------------------------------------------------------------------------------------

bool SoundDevice::sampleAt(Buffer& b, size_t frame, float& left, float& right) {
  const Pcm& p = *b.pcm;
  if (p.bitsPerSample == 16) {
    const auto* s = reinterpret_cast<const int16_t*>(p.bytes.data());
    if (p.channels == 1) {
      left = right = s[frame];
    } else {
      left = s[2 * frame];
      right = s[2 * frame + 1];
    }
  } else {
    const uint8_t* s = p.bytes.data();
    if (p.channels == 1) {
      left = right = (static_cast<float>(s[frame]) - 128.0f) * 256.0f;
    } else {
      left = (static_cast<float>(s[2 * frame]) - 128.0f) * 256.0f;
      right = (static_cast<float>(s[2 * frame + 1]) - 128.0f) * 256.0f;
    }
  }
  return true;
}

void SoundDevice::mixBuffer(Buffer& b, float* acc, size_t frames) {
  float gl = dbGain(b.volume), gr = gl;
  if (b.pan < 0) gr *= dbGain(b.pan);
  if (b.pan > 0) gl *= dbGain(-b.pan);
  if (b.spatial && mode3d_) {
    gl *= b.gain3d * (b.balance3d > 0 ? 1.0f - 0.5f * b.balance3d : 1.0f);
    gr *= b.gain3d * (b.balance3d < 0 ? 1.0f + 0.5f * b.balance3d : 1.0f);
  }
  const double rate = b.frequency ? b.frequency : b.pcm->sampleRate;
  const double step = rate / kOutputRate;

  if (b.stream) {
    // Decoded in chunks as playback advances; at the end it loops (`ResetMusicStream`, then decode) or plays silence.
    for (size_t i = 0; i < frames; ++i) {
      size_t whole = static_cast<size_t>(b.cursor);
      while (whole >= b.streamPcm.size() / 2 && !b.streamEnded) {
        b.cursor -= static_cast<double>(b.streamPcm.size() / 2);
        whole = static_cast<size_t>(b.cursor);
        b.streamPcm.assign(0x2000, 0);
        auto r = b.stream->decode(b.streamPcm.data(), 0x4000);
        uint32_t got = r.ok() ? r.value() : 0;
        while (r.ok() && got < 0x4000 && b.streamLooping) {
          b.stream->reset();
          r = b.stream->decode(b.streamPcm.data() + got / 2, 0x4000 - got);
          if (!r.ok() || r.value() == 0) break;
          got += r.value();
        }
        b.streamPcm.resize(got / 2);
        if (got == 0) b.streamEnded = true;
      }
      if (b.streamEnded) break;
      const int16_t* s = b.streamPcm.data() + 2 * whole;
      acc[2 * i] += s[0] * gl;
      acc[2 * i + 1] += s[1] * gr;
      const double before = b.cursor;
      b.cursor += step;
      b.streamPlayed += 4 * (static_cast<uint64_t>(b.cursor) - static_cast<uint64_t>(before));
    }
    return;
  }

  const Pcm& p = *b.pcm;
  const size_t frameBytes = size_t{p.channels} * (p.bitsPerSample / 8);
  const size_t count = frameBytes ? p.bytes.size() / frameBytes : 0;
  if (count == 0) {
    b.playing = false;
    return;
  }
  for (size_t i = 0; i < frames; ++i) {
    if (b.cursor >= static_cast<double>(count)) {
      if (!b.looping) {
        // A static buffer that reaches the end stops and rewinds.
        b.playing = false;
        b.cursor = 0;
        return;
      }
      b.cursor = std::fmod(b.cursor, static_cast<double>(count));
    }
    const size_t i0 = static_cast<size_t>(b.cursor);
    const double frac = b.cursor - static_cast<double>(i0);
    size_t i1 = i0 + 1;
    if (i1 >= count) i1 = b.looping ? 0 : i0;
    float l0, r0, l1, r1;
    sampleAt(b, i0, l0, r0);
    sampleAt(b, i1, l1, r1);
    const float f = static_cast<float>(frac);
    acc[2 * i] += (l0 + (l1 - l0) * f) * gl;
    acc[2 * i + 1] += (r0 + (r1 - r0) * f) * gr;
    b.cursor += step;
  }
}

void SoundDevice::render(int16_t* out, size_t frames) {
  std::lock_guard lock(mutex_);
  mix_.assign(frames * 2, 0.0f);
  for (auto& b : buffers_)
    if (b && b->playing) mixBuffer(*b, mix_.data(), frames);
  for (auto& v : voices_)
    if (v.buffer && v.buffer->playing) mixBuffer(*v.buffer, mix_.data(), frames);
  for (size_t i = 0; i < frames * 2; ++i) {
    const float s = std::round(mix_[i]);
    out[i] = static_cast<int16_t>(s > 32767.0f ? 32767 : (s < -32768.0f ? -32768 : s));
  }
}

}  // namespace omikron::audio
