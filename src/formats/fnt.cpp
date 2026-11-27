#include "formats/fnt.h"

#include <bit>
#include <cstring>
#include <string>

#include "core/orig_addr.h"

namespace omikron::formats {

static_assert(std::endian::native == std::endian::little, "Omikron formats are little-endian");

std::span<const uint8_t> Fnt::pixels(uint8_t code) const {
  const FntGlyph& g = glyphs[code];
  if (!g.defined()) return {};
  return std::span<const uint8_t>(data).subspan(g.pixelOffset, static_cast<size_t>(g.width) * static_cast<size_t>(g.height));
}

// Records are decoded as `DrawTextString` (0x43ea10) reads them.
Result<Fnt> parseFnt(std::span<const uint8_t> file) {
  ORIG_ADDR(0x0043ffc0);  // LoadFonts
  constexpr size_t kTable = 256 * 8;
  if (file.size() < kTable) return fail("FNT: file shorter than the glyph table");

  Fnt fnt;
  fnt.data.assign(file.begin(), file.end());
  for (size_t code = 0; code < 256; ++code) {
    uint16_t offset;
    std::memcpy(&offset, file.data() + code * 8, 2);
    FntGlyph& g = fnt.glyphs[code];
    std::memcpy(&g.bearingY, file.data() + code * 8 + 2, 2);
    std::memcpy(&g.width, file.data() + code * 8 + 4, 2);
    std::memcpy(&g.height, file.data() + code * 8 + 6, 2);
    if (offset == 0) continue;

    const std::string where = "FNT: glyph " + std::to_string(code) + ": ";
    if (g.width <= 0 || g.height <= 0) return fail(where + "non-positive size");
    g.pixelOffset = uint32_t{offset} * 8;
    if (g.pixelOffset < kTable) return fail(where + "pixels inside the table");
    if (size_t{g.pixelOffset} + static_cast<size_t>(g.width) * static_cast<size_t>(g.height) > file.size()) return fail(where + "pixels outside the file");
  }
  return fnt;
}

}  // namespace omikron::formats
