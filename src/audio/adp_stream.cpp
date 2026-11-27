#include "audio/adp_stream.h"

#include <cmath>
#include <cstring>

#include "core/orig_addr.h"

namespace omikron::audio {

namespace {

uint32_t rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }

}  // namespace

Result<AdpStream> AdpStream::open(std::shared_ptr<const std::vector<uint8_t>> file, Config config, uint32_t rootTrackId) {
  ORIG_ADDR(0x0042c300);  // ParseMusicStreamHeader
  if (!file || file->size() < 16) return fail("ADP stream: truncated header");
  AdpStream s;
  s.file_ = std::move(file);
  s.config_ = config;
  s.rootTrackId_ = rootTrackId;
  const uint8_t* p = s.file_->data();
  const uint32_t word0 = rd32(p), vertices = rd32(p + 4), tracks = rd32(p + 12);
  // The header has no reliable frame count (word 0x14 is zero); unsigned division, as the original.
  const uint32_t frameBytes = (word0 & 0xFFFFFF) + vertices * 0x18 + 0xC + tracks * 0x10;
  if (frameBytes != 0) s.frameCount_ = static_cast<uint32_t>(static_cast<uint32_t>(s.file_->size()) - tracks * 4 - 16) / frameBytes;
  s.decoder_ = config.channels;
  s.expand_ = config.channels == 1 ? 8 : 4;
  const uint32_t mode = word0 >> 24;
  s.outputRate_ = (mode > 1 && mode < 4) ? 0x5460 : config.sampleRate;
  const uint32_t bytesPerSec = (16u * 2u * s.outputRate_) >> 3;
  uint32_t ring = static_cast<uint32_t>(std::ceil(static_cast<double>(bytesPerSec) * 8.0));  // 8 seconds (double at 0x4bc298)
  if (ring & 3) ring = (ring & ~3u) + 4;
  s.ringBytes_ = ring;
  s.reset();
  return s;
}

void AdpStream::reset() {
  ORIG_ADDR(0x0042d8b0);  // ResetMusicStream
  remaining_ = static_cast<uint32_t>(file_->size());
  read_ = 0;
  ima_ = {};
  filter_ = {};
  headerRead_ = false;
  frameLeft_ = 0;
  frameIndex_ = 0;
  partial_ = 0;
  consumed_ = 0;
  mode_ = 0;
}

bool AdpStream::readSkip(uint32_t n) {
  // `ReadMusicStreamBytes` (0x42e290). Deviation: from memory, a read longer than the rest loops forever in the original.
  if (n > remaining_) return false;
  read_ += n;
  remaining_ -= n;
  return true;
}

Result<bool> AdpStream::readHeader() {
  headerRead_ = true;
  if (remaining_ < 16) return fail("ADP stream: truncated header");
  const uint8_t* p = file_->data() + read_;
  const uint32_t word0 = rd32(p);
  mode_ = word0 >> 24;
  if (mode_ == 1 || mode_ == 3) {
    decoder_ = 2;
    expand_ = 4;
  } else if (mode_ == 2) {
    decoder_ = 1;
    expand_ = 8;
  }
  frameSize_ = word0 & 0xFFFFFF;
  vertexCount_ = rd32(p + 4);
  trackCount_ = rd32(p + 12);
  if (vertexCount_ > 200) return fail("Game internal error : too much voices");
  if (trackCount_ > 0x1E) return fail("Game internal error : too much tracks");
  const uint32_t header = 16 + 4 * trackCount_;
  if (remaining_ < header) return fail("ADP stream: truncated track ids");
  for (uint32_t i = 0; i < trackCount_; ++i)
    if (rd32(p + 16 + 4 * i) == rootTrackId_) linkedTrack_ = static_cast<int>(i);
  read_ += header;
  remaining_ -= header;
  return true;
}

Result<bool> AdpStream::startFrame() {
  for (uint32_t i = 0; i < trackCount_; ++i) {
    if (static_cast<uint32_t>(linkedTrack_) == i && !readSkip(0xC)) return fail("ADP stream: truncated frame");
    if (!readSkip(0x10)) return fail("ADP stream: truncated frame");
  }
  if (!readSkip(vertexCount_ * 0x18)) return fail("ADP stream: truncated frame");
  frameLeft_ = frameSize_;
  return true;
}

