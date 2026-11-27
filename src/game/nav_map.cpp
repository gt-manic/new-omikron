#include "game/nav_map.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

constexpr size_t kQueueSize = 0x800;
constexpr uint32_t kRandWalkTie = 0x00435cfd;  // `PickWalkDirection` + 0xBD

float toFloat(double v) { return static_cast<float>(v); }
int truncToInt(double v) { return static_cast<int>(v); }  // `ftol`: truncation

}  // namespace

uint8_t NavMap::gridAt(size_t offset) const {
  if (gridBuffer_ < 0) return 0xFF;
  const std::vector<uint8_t>& buf = buffers_[static_cast<size_t>(gridBuffer_)];
  return offset < buf.size() ? buf[offset] : 0xFF;
}

// Both path-field buffers (largest layer size) are filled with 0xFF and `g_dwMapReloadFlag` = 1. The buffer index, queue and
// direction grid are NOT reset (they pointed into the freed memory).
void NavMap::load(formats::MptFile file, uint32_t areaId) {
  ORIG_ADDR(0x00434e30);  // LoadMap2D
  file_ = std::move(file);
  areaId_ = areaId;
  loaded_ = true;
  cellSize_ = static_cast<float>(file_.cellSize);
  size_t largest = 0;
  for (const formats::MptLayer& l : file_.layers) largest = std::max(largest, l.tiles.size());
  for (std::vector<uint8_t>& b : buffers_) b.assign(largest, 0xFF);
  fieldLayer_ = -1;
  buildBuffer_ = -1;
  // `g_pPathFieldGrid` stays on a freed buffer: nothing reads it usefully until a field is started.
  gridBuffer_ = -1;
  mapReloadFlag_ = true;
}

void NavMap::unload() {
  ORIG_ADDR(0x00434dd0);  // UnloadMap2D
  loaded_ = false;
  file_ = formats::MptFile{};
  for (std::vector<uint8_t>& b : buffers_) b.clear();
  fieldLayer_ = -1;
  buildBuffer_ = -1;
  gridBuffer_ = -1;
}

// The byte is signed. Deviation: the original checks no bounds; out of the grid reads 0 and writes nothing here.
int NavMap::tileType(int layer, int x, int y) const {
  ORIG_ADDR(0x004358d0);  // GetTileType
  const formats::MptLayer& l = file_.layers[static_cast<size_t>(layer)];
  const long offset = static_cast<long>(x) + static_cast<long>(l.width) * y;
  if (offset < 0 || static_cast<size_t>(offset) >= l.tiles.size()) return 0;
  return static_cast<int8_t>(l.tiles[static_cast<size_t>(offset)]);
}

void NavMap::setTileType(int layer, int x, int y, int type) {
  ORIG_ADDR(0x00435970);  // SetTileType
  formats::MptLayer& l = file_.layers[static_cast<size_t>(layer)];
  const long offset = static_cast<long>(x) + static_cast<long>(l.width) * y;
  if (offset < 0 || static_cast<size_t>(offset) >= l.tiles.size()) return;
  l.tiles[static_cast<size_t>(offset)] = static_cast<uint8_t>(type);
}

// `y - floor` must be <= 0 and strictly above the best gap so far (start -100000): the first of tied layers wins.
int NavMap::findLayerAtPoint(float x, float y, float z, int exclude) const {
  ORIG_ADDR(0x00435020);  // FindMapLayerAtPoint
  if (!loaded_) return -1;
  int result = -1;
  float best = -100000.0f;
  for (int i = 0; i < layerCount(); ++i) {
    const formats::MptLayer& l = file_.layers[static_cast<size_t>(i)];
    const int col = truncToInt((static_cast<double>(x) - l.origin[0]) / cellSize_);
    const int row = truncToInt((static_cast<double>(z) - l.origin[4]) / cellSize_);
    if (col < 0 || col >= l.width || row < 0 || row >= l.height) continue;
    const float diff = toFloat(static_cast<double>(y) - l.origin[3]);
    if (!(diff <= 0.0f)) continue;
    if (!(best < diff)) continue;
    if (exclude == i) continue;
    best = diff;
    result = i;
  }
  return result;
}

