#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "core/result.h"

namespace omikron::formats {

// Scenario state (`g_pScenarioContext`): the same 0x2000-byte buffer is the `IAM\START` template (0x1636 bytes used) and
// the serialized state of a save slot. Kept as a byte blob with offset accessors so saves stay compatible: the game
// edits it, then `SaveScenarioState` writes it back as is.
constexpr size_t kScenarioStateSize = 0x2000;
constexpr size_t kStartFileSize = 0x1636;

// The six indexed sections, in the order of their pointers (+0x08 to +0x1C) and counts.
enum class ScenarioSection : int {
  Variables = 0,       // i32: `GetScenarioVariable`
  AreaScene = 1,       // i16: area id -> linked scene id (-1: none); plus one padding entry
  PlacementFlags = 2,  // 2 bits: `Placement.nFlagsIndex`
  SpawnBits = 3,       // 1 bit: `Spawn.nFlagBit`
  AddressBits = 4,     // 1 bit: known addresses (shortkey id)
  ZoneBits = 5,        // 1 bit: active zones (`Zone.nTag & 0x7FFF`)
};

// Active character pose read by `SaveScenarioState` (`GetPersoPosition`: Perso+0xF4..+0xFC, yaw Perso+0x1A4 in degrees).
// `valid` false: no active character.
struct SavePose {
  bool valid = false;
  float x = 0, y = 0, z = 0, yaw = 0;
};

class ScenarioState {
 public:
  // `IAM\START`: exactly kStartFileSize bytes, zero-padded to 0x2000 as in memory.
  static Result<ScenarioState> fromStartFile(std::span<const uint8_t> file);
  // Save slot state: exactly kScenarioStateSize bytes.
  static Result<ScenarioState> fromBuffer(std::span<const uint8_t> buffer);

  std::span<const uint8_t> bytes() const { return bytes_; }

  // --- Header --------------------------------------------------------------------------------------
  uint32_t signature(int index) const;     // +0x00 (0x67), +0x04 (0x013109DC): never read
  uint32_t sectionOffset(ScenarioSection s) const;  // +0x08 to +0x1C: offsets on disk
  uint32_t sectionCount(ScenarioSection s) const;   // +0x20 to +0x2A, u16: build-time sizes
  int32_t positionRaw(int axis) const;     // +0x2C, +0x30, +0x34: meters x 256 (-1: no active character)
  int32_t angleRaw() const;                // +0x38: 12 bits (-1: none)
  int16_t currentArea() const;             // +0x586: current area id
  int16_t linkedScene() const;             // +0x588: linked scene id
  void setCurrentArea(int16_t id);
  void setLinkedScene(int16_t id);

  // `SaveScenarioState` (0x40d950): stores the current area, linked scene, quantized position and yaw, then returns a copy of the
  // 0x2000 bytes. Section pointers are already offsets here, so the copy needs no `pointer - base` relocation as in the original.
  // Deviation: without an active character (`pose.valid` false) the original writes stack garbage; the previous values stay.
  std::array<uint8_t, kScenarioStateSize> serializeForSave(int16_t area, int16_t linkedScene, const SavePose& pose);
  // Position rounding (same on all axes) and yaw conversion, exposed for tests.
  static int32_t quantizePosition(float coord);
  static int32_t quantizeAngle(float degrees);

  // --- Active character (copy of a 0x114-byte record at +0x3C) ------------------------------------
  std::span<const uint8_t> activePersoRecord() const;  // 0x114 bytes
  int16_t activePersoId() const;           // +0x14C; -1 before the first `SwapTagActiveCharacter`
  std::string activePersoName() const;     // +0x44, 32 bytes (UTF-8)
  std::span<const uint8_t> signsText() const;      // +0x150, 0x100 bytes
  std::span<const uint8_t> interestsText() const;  // +0x250, 0x100 bytes
  // Active character stats are written straight into its record (`SetCharacterStat` on `g_pActiveScenario`).
  std::span<uint8_t> activePersoRecordMutable();
  // `SwapTagActiveCharacter`: copies a record to +0x3C. "Signs" (+0x150) and "Interests" (+0x250) are `strcpy`'d into their buffers
  // when present; the two pointer words (+0x00, +0x04) are kept, +0x08..+0x113 come from the record.
  // Deviation: false, and nothing copied, when a text does not fit its 0x100-byte buffer.
  bool copyActivePerso(std::span<const uint8_t> record, const std::string& signsRaw, bool hasSigns, const std::string& interestsRaw, bool hasInterests);

  // --- Object lists (0: inventory, 1: chest, 2: hint log) ------------------------------------------
  static constexpr size_t listCapacity(int list) { return list == 0 ? 0x12 : list == 1 ? 0x100 : 9; }
  std::vector<int16_t> objectListSlots(int list) const;  // all slots, -1 = empty
  std::vector<int16_t> objectIds(int list) const;        // present ids only (!= -1)
  // One slot of a list; an index out of the list is ignored.
  int16_t objectSlot(int list, size_t index) const;
  void setObjectSlot(int list, size_t index, int16_t id);

  // --- Original accessors: same results, sign extension included --------------------------------
  // Deviation: the original accessors check no index; these reject an index outside the section.
  //
  // `GetScenarioVariable` / `SetScenarioVariable`.
  Result<int32_t> getScenarioVariable(int index) const;
  bool setScenarioVariable(int index, int32_t value);
  // Area -> linked scene table (written by `InitializeScenario`).
  Result<int16_t> getAreaScene(int areaId) const;
  bool setAreaScene(int areaId, int16_t sceneId);
  // Placement 2-bit fields (`GetTwoBitFlag` / `SetTwoBitFlag`). Reads `(char)(byte & mask) >> shift` like the original, so a
  // field in position 3 (bits 6-7) reads -2 or -1 instead of 2 or 3.
  Result<int> getTwoBitFlag(int index) const;
  bool setTwoBitFlag(int index, uint8_t value);
  // Spawn bits (`ReadScenarioFlagBit` / `WriteScenarioFlagBit`). Bit 7 of a byte reads -1 (sign extension), not 1.
  Result<int> readScenarioFlagBit(int index) const;
  bool writeScenarioFlagBit(int index, uint8_t value);
  // Known addresses (`SetTagAddressEnabled`; the original inlines the read as a bit test).
  Result<bool> isAddressEnabled(int index) const;
  bool setAddressEnabled(int index, bool enabled);
  // Active zones (`GetScenarioFlag` / `SetTagZoneEnabled`): index `tag & 0x7FFF`, bit 15 (single-use flag) ignored.
  // Same sign extension as `readScenarioFlagBit`.
  Result<int> getScenarioFlag(uint32_t tag) const;
  bool setTagZoneEnabled(uint32_t tag, bool enabled);

 private:
  Result<size_t> bitByte(ScenarioSection s, int index, int bitsPerElement) const;
  size_t sectionStart(ScenarioSection s) const;

  std::array<uint8_t, kScenarioStateSize> bytes_{};
};

}  // namespace omikron::formats
