#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/result.h"

namespace omikron::formats {

// `IAM\GAMES`: a 0xDA8-byte settings header followed by 256 slots of 0x8028 bytes, uncompressed.
constexpr size_t kSaveHeaderSize = 0xDA8;
constexpr size_t kSaveSlotSize = 0x8028;
constexpr int kSaveSlotCount = 256;
// Part of a slot `LoadScenarioFromSave` reads: name, clock, scenario state (not the 0x6000-byte thumbnail).
constexpr size_t kSaveSlotUsedSize = 0x28 + 0x2000;
// Whole file (`DAT_008035a8`) and the slot parts `SaveCurrentGameToSlot` writes: name (`g_dwSaveHeaderDefaults`, eight
// dwords), 128 x 96 5-5-5 thumbnail (`g_wSaveThumbnailPixels`).
constexpr size_t kSaveFileSize = kSaveHeaderSize + static_cast<size_t>(256) * kSaveSlotSize;
constexpr size_t kSaveNameSize = 0x20;
constexpr size_t kSaveStateSize = 0x2000;
constexpr size_t kSaveThumbnailOffset = 0x2028;
constexpr size_t kSaveThumbnailSize = 0x6000;
constexpr int kSaveThumbnailWidth = 128, kSaveThumbnailHeight = 96;

struct SaveSlot {
  std::string name;            // +0x00, 0x20 bytes, up to the first NUL
  std::array<uint8_t, kSaveNameSize> rawName{};  // raw 0x20 bytes; `LoadScenarioFromSave` copies all eight dwords, past the NUL too
  uint32_t clockTime = 0;      // +0x20: `GetGameClockTime`
  uint32_t subHour = 0;        // +0x24: `g_dwGameTimeMilliseconds % unitsPerHour`
  std::vector<uint8_t> state;  // +0x28, 0x2000 bytes: serialized scenario state (see `ScenarioState::fromBuffer`)
};

// Offset of a slot in the file.
constexpr size_t saveSlotOffset(int slot) { return kSaveHeaderSize + static_cast<size_t>(slot) * kSaveSlotSize; }

// Decodes the start of a slot (at least `kSaveSlotUsedSize` bytes).
Result<SaveSlot> parseSaveSlot(std::span<const uint8_t> bytes);

// Game time (ms) modulo units per hour, signed: `(int)ms % (int)unitsPerHour` keeps the sign of `ms` read as int.
// Deviation: the original divides by zero when there are no units; we return 0.
int32_t gameTimeHourOffset(uint32_t ms, uint32_t unitsPerHour);

// Writing. The original loads the whole file (`LoadFileToMemory`), edits it and rewrites all `kSaveFileSize` bytes;
// these functions likewise edit an in-memory image of the file.

// What `SaveCurrentGameToSlot` puts in a slot.
struct SaveSlotImage {
  std::array<uint8_t, kSaveNameSize> name{};  // `g_dwSaveHeaderDefaults`, copied verbatim
  uint32_t clockTime = 0;                      // `GetGameClockTime`
  uint32_t subHour = 0;                        // `GetGameTimeHourOffset`
  std::span<const uint8_t> state;              // `kSaveStateSize` bytes: `SaveScenarioState`
  std::span<const uint8_t> thumbnail;          // `kSaveThumbnailSize` bytes: `GetSaveThumbnailPixels`
};

// `WriteSaveGameData` and the "no file" branch of `SaveGamesDataBase`: the 0xDA8-byte header then 256 x 0x8028 zeros.
Result<std::vector<uint8_t>> makeNewSaveFile(std::span<const uint8_t> header);
// The "file exists" branch of `SaveGamesDataBase`: header replaced, rest untouched.
Result<bool> replaceSaveHeader(std::span<uint8_t> file, std::span<const uint8_t> header);
// `SaveCurrentGameToSlot`: header replaced by the current settings, then the slot: name, clock, sub-hour, state, thumbnail.
Result<bool> writeSaveSlot(std::span<uint8_t> file, int slot, std::span<const uint8_t> header, const SaveSlotImage& image);
// `ClearSaveSlot`: zeroes the first name byte (a slot is free when its name is empty); the rest is kept.
Result<bool> clearSaveSlot(std::span<uint8_t> file, int slot);
// `ClearSaveSlotsByName`: clears every slot named `name` (`strncmp` over 0x20 bytes) and returns how many.
Result<int> clearSaveSlotsByName(std::span<uint8_t> file, std::string_view name);

// The file on disk: `LoadFileToMemory` (at least `kSaveFileSize` bytes) and `OpenDataFile(.., 2)` + `WriteToSaveFile`.
// Deviation: writes go to a sibling file renamed afterwards, so a failed write leaves no truncated file.
Result<std::vector<uint8_t>> readSaveFile(const std::filesystem::path& path);
Result<bool> writeSaveFile(const std::filesystem::path& path, std::span<const uint8_t> bytes);

}  // namespace omikron::formats
