#include "formats/iam_objects.h"

#include <cstddef>
#include <cstring>

#include "core/orig_addr.h"
#include "core/text.h"
#include "formats/iam_container.h"

namespace omikron::formats {

namespace {

#pragma pack(push, 1)
struct ObjectDisk {
  uint16_t id;            // +0x00
  uint16_t type;          // +0x02
  uint16_t flags;         // +0x04
  uint16_t statId;        // +0x06
  uint16_t effectAmount;  // +0x08
  uint16_t value;         // +0x0A
  uint16_t quantity;      // +0x0C
  char name[0x0A];        // +0x0E
  char shortDesc[0x20];   // +0x18
  uint8_t reserved[0xE0]; // +0x38, always zero
  char longDesc[0x400];   // +0x118
};
#pragma pack(pop)
static_assert(sizeof(ObjectDisk) == kObjectRecordSize);
static_assert(offsetof(ObjectDisk, name) == 0x0E);
static_assert(offsetof(ObjectDisk, shortDesc) == 0x18);
static_assert(offsetof(ObjectDisk, longDesc) == 0x118);

}  // namespace

Result<ObjectRecord> parseObjectRecord(std::span<const uint8_t> record) {
  ORIG_ADDR(0x0040a4d0);  // AddTaggedObject (record read: 0x518 bytes, not 0x800)
  if (record.size() < kObjectRecordSize) return fail("IAM\\OBJECT: record too short");

  ObjectDisk d;
  std::memcpy(&d, record.data(), sizeof(d));
  ObjectRecord r;
  r.id = d.id;
  r.type = d.type;
  r.flags = d.flags;
  r.statId = d.statId;
  r.effectAmount = d.effectAmount;
  r.value = d.value;
  r.quantity = d.quantity;
  r.name = fixedFieldToUtf8(d.name, sizeof(d.name));
  r.shortDescription = fixedFieldToUtf8(d.shortDesc, sizeof(d.shortDesc));
  r.shortDescriptionRaw.assign(d.shortDesc, strnlen(d.shortDesc, sizeof(d.shortDesc)));
  r.longDescription = fixedFieldToUtf8(d.longDesc, sizeof(d.longDesc));
  r.longDescriptionRaw.assign(d.longDesc, strnlen(d.longDesc, sizeof(d.longDesc)));
  return r;
}

Result<std::vector<ObjectRecord>> parseObjectCatalog(std::span<const uint8_t> file) {
  std::vector<ObjectRecord> objects;
  const uint32_t blocks = static_cast<uint32_t>(file.size() / kObjectBlockSize);
  objects.reserve(blocks);
  for (uint32_t i = 0; i < blocks; ++i) {
    const auto block = fixedStrideRecord(file, kObjectBlockSize, i, kObjectRecordSize);
    if (!block) return fail(block.error());
    auto record = parseObjectRecord(block.value());
    if (!record) return fail(record.error());
    objects.push_back(std::move(record.value()));
  }
  return objects;
}

}  // namespace omikron::formats
