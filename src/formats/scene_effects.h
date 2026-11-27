#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "core/result.h"

namespace omikron::formats {

// Scene effect file (`SCPTDATA\<name>.SFX`, magic `5.0V`) as `LoadEffectFile` indexes it. Same format as `shoot2.sfx`
// (`formats/effects`, which holds the animation descriptors), plus:
//   - effect slots (0x50 bytes, `g_pEffectSlotTable`): what an effect spawns (sprite, count, lifetime, speed, color...);
//   - 0x10-byte scene sound emitter entries (`BuildSceneSoundEmitters`: a periodic effect per scene object whose name
//     starts with four given letters);
//   - scene paths (0x4C bytes, `DAT_00536bac`) and their node groups (0x10-byte header, 0x24 bytes per node): a point
//     that runs along the nodes and spawns an effect every frame.
//
// Layout: magic, `n` (one byte) and `n` 0x28-byte animation descriptors from +8; a byte `u` and `u` 0x2C-byte animation
// sound records (`FindObjectSfxDescriptor`); a count and the 0x50-byte slots; a count and the 0x10-byte entries; then,
// if the file goes on, a count and the 0x4C-byte paths, a count and the node groups. Each count is a dword of which
// only the first byte is read.

// Effect slot (0x50 bytes), as read by `SpawnObjectEffect` (0x46e3a0) and `Update3DSoundEmitters` (0x46db80).
struct SfxSlot {
  int32_t id = 0;                  // +0x00: id cited by paths and nodes
  int32_t soundId = 0;             // +0x04: short sound id (0xFFFF or -1: none)
  int32_t spriteId = 0;            // +0x08: scene sprite type (`ScxSprite::type`, 0xFFFF or -1: none)
  uint32_t flags = 0;              // +0x0C: 0x02 fading alpha, 0x04 grows, 0x10 random start roll, 0x40 random direction,
                                   //        0x80 random count, 0x100 random lifetime, 0x200 / 0x400 acceleration sign,
                                   //        0x1000 random cone, 0x2000 shrinks
  std::array<float, 3> direction = {};  // +0x10 / +0x14 / +0x18: emitter direction; its norm is the particle speed
  float acceleration = 0;          // +0x1C: vertical acceleration (sign from flags 0x600)
  float lifetime = 0;              // +0x20: particle lifetime, in frames
  float soundDelay = 0;            // +0x24: delay before the sound
  float spawnDelay = 0;            // +0x28: delay before the particles
  float unknown2C = 0;             // +0x2C: never read
  uint32_t colorStart = 0;         // +0x30: start color (0x00RRGGBB)
  uint32_t colorEnd = 0;           // +0x34: end color
  float size = 0;                  // +0x38: sprite start scale (the growth rate depends on it)
  float cone = 0;                  // +0x3C: cone half-angle, degrees
  float rollSpeed = 0;             // +0x40: sprite roll speed, degrees per frame
  int16_t count = 0;               // +0x44: particles per emission
  std::string name;                // +0x46: editor name
  int8_t blend = 0;                // +0x4E: blend (`SubmitBillboardQuads`: 1, 8 color key, 2 translucent, 4 additive, 6 subtractive)
};

// Path node (0x24 bytes).
struct SfxNode {
  int32_t index = 0;               // +0x00
  int32_t effect = 0;              // +0x04: effect slot spawned on this node (when the path names none)
  std::array<float, 3> position = {};  // +0x08: in the parent frame
  float duration = 0;              // +0x14: travel time to the next node, in frames
  int32_t parentType = 0;          // +0x18: 0 world, 1 path, 2 character, 3 fixed frame
  int32_t parentId = 0;            // +0x1C: parent id (`FindSceneResource`)
};

// Node group: 0x10-byte header, then the nodes.
struct SfxNodeGroup {
  int32_t id = 0;                  // +0x00
  std::string name;                // +0x04
  float totalLength = 0;           // +0x0C: written on path activation (sum of all durations but the last)
  std::vector<SfxNode> nodes;
};

// Scene path (0x4C bytes), in its initial state.
struct SfxPath {
  int32_t id = 0;                  // +0x00
  std::string name;                // +0x04
  int32_t objectSet = 0;           // +0x08: 1 with +0x0C = -1: active at scene load (`BuildSceneSoundEmitters`);
                                   //        0: active when scene object +0x0C starts (`ActivateObjectPathsById`)
  int32_t objectId = 0;            // +0x0C
  int32_t groupId = 0;             // +0x10: node group
  int32_t parentType = 0;          // +0x28: 0 none, 1 path, 2 character, 3 fixed frame (overrides nodes with a non-zero type)
  int32_t parentId = 0;            // +0x2C
  int32_t effect = 0;              // +0x34: effect every frame (0: the node's)
  float delay = 0;                 // +0x38: wait before starting (non-zero: flag 0x20 on activation)
  float time = 0;                  // +0x3C: start time
  int32_t maxPasses = 0;           // +0x40: pass count (999: endless)
  int32_t pass = 0;                // +0x44: current pass
  uint32_t flags = 0;              // +0x48: 1 active, 4 / 8 reverse, 0x10 ping-pong, 0x20 waiting, 0x40 smooth tangent, 0x80 / 0x100 angle
};

// Animation effect record (0x2C bytes): when, in a body animation (`Script_SelectBodyAnimation`), two effects spawn at a
// node of the animated model (`UpdateObjectSfxEffects`, 0x4a4130; copied by `FindObjectSfxDescriptor`, 0x44f370).
// Only records with flag 0x80 are used.
struct SfxAnimRecord {
  int32_t id = 0;            // +0x00: id kept by the animation block
  int16_t animationId = 0;   // +0x04: editor number of the scene animation (`FindSoundEntryById`)
  uint32_t flags = 0;        // +0x08: 0x80 active, 0x08 first effect spawns every frame of its range, 0x10 the second
  int32_t effect1 = 0;       // +0x0C: first effect slot
  float start1 = 0, end1 = 0;  // +0x10 / +0x14: frame range
  int32_t handle1 = 0;       // +0x18: node (track id + 1) carrying the effect
  int32_t effect2 = 0;       // +0x1C
  float start2 = 0, end2 = 0;  // +0x20 / +0x24
  int32_t handle2 = 0;       // +0x28
};

struct SceneEffects {
  std::vector<SfxAnimRecord> animRecords;  // all records, in file order
  std::vector<SfxSlot> slots;
  // Slot at index `slots.size()`: the bytes after the table in the file buffer. `SpawnEffectById` (0x44ef00),
  // `SpawnEffectByDescriptorPointer` (0x44ef80) and `EmitProjectileTrailEffect` (0x44f030) compare the loop index with
  // the count's address (0x536B90), not its value, so a missing id spawns this slot (`ApplyPersoAreaDamage` and
  // `UpdateProjectiles` cite id 0x5D, absent from `shoot2.sfx`). Past the end of the file it is heap, unknown here:
  // zeros (see `EffectSystem::globalOverflowHeap`).
  SfxSlot overflowSlot;
  std::array<uint8_t, 0x50> overflowBytes{};  // those 0x50 bytes
  size_t overflowFileBytes = 0;               // how many come from the file (12 for `shoot2.sfx`: up to `spriteId`); the rest is heap
  // 0x10-byte entries: {slot id, four letters of the object name, delay (float), repeat (float)}.
  struct SoundEmitterEntry {
    int32_t slotId = 0;
    uint32_t nameKey = 0;
    float delay = 0;
    float repeat = 0;
  };
  std::vector<SoundEmitterEntry> soundEmitters;
  std::vector<SfxPath> paths;
  std::vector<SfxNodeGroup> groups;
  uint32_t animationDescriptors = 0;  // `n`
  uint32_t animationRecords = 0;      // `u`
};

// One 0x50-byte effect slot.
SfxSlot parseSfxSlot(const uint8_t* s);

// Indexes the tables of an effect file. Fails on a bad magic or a table past the end of the file.
Result<SceneEffects> parseSceneEffects(std::span<const uint8_t> file);

}  // namespace omikron::formats
