#include "formats/mpt.h"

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

// The original keeps pointers into the file image; this loader copies into arrays.
Result<MptFile> parseMpt(std::span<const uint8_t> file) {
  ORIG_ADDR(0x00434e30);  // LoadMap2D (file parsing)
  if (file.size() < 8) return fail("MPT: truncated header");
  MptFile out;
  out.cellSize = rd<int32_t>(file.data());
  const int32_t layerCount = rd<int32_t>(file.data() + 4);
  if (layerCount < 0 || layerCount > 64) return fail("MPT: invalid layer count");
  size_t pos = 8;
  const auto need = [&](size_t bytes) { return pos + bytes <= file.size(); };
  out.layers.resize(static_cast<size_t>(layerCount));
  for (MptLayer& layer : out.layers) {
    if (!need(4)) return fail("MPT: truncated object list");
    const int32_t linkCount = rd<int32_t>(file.data() + pos);
    pos += 4;
    if (linkCount < 0 || !need(static_cast<size_t>(linkCount) * 28 + 32)) return fail("MPT: truncated object list");
    layer.links.resize(static_cast<size_t>(linkCount));
    for (MptLink& link : layer.links) {
      link.target = rd<int32_t>(file.data() + pos);
      for (int i = 0; i < 3; ++i) {
        link.from[i] = rd<float>(file.data() + pos + 4 + 4 * static_cast<size_t>(i));
        link.to[i] = rd<float>(file.data() + pos + 16 + 4 * static_cast<size_t>(i));
      }
      pos += 28;
    }
    for (int i = 0; i < 6; ++i) layer.origin[i] = rd<float>(file.data() + pos + 4 * static_cast<size_t>(i));
    layer.width = rd<int32_t>(file.data() + pos + 0x18);
    layer.height = rd<int32_t>(file.data() + pos + 0x1C);
    pos += 32;
    if (layer.width < 0 || layer.height < 0 || layer.width > 255 || layer.height > 255 || !need(static_cast<size_t>(layer.width) * static_cast<size_t>(layer.height))) return fail("MPT: truncated cell grid");
    layer.tiles.assign(file.begin() + static_cast<std::ptrdiff_t>(pos), file.begin() + static_cast<std::ptrdiff_t>(pos) + layer.width * layer.height);
    pos += layer.tiles.size();
  }
  for (MptLayer& layer : out.layers) {
    if (!need(4)) return fail("MPT: truncated paths");
    const int32_t pointCount = rd<int32_t>(file.data() + pos);
    pos += 4;
    if (pointCount < 0) return fail("MPT: invalid paths");
    for (int32_t i = 0; i < pointCount; ++i) {
      if (!need(12)) return fail("MPT: truncated path");
      const int32_t cells = rd<int32_t>(file.data() + pos);
      if (cells < 0 || !need((static_cast<size_t>(cells) + 3) * 4)) return fail("MPT: truncated path");
      MptPoint point;
      point.id = rd<int32_t>(file.data() + pos + 4);
      point.flags = rd<uint32_t>(file.data() + pos + 8);
      point.cells.resize(static_cast<size_t>(cells));
      for (int32_t c = 0; c < cells; ++c) {
        const uint8_t* q = file.data() + pos + 12 + 4 * static_cast<size_t>(c);
        point.cells[static_cast<size_t>(c)] = {q[0], q[1], rd<int16_t>(q + 2)};
      }
      pos += (static_cast<size_t>(cells) + 3) * 4;
      layer.points.push_back(std::move(point));
    }
  }
  const size_t slots = static_cast<size_t>(layerCount) * 16;
  if (!need(slots * 12)) return fail("MPT: truncated door slots");
  out.doors.resize(slots);
  for (size_t i = 0; i < slots; ++i) {
    out.doors[i] = {rd<int32_t>(file.data() + pos), rd<int32_t>(file.data() + pos + 4), rd<int32_t>(file.data() + pos + 8)};
    pos += 12;
  }
  return out;
}

}  // namespace omikron::formats
