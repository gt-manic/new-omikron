#include "formats/iam_area.h"

#include <cstring>

#include "core/orig_addr.h"
#include "core/text.h"

namespace omikron::formats {

namespace {

constexpr size_t kTablesShift = 0x20;  // an area's 8 tables are a scene's, shifted by 0x20

}  // namespace

Result<Area> parseArea(std::span<const uint8_t> record) {
  ORIG_ADDR(0x0040cc90);  // LoadAreaResource

  auto tables = parseSceneTables(record, kTablesShift, kAreaHeaderSize, /*convertShortKeys=*/true);
  if (!tables) return fail(tables.error());

  Area area;
  static_cast<Scene&>(area) = std::move(tables.value());

  std::memcpy(area.shopStock.data(), record.data() + 0x08, sizeof(int16_t) * 16);
  const char* r = reinterpret_cast<const char*>(record.data());
  area.decor = fixedFieldToUtf8(r + 0x58, 9);
  area.effects = fixedFieldToUtf8(r + 0x61, 9);
  area.map2d = fixedFieldToUtf8(r + 0x6A, 9);
  area.paths = fixedFieldToUtf8(r + 0x73, 9);
  area.animBank = fixedFieldToUtf8(r + 0x7C, 9);
  area.sky = fixedFieldToUtf8(r + 0x85, 9);
  std::memcpy(&area.music, record.data() + 0x8E, 2);
  std::memcpy(area.dayColors, record.data() + 0x90, sizeof(area.dayColors));
  std::memcpy(&area.clipDistance, record.data() + 0xA0, 4);
  std::memcpy(&area.pshBank, record.data() + 0xA4, 4);
  std::memcpy(&area.fshBank, record.data() + 0xA8, 4);
  std::memcpy(&area.slideBank, record.data() + 0xAC, 2);
  std::memcpy(&area.motorBank, record.data() + 0xAE, 2);
  std::memcpy(&area.renderMode, record.data() + 0xB0, 2);
  std::memcpy(&area.renderByte, record.data() + 0xB2, 2);
  return area;
}

}  // namespace omikron::formats
