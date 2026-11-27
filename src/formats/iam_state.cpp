#include "formats/iam_state.h"

#include <bit>
#include <climits>
#include <cmath>
#include <cstring>
#include <string>

#include "core/orig_addr.h"
#include "core/text.h"

namespace omikron::formats {

namespace {

constexpr size_t kFirstSection = 0x58C;
constexpr size_t kSectionPointer[6] = {0x08, 0x0C, 0x10, 0x14, 0x18, 0x1C};
constexpr size_t kSectionCount[6] = {0x20, 0x22, 0x24, 0x26, 0x28, 0x2A};
constexpr int kSectionBits[6] = {32, 16, 2, 1, 1, 1};
constexpr size_t kPersoOffset = 0x3C;
constexpr size_t kPersoSize = 0x114;
constexpr size_t kListOffset[3] = {0x350, 0x374, 0x574};
constexpr size_t kAreaOffset = 0x586;
constexpr size_t kLinkedOffset = 0x588;

constexpr size_t align4(size_t n) { return (n + 3) & ~size_t{3}; }

uint32_t read32(const std::array<uint8_t, kScenarioStateSize>& b, size_t off) {
  uint32_t v;
  std::memcpy(&v, b.data() + off, 4);
  return v;
}
uint16_t read16(const std::array<uint8_t, kScenarioStateSize>& b, size_t off) {
  uint16_t v;
  std::memcpy(&v, b.data() + off, 2);
  return v;
}

// Bit read as the original does: `(char)(byte & mask) >> shift` (sign extension).
int engineBit(uint8_t byte, int shift) {
  return static_cast<int>(static_cast<int8_t>(byte & (1u << shift))) >> shift;
}

// Same for a 2-bit field (`GetTwoBitFlag`).
int engineBit2(uint8_t byte, int shift) {
  return static_cast<int>(static_cast<int8_t>(byte & (3u << shift))) >> shift;
}

// The six sections follow each other from 0x58C, each 4-byte aligned except the last, and fit in the buffer.
Result<bool> validateLayout(const std::array<uint8_t, kScenarioStateSize>& b) {
  size_t expected = kFirstSection;
  for (int s = 0; s < 6; ++s) {
    if (read32(b, kSectionPointer[s]) != expected) {
      return fail("Scenario state: section " + std::to_string(s) + " misplaced");
    }
    const size_t size = (size_t{read16(b, kSectionCount[s])} * kSectionBits[s] + 7) / 8;
    expected += s == 5 ? size : align4(size);
  }
  if (expected > kScenarioStateSize) return fail("Scenario state: sections past the end of the buffer");

  const size_t areaCount = read16(b, kSectionCount[1]);
  const int16_t area = static_cast<int16_t>(read16(b, kAreaOffset));
  if (area < 0 || static_cast<size_t>(area) >= areaCount) return fail("Scenario state: current area out of the table");
  return true;
}

}  // namespace

// Buffer layout and section relocation only; the rest of the initialization (area, character) belongs to the engine.
Result<ScenarioState> ScenarioState::fromBuffer(std::span<const uint8_t> buffer) {
  ORIG_ADDR(0x0040db00);  // InitializeScenario
  if (buffer.size() != kScenarioStateSize) return fail("Scenario state: expected size 0x2000");
  ScenarioState st;
  std::memcpy(st.bytes_.data(), buffer.data(), kScenarioStateSize);
  const auto layout = validateLayout(st.bytes_);
  if (!layout) return fail(layout.error());
  return st;
}

// A 0x2000-byte buffer from calloc (`AllocateScenarioBuffer`, 0x408e00), then the file copied in. The other effects (cleared
// tables, game clock at 2,000,000 ms) are not part of this loader.
Result<ScenarioState> ScenarioState::fromStartFile(std::span<const uint8_t> file) {
  ORIG_ADDR(0x0040e060);  // LoadScenarioStart
  if (file.size() != kStartFileSize) return fail("IAM\\START: expected size 0x1636");
  std::array<uint8_t, kScenarioStateSize> padded{};
  std::memcpy(padded.data(), file.data(), file.size());  // the rest of the buffer is zero in memory
  return fromBuffer(padded);
}

// x87: `FLD float`, `FMUL 0.0254f`, `FMUL 256.0f`, `__ftol`, then the nearer of `n` and `n + 1` at step 0.15378937f. Computed in
// double like the process's 53-bit x87 stack (control word 0x27F). `n` is truncated toward zero, so for a negative `coord`
// the `n + 1` candidate is closer to zero, never further.
int32_t ScenarioState::quantizePosition(float coord) {
  ORIG_ADDR(0x0040d950);  // SaveScenarioState
  const double c = static_cast<double>(coord);
  const double step = static_cast<double>(std::bit_cast<float>(uint32_t{0x3E1D7AF6}));  // 0.15378937f = 1 / (0.0254 x 256)
  const double v = c * static_cast<double>(std::bit_cast<float>(uint32_t{0x3CD013A9})) * 256.0;  // 0.0254f: one inch in meters
  int32_t n = (v > -2147483649.0 && v < 2147483648.0) ? static_cast<int32_t>(v) : INT32_MIN;  // `__ftol`: the "integer indefinite" out of range
  const int32_t next = static_cast<int32_t>(static_cast<uint32_t>(n) + 1u);
  if (std::fabs(c - static_cast<double>(next) * step) < std::fabs(c - static_cast<double>(n) * step)) n = next;
  return n;
}

// `FLD float`, `FMUL double 4096 / 360`, `__ftol`, `AND 0xFFF`, `MOVSX`: 0 to 4095.
int32_t ScenarioState::quantizeAngle(float degrees) {
  ORIG_ADDR(0x0040d950);  // SaveScenarioState
  const double v = static_cast<double>(degrees) * std::bit_cast<double>(uint64_t{0x4026C16C16C16C17});
  const int32_t t = (v > -2147483649.0 && v < 2147483648.0) ? static_cast<int32_t>(v) : INT32_MIN;
  return static_cast<int16_t>(static_cast<uint32_t>(t) & 0xFFFu);
}

// The original takes area and linked scene from `g_dwSceneSlotRecordId` / `g_nSceneSlotLinkedId` of the active slot and writes them
// into the live `g_pScenarioContext` before copying it, so the live state gets them too.
std::array<uint8_t, kScenarioStateSize> ScenarioState::serializeForSave(int16_t area, int16_t linkedScene, const SavePose& pose) {
  ORIG_ADDR(0x0040d950);  // SaveScenarioState
  std::memcpy(bytes_.data() + kAreaOffset, &area, 2);
  std::memcpy(bytes_.data() + kLinkedOffset, &linkedScene, 2);
  if (pose.valid) {
    const int32_t raw[4] = {quantizePosition(pose.x), quantizePosition(pose.y), quantizePosition(pose.z), quantizeAngle(pose.yaw)};
    std::memcpy(bytes_.data() + 0x2C, raw, sizeof raw);
  }
  return bytes_;
}

uint32_t ScenarioState::signature(int index) const { return read32(bytes_, index == 0 ? 0 : 4); }
uint32_t ScenarioState::sectionOffset(ScenarioSection s) const {
  return read32(bytes_, kSectionPointer[static_cast<int>(s)]);
}
uint32_t ScenarioState::sectionCount(ScenarioSection s) const {
  return read16(bytes_, kSectionCount[static_cast<int>(s)]);
}
int32_t ScenarioState::positionRaw(int axis) const {
  return static_cast<int32_t>(read32(bytes_, 0x2C + 4 * static_cast<size_t>(axis)));
}
int32_t ScenarioState::angleRaw() const { return static_cast<int32_t>(read32(bytes_, 0x38)); }
int16_t ScenarioState::currentArea() const { return static_cast<int16_t>(read16(bytes_, kAreaOffset)); }
int16_t ScenarioState::linkedScene() const { return static_cast<int16_t>(read16(bytes_, kLinkedOffset)); }
void ScenarioState::setCurrentArea(int16_t id) { std::memcpy(bytes_.data() + kAreaOffset, &id, 2); }
void ScenarioState::setLinkedScene(int16_t id) { std::memcpy(bytes_.data() + kLinkedOffset, &id, 2); }

std::span<const uint8_t> ScenarioState::activePersoRecord() const {
  return std::span<const uint8_t>(bytes_).subspan(kPersoOffset, kPersoSize);
}
int16_t ScenarioState::activePersoId() const {
  return static_cast<int16_t>(read16(bytes_, kPersoOffset + 0x110));
}
std::string ScenarioState::activePersoName() const {
  return fixedFieldToUtf8(reinterpret_cast<const char*>(bytes_.data()) + kPersoOffset + 0x08, 32);
}
std::span<const uint8_t> ScenarioState::signsText() const {
  return std::span<const uint8_t>(bytes_).subspan(0x150, 0x100);
}
std::span<const uint8_t> ScenarioState::interestsText() const {
  return std::span<const uint8_t>(bytes_).subspan(0x250, 0x100);
}
std::span<uint8_t> ScenarioState::activePersoRecordMutable() { return std::span<uint8_t>(bytes_).subspan(kPersoOffset, kPersoSize); }
bool ScenarioState::copyActivePerso(std::span<const uint8_t> record, const std::string& signsRaw, bool hasSigns, const std::string& interestsRaw, bool hasInterests) {
  if (record.size() < kPersoSize || (hasSigns && signsRaw.size() >= 0x100) || (hasInterests && interestsRaw.size() >= 0x100)) return false;
  if (hasSigns) {
    std::memcpy(bytes_.data() + 0x150, signsRaw.data(), signsRaw.size());
    bytes_[0x150 + signsRaw.size()] = 0;
  }
  if (hasInterests) {
    std::memcpy(bytes_.data() + 0x250, interestsRaw.data(), interestsRaw.size());
    bytes_[0x250 + interestsRaw.size()] = 0;
  }
  std::memcpy(bytes_.data() + kPersoOffset + 8, record.data() + 8, kPersoSize - 8);
  return true;
}

std::vector<int16_t> ScenarioState::objectListSlots(int list) const {
  std::vector<int16_t> slots(listCapacity(list));
  std::memcpy(slots.data(), bytes_.data() + kListOffset[list], slots.size() * sizeof(int16_t));
  return slots;
}
int16_t ScenarioState::objectSlot(int list, size_t index) const {
  if (list < 0 || list > 2 || index >= listCapacity(list)) return -1;
  int16_t v;
  std::memcpy(&v, bytes_.data() + kListOffset[list] + index * sizeof(int16_t), sizeof(v));
  return v;
}
void ScenarioState::setObjectSlot(int list, size_t index, int16_t id) {
  if (list < 0 || list > 2 || index >= listCapacity(list)) return;
  std::memcpy(bytes_.data() + kListOffset[list] + index * sizeof(int16_t), &id, sizeof(id));
}
std::vector<int16_t> ScenarioState::objectIds(int list) const {
  std::vector<int16_t> ids;
  for (int16_t v : objectListSlots(list)) {
    if (v != -1) ids.push_back(v);
  }
  return ids;
}

size_t ScenarioState::sectionStart(ScenarioSection s) const { return sectionOffset(s); }

// Byte holding element `index` of a bit section, bounded by the section count.
Result<size_t> ScenarioState::bitByte(ScenarioSection s, int index, int bitsPerElement) const {
  if (index < 0 || static_cast<uint32_t>(index) >= sectionCount(s)) {
    return fail("Scenario state: index " + std::to_string(index) + " outside the section");
  }
  return sectionStart(s) + static_cast<size_t>(index) * bitsPerElement / 8;
}

Result<int32_t> ScenarioState::getScenarioVariable(int index) const {
  if (index < 0 || static_cast<uint32_t>(index) >= sectionCount(ScenarioSection::Variables)) {
    return fail("Scenario state: variable " + std::to_string(index) + " out of the table");
  }
  return static_cast<int32_t>(read32(bytes_, sectionStart(ScenarioSection::Variables) + 4 * static_cast<size_t>(index)));
}
bool ScenarioState::setScenarioVariable(int index, int32_t value) {
  if (index < 0 || static_cast<uint32_t>(index) >= sectionCount(ScenarioSection::Variables)) return false;
  std::memcpy(bytes_.data() + sectionStart(ScenarioSection::Variables) + 4 * static_cast<size_t>(index), &value, 4);
  return true;
}

Result<int16_t> ScenarioState::getAreaScene(int areaId) const {
  if (areaId < 0 || static_cast<uint32_t>(areaId) >= sectionCount(ScenarioSection::AreaScene)) {
    return fail("Scenario state: area " + std::to_string(areaId) + " out of the table");
  }
  return static_cast<int16_t>(read16(bytes_, sectionStart(ScenarioSection::AreaScene) + 2 * static_cast<size_t>(areaId)));
}
bool ScenarioState::setAreaScene(int areaId, int16_t sceneId) {
  if (areaId < 0 || static_cast<uint32_t>(areaId) >= sectionCount(ScenarioSection::AreaScene)) return false;
  std::memcpy(bytes_.data() + sectionStart(ScenarioSection::AreaScene) + 2 * static_cast<size_t>(areaId), &sceneId, 2);
  return true;
}

// Deviation: the original reads signed without checking the index.
Result<int> ScenarioState::getTwoBitFlag(int index) const {
  ORIG_ADDR(0x0040b010);  // GetTwoBitFlag
  const auto byte = bitByte(ScenarioSection::PlacementFlags, index, 2);
  if (!byte) return fail(byte.error());
  return engineBit2(bytes_[byte.value()], (index & 3) * 2);
}
bool ScenarioState::setTwoBitFlag(int index, uint8_t value) {
  const auto byte = bitByte(ScenarioSection::PlacementFlags, index, 2);
  if (!byte) return false;
  const int shift = (index & 3) * 2;
  uint8_t& b = bytes_[byte.value()];
  b = static_cast<uint8_t>(((value & 3u) << shift) | (~(3u << shift) & b));
  return true;
}

Result<int> ScenarioState::readScenarioFlagBit(int index) const {
  const auto byte = bitByte(ScenarioSection::SpawnBits, index, 1);
  if (!byte) return fail(byte.error());
  return engineBit(bytes_[byte.value()], index & 7);
}
bool ScenarioState::writeScenarioFlagBit(int index, uint8_t value) {
  const auto byte = bitByte(ScenarioSection::SpawnBits, index, 1);
  if (!byte) return false;
  uint8_t& b = bytes_[byte.value()];
  b = static_cast<uint8_t>(((value & 1u) << (index & 7)) | (~(1u << (index & 7)) & b));
  return true;
}

Result<bool> ScenarioState::isAddressEnabled(int index) const {
  const auto byte = bitByte(ScenarioSection::AddressBits, index, 1);
  if (!byte) return fail(byte.error());
  return (bytes_[byte.value()] >> (index & 7) & 1) != 0;
}
bool ScenarioState::setAddressEnabled(int index, bool enabled) {
  const auto byte = bitByte(ScenarioSection::AddressBits, index, 1);
  if (!byte) return false;
  uint8_t& b = bytes_[byte.value()];
  b = static_cast<uint8_t>(((enabled ? 1u : 0u) << (index & 7)) | (~(1u << (index & 7)) & b));
  return true;
}

Result<int> ScenarioState::getScenarioFlag(uint32_t tag) const {
  const int index = static_cast<int>(tag & 0x7FFF);
  const auto byte = bitByte(ScenarioSection::ZoneBits, index, 1);
  if (!byte) return fail(byte.error());
  return engineBit(bytes_[byte.value()], index & 7);
}
bool ScenarioState::setTagZoneEnabled(uint32_t tag, bool enabled) {
  const int index = static_cast<int>(tag & 0x7FFF);
  const auto byte = bitByte(ScenarioSection::ZoneBits, index, 1);
  if (!byte) return false;
  uint8_t& b = bytes_[byte.value()];
  b = static_cast<uint8_t>(((enabled ? 1u : 0u) << (index & 7)) | (~(1u << (index & 7)) & b));
  return true;
}

}  // namespace omikron::formats
