#include "formats/wav.h"

#include <cstring>

#include "core/orig_addr.h"

namespace omikron::formats {

namespace {

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
uint32_t rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }

}  // namespace

Result<Wav> parseWav(std::span<const uint8_t> file) {
  ORIG_ADDR(0x0049f830);  // CreateSoundBuffer
  if (file.empty()) return fail("bad filesize !");
  size_t pos = 0;
  if (file.size() < 0x14) return fail("read error in header !");
  if (std::memcmp(file.data(), "RIFF", 4) != 0 || std::memcmp(file.data() + 8, "WAVEfmt ", 8) != 0) return fail("bad wav format !");
  pos = 0x14;
  if (file.size() - pos < 0x10) return fail("read error in pcm header !");
  Wav wav;
  wav.formatTag = rd16(file.data() + pos);
  if (wav.formatTag != 1) return fail("bad wav format !");
  wav.channels = rd16(file.data() + pos + 2);
  wav.samplesPerSec = rd32(file.data() + pos + 4);
  wav.avgBytesPerSec = rd32(file.data() + pos + 8);
  wav.blockAlign = rd16(file.data() + pos + 12);
  wav.bitsPerSample = rd16(file.data() + pos + 14);
  pos += 0x10;
  // The "dummy byte for extended header": a zero word is skipped, a non-zero one is reread as the next chunk start.
  if (file.size() - pos < 2) return fail("cant read dummy byte for extended header !");
  if (rd16(file.data() + pos) == 0) pos += 2;
  for (;;) {
    if (file.size() - pos < 8) return fail("read error in data header !");
    const uint32_t id = rd32(file.data() + pos);
    const uint32_t size = rd32(file.data() + pos + 4);
    pos += 8;
    if (id == 0x61746164) {  // "data"
      if (file.size() - pos < size) return fail("read error in wave file !");
      wav.data = file.subspan(pos, size);
      return wav;
    }
    // `fseek(SEEK_CUR)` past the end succeeds; reading the next header is what fails.
    if (file.size() - pos < size) return fail("read error in data header !");
    pos += size;
  }
}

}  // namespace omikron::formats