// Arguments are (layer, x, z).
int NavMap::worldPointToTileIndex(int layer, float x, float z) const {
  ORIG_ADDR(0x00435770);  // WorldPointToTileIndex
  const formats::MptLayer& l = file_.layers[static_cast<size_t>(layer)];
  const int row = truncToInt((static_cast<double>(z) - l.origin[4]) / cellSize_);
  const int col = truncToInt((static_cast<double>(x) - l.origin[0]) / cellSize_);
  return static_cast<int>(static_cast<uint32_t>(row) << 16) + col;
}

void NavMap::worldPointToTile(int layer, float x, float z, int& col, int& row) const {
  const formats::MptLayer& l = file_.layers[static_cast<size_t>(layer)];
  col = truncToInt((static_cast<double>(x) - l.origin[0]) / cellSize_);
  row = truncToInt((static_cast<double>(z) - l.origin[4]) / cellSize_);
}

// Index from (x - ox) / cell and (z - oz) / cell; bounds are tested with half a cell of slack (x + cell / 2 against the
// width, ox - (-cell / 2) against x).
int NavMap::mapPointToTile(int layer, float x, float z) const {
  ORIG_ADDR(0x00435810);  // MapPointToTile
  const formats::MptLayer& l = file_.layers[static_cast<size_t>(layer)];
  const double fx = static_cast<double>(x) - l.origin[0];
  const int col = truncToInt(fx / cellSize_);
  const float fz = toFloat(static_cast<double>(z) - l.origin[4]);
  const int row = truncToInt(static_cast<double>(fz) / cellSize_);
  const float half = toFloat(static_cast<double>(cellSize_) * -0.5);
  const int col2 = truncToInt((fx - half) / cellSize_);
  const int row2 = truncToInt((static_cast<double>(fz) - half) / cellSize_);
  if (static_cast<double>(x) < static_cast<double>(l.origin[0]) - half) return -1;
  if (col2 >= l.width) return -1;
  if (static_cast<double>(l.origin[4]) - half > static_cast<double>(z)) return -1;
  if (row2 >= l.height) return -1;
  return static_cast<int>(static_cast<uint32_t>(row) << 16) + col;
}

// Center = tile * size + origin + size / 2.
void NavMap::tileCenter(int layer, int tx, int ty, float out[2]) const {
  ORIG_ADDR(0x004357b0);  // GetTileCenter
  const formats::MptLayer& l = file_.layers[static_cast<size_t>(layer)];
  const double half = static_cast<double>(toFloat(static_cast<double>(cellSize_) * -0.5));
  const double a = static_cast<double>(tx) * cellSize_ + l.origin[0];
  const double b = static_cast<double>(ty) * cellSize_ + l.origin[4];
  out[0] = toFloat(a - half);
  out[1] = toFloat(b - half);
}

bool NavMap::isPointWithinTileBounds(const float tile[3], float x, float z) const {
  ORIG_ADDR(0x00435900);  // IsPointWithinTileBounds
  return x - cellSize_ < tile[0] && tile[0] < x + cellSize_ && z - cellSize_ < tile[2] && tile[2] < z + cellSize_;
}

// Column 0 and row 0 count as outside the grid.
int NavMap::isTileBlocked(int layer, int x, int y) const {
  ORIG_ADDR(0x004353e0);  // IsTileBlocked
  if (layer == -1) return 1;
  const formats::MptLayer& l = file_.layers[static_cast<size_t>(layer)];
  if (x < 1 || x >= l.width || y < 1 || y >= l.height) return 1;
  switch (tileType(layer, x, y)) {
    case -128:
    case 0:
    case 2:
    case 3: return 1;
    default: return 0;
  }
}

// The type comes as a signed int: 0xCD is 0xFFFFFFCD, above 0x80 unsigned, so it goes through the 0x10 bit test.
int NavMap::cellPassability(int layer, int type) const {
  ORIG_ADDR(0x00435210);  // GetMapCellPassability
  const uint32_t t = static_cast<uint32_t>(type);
  if (t <= 0x80) {
    if (t == 0) return 0;
    if (t == 0x80) return 2;
    if (t <= 3) return 1;
  }
  if (t & 0x10) {
    const size_t slot = static_cast<size_t>(layer) * 16 + (t & 0xF);
    if (slot < file_.doors.size()) {
      const formats::MptDoorSlot& d = file_.doors[slot];
      if (host_->doorPairState(static_cast<int16_t>(d.idA), static_cast<int16_t>(d.idB)) != 0x10) return 0;
    }
  }
  return 1;
}

