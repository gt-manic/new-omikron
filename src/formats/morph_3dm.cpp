#include "formats/morph_3dm.h"

#include <cstring>

#include "core/orig_addr.h"

namespace omikron::formats {

namespace {

uint32_t read32(const std::vector<uint8_t>& b, size_t offset) {
  uint32_t v = 0;
  std::memcpy(&v, b.data() + offset, 4);
  return v;
}

}  // namespace

// The frame count ignores the header: (size - 16 - 4 x tracks) / frame size. The linked track is the LAST match.
Result<Morph3dm> parseMorph3dm(std::vector<uint8_t> file, uint32_t rootTrackId, int previousLinked) {
  ORIG_ADDR(0x0042c300);  // ParseMusicStreamHeader
  ORIG_ADDR(0x0042d960);  // DecodeMusicFrame (header part)
  if (file.size() < 16) return Error{"3DM: file too short"};
  Morph3dm m;
  const uint32_t first = read32(file, 0);
  m.mode = first >> 24;
  m.frameSize = first & 0xFFFFFF;
  m.vertexCount = read32(file, 4);
  m.headerFrames = read32(file, 8);
  m.trackCount = read32(file, 12);
  if (m.vertexCount > 200) return Error{"3DM: too many vertices (" + std::to_string(m.vertexCount) + ")"};
  if (m.trackCount > 0x1E) return Error{"3DM: too many tracks (" + std::to_string(m.trackCount) + ")"};
  if (file.size() < 16 + 4 * static_cast<size_t>(m.trackCount)) return Error{"3DM: truncated track ids"};
  m.linkedTrack = previousLinked;
  for (uint32_t t = 0; t < m.trackCount; ++t) {
    const uint32_t id = read32(file, 16 + 4 * static_cast<size_t>(t));
    m.trackIds.push_back(id);
    if (id == rootTrackId) m.linkedTrack = static_cast<int>(t);
  }
  m.frameBytes = static_cast<size_t>(m.frameSize) + static_cast<size_t>(m.vertexCount) * 0x18 + 0xC + static_cast<size_t>(m.trackCount) * 0x10;
  m.dataOffset = 16 + 4 * static_cast<size_t>(m.trackCount);
  m.frameCount = m.frameBytes == 0 ? 0 : (file.size() - m.dataOffset) / m.frameBytes;
  m.bytes = std::make_shared<const std::vector<uint8_t>>(std::move(file));
  return m;
}

// Tracks are contiguous; the linked track is preceded by its 0xC translation bytes.
size_t Morph3dm::trackOffset(size_t frame, size_t track) const {
  size_t offset = dataOffset + frame * frameBytes;
  for (size_t t = 0; t < track; ++t) {
    if (static_cast<int>(t) == linkedTrack) offset += 0xC;
    offset += 0x10;
  }
  if (static_cast<int>(track) == linkedTrack) offset += 0xC;
  return offset;
}

std::array<float, 4> Morph3dm::quaternion(size_t frame, size_t track) const {
  std::array<float, 4> q{1, 0, 0, 0};
  if (frame >= frameCount || track >= trackCount) return q;
  std::memcpy(q.data(), bytes->data() + trackOffset(frame, track), sizeof(q));
  return q;
}

std::array<float, 3> Morph3dm::translation(size_t frame) const {
  std::array<float, 3> t{0, 0, 0};
  if (frame >= frameCount || linkedTrack < 0 || static_cast<size_t>(linkedTrack) >= trackCount) return t;
  std::memcpy(t.data(), bytes->data() + trackOffset(frame, static_cast<size_t>(linkedTrack)) - 0xC, sizeof(t));
  return t;
}

std::array<float, 6> Morph3dm::vertex(size_t frame, size_t v) const {
  std::array<float, 6> out{};
  if (frame >= frameCount || v >= vertexCount) return out;
  const size_t base = dataOffset + frame * frameBytes + static_cast<size_t>(trackCount) * 0x10 + (linkedTrack >= 0 && static_cast<size_t>(linkedTrack) < trackCount ? 0xC : 0) + v * 0x18;
  std::memcpy(out.data(), bytes->data() + base, sizeof(out));
  return out;
}

}  // namespace omikron::formats
