#include "formats/save_games.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <system_error>

#include "core/orig_addr.h"

namespace omikron::formats {

// Name: 8 dwords to `g_dwSaveHeaderDefaults`, two clock dwords, 0x800 dwords to the scenario buffer.
Result<SaveSlot> parseSaveSlot(std::span<const uint8_t> bytes) {
  ORIG_ADDR(0x00408fc0);  // LoadScenarioFromSave (slot read)
  if (bytes.size() < kSaveSlotUsedSize) return fail("Save slot: " + std::to_string(bytes.size()) + " bytes, expected " + std::to_string(kSaveSlotUsedSize));
  SaveSlot s;
  size_t len = 0;
  while (len < 0x20 && bytes[len] != 0) ++len;
  s.name.assign(reinterpret_cast<const char*>(bytes.data()), len);
  std::memcpy(s.rawName.data(), bytes.data(), kSaveNameSize);
  std::memcpy(&s.clockTime, bytes.data() + 0x20, 4);
  std::memcpy(&s.subHour, bytes.data() + 0x24, 4);
  s.state.assign(bytes.begin() + 0x28, bytes.begin() + 0x28 + 0x2000);
  return s;
}

int32_t gameTimeHourOffset(uint32_t ms, uint32_t unitsPerHour) {
  ORIG_ADDR(0x0041e730);  // GetGameTimeHourOffset
  const int32_t units = static_cast<int32_t>(unitsPerHour);
  if (units == 0 || (units == -1)) return 0;
  return static_cast<int32_t>(ms) % units;
}

namespace {

Result<bool> checkFile(std::span<const uint8_t> file, std::span<const uint8_t> header) {
  if (file.size() < kSaveFileSize) return fail("IAM\\GAMES: " + std::to_string(file.size()) + " bytes, expected " + std::to_string(kSaveFileSize));
  if (header.size() != kSaveHeaderSize) return fail("IAM\\GAMES: header of " + std::to_string(header.size()) + " bytes, expected " + std::to_string(kSaveHeaderSize));
  return true;
}

// `strncmp(a, b, 0x20)`: equal up to the first NUL or the 32nd byte.
bool sameSlotName(const uint8_t* slotName, std::string_view name) {
  for (size_t i = 0; i < kSaveNameSize; ++i) {
    const uint8_t a = slotName[i];
    const uint8_t b = i < name.size() ? static_cast<uint8_t>(name[i]) : uint8_t{0};
    if (a != b) return false;
    if (a == 0) return true;
  }
  return true;
}

}  // namespace

// Same as the "no file" branch of `SaveGamesDataBase` (0x4092a0): header from `g_abSaveGameData`, then
// `WriteZeroPaddingToFile(0x802800)`.
Result<std::vector<uint8_t>> makeNewSaveFile(std::span<const uint8_t> header) {
  ORIG_ADDR(0x00408e70);  // WriteSaveGameData
  if (header.size() != kSaveHeaderSize) return fail("IAM\\GAMES: header of " + std::to_string(header.size()) + " bytes, expected " + std::to_string(kSaveHeaderSize));
  std::vector<uint8_t> file(kSaveFileSize, 0);
  std::copy(header.begin(), header.end(), file.begin());
  return file;
}

// 0x36A dwords of `g_abSaveGameData` copied to the head, then `WriteToSaveFile(.., 0x8035A8)`.
Result<bool> replaceSaveHeader(std::span<uint8_t> file, std::span<const uint8_t> header) {
  ORIG_ADDR(0x004092a0);  // SaveGamesDataBase ("file exists" branch)
  if (auto ok = checkFile(file, header); !ok) return ok;
  std::copy(header.begin(), header.end(), file.begin());
  return true;
}

// In order: header from `g_abSaveGameData` (0x36A dwords), then the slot: `g_dwSaveHeaderDefaults` (+0x00), `GetGameClockTime`
// (+0x20), `GetGameTimeHourOffset` (+0x24), `SaveScenarioState` (+0x28), `GetSaveThumbnailPixels` (+0x2028, 0x1800 words).
Result<bool> writeSaveSlot(std::span<uint8_t> file, int slot, std::span<const uint8_t> header, const SaveSlotImage& image) {
  ORIG_ADDR(0x00408ef0);  // SaveCurrentGameToSlot
  if (auto ok = checkFile(file, header); !ok) return ok;
  if (slot < 0 || slot >= kSaveSlotCount) return fail("IAM\\GAMES: slot " + std::to_string(slot) + " out of file");
  if (image.state.size() != kSaveStateSize) return fail("IAM\\GAMES: scenario state of " + std::to_string(image.state.size()) + " bytes, expected " + std::to_string(kSaveStateSize));
  if (image.thumbnail.size() != kSaveThumbnailSize) return fail("IAM\\GAMES: thumbnail of " + std::to_string(image.thumbnail.size()) + " bytes, expected " + std::to_string(kSaveThumbnailSize));
  std::copy(header.begin(), header.end(), file.begin());
  uint8_t* base = file.data() + saveSlotOffset(slot);
  std::memcpy(base, image.name.data(), kSaveNameSize);
  std::memcpy(base + 0x20, &image.clockTime, 4);
  std::memcpy(base + 0x24, &image.subHour, 4);
  std::memcpy(base + 0x28, image.state.data(), kSaveStateSize);
  std::memcpy(base + kSaveThumbnailOffset, image.thumbnail.data(), kSaveThumbnailSize);
  return true;
}

// The slot keeps its clock, state and thumbnail; only its name becomes empty.
Result<bool> clearSaveSlot(std::span<uint8_t> file, int slot) {
  ORIG_ADDR(0x004090a0);  // ClearSaveSlot
  if (file.size() < kSaveFileSize) return fail("IAM\\GAMES: " + std::to_string(file.size()) + " bytes, expected " + std::to_string(kSaveFileSize));
  if (slot < 0 || slot >= kSaveSlotCount) return fail("IAM\\GAMES: slot " + std::to_string(slot) + " out of file");
  file[saveSlotOffset(slot)] = 0;
  return true;
}

// Without a readable file (`LoadGameSlotsTable` returns 0) the original does nothing, so the caller skips this.
Result<int> clearSaveSlotsByName(std::span<uint8_t> file, std::string_view name) {
  ORIG_ADDR(0x00409100);  // ClearSaveSlotsByName
  if (file.size() < kSaveFileSize) return fail("IAM\\GAMES: " + std::to_string(file.size()) + " bytes, expected " + std::to_string(kSaveFileSize));
  int cleared = 0;
  for (int slot = 0; slot < kSaveSlotCount; ++slot) {
    uint8_t* slotName = file.data() + saveSlotOffset(slot);
    if (!sameSlotName(slotName, name)) continue;
    slotName[0] = 0;
    ++cleared;
  }
  return cleared;
}

// Mode 1: path relative to the working directory.
// Deviation: the original does not check the size (a shorter file overruns the buffer); we reject it.
Result<std::vector<uint8_t>> readSaveFile(const std::filesystem::path& path) {
  ORIG_ADDR(0x00411940);  // LoadFileToMemory
  std::ifstream in(path, std::ios::binary);
  if (!in) return fail("IAM\\GAMES: cannot read " + path.string());
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  in.seekg(0);
  if (size < static_cast<std::streamoff>(kSaveFileSize)) return fail("IAM\\GAMES: " + path.string() + " is " + std::to_string(size) + " bytes, expected " + std::to_string(kSaveFileSize));
  std::vector<uint8_t> bytes(static_cast<size_t>(size));
  if (!in.read(reinterpret_cast<char*>(bytes.data()), size)) return fail("IAM\\GAMES: " + path.string() + ": incomplete read");
  return bytes;
}

// `fopen(path, "wb")` then `WriteToSaveFile` (0x40ff20, `fwrite`, unchecked). The first `kSaveFileSize` bytes are written.
Result<bool> writeSaveFile(const std::filesystem::path& path, std::span<const uint8_t> bytes) {
  ORIG_ADDR(0x004129c0);  // CreateGameFileForWrite
  if (bytes.size() < kSaveFileSize) return fail("IAM\\GAMES: " + std::to_string(bytes.size()) + " bytes to write, expected " + std::to_string(kSaveFileSize));
  std::filesystem::path temp = path;
  temp += ".tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) return fail("IAM\\GAMES: cannot create " + temp.string());
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(kSaveFileSize));
    out.flush();
    if (!out) {
      std::error_code ignored;
      std::filesystem::remove(temp, ignored);
      return fail("IAM\\GAMES: incomplete write of " + temp.string());
    }
  }
  std::error_code ec;
  std::filesystem::rename(temp, path, ec);
  if (ec) {
    std::filesystem::remove(temp, ec);
    return fail("IAM\\GAMES: cannot replace " + path.string());
  }
  return true;
}

}  // namespace omikron::formats
