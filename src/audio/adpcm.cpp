#include "audio/adpcm.h"

#include "core/orig_addr.h"

namespace omikron::audio {

namespace {

// `g_dwAdpcmStepSizeTable` (0x4bcc50), the standard IMA table.
constexpr int32_t kStep[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,    31,    34,    37,    41,    45,    50,    55,    60,
    66,    73,    80,    88,    97,    107,   118,   130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,   544,
    598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,  2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,
    5358,  5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
// Index adjustment (0x4bcc10).
constexpr int32_t kIndexAdjust[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};
// 0x4d0db8: (k0, k1) per filter; prediction = `(prev1 * k0 + prev2 * k1) / 64`, truncated toward zero.
constexpr int32_t kFilter[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};

// One IMA nibble: the index is adjusted (clamped to 0..88) BEFORE the diff, which uses the old step.
inline int32_t imaNibble(uint32_t code, int32_t& sample, int32_t& index, int32_t step) {
  index += kIndexAdjust[code & 0xF];
  if (index < 0)
    index = 0;
  else if (index > 0x58)
    index = 0x58;
  int32_t diff = 0;
  if (code & 4) diff = step * 4;
  if (code & 2) diff += step * 2;
  if (code & 1) diff += step;
  diff >>= 2;
  if (code & 8) diff = -diff;
  sample += diff;
  if (sample >= 0x8000)
    sample = 0x7FFF;
  else if (sample < -0x8000)
    sample = -0x8000;
  return kStep[index];
}

inline int16_t saturate(int32_t v) { return static_cast<int16_t>(v > 0x7FFF ? 0x7FFF : (v < -0x8000 ? -0x8000 : v)); }

inline int32_t predict(int32_t p1, int32_t p2, uint32_t filter) {
  const int32_t x = p1 * kFilter[filter][0] + p2 * kFilter[filter][1];
  return (x + ((x >> 31) & 0x3F)) >> 6;
}

}  // namespace

void decodeImaMono(const uint8_t*& src, int16_t* out, uint32_t outBytes, ImaState& state) {
  ORIG_ADDR(0x00483200);  // DecodeAdpcmMono
  int32_t index = state.index[0];
  int32_t step = kStep[index];
  int32_t sample = state.sample[0];
  uint32_t low = state.lowNibble;
  int32_t held = state.held;
  state.bytesOut += outBytes;
  if (static_cast<int32_t>(outBytes) > 0) {
    for (uint32_t n = (outBytes + 3) >> 2; n != 0; --n) {
      uint32_t code = static_cast<uint32_t>(held);
      if (low == 0) {
        held = static_cast<int8_t>(*src++);
        ++state.bytesRead;
        code = static_cast<uint32_t>(held >> 4);
      }
      low = low == 0 ? 1 : 0;
      step = imaNibble(code, sample, index, step);
      out[0] = out[1] = static_cast<int16_t>(sample);
      out += 2;
    }
  }
  state.sample[0] = static_cast<int16_t>(sample);
  state.index[0] = static_cast<int8_t>(index);
  state.held = held;
  state.lowNibble = low;
}

void decodeImaStereo(const uint8_t*& src, int16_t* out, uint32_t outBytes, ImaState& state) {
  ORIG_ADDR(0x00483340);  // DecodeAdpcmStereo
  int32_t indexL = state.index[0], indexR = state.index[1];
  int32_t stepL = kStep[indexL], stepR = kStep[indexR];
  int32_t left = state.sample[0], right = state.sample[1];
  state.bytesOut += outBytes;
  if (static_cast<int32_t>(outBytes) > 0) {
    for (uint32_t n = (outBytes + 3) >> 2; n != 0; --n) {
      const uint32_t b = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(*src++)));
      ++state.bytesRead;
      stepL = imaNibble(static_cast<uint32_t>(static_cast<int32_t>(b) >> 4), left, indexL, stepL);
      out[0] = static_cast<int16_t>(left);
      stepR = imaNibble(b, right, indexR, stepR);
      out[1] = static_cast<int16_t>(right);
      out += 2;
    }
  }
  state.index[0] = static_cast<int8_t>(indexL);
  state.sample[0] = static_cast<int16_t>(left);
  state.sample[1] = static_cast<int16_t>(right);
  state.index[1] = static_cast<int8_t>(indexR);
}

bool decodeFilterMono(const uint8_t*& src, int16_t*& out, int32_t& outBytes, int32_t& inBytes, FilterState& state) {
  ORIG_ADDR(0x00483850);  // DecodeNibbleAudioSpan
  uint32_t filter = state.filter[0], shift = state.shift[0], held = state.held[0];
  int32_t p1 = state.prev1[0], p2 = state.prev2[0];
  uint32_t counter = state.counter;
  bool ok = true;
  while (outBytes != 0) {
    if (counter == 0) {
      if (inBytes == 0 || (*src & 0x80) != 0) break;
      const uint8_t b = *src++;
      filter = b >> 4;
      shift = b & 0xF;
      --inBytes;
      if (filter > 4) {
        ok = false;
        break;
      }
      counter = 0x1E;
      continue;
    }
    int16_t code;
    if ((counter & 1) == 0) {
      if (inBytes == 0) break;
      held = *src++;
      --inBytes;
      code = static_cast<int16_t>(held << 12);
    } else {
      code = static_cast<int16_t>((held & 0xF0) << 8);
    }
    const int32_t value = predict(p1, p2, filter) + (static_cast<int32_t>(code) >> (shift & 0x1F));
    out[0] = out[1] = saturate(value);
    out += 2;
    --counter;
    outBytes -= 4;
    p2 = p1;
    p1 = value;
  }
  state.shift[0] = shift;
  state.counter = counter;
  state.held[0] = held;
  state.prev2[0] = p2;
  state.filter[0] = filter;
  state.prev1[0] = p1;
  return ok;
}

bool decodeFilterStereo(const uint8_t*& src, int16_t*& out, int32_t& outBytes, int32_t& inBytes, FilterState& state) {
  ORIG_ADDR(0x00483520);  // DecodeStereoAudioPair
  uint32_t counter = state.counter;
  bool ok = true;
  while (outBytes != 0) {
    if (counter < 4) {
      // Positions 0 (left header) and 2 (right header).
      if (inBytes == 0 || (*src & 0x80) != 0) break;
      const uint8_t b = *src++;
      const int ch = counter == 0 ? 0 : 1;
      if ((b >> 4) > 4) {
        ok = false;
        break;
      }
      state.shift[ch] = b & 0xF;
      state.filter[ch] = b >> 4;
      counter += 2;
      --inBytes;
      continue;
    }
    if ((counter & 1) == 0 && inBytes == 0) break;
    const int ch = static_cast<int>(counter & 1);
    int16_t code;
    if ((counter & 2) == 0) {  // positions 0 and 1 mod 4: new byte, low nibble first
      state.held[ch] = *src++;
      --inBytes;
      code = static_cast<int16_t>(state.held[ch] << 12);
    } else {
      code = static_cast<int16_t>((state.held[ch] & 0xF0) << 8);
    }
    const int32_t value = predict(state.prev1[ch], state.prev2[ch], state.filter[ch]) + (static_cast<int32_t>(code) >> (state.shift[ch] & 0x1F));
    state.prev2[ch] = state.prev1[ch];
    state.prev1[ch] = value;
    *out++ = saturate(value);
    counter = (counter + 1) & 0x3F;
    outBytes -= 2;
  }
  state.counter = counter;
  return ok;
}

}  // namespace omikron::audio
