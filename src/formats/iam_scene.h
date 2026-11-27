#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "core/result.h"
#include "formats/camera_record.h"

namespace omikron::formats {

// `IAM\SCENE` record. `LoadSceneResource` (0x40c120) relocates pointers and converts coordinates (meters x 256 ->
// engine units) and angles (4096 = 360° -> whole degrees) in place; values here are post-conversion, as the rest of
// the engine reads them. Relative pointers stay offsets into `Scene::record`.

// Character spawn (0x14 bytes).
struct SceneSpawn {
  int16_t slot = 0;        // +0x00, runtime slot: -1 on disk
  int16_t persoId = 0;     // +0x02, character id
  int32_t position[3] = {};
  int16_t angle = 0;       // +0x10, degrees
  int16_t flagBit = 0;     // +0x12, bit index in the scenario context
};

// Object placement (0x18 bytes).
struct ScenePlacement {
  int16_t slot = 0;        // +0x00, runtime slot: -1 on disk
  int16_t objectId = 0;    // +0x02, object id (tag lookup key)
  int32_t position[3] = {};
  int16_t rotation[3] = {};  // +0x10, +0x12, +0x14, degrees
  int16_t flagsIndex = 0;    // +0x16, index of a 2-bit field
};

// Zone (0x44 bytes).
struct SceneZone {
  uint32_t scriptMode[3] = {};  // +0x00, +0x04, +0x08: mode 1, 2, 3 script offsets (0: none)
  int32_t corners[4][3] = {};   // +0x0C: quad; each corner's y is lowered by 9
  int16_t facingAngle = 0;      // +0x3C, activation sector center, degrees
  int16_t facingWidth = 0;      // +0x3E, total width in degrees (0: any direction)
  uint16_t tag = 0;             // +0x40, tag id; bit 0x8000 = single use
  int16_t reserved = 0;         // +0x42, camera label the zone forces on the player (`CameraFromSceneEntity`), -1: none
};

// Scene object definition: a 0x18-byte `ObjectEntryHeader` (see iam_objects.h).
struct SceneObjectDef {
  uint16_t id = 0;
  uint16_t type = 0;
  uint16_t flags = 0;
  uint16_t statId = 0;
  uint16_t effectAmount = 0;
  uint16_t value = 0;
  uint16_t quantity = 0;
  std::string name;  // +0x0E, 10 bytes: MESHES\OBJETS\<name>.3DO
};

constexpr size_t kPersoRecordSize = 0x114;

// Character record (0x114 bytes). Only identity and text fields are decoded; numeric stats are read with `i16At` /
// `i32At` (see `GetCharacterStat`, 0x40b360).
struct ScenePerso {
  uint32_t signsOffset = 0;      // +0x00, "Signs" text offset (0: none)
  uint32_t interestsOffset = 0;  // +0x04, "Interests" text offset
  std::string signs;             // resolved text (UTF-8)
  std::string interests;
  std::string signsRaw;          // same texts as raw CP1252 bytes without the NUL, copied verbatim by `SwapTagActiveCharacter`
  std::string interestsRaw;
  std::string name;              // +0x08, 32 bytes
  std::string job;               // +0x28, 32 bytes
  std::string controlBank[3];    // +0x48, +0x51, +0x5A: exploration, shoot, fight .CTL banks (9 bytes)
  std::string sex;               // +0x6C, 8 bytes
  std::string eyes;              // +0x74, 8 bytes
  std::string bloodType;         // +0x7C, 4 bytes
  std::string height;            // +0x80, 8 bytes
  std::string weight;            // +0x88, 8 bytes
  std::string model;             // +0x90, 8 bytes: MESHES\PERSOS\<model>.3DO
  int16_t runtimeSlot = 0;       // +0x10E, -1 on disk
  int16_t id = 0;                // +0x110, character id (`FindPersoById`)
  std::array<uint8_t, kPersoRecordSize> raw{};  // whole record

  int16_t i16At(size_t offset) const;
  int32_t i32At(size_t offset) const;
};

// Fields of a 0x114-byte character record except the "Signs" and "Interests" texts, whose location depends on the
// container (area or scene record, or the active character copy in the scenario state).
ScenePerso decodePersoFields(std::span<const uint8_t> raw);

// "Shortkey" (0x10 bytes): arrival point of a game address (player position and facing after a teleport). Only areas
// have them, and only `LoadAreaResource` converts them.
struct SceneShortKey {
  int32_t position[3] = {};  // +0x00: engine units (area) or meters x 256 (scene, unconverted)
  int16_t angle = 0;         // +0x0C: degrees (area) or disk units (scene)
  int16_t addressId = 0;     // +0x0E: address bit index, unique in the game
};

// Script address (8 bytes): target of `GotoTagSceneAddress`.
struct SceneAddress {
  uint32_t scriptOffset = 0;  // script offset (0: none)
  uint32_t group = 0;
};

struct Scene {
  uint32_t entryScript = 0;  // +0x04, scene entry script offset (0: none)
  std::vector<SceneSpawn> spawns;
  std::vector<ScenePlacement> placements;
  std::vector<SceneZone> zones;
  std::vector<SceneObjectDef> objects;
  std::vector<ScenePerso> persos;
  std::vector<SceneShortKey> shortKeys;
  std::vector<CameraRecord> cameras;
  std::vector<SceneAddress> addresses;
  std::vector<uint8_t> record;  // record bytes, for scripts and texts

  // Bytes from `offset` to the end of the record (a script ends with opcode 0x03).
  std::span<const uint8_t> scriptFrom(uint32_t offset) const {
    return std::span<const uint8_t>(record).subspan(offset);
  }
};

// Decodes an `IAM\SCENE` record (`LoadSceneResource`).
Result<Scene> parseScene(std::span<const uint8_t> record);

// The 8 tables shared by `IAM\SCENE` and `IAM\AREA`. `headerShift` is 0 for a scene and 0x20 for an area (0xB4-byte
// header, `headerSize`); `convertShortKeys` is true for areas only.
Result<Scene> parseSceneTables(std::span<const uint8_t> record, size_t headerShift, size_t headerSize,
                               bool convertShortKeys);

}  // namespace omikron::formats
