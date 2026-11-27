#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "core/result.h"
#include "formats/animation.h"

namespace omikron::formats {

// Move graph of a character type: `.CTL` ("CE70"). The file is a memory image whose pointers `InitControlFile` (0x45d270)
// rebuilds by walking consecutive sections; this loader walks them the same way and stores indices instead of pointers.
// The pointers in the file are editor leftovers and are ignored.

constexpr uint32_t kCtlMagic = 0x30374543;  // "CE70"

// `CtlMove::flags` bits.
namespace ctl_flag {
inline constexpr uint32_t Polled = 0x1, Instant = 0x2, InBlend = 0x4, PurgeQueue = 0x8, Message = 0x10, Start = 0x20, RotationPerFrame = 0x40,
                          TranslationPerFrame = 0x80, RotationOnce = 0x100, TranslationOnce = 0x200, QueueDriven = 0x400, SetReturn = 0x800,
                          DropUnmatched = 0x1000, UseTableGlobals = 0x2000, TableGlobal = 0x4000, Pass = 0x8000, KeepPhase = 0x10000,
                          BlendFromTail = 0x20000, SelfConsume = 0x40000, ExactMask = 0x80000, PopOnEnter = 0x100000, MessageEveryFrame = 0x200000,
                          PopOnLeave = 0x400000, PopAfterEnter = 0x800000, ResetOnEnter = 0x1000000, Hit = 0x2000000, ResetOnLeave = 0x4000000,
                          HardCut = 0x8000000, ClearLast = 0x10000000, QueueDepth1 = 0x20000000, Latch = 0x40000000, Interruptible = 0x80000000;
}

// Move reference: table index and index within the table (-1: none).
struct CtlRef {
  int table = -1, index = -1;
  bool valid() const { return table >= 0; }
  bool operator==(const CtlRef&) const = default;
};

struct CtlRotation {  // 0x18 bytes, `flags & 0x140`: rotation in degrees, per frame between t0 and t1, or once
  float t0 = 0, t1 = 0;
  Vec3 xyz = {};
};
struct CtlTranslation {  // 0x14 bytes, `flags & 0x280`
  float t0 = 0, t1 = 0;
  Vec3 xyz = {};
};
struct CtlHit {  // 0x28 bytes, `flags & 0x2000000`: hit data (10 words)
  std::array<uint32_t, 10> words = {};
};
// A move's "object voice" (0x20 bytes, byte +0x4C bit 3), read by `UpdateChildVoices` (0x45b260), `RegisterObjectVoice`
// (0x45b3b0) and `UpdateRegisteredObjectVoices` (0x45adf0): a `SCPTDATA` scene sprite attached to a body point and/or a 3D
// sound. Flags (+0x19): 1 the sprite follows its attachment point; 2 the voice is (re)registered every frame of the move's
// `rangeStart`..`rangeEnd` (otherwise once at move start, the range then applying to the voice's elapsed time); 4 random
// start angle; 8 the sprite spins; 0x10 the voice stops when the move changes.
struct CtlVoice {
  float lifetime = 0, rangeStart = 0, rangeEnd = 0, trigger = 0;  // +0x00 sprite lifetime, +0x04/+0x08 range (end 0: none), +0x0C sound time
  uint32_t color = 0;                                              // +0x10 sprite tint (0: the sprite's own, opacity unchanged)
  int16_t sprite = 0, sound = 0;                                   // +0x14 sprite type in the `SCPTDATA` scene, +0x16 sound id (0: none)
  uint8_t node = 0, flags = 0;                                     // +0x18 attachment point (`GetObjectVoiceAttachment`), +0x19
  float scale = 0;                                                 // +0x1C sprite scale (X and Y)
};

struct CtlMove {  // 0x58 bytes
  uint32_t fileOffset = 0;  // record position in the file (in the original's memory image, a move pointer is base + this)
  uint32_t id = 0;         // +0x00 move key (target of the lists and the link)
  uint32_t inputMask = 0;  // +0x04 input condition that triggers this move from its parent
  uint32_t flags = 0;      // +0x08 `ctl_flag`
  uint32_t combat = 0;     // +0x0C byte 0: combat state
  float windowStart = 0, windowEnd = 0;  // +0x10, +0x14 frame window where this move can be chosen (0 / 0: always)
  float startFrame = 0;                  // +0x18 clip start frame
  uint16_t mode = 0;                     // +0x4C bits 12..15: speed divisor; 3: voices; 5: reversed children; 0/1: hit profile
  uint16_t blend = 0;                    // +0x4E blend length in frames with the previous clip
  uint16_t phase = 0;                    // +0x50 start frame offset
  uint16_t hold = 0;                     // +0x52 input window in frames
  uint16_t priority = 0;                 // +0x54
  std::string name;                      // +0x44, 12 bytes; empty for an unnamed node (`flags & 0x8002`)
  std::vector<int> parents, children;    // move indices in the SAME table (`FindTableEntry` looks the id up there)
  CtlRef link;                           // +0x28 natural follow-up (id looked up in ALL tables)
  bool hasRotation = false, hasTranslation = false, hasHit = false;
  CtlRotation rotation;
  CtlTranslation translation;
  CtlHit hit;
  std::string message;  // +0x40, `flags & 0x10`: message name (first 8 bytes significant)
  std::vector<CtlVoice> voices;
  int bank = -1;  // index into `CtlFile::banks`; -1: node without name or animation

  bool reversedChildren() const { return mode & 0x20; }
  bool hasVoices() const { return mode & 0x08; }
};

struct CtlTable {  // 0x20 bytes: move group
  uint32_t id = 0;     // +0x00 (`FindAnimationById`)
  uint32_t flags = 0;  // +0x08: bit 0 marks the start table (`FindStartTable`, 0x46ad90)
  std::string name;    // +0x14, 12 bytes
  std::vector<CtlMove> moves;
};

struct CtlProfileItem {  // 0x10 bytes: one combo
  uint32_t number = 0, extra = 0;  // +0x00, +0x0C
  std::vector<uint32_t> actions;   // virtual button masks, each followed by 0x40000000 ("no input")
};
struct CtlProfileGroup {
  uint32_t weight = 0;  // low byte used: a percentage
  std::vector<CtlProfileItem> items;
};
struct CtlProfile {  // 0x9C bytes: combat behaviour
  uint32_t id = 0;
  std::array<uint16_t, 4> delays = {};  // +0x04..+0x0B: min / max delays (ms) of two draws
  std::array<CtlProfileGroup, 12> groups;
};

struct CtlFile {
  uint32_t headerFlags = 0;  // +0x04
  std::vector<CtlTable> tables;
  std::vector<CtlProfile> profiles;
  std::vector<AnimBank> banks;  // one per distinct named move (moves with the same name, case-insensitive, share it)
  size_t end = 0;               // final cursor: must equal the file size

  const CtlMove& move(CtlRef r) const { return tables[static_cast<size_t>(r.table)].moves[static_cast<size_t>(r.index)]; }
  // `FindAnimationById` (0x46ace0): first table with this id.
  const CtlTable* findTable(uint32_t id) const;
  // `FindStartTable` (0x46ad90): first table with flag bit 0 set (-1: none).
  int firstTable() const;
  // `FindTableStartMove` (0x47dd40): first move of the table with flag 0x20 (empty if none).
  CtlRef startMove(int table) const;
  // `FindControlEntry` (0x45dcb0): combat profile by id.
  const CtlProfile* findProfile(uint32_t id) const;
};

Result<CtlFile> parseCtl(std::span<const uint8_t> file);

}  // namespace omikron::formats
