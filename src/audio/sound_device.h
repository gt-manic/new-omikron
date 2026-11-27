#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "audio/adp_stream.h"
#include "formats/wav.h"

namespace omikron::audio {

// The original's DirectSound layer (`InitializeDirectSound` 0x46c3a0 and neighbors 0x46c190..0x46d660), emulated with a deterministic
// software mixer.
//
//   - 0xA0 buffers (`g_pSoundBuffers` 0x53b0f8): a loaded sound (WAV) or a stream; play / stop / volume (hundredths of dB, -10000..0),
//     pan (-10000..10000), frequency. As in DirectSound, an out-of-range value is rejected and the previous setting stays; this happens
//     in the game (software 3D volume can exceed 0).
//   - 16 3D voices (`g_apSoundVoice3DBuffer` 0x53b368, 0x40 bytes): `playSound3D` duplicates a buffer (same PCM, own cursor); the voice
//     starts at the next `update3DVoices`, which frees it when finished (unless paused).
//   - 3D mode (`g_bSound3DEnabled` 0x4cc85c, initially 1, "3D Sound" option, `SetSound3DMode`): at 1, DirectSound3D attenuates and places
//     the voice, emulated from the DirectSound spec (gain = min / distance beyond the minimum distance, clamped at the maximum, rolloff 1,
//     pan from direction; Doppler is not emulated); at 0, the game computes volume, pan and frequency itself (`Update3DSoundVoices`).
//   - Primary buffer: 22050 Hz, stereo, 16-bit; the output format of `render`.
//
// All methods are safe between the game thread and the audio output thread (one mutex).
class SoundDevice {
 public:
  static constexpr uint16_t kNone = 0xFFFF;
  static constexpr size_t kBufferCount = 0xA0;
  static constexpr size_t kVoiceCount = 0x10;
  static constexpr uint32_t kOutputRate = 0x5622;

  // The eight values of a 3D voice (`SetSoundVoice3DParameters`, `PlaySound3D`).
  struct Voice3dParams {
    float position[3] = {};
    float velocity[3] = {};
    float minDistance = 0;
    float maxDistance = 0;
  };
  // `Set3DListenerPosition`: twelve floats (the front vector is normalized and kept for the software path).
  struct Listener {
    float position[3] = {};
    float top[3] = {0, 1, 0};
    float front[3] = {0, 0, 1};
    float velocity[3] = {};
  };

  // PCM sound, 8 or 16 bits, mono or stereo.
  struct Pcm {
    uint16_t channels = 1;
    uint16_t bitsPerSample = 16;
    uint32_t sampleRate = 22050;
    std::vector<uint8_t> bytes;
  };

  // `CreateVoiceBuffer` (0x46c740) plus the fill of `CreateSoundBuffer`: first free buffer, `kNone` if none.
  uint16_t createBuffer(const formats::Wav& wav);
  uint16_t createBuffer(Pcm pcm);
  // Shared sound (reloading a scene does not copy its sounds again).
  uint16_t createBuffer(std::shared_ptr<const Pcm> pcm);
  // `ReleaseSoundBuffer` (0x46c8b0): also stops and frees the 3D voices playing this buffer.
  bool releaseBuffer(uint16_t index);
  // `PlaySoundBuffer` (0x46ca40): `restart` rewinds (`SetCurrentPosition(0)`).
  bool play(uint16_t index, bool looping, bool restart);
  bool stop(uint16_t index);                         // `StopSoundBuffer` (0x46cae0)
  bool setVolume(uint16_t index, int32_t volume);    // `ApplySoundBufferVolume` (0x46cbb0)
  bool setPan(uint16_t index, int32_t pan);          // `SetSoundBufferPan` (0x46cb70)
  bool setFrequency(uint16_t index, uint32_t hz);    // `SetSoundBufferFrequency` (0x46cbf0) (0: the sound's rate)
  uint32_t frequency(uint16_t index) const;          // `GetSoundBufferFrequency` (0x46cc30)
  bool isPlaying(uint16_t index) const;              // `GetSoundBufferStatus` (0x46d5e0)
  // Sound duration; `ComputeWaveDurationMilliseconds` (0x46cc70) is not ported as is (its decompilation is unusable).
  uint32_t durationMs(uint16_t index) const;
  size_t bufferCount() const;                        // `GetVoiceBufferCount` (0x46c1b0)

