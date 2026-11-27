#include "formats/opt.h"

#include <cstring>

#include "core/orig_addr.h"

namespace omikron::formats {

namespace {

constexpr size_t kHeaderSize = 0x4C;

template <class T>
T rd(const uint8_t* p) {
  T v;
  std::memcpy(&v, p, sizeof v);
  return v;
}

struct Table {
  uint32_t count, offset;
  size_t stride;
};

}  // namespace

// The seven pointers +0x18, +0x20, ..., +0x48 are file offsets; in the game files each table directly follows the previous one
// and T6 ends the file.
Result<OptFile> parseOpt(std::span<const uint8_t> file) {
  ORIG_ADDR(0x00453450);  // LoadPersoControlBanks (file read)
  if (file.size() < kHeaderSize) return fail("OPT: truncated header");
  if (rd<uint32_t>(file.data()) != kOptMagic) return fail("OPT: missing \"V1.0\" magic");
  OptFile out;
  out.passersBegin = rd<uint32_t>(file.data() + 0x04);
  out.slidersBegin = rd<uint32_t>(file.data() + 0x08);
  out.spacing = rd<uint32_t>(file.data() + 0x0C);
  out.sliderSpacing = rd<uint32_t>(file.data() + 0x10);
  const uint32_t nodeCount = rd<uint32_t>(file.data() + 0x14);
  const Table tables[7] = {
      {nodeCount, rd<uint32_t>(file.data() + 0x18), 0x18},
      {rd<uint32_t>(file.data() + 0x1C), rd<uint32_t>(file.data() + 0x20), 0x14},
      {rd<uint32_t>(file.data() + 0x24), rd<uint32_t>(file.data() + 0x28), 0x14},
      {rd<uint32_t>(file.data() + 0x2C), rd<uint32_t>(file.data() + 0x30), 0x0C},
      {rd<uint32_t>(file.data() + 0x34), rd<uint32_t>(file.data() + 0x38), 0x10},
      {rd<uint32_t>(file.data() + 0x3C), rd<uint32_t>(file.data() + 0x40), 0x04},
      {rd<uint32_t>(file.data() + 0x44), rd<uint32_t>(file.data() + 0x48), 0x02},
  };
  for (int i = 0; i < 7; ++i) {
    const Table& t = tables[i];
    const uint64_t end = static_cast<uint64_t>(t.offset) + static_cast<uint64_t>(t.count) * t.stride;
    if (t.offset < kHeaderSize || end > file.size()) return fail("OPT: table T" + std::to_string(i) + " past end of file");
  }
  if (out.passersBegin > out.slidersBegin || out.slidersBegin > nodeCount) return fail("OPT: inconsistent node bounds");

  const auto at = [&](int table, uint32_t i) { return file.data() + tables[table].offset + static_cast<size_t>(i) * tables[table].stride; };
  out.nodes.resize(tables[0].count);
  for (uint32_t i = 0; i < tables[0].count; ++i) {
    const uint8_t* p = at(0, i);
    OptNode& n = out.nodes[i];
    n.position = {rd<float>(p), rd<float>(p + 4), rd<float>(p + 8)};
    n.firstPoint = rd<int16_t>(p + 0x10);
    n.laneBase = rd<int16_t>(p + 0x12);
    n.laneCount = p[0x14];
    n.pointCount = p[0x15];
  }
  out.points.resize(tables[1].count);
  for (uint32_t i = 0; i < tables[1].count; ++i) {
    const uint8_t* p = at(1, i);
    out.points[i].vector = {rd<float>(p + 4), rd<float>(p + 8), rd<float>(p + 12)};
    out.points[i].event = rd<int16_t>(p + 0x10);
  }
  out.events.resize(tables[2].count);
  for (uint32_t i = 0; i < tables[2].count; ++i) {
    const uint8_t* p = at(2, i);
    OptEvent& e = out.events[i];
    e.offset = {rd<float>(p), rd<float>(p + 4), rd<float>(p + 8)};
    e.duration = rd<float>(p + 12);
    e.id = rd<int16_t>(p + 0x10);
    e.kind = static_cast<int8_t>(p[0x12]);
    e.spare = static_cast<int8_t>(p[0x13]);
  }
  out.lanes.resize(tables[3].count);
  for (uint32_t i = 0; i < tables[3].count; ++i) {
    const uint8_t* p = at(3, i);
    OptLane& l = out.lanes[i];
    l.node = rd<int16_t>(p + 4);
    l.deltaBase = rd<int16_t>(p + 6);
    l.ref = rd<int16_t>(p + 8);
    l.limit = static_cast<int8_t>(p[0x0A]);
    l.spare = static_cast<int8_t>(p[0x0B]);
  }
  out.deltas.resize(tables[4].count);
  for (uint32_t i = 0; i < tables[4].count; ++i) {
    const uint8_t* p = at(4, i);
    out.deltas[i].offset = {rd<float>(p), rd<float>(p + 4), rd<float>(p + 8)};
    out.deltas[i].ref = rd<int16_t>(p + 12);
    out.deltas[i].spare = rd<int16_t>(p + 14);
  }
  out.refs.resize(tables[5].count);
  for (uint32_t i = 0; i < tables[5].count; ++i) {
    const uint8_t* p = at(5, i);
    out.refs[i] = {rd<int16_t>(p), static_cast<int8_t>(p[2]), static_cast<int8_t>(p[3])};
  }
  out.refList.resize(tables[6].count);
  for (uint32_t i = 0; i < tables[6].count; ++i) out.refList[i] = rd<int16_t>(at(6, i));
  return out;
}

}  // namespace omikron::formats
