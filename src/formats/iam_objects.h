#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "core/result.h"

namespace omikron::formats {

// Object catalog `IAM\OBJECT`: one 0x800-byte block per object, of which the first 0x518 are used;
// object `id` is at `id * 0x800`.
constexpr uint32_t kObjectBlockSize = 0x800;
constexpr uint32_t kObjectRecordSize = 0x518;

struct ObjectRecord {
  uint16_t id = 0;            // +0x00, equals the block index
  uint16_t type = 0;          // +0x02; 0xFFFF: script / zone object, not a real object
  uint16_t flags = 0;         // +0x04: 0x01 consumable, 0x02 movable, 0x20 equipment, ...
  uint16_t statId = 0;        // +0x06: stat changed by a consumable
  uint16_t effectAmount = 0;  // +0x08
  uint16_t value = 0;         // +0x0A: price in seteks / script "field"
  uint16_t quantity = 0;      // +0x0C
  std::string name;               // +0x0E, 10 bytes (UTF-8)
  std::string shortDescription;   // +0x18, 0x20 bytes
  std::string shortDescriptionRaw; // same CP1252 bytes up to the first null: what `GetObjectName` copies (`strncpy`, 0x20)
  std::string longDescription;    // +0x118, 0x400 bytes, with the game's color tags
  std::string longDescriptionRaw; // same CP1252 bytes up to the first null: copied by `DisplayTagMessage`, read by `FormatTextString`
};

// Decodes a 0x518-byte record; CP1252 strings are converted to UTF-8.
Result<ObjectRecord> parseObjectRecord(std::span<const uint8_t> record);

Result<std::vector<ObjectRecord>> parseObjectCatalog(std::span<const uint8_t> file);

}  // namespace omikron::formats