  // `PlaySound3D` (0x46cdc0): voice index (-1: none free or no buffer). Null `params`: unpositioned voice (flag 4). `owner` goes to +0x38
  // (`FindActiveSoundVoice`).
  int playSound3D(uint16_t sound, bool looping, const Voice3dParams* params, uint32_t owner);
  void setVoice3dParams(int voice, const Voice3dParams& params);   // `SetSoundVoice3DParameters` (0x46cfc0)
  void setListener(const Listener& listener);                      // `Set3DListenerPosition` (0x46d080)
  std::array<float, 3> listenerPosition() const;                   // `Get3DListenerPosition` (0x46d200)
  void update3DVoices();                                           // `Update3DSoundVoices` (0x46d250), once per frame
  int findVoice(uint16_t sound, uint32_t owner) const;             // `FindActiveSoundVoice` (0x46cd10)
  bool freeVoice(int voice);                                       // `FreeSoundVoice` (0x46cd40)
  void releaseVoicesOf(uint16_t sound);                            // `ReleaseAllVoiceBuffers` (0x46c330)
  int activeVoiceCount() const;                                    // `CountActiveVoices` (0x46c190)
  void pauseAllVoices();                                           // `PauseAllVoices` (0x46c290)
  void resumeAllVoices();                                          // `ResumeAllVoices` (0x46c2c0)
  void setAllVoiceVolume(uint32_t percent);                        // `SetAllVoiceVolume` (0x46c1c0) (0..100 -> 0..-10 000)
  int32_t voiceVolume() const;                                     // `g_nVoiceVolume` (0x53b31c)
  void set3dMode(bool enabled);                                    // `SetSound3DMode` (0x46d660) (minus recreating buffers)
  bool mode3d() const;
  // Voice state for tests and tools.
  struct VoiceState {
    bool active = false, playing = false;
    int32_t volume = 0, pan = 0;
    uint32_t frequency = 0;  // 0: the sound's rate
    float previousDistance = 0;
    uint32_t flags = 0;
  };
  VoiceState voiceState(int voice) const;

  // Music or voice stream: a buffer fed by an `AdpStream` (`StartMusicStream` / `StartSecondaryAudioStream` create an 8 s buffer refilled
  // every 15 ms by `ServiceAudioStreamBuffer` 0x42cc40). At end of file it restarts (`looping`, `+0x80`) or plays silence until stopped
  // (`+0x84` set: `streamEnded`).
  uint16_t createStream(AdpStream stream, bool looping);
  // `+0x74`: output bytes played since start (drives voice lip-sync, `UpdateMusicStream`).
  uint64_t streamPlayedBytes(uint16_t index) const;
  bool streamEnded(uint16_t index) const;

  // Mixes `frames` stereo samples at 22050 Hz.
  void render(int16_t* out, size_t frames);

 private:
  struct Buffer {
    std::shared_ptr<const Pcm> pcm;
    std::shared_ptr<AdpStream> stream;  // stream buffer
    bool streamLooping = false, streamEnded = false;
    std::vector<int16_t> streamPcm;     // decoded output not yet played
    size_t streamPos = 0;
    uint64_t streamPlayed = 0;
    bool playing = false, looping = false;
    double cursor = 0;                  // in source samples
    int32_t volume = 0, pan = 0;
    uint32_t frequency = 0;             // 0: the sound's rate
    // DirectSound3D (mode 1, `DS3DMODE_NORMAL`): gain and direction from the last `update3DVoices`; a voice without params is
    // `DS3DMODE_DISABLE`.
    bool spatial = false;
    float gain3d = 1, balance3d = 0;
  };
  struct VoiceRecord {      // 0x40 bytes
    std::optional<Buffer> buffer;  // +0x04 (duplicated buffer)
    Voice3dParams params;          // +0x08..+0x27
    float previousDistance = -1;   // +0x28
    float frequency = 0;           // +0x2C
    uint32_t flags = 0;            // +0x30: 1 to start, 2 loop, 4 unpositioned, 8 paused
    int32_t sound = -1;            // +0x34
    uint32_t owner = 0;            // +0x38
  };

  uint16_t addBuffer(Buffer b);
  void freeVoiceLocked(VoiceRecord& v);
  void spatialize(VoiceRecord& v);
  bool setVolumeOf(Buffer& b, int32_t volume);
  bool setPanOf(Buffer& b, int32_t pan);
  bool setFrequencyOf(Buffer& b, uint32_t hz);
  void mixBuffer(Buffer& b, float* acc, size_t frames);
  bool sampleAt(Buffer& b, size_t frame, float& left, float& right);

  mutable std::mutex mutex_;
  std::array<std::optional<Buffer>, kBufferCount> buffers_;
  std::array<VoiceRecord, kVoiceCount> voices_;
  Listener listener_;
  float listenerFront_[3] = {0, 0, 1};  // 0x0053b7bc: normalized front
  int32_t voiceVolume_ = 0;
  bool mode3d_ = true;
  std::vector<float> mix_;
};

}  // namespace omikron::audio