int NavMap::tileCollisionKind(int type) {
  ORIG_ADDR(0x00435310);  // GetTileCollisionKind
  const uint32_t t = static_cast<uint32_t>(type);
  if (t == 0 || t == 2 || t == 3) return 0;
  if (t == 0x80) return 2;
  return 1;
}

// Bresenham trace testing both tiles of a diagonal step. Ported from the disassembly (the decompiler mixes up tiles and row
// offsets). Always walks the major axis from low to high (endpoints swapped if needed); the start tile is not tested.
// `blockedTile` / `contactTile` hold (column, row x width).
int NavMap::traceTileLine(int layer, const int from[2], const int to[2], bool passability) {
  ORIG_ADDR(0x004359a0);  // TraceTileLine
  const formats::MptLayer& l = file_.layers[static_cast<size_t>(layer)];
  const auto kind = [&](int offset) {
    int type = 0;
    if (offset >= 0 && static_cast<size_t>(offset) < l.tiles.size()) type = static_cast<int8_t>(l.tiles[static_cast<size_t>(offset)]);
    return passability ? cellPassability(layer, type) : tileCollisionKind(type);
  };
  int result = 1;
  int x = from[0], y = from[1];
  int x1 = to[0], y1 = to[1];
  const int stride0 = l.width;
  int dx = x1 - x, dy = y1 - y;
  const int adx = std::abs(dx), ady = std::abs(dy);
  const auto record = [&](int tx, int rowOffset) {
    blockedTile[0] = tx;
    blockedTile[1] = rowOffset;
  };
  const auto contact = [&](int tx, int rowOffset) {
    if (result != 2) {
      contactTile[0] = tx;
      contactTile[1] = rowOffset;
    }
    result = 2;
  };
  if (adx > ady) {  // major axis: x
    int sy = dy;
    int xs = x, xe = x1, ys = y;
    if (dx < 0) {
      xs = x1;
      xe = x;
      ys = y1;
      sy = -sy;
    }
    const int d2 = 2 * ady;
    const int diag = (ady - adx) * 2;
    int d = d2 - adx;
    int row = ys * stride0;
    int stride = stride0;
    if (sy < 0) stride = -stride;
    int px = xs;
    while (px < xe) {
      if (d > 0) {
        d += diag;
        ++px;
        const int k = kind(row + px);
        if (k == 0) {
          record(px, row);
          return 0;
        }
        if (k == 2) contact(px, row);
        row += stride;
      } else {
        d += d2;
        ++px;
      }
      const int k = kind(row + px);
      if (k == 0) {
        record(px, row);
        return 0;
      }
      if (k == 2) contact(px, row);
    }
    return result;
  }
  // major axis: y (ties too)
  int xs = x, ys = y, ye = y1;
  int sx = dx;
  if (dy < 0) {
    xs = x1;
    ys = y1;
    ye = y;
    sx = -sx;
  }
  const int d2 = 2 * adx;
  int d = d2 - ady;
  const int diag = (adx - ady) * 2;
  int row = ys * stride0;
  const int rowEnd = ye * stride0;
  const int step = sx >= 0 ? 1 : -1;
  int px = xs;
  while (row < rowEnd) {
    if (d > 0) {
      px += step;
      const int k = kind(row + px);
      if (k == 0) {
        record(px, row);
        return 0;
      }
      if (k == 2) contact(px, row);
      d += diag;
    } else {
      d += d2;
    }
    row += stride0;
    const int k = kind(row + px);
    if (k == 0) {
      record(px, row);
      return 0;
    }
    if (k == 2) contact(px, row);
  }
  return result;
}

