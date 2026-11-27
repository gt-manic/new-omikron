#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "core/result.h"

namespace omikron::formats {

// `MORPH\*.3DM` face motion file: the original's secondary stream, face motion interleaved with ADPCM voice.
// Each frame lasts 1/30 s (736 samples at 22080 Hz) and holds, in order (`DecodeMusicFrame`, 0x42d960): per track,
// an `f32[3]` root translation (linked track only: the one whose id is the character's root node track) then an
// `f32[4]` quaternion; then `vertexCount` vertices of 0x18 bytes (position, normal); then `frameSize` audio bytes.
struct Morph3dm {
  uint32_t mode = 0;          // high byte of the first word: 0 mono, 1 stereo
  uint32_t frameSize = 0;     // low 24 bits of the first word: audio bytes per frame
  uint32_t vertexCount = 0;   // `nVoices`: face vertices
  uint32_t headerFrames = 0;  // header `nFrames`: unreliable (often overestimated), the frame count is recomputed
  uint32_t trackCount = 0;
  std::vector<uint32_t> trackIds;
  int linkedTrack = -1;       // index of the track carrying the `f32[3]` (-1: none)
  size_t frameBytes = 0;      // `frameSize + vertexCount x 0x18 + 0xC + trackCount x 0x10`
  size_t frameCount = 0;      // (file size - 16 - 4 x trackCount) / frameBytes, as `ParseMusicStreamHeader`
  size_t dataOffset = 0;      // start of the first frame
  std::shared_ptr<const std::vector<uint8_t>> bytes;

  // Quaternion (w, x, y, z) of `track` at `frame`.
  std::array<float, 4> quaternion(size_t frame, size_t track) const;
  // Root translation (0 without a linked track).
  std::array<float, 3> translation(size_t frame) const;
  // x, y, z, nx, ny, nz.
  std::array<float, 6> vertex(size_t frame, size_t vertex) const;
  // Speech duration in 1/30 s frames.
  size_t durationFrames() const { return frameCount; }

 private:
  size_t trackOffset(size_t frame, size_t track) const;
};

// Header and track ids (at most 0x1E tracks and 200 vertices; the original calls `FatalErrorExit` beyond, here an error).
// `rootTrackId`: track id of the character's root node (`*(*g_pMusicStreamObject + 0xC)`). The linked track is the
// last one carrying it. Without a match the original keeps the previous stream's index (0 at first): `previousLinked`.
Result<Morph3dm> parseMorph3dm(std::vector<uint8_t> file, uint32_t rootTrackId, int previousLinked = 0);

}  // namespace omikron::formats
