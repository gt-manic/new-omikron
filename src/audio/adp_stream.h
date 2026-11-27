#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "audio/adpcm.h"
#include "core/result.h"

namespace omikron::audio {

// Secondary stream decoder (`TRACKS\*.ADP` music, `VOICEOFF\*.ADP` and `MORPH\*.3DM` voices): the 0x38F-word stream state
// (`g_dwMusicStreamState` 0x4e9990 for music, `g_pAudioStreamState` 0x4ea7d0 for voice) reduced to what decoding reads, on a file held
// in memory. The original reads music from memory (word 0 non-zero) and voice via `mmioRead` (word 0 zero); decoded bytes are the same.
//
// Output is always 16-bit stereo PCM (4 bytes per sample) at `outputRate()`. Each frame holds, per track, an `f32[3]` (linked track
// only) and a quaternion, then `vertexCount` 0x18-byte vertices, then `frameSize` ADPCM bytes. Motion data is skipped (faces are read
// by `formats::Morph3dm`); the motion frame ring (`+0x950`, `+0xE24`, `+0xE20`) and root displacement sum (`+0xD4`) are not ported.
class AdpStream {
 public:
  // Set by `ConfigureAudioStream` (0x42bd90, voice: 22080 Hz, mono, 30 frames/s) or `StartMusicStream` (0x42bec0, music: 22050 Hz,
  // stereo, 30).
  struct Config {
    uint32_t sampleRate = 22080;  // +0x88
    uint32_t channels = 1;        // +0x8C: 1 mono, 2 stereo; header mode 0 keeps it
    uint32_t framesPerSecond = 30;  // +0x94
  };
  static constexpr Config kVoice = {0x5640, 1, 0x1E};
  static constexpr Config kMusic = {0x5622, 2, 0x1E};

  // `ParseMusicStreamHeader` (0x42c300): word 0 sets the output rate (21600 Hz for modes 2 and 3), the frame count comes from the file
  // size, then the stream is rewound. `rootTrackId`: track id of the character's root node (`*(*object + 0xC)`), selecting the linked
  // track (no effect on audio).
  static Result<AdpStream> open(std::shared_ptr<const std::vector<uint8_t>> file, Config config, uint32_t rootTrackId = 0xFFFFFFFF);

  uint32_t outputRate() const { return outputRate_; }
  // DirectSound buffer size: 8 seconds of output, 4-byte aligned (`+0x6C`).
  uint32_t ringBytes() const { return ringBytes_; }
  // `+0x940`: frame count from the file size (a float in the original).
  uint32_t frameCount() const { return frameCount_; }
  // `+0xA8`: frames whose audio is fully decoded.
  uint32_t framesDecoded() const { return frameIndex_; }
  uint32_t mode() const { return mode_; }
  // State counters `+0x98`, `+0xA4`, `+0xA8`, `+0xAC`, `+0xB0` (compared with the machine code by tests).
  std::array<uint32_t, 5> counters() const { return {remaining_, frameLeft_, frameIndex_, partial_, consumed_}; }

  // `ResetMusicStream` (0x42d8b0): rewinds, clears ADPCM state and counters (the header is read again).
  void reset();
  // `DecodeMusicFrame` (0x42d960): decodes at most `bytes` output bytes and returns the count produced (fewer at end of file).
  // Deviation: a truncated or inconsistent file is an error; the original loops forever or stops on `FatalErrorExit`.
  Result<uint32_t> decode(int16_t* out, uint32_t bytes);

 private:
  bool readSkip(uint32_t n);
  Result<bool> readHeader();
  Result<bool> startFrame();

  std::shared_ptr<const std::vector<uint8_t>> file_;
  Config config_;
  uint32_t rootTrackId_ = 0xFFFFFFFF;
  uint32_t outputRate_ = 0;
  uint32_t ringBytes_ = 0;
  uint32_t frameCount_ = 0;

  // Stream state (byte offsets in the original).
  uint32_t mode_ = 0;             // +0x04
  ImaState ima_;                  // +0x08..+0x1F
  FilterState filter_;            // +0x20..+0x4B
  uint32_t decoder_ = 1;          // +0x8C: 1 mono, 2 stereo (set by the header mode)
  uint32_t expand_ = 8;           // +0x90: output bytes per input byte (8 mono, 4 stereo)
  uint32_t remaining_ = 0;        // +0x98: unconsumed file bytes (a partly used byte still counts)
  bool headerRead_ = false;       // +0xA0
  uint32_t frameLeft_ = 0;        // +0xA4: ADPCM bytes left in the current frame
  uint32_t frameIndex_ = 0;       // +0xA8
  uint32_t partial_ = 0;          // +0xAC: output bytes already produced from the partly used input byte
  uint32_t consumed_ = 0;         // +0xB0
  size_t read_ = 0;               // +0xE2C: read position
  uint32_t frameSize_ = 0;        // +0x934
  uint32_t vertexCount_ = 0;      // +0x938
  uint32_t trackCount_ = 0;       // +0x948
  int linkedTrack_ = 0;           // +0x95C: last track whose id is `rootTrackId`; kept across streams (not cleared by `ResetMusicStream`)
};

}  // namespace omikron::audio