// Spiral from corner (-cell, -cell), four rings of side 2 x r (r = cell, 2 cells...). Floats round at each store (x87).
// `layer` = -1: the layer is looked up at each point.
bool NavMap::findWalkableNearPoint(int layer, float p[4]) {
  ORIG_ADDR(0x004368e0);  // FindWalkableNearPoint
  const float cell = cellSize_;
  float ring = cell;       // local_2c
  float ox = -cell;        // local_28
  float oz = -cell;        // local_24 (a copy of local_28 in the original)
  float lowerBound = -cell;  // local_20
  int rings = 4;
  int noLayer = 0;
  float stepX = cell, stepZ = 0.0f;  // local_1c / local_18
  for (;;) {
    for (;;) {
      if (ring < ox) {
        stepX = 0.0f;
        stepZ = cell;
        ox = ring;
      }
      if (ring < oz) {
        stepZ = 0.0f;
        stepX = -cell;
        oz = ring;
      }
      if (ox < lowerBound) {
        stepX = 0.0f;
        stepZ = -cell;
        ox = lowerBound;
      }
      if (oz < lowerBound) {
        ring = toFloat(static_cast<double>(ring) + cell);
        stepZ = 0.0f;
        stepX = cell;
        --rings;
        ox = -ring;
        oz = ox;
        lowerBound = ox;
        if (rings < 0) return false;
      }
      if (layer == -1) {
        layer = findLayerAtPoint(toFloat(static_cast<double>(ox) + p[0]), p[1], toFloat(static_cast<double>(oz) + p[2]), -1);
        if (layer == -1) {
          if (++noLayer > 8) return false;  // Deviation: the original loops forever without advancing
          continue;
        }
      }
      break;
    }
    const float px = toFloat(static_cast<double>(ox) + p[0]);
    const float pz = toFloat(static_cast<double>(oz) + p[2]);
    const formats::MptLayer& l = file_.layers[static_cast<size_t>(layer)];
    const int row = truncToInt((static_cast<double>(pz) - l.origin[4]) / cellSize_);
    const int col = truncToInt((static_cast<double>(px) - l.origin[0]) / cellSize_);
    const uint32_t packed = (static_cast<uint32_t>(row) << 16) + static_cast<uint32_t>(col);
    const int c = static_cast<int>(packed & 0xFF);
    const int r = static_cast<int32_t>(packed) >> 16;
    if (c >= 1 && c < l.width && r >= 1 && r < l.height) {
      switch (tileType(layer, c, r)) {
        case -128:
        case 0:
        case 2:
        case 3: break;
        default:
          p[0] = px;
          p[2] = pz;
          return true;
      }
    }
    ox = toFloat(static_cast<double>(ox) + stepX);
    oz = toFloat(static_cast<double>(oz) + stepZ);
  }
}

// The proximity search compares the squared tile deltas (bytes) of each free route's first tile with a 1,000,000 ceiling.
formats::MptPoint* NavMap::findPointEntry(int layer, int x, int z, int id) {
  ORIG_ADDR(0x004354e0);  // FindMapLayerPointEntry
  if (layer == -1) return nullptr;
  std::vector<formats::MptPoint>& points = file_.layers[static_cast<size_t>(layer)].points;
  if (id < 1) {
    formats::MptPoint* best = nullptr;
    int bestDistance = 1000000;
    for (formats::MptPoint& p : points) {
      if (p.cells.empty()) continue;
      const int dx = x - p.cells[0].x;
      const int dz = z - p.cells[0].y;
      const int d = dx * dx + dz * dz;
      if (d < bestDistance && (p.flags & 2) == 0) {
        bestDistance = d;
        best = &p;
      }
    }
    return best;
  }
  for (formats::MptPoint& p : points) {
    if (p.id == id) return (p.flags & 2) != 0 ? nullptr : &p;
  }
  return nullptr;
}

// World center = (tile + 0.5) x size + origin.
int NavMap::pointNodeWorldPosition(formats::MptPoint* point, int layer, int cell, float out[2]) {
  ORIG_ADDR(0x004356b0);  // GetMapPointNodeWorldPosition
  if (point == nullptr || cell == -1) return 0;
  const formats::MptLayer& l = file_.layers[static_cast<size_t>(layer)];
  if (static_cast<size_t>(cell) >= point->cells.size()) return 0;
  const formats::MptCell& c = point->cells[static_cast<size_t>(cell)];
  point->flags |= 2;
  const float fz = toFloat((static_cast<double>(static_cast<float>(c.y)) - -0.5) * cellSize_);
  out[0] = toFloat((static_cast<double>(static_cast<float>(c.x)) - -0.5) * cellSize_ + l.origin[0]);
  out[1] = toFloat(static_cast<double>(fz) + l.origin[4]);
  return c.value;
}

