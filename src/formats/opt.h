#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "core/result.h"
#include "formats/animation.h"

namespace omikron::formats {

// Crowd trajectories: `TRAJECTOIRES\<name>.OPT` ("V1.0"), a memory image of 7 tables that `LoadPersoControlBanks` relocates
// (pointer = base + value). The original then writes its object chains into it (list-head words of nodes, points and lanes,
// word +0x10 of events); only file contents are kept here, runtime fields live in `game/passers`.
//
// A node is a street section: a start position, then `pointCount` points (each gives the vector of the next segment). It
// offers `laneCount` lanes (T3, one per route variant, taken in turn) giving the next node and the lateral offset (T4) to
// apply. An event (T2) is a stop: at a point, the passer stops and plays a named animation.

constexpr uint32_t kOptMagic = 0x302E3156;  // "V1.0"

struct OptNode {  // T0, 0x18 bytes
  Vec3 position = {};          // +0x00
  int16_t firstPoint = 0;      // +0x10: first point index in T1
  int16_t laneBase = 0;        // +0x12: first lane index in T3
  uint8_t laneCount = 0;       // +0x14: lane count (picked as `counter % laneCount`)
  uint8_t pointCount = 0;      // +0x15: point count
};
struct OptPoint {  // T1, 0x14 bytes
  Vec3 vector = {};            // +0x04: displacement to the next point
  int16_t event = -1;          // +0x10: index in T2, -1: none
};
struct OptEvent {  // T2, 0x14 bytes
  Vec3 offset = {};            // +0x00: stop location offset
  float duration = 0;          // +0x0C
  int16_t id = 0;              // +0x10: bank animation id, 0: event consumed
  int8_t kind = 0;             // +0x12
  int8_t spare = 0;            // +0x13
};
struct OptLane {  // T3, 0xC bytes
  int16_t node = 0;            // +0x04: next node
  int16_t deltaBase = 0;       // +0x06: first row index in T4
  int16_t ref = -1;            // +0x08: lane ref-count index in T5, -1: none
  int8_t limit = 0;            // +0x0A: point index where the lane switches to `node`
  int8_t spare = 0;            // +0x0B
};
struct OptDelta {  // T4, 0x10 bytes
  Vec3 offset = {};            // offset applied along a segment
  int16_t ref = -1;            // +0x0C (low word): ref-count index in T5, -1: none
  int16_t spare = 0;           // +0x0E
};
struct OptRefCount {  // T5, 4 bytes
  int16_t first = 0;           // +0x00: index in T6
  int8_t count = 0;            // +0x02: number of T6 indices
  int8_t initial = 0;          // +0x03: ref count (0 in the file)
};

struct OptFile {
  uint32_t passersBegin = 0;   // +0x04: first passer node (`SpawnPasser`)
  uint32_t slidersBegin = 0;   // +0x08: end of passers, first slider object node (`CreatePasserObject`)
  uint32_t spacing = 0;        // +0x0C: passer spacing factor
  uint32_t sliderSpacing = 0;  // +0x10: same for slider objects
  std::vector<OptNode> nodes;       // T0 (+0x14 count)
  std::vector<OptPoint> points;     // T1
  std::vector<OptEvent> events;     // T2
  std::vector<OptLane> lanes;       // T3
  std::vector<OptDelta> deltas;     // T4
  std::vector<OptRefCount> refs;    // T5
  std::vector<int16_t> refList;     // T6
};

// Decodes an `.OPT`.
// Deviation: where the original would read past its buffer (a table beyond the file), this fails.
Result<OptFile> parseOpt(std::span<const uint8_t> file);

}  // namespace omikron::formats
