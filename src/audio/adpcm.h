#pragma once

#include <cstddef>
#include <cstdint>

namespace omikron::audio {

// 4-bit ADPCM decoders for secondary streams (`TRACKS\*.ADP`, `VOICEOFF\*.ADP`, `MORPH\*.3DM`). All write interleaved
// 16-bit stereo PCM (`ParseMusicStreamHeader`, 0x42c300, forces `nChannels = 2`); mono streams duplicate each sample.
//
// `DecodeMusicFrame` (0x42d960) picks a family from the header mode:
//   - modes 0 and 1: IMA-like (89-entry step table, 0x4bcc50) but WITHOUT the standard `step / 8` rounding term:
//     `diff = (step * (code & 7)) >> 2`. Shipped files only use these.
//   - modes 2 and 3: two-sample predictor ADPCM ("XA"-style filters, 0x4d0db8), one header byte (filter, shift) per
//     block; byte 0x80 ends the stream. Unused by shipped files.

// IMA state, laid out like `+0x08..+0x1F` of the original stream state (4th argument of `DecodeAdpcmMono/Stereo`).
struct ImaState {
  int16_t sample[2] = {};   // +0x00 left (or mono), +0x04 right
  int8_t index[2] = {};     // +0x02, +0x06
  uint32_t lowNibble = 0;   // +0x08 (mono): 1 while the low nibble of `held` is still to read
  int32_t held = 0;         // +0x0C (mono): current byte, sign-extended (`(int)(char)`)
  uint32_t bytesRead = 0;   // +0x10
  uint32_t bytesOut = 0;    // +0x14: cumulative output bytes requested
};

// Filter decoder state, laid out like `+0x18..+0x43` of the stream state (relative to `state + 8`, as the original passes).
struct FilterState {
  uint32_t counter = 0;     // +0x18: mono, samples left in the block (0: header next); stereo, position 0..63 in the block
  int32_t prev1[2] = {};    // +0x1C / +0x30: last UNCLAMPED sample (the original keeps history before saturation)
  int32_t prev2[2] = {};    // +0x20 / +0x34
  uint32_t shift[2] = {};   // +0x24 / +0x38
  uint32_t filter[2] = {};  // +0x28 / +0x3C
  uint32_t held[2] = {};    // +0x2C / +0x40: byte whose high nibble is still to read
};

// `DecodeAdpcmMono` (0x483200): `outBytes` rounded up to a multiple of 4 (one stereo sample per nibble), HIGH nibble first.
// `src` advances by the bytes read.
void decodeImaMono(const uint8_t*& src, int16_t* out, uint32_t outBytes, ImaState& state);
// `DecodeAdpcmStereo` (0x483340): one byte per stereo sample, high nibble = left, low = right.
void decodeImaStereo(const uint8_t*& src, int16_t* out, uint32_t outBytes, ImaState& state);

// `DecodeNibbleAudioSpan` (0x483850, mode 2): decodes while `outBytes` (-4 per sample) and `inBytes` (-1 per byte) allow;
// also stops before a header byte with bit 7 set. Returns false on a filter > 4 (the original writes to address 0).
bool decodeFilterMono(const uint8_t*& src, int16_t*& out, int32_t& outBytes, int32_t& inBytes, FilterState& state);
// `DecodeStereoAudioPair` (0x483520, mode 3): 32-byte blocks (left and right headers, then 30 bytes = 60 interleaved
// samples), `outBytes` -2 per single-channel sample.
bool decodeFilterStereo(const uint8_t*& src, int16_t*& out, int32_t& outBytes, int32_t& inBytes, FilterState& state);

}  // namespace omikron::audio
