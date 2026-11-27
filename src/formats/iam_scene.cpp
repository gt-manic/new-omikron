#include "formats/iam_scene.h"

#include <cstddef>
#include <cstring>
#include <string>

#include "core/orig_addr.h"
#include "core/text.h"
#include "formats/iam_units.h"

namespace omikron::formats {

namespace {

#pragma pack(push, 1)
struct SpawnDisk {
  int16_t slot;
  int16_t persoId;
  int32_t position[3];
  uint16_t angle;
  int16_t flagBit;
};
struct PlacementDisk {
  int16_t slot;
  int16_t objectId;
  int32_t position[3];
  int16_t rotation[3];
  int16_t flagsIndex;
};
struct ZoneDisk {
  uint32_t scriptMode[3];
  int32_t corners[4][3];
  uint16_t facingAngle;  // +0x3C, read unsigned by the original
  uint16_t facingWidth;  // +0x3E
  uint16_t tag;          // +0x40
  int16_t reserved;      // +0x42
};
struct ObjectDefDisk {
  uint16_t id, type, flags, statId, effectAmount, value, quantity;
  char name[10];
};
struct ShortKeyDisk {
  int32_t position[3];
  int16_t angle;
  int16_t addressId;
};
struct AddressDisk {
  uint32_t scriptOffset;
  uint32_t group;
};
#pragma pack(pop)
static_assert(sizeof(SpawnDisk) == 0x14);
static_assert(sizeof(PlacementDisk) == 0x18);
static_assert(sizeof(ZoneDisk) == 0x44);
static_assert(offsetof(ZoneDisk, facingAngle) == 0x3C);
static_assert(sizeof(ObjectDefDisk) == 0x18);
static_assert(sizeof(ShortKeyDisk) == 0x10);
static_assert(sizeof(AddressDisk) == 8);

// A table of `count` elements of `stride` bytes at `offset` fits in the record.
bool fits(size_t size, uint64_t offset, uint64_t count, uint64_t stride) {
  return offset + count * stride <= size;
}

// NUL-terminated text at `offset` (0: none), converted to UTF-8.
Result<std::string> textAt(std::span<const uint8_t> record, uint32_t offset) {
  if (offset == 0) return std::string();
  size_t stop = offset;
  while (stop < record.size() && record[stop] != 0) ++stop;
  if (offset >= record.size() || stop >= record.size()) return fail("SCENE: unterminated text");
  return cp1252ToUtf8(std::string_view(reinterpret_cast<const char*>(record.data()) + offset, stop - offset));
}

// Raw bytes of the NUL-terminated text at `offset` (`textAt` already checked the terminator).
std::string rawTextAt(std::span<const uint8_t> record, uint32_t offset) {
  if (offset == 0 || offset >= record.size()) return std::string();
  size_t stop = offset;
  while (stop < record.size() && record[stop] != 0) ++stop;
  return std::string(reinterpret_cast<const char*>(record.data()) + offset, stop - offset);
}

}  // namespace

ScenePerso decodePersoFields(std::span<const uint8_t> raw) {
  ScenePerso p;
  std::memcpy(p.raw.data(), raw.data(), kPersoRecordSize);
  const char* r = reinterpret_cast<const char*>(p.raw.data());
  std::memcpy(&p.signsOffset, p.raw.data() + 0x00, 4);
  std::memcpy(&p.interestsOffset, p.raw.data() + 0x04, 4);
  p.name = fixedFieldToUtf8(r + 0x08, 32);
  p.job = fixedFieldToUtf8(r + 0x28, 32);
  p.controlBank[0] = fixedFieldToUtf8(r + 0x48, 9);
  p.controlBank[1] = fixedFieldToUtf8(r + 0x51, 9);
  p.controlBank[2] = fixedFieldToUtf8(r + 0x5A, 9);
  p.sex = fixedFieldToUtf8(r + 0x6C, 8);
  p.eyes = fixedFieldToUtf8(r + 0x74, 8);
  p.bloodType = fixedFieldToUtf8(r + 0x7C, 4);
  p.height = fixedFieldToUtf8(r + 0x80, 8);
  p.weight = fixedFieldToUtf8(r + 0x88, 8);
  p.model = fixedFieldToUtf8(r + 0x90, 8);
  p.runtimeSlot = p.i16At(0x10E);
  p.id = p.i16At(0x110);
  return p;
}

int16_t ScenePerso::i16At(size_t offset) const {
  int16_t v = 0;
  if (offset + 2 <= raw.size()) std::memcpy(&v, raw.data() + offset, 2);
  return v;
}

int32_t ScenePerso::i32At(size_t offset) const {
  int32_t v = 0;
  if (offset + 4 <= raw.size()) std::memcpy(&v, raw.data() + offset, 4);
  return v;
}

Result<Scene> parseScene(std::span<const uint8_t> record) {
  return parseSceneTables(record, 0, 0x44, false);
}

Result<Scene> parseSceneTables(std::span<const uint8_t> record, size_t shift, size_t headerSize,
                               bool convertShortKeys) {
  ORIG_ADDR(0x0040c120);  // LoadSceneResource
  ORIG_ADDR(0x0040cc90);  // LoadAreaResource

  if (record.size() < headerSize) return fail("SCENE: record too short");
  auto u32At = [&](size_t o) {
    uint32_t v;
    std::memcpy(&v, record.data() + o, 4);
    return v;
  };
  auto i16At = [&](size_t o) {
    int16_t v;
    std::memcpy(&v, record.data() + o, 2);
    return v;
  };
  const uint32_t entryScript = u32At(0x04);
  const uint32_t spawnsAt = u32At(shift + 0x08), placementsAt = u32At(shift + 0x0C),
                 zonesAt = u32At(shift + 0x10), objectsAt = u32At(shift + 0x14),
                 persosAt = u32At(shift + 0x18), shortKeysAt = u32At(shift + 0x1C),
                 camerasAt = u32At(shift + 0x20), addressesAt = u32At(shift + 0x24);
  const int16_t spawnCount = i16At(shift + 0x28), placementCount = i16At(shift + 0x2A),
                zoneCount = i16At(shift + 0x2C), objectCount = i16At(shift + 0x2E),
                persoCount = i16At(shift + 0x30), shortKeyCount = i16At(shift + 0x32),
                cameraCount = i16At(shift + 0x34), addressCount = i16At(shift + 0x36);
  if (spawnCount < 0 || placementCount < 0 || zoneCount < 0 || objectCount < 0 || persoCount < 0 ||
      shortKeyCount < 0 || cameraCount < 0 || addressCount < 0) {
    return fail("SCENE: negative count");
  }
  if (!fits(record.size(), spawnsAt, spawnCount, sizeof(SpawnDisk)) ||
      !fits(record.size(), placementsAt, placementCount, sizeof(PlacementDisk)) ||
      !fits(record.size(), zonesAt, zoneCount, sizeof(ZoneDisk)) ||
      !fits(record.size(), objectsAt, objectCount, sizeof(ObjectDefDisk)) ||
      !fits(record.size(), persosAt, persoCount, kPersoRecordSize) ||
      !fits(record.size(), shortKeysAt, shortKeyCount, sizeof(ShortKeyDisk)) ||
      !fits(record.size(), camerasAt, cameraCount, kCameraRecordSize) ||
      !fits(record.size(), addressesAt, addressCount, sizeof(AddressDisk))) {
    return fail("SCENE: table out of record");
  }
  auto scriptOk = [&](uint32_t offset) { return offset == 0 || offset < record.size(); };

  Scene scene;
  scene.entryScript = entryScript;
  if (!scriptOk(entryScript)) return fail("SCENE: entry script out of record");
  scene.record.assign(record.begin(), record.end());

  scene.spawns.resize(static_cast<size_t>(spawnCount));
  for (size_t i = 0; i < scene.spawns.size(); ++i) {
    SpawnDisk d;
    std::memcpy(&d, record.data() + spawnsAt + i * sizeof(d), sizeof(d));
    SceneSpawn& s = scene.spawns[i];
    s.slot = d.slot;
    s.persoId = d.persoId;
    for (int a = 0; a < 3; ++a) s.position[a] = convertCoordinate(d.position[a]);
    s.angle = convertAngle(static_cast<int16_t>(d.angle));  // sign-extended (MOVSX) by the original
    s.flagBit = d.flagBit;
  }

  scene.placements.resize(static_cast<size_t>(placementCount));
  for (size_t i = 0; i < scene.placements.size(); ++i) {
    PlacementDisk d;
    std::memcpy(&d, record.data() + placementsAt + i * sizeof(d), sizeof(d));
    ScenePlacement& p = scene.placements[i];
    p.slot = d.slot;
    p.objectId = d.objectId;
    for (int a = 0; a < 3; ++a) {
      p.position[a] = convertCoordinate(d.position[a]);
      p.rotation[a] = convertAngle(d.rotation[a]);
    }
    p.flagsIndex = d.flagsIndex;
  }

  scene.zones.resize(static_cast<size_t>(zoneCount));
  for (size_t i = 0; i < scene.zones.size(); ++i) {
    ZoneDisk d;
    std::memcpy(&d, record.data() + zonesAt + i * sizeof(d), sizeof(d));
    SceneZone& z = scene.zones[i];
    for (int k = 0; k < 3; ++k) {
      if (!scriptOk(d.scriptMode[k])) {
        return fail("SCENE: zone " + std::to_string(i) + ": script out of record");
      }
      z.scriptMode[k] = d.scriptMode[k];
    }
    for (int c = 0; c < 4; ++c) {
      z.corners[c][0] = convertCoordinate(d.corners[c][0]);
      z.corners[c][1] = convertZoneCornerY(d.corners[c][1]);
      z.corners[c][2] = convertCoordinate(d.corners[c][2]);
    }
    z.facingAngle = convertAngle(d.facingAngle);  // read unsigned (MOVZX / XOR + MOV)
    z.facingWidth = convertAngle(d.facingWidth);
    z.tag = d.tag;
    z.reserved = d.reserved;
  }

  scene.objects.resize(static_cast<size_t>(objectCount));
  for (size_t i = 0; i < scene.objects.size(); ++i) {
    ObjectDefDisk d;
    std::memcpy(&d, record.data() + objectsAt + i * sizeof(d), sizeof(d));
    SceneObjectDef& o = scene.objects[i];
    o.id = d.id;
    o.type = d.type;
    o.flags = d.flags;
    o.statId = d.statId;
    o.effectAmount = d.effectAmount;
    o.value = d.value;
    o.quantity = d.quantity;
    o.name = fixedFieldToUtf8(d.name, sizeof(d.name));
  }

  scene.persos.resize(static_cast<size_t>(persoCount));
  for (size_t i = 0; i < scene.persos.size(); ++i) {
    ScenePerso& p = scene.persos[i];
    const std::span<const uint8_t> raw = record.subspan(persosAt + i * kPersoRecordSize, kPersoRecordSize);
    ScenePerso decoded = decodePersoFields(raw);
    auto signsText = textAt(record, decoded.signsOffset);
    auto interestsText = textAt(record, decoded.interestsOffset);
    if (!signsText) return fail("SCENE: character " + std::to_string(i) + ": " + signsText.error());
    if (!interestsText) return fail("SCENE: character " + std::to_string(i) + ": " + interestsText.error());
    decoded.signs = signsText.value();
    decoded.interests = interestsText.value();
    decoded.signsRaw = rawTextAt(record, decoded.signsOffset);
    decoded.interestsRaw = rawTextAt(record, decoded.interestsOffset);
    p = std::move(decoded);
  }

  scene.shortKeys.resize(static_cast<size_t>(shortKeyCount));
  for (size_t i = 0; i < scene.shortKeys.size(); ++i) {
    ShortKeyDisk d;
    std::memcpy(&d, record.data() + shortKeysAt + i * sizeof(d), sizeof(d));
    SceneShortKey& k = scene.shortKeys[i];
    for (int a = 0; a < 3; ++a) k.position[a] = convertShortKeys ? convertCoordinate(d.position[a]) : d.position[a];
    k.angle = convertShortKeys ? convertAngle(d.angle) : d.angle;  // sign-extended (MOVSX)
    k.addressId = d.addressId;
  }

  scene.cameras.resize(static_cast<size_t>(cameraCount));
  for (size_t i = 0; i < scene.cameras.size(); ++i) {
    auto camera = parseCameraRecord(record.subspan(camerasAt + i * kCameraRecordSize, kCameraRecordSize));
    if (!camera) return fail(camera.error());
    scene.cameras[i] = camera.value();
  }

  scene.addresses.resize(static_cast<size_t>(addressCount));
  for (size_t i = 0; i < scene.addresses.size(); ++i) {
    AddressDisk d;
    std::memcpy(&d, record.data() + addressesAt + i * sizeof(d), sizeof(d));
    if (!scriptOk(d.scriptOffset)) return fail("SCENE: address " + std::to_string(i) + " out of record");
    scene.addresses[i] = {d.scriptOffset, d.group};
  }
  return scene;
}

}  // namespace omikron::formats