int NavMap::advancePointCursor(formats::MptPoint* point, int cursor) {
  ORIG_ADDR(0x00435660);  // AdvanceMapPointCursor
  if (point == nullptr) return -1;
  const int count = static_cast<int>(point->cells.size());
  if ((point->flags & 1) == 0) {
    ++cursor;
    if (cursor == count) return 0;
  } else if ((point->flags & 4) == 0) {
    ++cursor;
    if (cursor == count) {
      cursor = count - 1;
      point->flags |= 4;
    }
  } else {
    --cursor;
    if (cursor < 0) {
      point->flags &= ~4u;
      return 0;
    }
  }
  return cursor;
}

void NavMap::clearPointBusy(formats::MptPoint* point) {
  ORIG_ADDR(0x00435650);  // ClearMapPointBusyFlag
  if (point != nullptr) point->flags &= ~2u;
}

// Squared (x, z) distance, 1e7 ceiling.
const formats::MptLink* NavMap::findNearestLink(int layer, int target, const float position[3]) const {
  ORIG_ADDR(0x00436bb0);  // FindNearestTypedObject
  const formats::MptLink* best = nullptr;
  float bestDistance = 1e7f;
  for (const formats::MptLink& link : file_.layers[static_cast<size_t>(layer)].links) {
    if (link.target != target) continue;
    const float dz = toFloat(static_cast<double>(link.from[2]) - position[2]);
    const float dx = toFloat(static_cast<double>(link.from[0]) - position[0]);
    const float d = toFloat(static_cast<double>(dz) * dz + static_cast<double>(dx) * dx);
    if (d < bestDistance) {
      best = &link;
      bestDistance = d;
    }
  }
  return best;
}

// A slot counter of -1 is reset to 0 on first entry.
uint32_t NavMap::enterDoorCell(int layer, int type, uint32_t flags) {
  ORIG_ADDR(0x0047c1b0);  // EnterDoorCell
  if ((static_cast<uint32_t>(type) & 0x10) != 0x10) return flags;
  const size_t slot = static_cast<size_t>(layer) * 16 + (static_cast<uint32_t>(type) & 0xF);
  if (slot >= file_.doors.size()) return flags;
  formats::MptDoorSlot& d = file_.doors[slot];
  if (d.counter == -1) d.counter = 0;
  const int state = host_->doorPairState(static_cast<int16_t>(d.idA), static_cast<int16_t>(d.idB));
  ++d.counter;
  return state == 0x10 ? (flags & 0xFFFFFBFFu) : (flags | 0x400u);
}

void NavMap::leaveDoorCell(int layer, int type) {
  ORIG_ADDR(0x0047c230);  // LeaveDoorCell
  if ((static_cast<uint32_t>(type) & 0x10) != 0x10) return;
  const size_t slot = static_cast<size_t>(layer) * 16 + (static_cast<uint32_t>(type) & 0xF);
  if (slot >= file_.doors.size()) return;
  --file_.doors[slot].counter;
}

void NavMap::updateDoorCellTriggers() {
  ORIG_ADDR(0x0047bef0);  // UpdateDoorCellTriggers
  if (!host_->ownerLoaded()) return;
  for (formats::MptDoorSlot& d : file_.doors) {
    if (d.idA == -1 || d.idB == -1) continue;
    const int state = host_->doorPairState(static_cast<int16_t>(d.idA), static_cast<int16_t>(d.idB));
    if (state == 0x40 || state == 0xC0) continue;
    if (d.counter > 0)
      host_->activateDoorObject(d.idA);
    else if (d.counter == 0)
      host_->activateDoorObject(d.idB);
  }
}

