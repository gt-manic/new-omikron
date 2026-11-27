#include "formats/lzss.h"

#include "core/orig_addr.h"

namespace omikron::formats {

Result<size_t> decompressLzss(std::span<const uint8_t> src, std::span<uint8_t> dst) {
  ORIG_ADDR(0x004b4b40);  // DecompressLZSS

  const size_t n = src.size();
  if (n < 2) return fail("LZSS: stream too short");
  if (dst.empty()) return fail("LZSS: empty output buffer");

  size_t out = 0;
  dst[out++] = src[0];  // first literal, outside the flag bytes
  uint8_t flags = src[1];
  int bits = 8;
  size_t i = 2;

  while (i < n) {
    if ((flags & 0x80) == 0) {
      if (out >= dst.size()) return fail("LZSS: output overflow");
      dst[out++] = src[i++];
    } else {
      const uint8_t token = src[i++];
      const unsigned kind = token & 3;
      const size_t val = token >> 2;

      if (kind == 0) {  // RLE: repeat the last byte val + 2 times
        const size_t length = val + 2;
        if (out + length > dst.size()) return fail("LZSS: output overflow");
        const uint8_t last = dst[out - 1];
        for (size_t k = 0; k < length; ++k) dst[out++] = last;
      } else {  // back-reference of val + 3 bytes
        size_t offset = 0;
        if (kind == 1) {  // 1 byte: distance 1..256
          if (i + 1 > n) return fail("LZSS: truncated reference");
          offset = 1 + src[i];
          i += 1;
        } else if (kind == 2) {  // 2 bytes, big-endian: distance 1..65536
          if (i + 2 > n) return fail("LZSS: truncated reference");
          offset = 1 + src[i + 1] + static_cast<size_t>(src[i]) * 0x100;
          i += 2;
        } else {  // 1 byte: distance in multiples of 256, without the +1 of kinds 1 and 2
          if (i + 1 > n) return fail("LZSS: truncated reference");
          offset = static_cast<size_t>(src[i]) * 0x100;
          i += 1;
        }
        const size_t length = val + 3;
        if (offset == 0 || offset > out) return fail("LZSS: reference before start of output");
        if (out + length > dst.size()) return fail("LZSS: output overflow");
        // Byte by byte: source and destination may overlap.
        for (size_t k = 0; k < length; ++k, ++out) dst[out] = dst[out - offset];
      }
    }

    if (--bits == 0) {
      // Deviation: the original reads the next byte even past the end.
      if (i < n) flags = src[i++];
      bits = 8;
    } else {
      flags = static_cast<uint8_t>(flags << 1);
    }
  }
  return out;
}

}  // namespace omikron::formats
