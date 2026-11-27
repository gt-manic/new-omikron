#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/result.h"

namespace omikron::formats {

// Animation track banks, shared by `.3DA`, `.ANI` and the banks embedded in `SCX` files. A bank is one full animation:
// one track per bone, a quaternion per frame and, for the root bone only, the root displacements.

inline constexpr uint32_t kAnimNoTrackId = 0xFFFFFFFF;  // editor collision sphere (never reached)

using Quat = std::array<float, 4>;   // (w, x, y, z) in file order; identity (1, 0, 0, 0)
using Vec3 = std::array<float, 3>;

// 0x28-byte track. The two key arrays are at the offsets (relative to the bank start) in +0x1C and +0x24; a null offset
// leaves the array empty (the +0x18 count is then leftover and ignored).
struct AnimTrack {
  uint32_t trackId = 0;  // +0x00, `.3DO` node field +0x0C; matching key (`FindObjectAnimationTrack`)
  std::string name;      // +0x04, 0x14 bytes
  // Key 0: absolute start position; key k >= 1: displacement from frame k-1 to frame k (root motion).
  std::vector<Vec3> positionKeys;
  // The original reads key k at `keys + 12·k` unbounded (`InterpolateTrackPosition`, 0x4711d0). When the buffer holding
  // the bank is known (a `.CTL` bank block, relocated in place), a key past the array is read from it at `positionStart`;
  // otherwise, and outside the buffer, it is zero.
  std::shared_ptr<const std::vector<uint8_t>> buffer;
  size_t positionStart = 0;
  Vec3 positionKey(long k) const;
  // Key i: pose of frame i. Most tracks have `frameCount + 1`; a few combat leg tracks only `frameCount`, a few effect
  // tracks a single one.
  std::vector<Quat> rotationKeys;
};

struct AnimBank {
  uint32_t frameCount = 0;  // +0x00, length in frames (`GetAnimationFrameCount`)
  std::vector<AnimTrack> tracks;
  size_t extent = 0;  // bytes used from the bank start: header, tracks and keys

  // `FindObjectAnimationTrack` (0x470fe0): first track with this id, or nullptr.
  const AnimTrack* findTrack(uint32_t trackId) const;
};

// Reads a bank whose header starts at `file[offset]` (`{u32 nFrames; u32 nNodes; 0x28-byte tracks}` + keys), like
// `RegisterEffectBankPointerTable` (0x46e5f0) but without relocating pointers: offsets stay relative to the bank start.
// Deviation: where the original reads past its buffer (overflowing header or keys), this fails.
// `buffer`, if given, holds the same bytes as `file`: the original's bank buffer, where tracks read out-of-array
// translation keys.
Result<AnimBank> parseAnimBank(std::span<const uint8_t> file, size_t offset = 0, std::shared_ptr<const std::vector<uint8_t>> buffer = nullptr);

// `.3DA` file: one bank at offset 0 (`Load3DAnimationBank` 0x46e690, `ReadAnimationBank` 0x46e880).
Result<AnimBank> parse3da(std::span<const uint8_t> file);

// --- `.ANI` ("3.0V"): banks per character class (`LoadAnimationBank`, 0x434010) ---------------------

// 0x24-byte animation record, linked through +0x18.
struct AniAnimation {
  uint32_t kind = 0;  // +0x00, animation type (0..35, `GetRandomEntryByType`)
  uint32_t id = 0;    // +0x04, role id, unique within the class (`GetPersoEntryById`)
  bool hasBank = false;  // +0x08 non-zero; `bank` is empty otherwise
  AnimBank bank;
  // +0x0C..+0x17 (`PlayFootstepSounds`, 0x4348e0): two (frame, short sound id) pairs. |frame| is when the sound plays,
  // a negative frame widens its range, id -1 plays nothing.
  float footFrame[2] = {};
  int16_t footSound[2] = {-1, -1};
  std::string name;  // +0x1C, 8 bytes; empty for most types
};

// 0x18-byte class record.
struct AniClass {
  uint32_t id = 0;          // +0x00, a character's `GetCharacterStat(7)`
  uint32_t flags = 0;       // +0x08, bit 0 goes to `SetPersoMoveAnimation` (`FUN_004348b0`)
  uint16_t words[2] = {};   // +0x0C, 0x0064 and 0x00C8 on combat classes, no reader found
  int16_t actionDuration = 0;  // +0x10, `GetCombatActionDuration` (0x434890)
  std::vector<AniAnimation> animations;  // linked list order (class +0x04, then +0x18)

  // `GetPersoEntryById` (0x434630): first animation with this id (0: none), or nullptr.
  const AniAnimation* findById(uint32_t id) const;
  // Animations of this type in list order (`GetRandomEntryByType` picks one at random).
  std::vector<const AniAnimation*> findByKind(uint32_t kind) const;
};

struct AniFile {
  std::vector<AniClass> classes;
  // `GetPersoBankEntry`: first class with this id, or nullptr.
  const AniClass* findClass(uint32_t id) const;
};

Result<AniFile> parseAni(std::span<const uint8_t> file);

}  // namespace omikron::formats