// The field is written into buffer `g_dwPathFieldBufferIndex`; the index then flips and the direction grid becomes the other
// buffer (the previous complete field). Width and height are truncated to a byte.
void NavMap::initializePathField(int layer, int x, int y) {
  ORIG_ADDR(0x00436260);  // InitializePathField
  if (layer == -1) return;
  fieldLayer_ = layer;
  const formats::MptLayer& l = file_.layers[static_cast<size_t>(layer)];
  buildBuffer_ = bufferIndex_;
  fieldWidth_ = l.width & 0xFF;
  fieldHeight_ = l.height & 0xFF;
  std::vector<uint8_t>& buf = buffers_[static_cast<size_t>(buildBuffer_)];
  const size_t cells = static_cast<size_t>(fieldWidth_) * static_cast<size_t>(fieldHeight_);
  if (buf.size() < cells) buf.resize(cells, 0xFF);
  std::fill(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(cells), 0xFF);
  readPtr_ = 0;
  writePtr_ = 2;
  cost_ = 0;
  bufferIndex_ = (bufferIndex_ - 1) & 1;
  wrapped_ = false;
  gridBuffer_ = bufferIndex_;
  queue_[1] = static_cast<uint8_t>(y);
  queue_[0] = static_cast<uint8_t>(x);
  const size_t at = static_cast<size_t>(y * fieldWidth_ + x);
  if (at < buf.size()) buf[at] = 0;
}

// Neighbors in order left, right, down, up. A tile blocks the field if its type is 0, 2 or 3 (signed byte: 0x80 and 0xCD are
// free). A tile's cost is the dequeued tile's + 1 (one byte); 0xFF stops everything.
bool NavMap::propagatePathField() {
  ORIG_ADDR(0x00436350);  // PropagatePathField
  if (buildBuffer_ < 0 || fieldLayer_ < 0) return true;
  std::vector<uint8_t>& buf = buffers_[static_cast<size_t>(buildBuffer_)];
  const formats::MptLayer& l = file_.layers[static_cast<size_t>(fieldLayer_)];
  const int width = fieldWidth_;
  size_t write = writePtr_;
  int counter = 0;
  const auto tileAt = [&](int offset) -> int {
    if (offset < 0 || static_cast<size_t>(offset) >= l.tiles.size()) return 0;
    return static_cast<int8_t>(l.tiles[static_cast<size_t>(offset)]);
  };
  const auto blocked = [&](int type) { return type == 0 || type == 2 || type == 3; };
  const auto push = [&](int nx, int ny) {
    queue_[write] = static_cast<uint8_t>(nx);
    ++write;
    queue_[write] = static_cast<uint8_t>(ny);
    ++write;
    if (write == kQueueSize) {
      write = 0;
      wrapped_ = true;
    }
  };
  for (;;) {
    const int x = queue_[readPtr_];
    const int y = queue_[readPtr_ + 1];
    readPtr_ += 2;
    if (readPtr_ == kQueueSize) {
      readPtr_ = 0;
      wrapped_ = false;
    }
    const int rowBase = y * width;
    const size_t cellIndex = static_cast<size_t>(rowBase + x);
    cost_ = static_cast<uint8_t>((cellIndex < buf.size() ? buf[cellIndex] : 0xFF) + 1);
    if (cost_ == 0xFF) break;
    // left
    {
      const int nx = x - 1;
      const size_t at = static_cast<size_t>(rowBase + nx);
      if (nx >= 0 && nx < width && static_cast<unsigned>(y) < static_cast<unsigned>(fieldHeight_) && !blocked(tileAt(rowBase + nx)) && at < buf.size() && buf[at] > cost_) {
        buf[at] = cost_;
        push(nx, y);
      }
    }
    // right
    {
      const int nx = x + 1;
      const size_t at = static_cast<size_t>(rowBase + nx);
      if (nx >= 0 && nx < width && static_cast<unsigned>(y) < static_cast<unsigned>(fieldHeight_) && !blocked(tileAt(rowBase + nx)) && at < buf.size() && buf[at] > cost_) {
        buf[at] = cost_;
        push(nx, y);
      }
    }
    // down
    {
      const int ny = y + 1;
      const int offset = ny * width + x;
      if (x >= 0 && x < width && ny >= 0 && ny < fieldHeight_ && !blocked(tileAt(offset)) && static_cast<size_t>(offset) < buf.size() && buf[static_cast<size_t>(offset)] > cost_) {
        buf[static_cast<size_t>(offset)] = cost_;
        push(x, ny);
      }
    }
    // up
    {
      const int ny = y - 1;
      const int offset = ny * width + x;
      if (x >= 0 && x < width && ny >= 0 && ny < fieldHeight_ && !blocked(tileAt(offset)) && static_cast<size_t>(offset) < buf.size() && buf[static_cast<size_t>(offset)] > cost_) {
        buf[static_cast<size_t>(offset)] = cost_;
        push(x, ny);
      }
    }
    if (!wrapped_) {
      if (write <= readPtr_) break;
    } else if (write >= readPtr_) {
      break;
    }
    ++counter;
    if (counter >= 100) break;
  }
  writePtr_ = write;
  return counter != 100;
}