Result<uint32_t> AdpStream::decode(int16_t* out, uint32_t bytes) {
  ORIG_ADDR(0x0042d960);  // DecodeMusicFrame
  if (!headerRead_) {
    auto h = readHeader();
    if (!h) return Error{h.error()};
  }
  uint8_t* dst = reinterpret_cast<uint8_t*>(out);
  if (mode_ < 2) {
    uint32_t limit = remaining_ * expand_;
    if (bytes <= limit) limit = bytes;
    uint32_t done = 0;
    while (done < limit) {
      if (frameLeft_ == 0) {
        auto f = startFrame();
        // Truncated last frame (common in `MORPH`): via `mmio` the original returns 0 with `*param_3` = output already written; we return
        // that output and the error comes on the next call.
        if (!f) return done != 0 ? Result<uint32_t>(done) : Error{f.error()};
      }
      uint32_t inBytes = remaining_;
      uint32_t extra = 0;
      if (partial_ != 0) {
        inBytes -= 1;
        extra = expand_ - partial_;
      }
      uint32_t n = inBytes * expand_ + extra;
      const uint32_t want = limit - done;
      if (want < n) {
        inBytes = want / expand_;
        extra = want - inBytes * expand_;
        n = want;
      }
      const uint32_t frameLimit = expand_ * frameLeft_ - partial_;
      if (frameLimit < n) {
        inBytes = frameLimit / expand_;
        extra = frameLimit - inBytes * expand_;
        n = frameLimit;
      }
      // No audio left: the `remaining x expand` bound also counts motion data, and many `MORPH` files end on a motion-only frame. From
      // memory the original loops forever here; via `mmio`, `mmioAdvance` with no bytes returns 0. We return what was produced (the next
      // call returns 0); otherwise the audio thread spins holding the device lock and the game freezes.
      if (n == 0) break;
      const uint8_t* src = file_->data() + read_;
      const uint8_t* before = src;
      if (decoder_ == 1)
        decodeImaMono(src, reinterpret_cast<int16_t*>(dst + done), n, ima_);
      else if (decoder_ == 2)
        decodeImaStereo(src, reinterpret_cast<int16_t*>(dst + done), n, ima_);
      read_ += static_cast<size_t>(src - before);
      done += n;
      remaining_ -= inBytes;
      consumed_ += inBytes;
      partial_ += extra;
      frameLeft_ -= inBytes;
      if (partial_ >= expand_) {
        partial_ -= expand_;
        remaining_ -= 1;
        frameLeft_ -= 1;
        consumed_ += 1;
      }
      if (frameLeft_ == 0) ++frameIndex_;
    }
    return done;
  }
  // Modes 2 and 3: filter decoder, bounded by the 15 sample bytes of each 16-byte block.
  uint32_t limit = ((expand_ * 0xF) >> 4) * remaining_;
  if (bytes <= limit) limit = bytes;
  int32_t outLeft = static_cast<int32_t>(limit);
  int16_t* cursor = out;
  while (outLeft != 0) {
    if (frameLeft_ == 0) {
      auto f = startFrame();
      if (!f) return Error{f.error()};
    }
    int32_t avail = static_cast<int32_t>(remaining_);
    if (static_cast<int32_t>(frameLeft_) < avail) avail = static_cast<int32_t>(frameLeft_);
    if (outLeft < avail) avail = outLeft;  // the original compares output bytes with input bytes
    int32_t budget = avail;
    const uint8_t* src = file_->data() + read_;
    const uint8_t* before = src;
    const int32_t outBefore = outLeft;
    const bool ok = decoder_ == 1 ? decodeFilterMono(src, cursor, outLeft, budget, filter_) : decodeFilterStereo(src, cursor, outLeft, budget, filter_);
    if (!ok) return fail("ADP stream: invalid filter");
    read_ += static_cast<size_t>(src - before);
    remaining_ += static_cast<uint32_t>(budget - avail);
    frameLeft_ += static_cast<uint32_t>(budget - avail);
    if (frameLeft_ == 0) ++frameIndex_;
    if (outLeft == outBefore && budget == avail) return fail("ADP stream: final block (the original loops forever)");
  }
  return static_cast<uint32_t>(reinterpret_cast<uint8_t*>(cursor) - dst);
}

}  // namespace omikron::audio
