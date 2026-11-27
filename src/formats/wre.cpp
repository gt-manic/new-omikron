#include "formats/wre.h"

#include <cstring>

#include "core/orig_addr.h"

namespace omikron::formats {

namespace {

template <class T>
T rd(const uint8_t* p) {
  T v;
  std::memcpy(&v, p, sizeof v);
  return v;
}

}  // namespace

// Deviation: the original checks nothing; a truncated file makes it read the heap past the buffer.
Result<WreFile> parseWre(std::span<const uint8_t> file) {
  ORIG_ADDR(0x0042f000);  // RenderRadarMap (file parsing)
  if (file.size() < 8) return fail("WRE: truncated header");
  const uint32_t vertexCount = rd<uint32_t>(file.data());
  const uint32_t segmentCount = rd<uint32_t>(file.data() + 4);
  const uint64_t size = 8 + uint64_t{12} * vertexCount + uint64_t{4} * segmentCount;
  if (size > file.size()) return fail("WRE: truncated file");
  WreFile out;
  out.vertices.resize(vertexCount);
  size_t pos = 8;
  for (auto& v : out.vertices) {
    for (size_t k = 0; k < 3; ++k) v[k] = rd<float>(file.data() + pos + 4 * k);
    pos += 12;
  }
  out.segments.resize(segmentCount);
  for (auto& s : out.segments) {
    s = {rd<uint16_t>(file.data() + pos), rd<uint16_t>(file.data() + pos + 2)};
    if (s[0] >= vertexCount || s[1] >= vertexCount) return fail("WRE: segment index out of range");
    pos += 4;
  }
  return out;
}

}  // namespace omikron::formats