// Reads the cost grid of the OTHER buffer than the one `PropagatePathField` fills. Eight neighbors, angles in degrees:
// left 270 (first, any cost < 255), right 90 (tie: taken on an odd draw), then up 0, down 180, up-left 315, up-right 45,
// down-right 135, down-left 225 (strictly lower cost).
int NavMap::pickWalkDirection(int layer, int x, int y) {
  ORIG_ADDR(0x00435c40);  // PickWalkDirection
  if (gridBuffer_ < 0) return -1;
  const formats::MptLayer& l = file_.layers[static_cast<size_t>(layer)];
  const size_t stride = static_cast<size_t>(l.width & 0xFF);
  const int w = l.width, h = l.height;
  const auto at = [&](int cx, int cy) { return gridAt(stride * static_cast<size_t>(cy) + static_cast<size_t>(cx)); };
  int best = 0xFF;
  int dir = -1;
  if (x - 1 >= 0 && x - 1 < w && y >= 0 && y < h) {
    const int v = at(x - 1, y);
    if (v < 0xFF) {
      best = v;
      dir = 0x10e;
    }
  }
  if (x + 1 >= 0 && x + 1 < w && y >= 0 && y < h) {
    const int v = at(x + 1, y);
    bool take;
    if (v > best) {
      take = false;
    } else if (v == best) {
      take = (rand(kRandWalkTie) & 1) != 0;
    } else {
      take = true;
    }
    if (take) {
      best = v;
      dir = 0x5a;
    }
  }
  const auto better = [&](int cx, int cy, int direction) {
    if (cx >= 0 && cx < w && cy >= 0 && cy < h) {
      const int v = at(cx, cy);
      if (v < best) {
        best = v;
        dir = direction;
      }
    }
  };
  better(x, y - 1, 0);
  better(x, y + 1, 0xb4);
  better(x - 1, y - 1, 0x13b);
  better(x + 1, y - 1, 0x2d);
  better(x + 1, y + 1, 0x87);
  // the last neighbor does not update the cost
  if (x - 1 >= 0 && x - 1 < w && y + 1 >= 0 && y + 1 < h && at(x - 1, y + 1) < best) dir = 0xe1;
  return dir;
}

// Neighbors left, right, up, down, up-left, up-right, down-right, down-left: keeps the HIGHEST cost (>= best; a tie is taken
// only on an even draw).
int NavMap::pickDownhillDirection(int layer, int x, int y, uint32_t& best) {
  ORIG_ADDR(0x00435e90);  // PickDownhillDirection
  if (gridBuffer_ < 0) return -1;
  const formats::MptLayer& l = file_.layers[static_cast<size_t>(layer)];
  const size_t stride = static_cast<size_t>(l.width & 0xFF);
  const int w = l.width, h = l.height;
  int dir = -1;
  static const uint32_t kCallers[8] = {0x435ed5, 0x435f2c, 0x435f8a, 0x435fe8, 0x436054, 0x4360c0, 0x43612c, 0x436198};  // unverified
  const auto consider = [&](int cx, int cy, int direction, int k) {
    if (cx >= 0 && cx < w && cy >= 0 && cy < h) {
      const uint32_t v = gridAt(stride * static_cast<size_t>(cy) + static_cast<size_t>(cx));
      if (v != 0xFF && static_cast<int>(best) <= static_cast<int>(v) && (v != best || (rand(kCallers[k]) & 1) == 0)) {
        best = v;
        dir = direction;
      }
    }
  };
  consider(x - 1, y, 0x10e, 0);
  consider(x + 1, y, 0x5a, 1);
  consider(x, y - 1, 0, 2);
  consider(x, y + 1, 0xb4, 3);
  consider(x - 1, y - 1, 0x13b, 4);
  consider(x + 1, y - 1, 0x2d, 5);
  consider(x + 1, y + 1, 0x87, 6);
  consider(x - 1, y + 1, 0xe1, 7);
  return dir;
}

}  // namespace omikron::game
