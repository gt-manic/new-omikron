#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "core/result.h"

namespace omikron::formats {

// PCM `.WAV` sound (`SOUNDS\*.wav`, `I2D\sounds\*.wav`, `.SCX` WAV blocks). Only the base `WAVEFORMAT` and the first `data` chunk are
// read. The `fmt ` chunk size is ignored: after its 16 bytes, a 16-bit word is read and, if non-zero, taken as the start of the next
// chunk, else skipped (the zero `cbSize` of an 18-byte `fmt `). Chunks are then walked by `8 + size`, without the odd-size pad byte.
struct Wav {
  uint16_t formatTag = 0;      // always 1 (PCM); anything else is "bad wav format"
  uint16_t channels = 0;
  uint32_t samplesPerSec = 0;
  uint32_t avgBytesPerSec = 0;
  uint16_t blockAlign = 0;
  uint16_t bitsPerSample = 0;
  std::span<const uint8_t> data;  // samples, inside the buffer given to `parseWav`
};

// File parsing of `CreateSoundBuffer` and its copy `LoadWaveSoundFile` (0x49f2d0), which keeps the samples in memory. For a `.SCX`
// block, `LoadWavFromFileHandle` (0x49fc80) reads from the current file position: pass the block. Error messages are the original's.
Result<Wav> parseWav(std::span<const uint8_t> file);

}  // namespace omikron::formats
