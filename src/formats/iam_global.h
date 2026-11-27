#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "core/result.h"
#include "formats/camera_record.h"

namespace omikron::formats {

// `IAM\GLOBAL`: game-wide tables read by `LoadGlobalGameData` (0x40de60).
// Relative pointers stay as offsets into `Global::record`.

// Engine event script (8 bytes): `AddZoneToScene(type, ...)` looks here after the scene and the area.
struct GlobalEventScript {
  uint32_t scriptOffset = 0;  // +0x00, script offset (0: none)
  int16_t type = 0;           // +0x04, event type (4, 0xA, 0xB, 0xD to 0x10, 0x14, 0x19, 0x1A, 0)
  int16_t padding = 0;        // +0x06
};

// Object combination pair (8 bytes); lookup is symmetric.
struct GlobalPair {
  int16_t idA = 0;
  int16_t idB = 0;
  int16_t result = 0;     // id of the resulting object
  int16_t state = 0;      // +0x06 after loading: the loader turns any non-zero value into 1
  int16_t rawState = 0;   // +0x06 on disk (0: physical combination, 8: spell recipe)
};

// Teleporter destination (0x24 bytes).
struct GlobalDestination {
  int16_t address = 0;  // +0x00, bit index = address id of an area shortkey
  int16_t area = 0;     // +0x02, area id
  std::string label;    // +0x04, 0x20 bytes, displayed label
  std::string labelRaw; // same CP1252 bytes up to the first null (`GetVisibleObjectName` returns a pointer to them)
};

struct Global {
  uint32_t signature[2] = {};  // +0x00, +0x04: 0x67 and 0x013109DC, never read by the engine
  std::vector<GlobalEventScript> scripts;
  std::vector<GlobalPair> pairs;
  std::vector<GlobalDestination> destinations;
  std::vector<CameraRecord> cameras;  // same conversions as scene cameras
  std::array<int16_t, 16> objectIds{};     // +0x20: 0..4 ammo, 5..14 weapons, 15 = -1
  int16_t specialObject = 0;               // +0x40: 330, the sacred bowl ("Beshe'm")
  std::array<int16_t, 3> messageObjects{}; // +0x42: message objects (text + sound)
  int16_t adviceVariable = 0;              // +0x48: variable holding the cost of advice
  std::array<uint8_t, 6> reserved{};       // +0x4A, zero
  std::vector<uint8_t> record;

  // Bytes from `offset` to the end of the file (a script ends with opcode 0x03).
  std::span<const uint8_t> scriptFrom(uint32_t offset) const {
    return std::span<const uint8_t>(record).subspan(offset);
  }
};

constexpr size_t kGlobalHeaderSize = 0x50;

Result<Global> parseGlobal(std::span<const uint8_t> file);

}  // namespace omikron::formats
