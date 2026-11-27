#include "game/scene_polygons.h"

#include "core/orig_addr.h"

namespace omikron::game {

// Columns (100 bytes each), rows (0x68), cells (8) and grid bits start zeroed; bound lists start empty.
ScenePolygonGrid::ScenePolygonGrid(uint16_t width, uint16_t capacity)
    : width_(width),
      capacity_(capacity),
      columns_(width),
      rows_(capacity),
      dirty_(capacity, 0),
      cells_(static_cast<size_t>(width) * capacity),
      bits_(static_cast<size_t>(width) * capacity, 0) {
  ORIG_ADDR(0x00431500);  // AllocatePolygonBuffers
}

size_t ScenePolygonGrid::polygonCount() const {
  size_t n = 0;
  for (const Column& c : columns_) n += c.polygon != 0;
  return n;
}

// Also the removal branch of `TogglePolygonVisibleBit`. The visible list is doubly linked; its head is at row+0x64.
void ScenePolygonGrid::unlinkCell(int row, int cell) {
  ORIG_ADDR(0x00432240);  // RemoveVisiblePolygonNode
  Cell& c = cells_[static_cast<size_t>(cell)];
  const int next = c.next;
  if (next != kNil) cells_[static_cast<size_t>(next)].prev = c.prev;
  if (c.prev == kNil) {
    if (rows_[static_cast<size_t>(row)].visibleHead == cell) rows_[static_cast<size_t>(row)].visibleHead = next;
  } else {
    cells_[static_cast<size_t>(c.prev)].next = next;
  }
  c.prev = c.next = kNil;
}

// Inserts at the HEAD.
void ScenePolygonGrid::insertCell(int row, int cell) {
  ORIG_ADDR(0x00432220);  // InsertVisiblePolygonNode
  Row& r = rows_[static_cast<size_t>(row)];
  Cell& c = cells_[static_cast<size_t>(cell)];
  c.prev = kNil;
  c.next = r.visibleHead;
  if (r.visibleHead != kNil) cells_[static_cast<size_t>(r.visibleHead)].prev = cell;
  r.visibleHead = cell;
}

// The four loops of `SortAndCullPolygons` inline the same logic. The cell enters the visible list when the mask becomes 7
// and leaves it when the mask leaves 7.
void ScenePolygonGrid::toggleBit(int row, int col, int axis) {
  ORIG_ADDR(0x00432140);  // TogglePolygonVisibleBit
  const int cell = cellId(row, col);
  uint8_t& bits = bits_[static_cast<size_t>(cell)];
  const uint8_t old = bits;
  bits = static_cast<uint8_t>(old ^ (1u << axis));
  if (old == 7) {
    unlinkCell(row, cell);
  } else if (bits == 7) {
    insertCell(row, cell);
  }
}

bool ScenePolygonGrid::registerOwner(uint32_t owner, int16_t& row) {
  ORIG_ADDR(0x00431ba0);  // RegisterPolygonOwnerSlot
  int r = 0;
  while (r < capacity_ && rows_[static_cast<size_t>(r)].owner != 0) ++r;
  if (r == capacity_) return false;
  Row& R = rows_[static_cast<size_t>(r)];
  R = Row();
  R.owner = owner;
  for (int a = 0; a < 3; ++a) {
    R.lower[a] = Cursor{0, kNil, heads_[static_cast<size_t>(a)]};
    R.upper[a] = Cursor{0, kNil, heads_[static_cast<size_t>(a)]};
  }
  for (int c = 0; c < width_; ++c) {
    if (columns_[static_cast<size_t>(c)].polygon != 0) cells_[static_cast<size_t>(cellId(r, c))] = Cell();
  }
  row = static_cast<int16_t>(r);
  return true;
}

bool ScenePolygonGrid::resetCulling(int row) {
  ORIG_ADDR(0x00431c70);  // ResetScenePolygonCulling (unsigned bound test: -1 is refused)
  if (row < 0 || row >= capacity_) return false;
  Row& R = rows_[static_cast<size_t>(row)];
  if (R.owner == 0) return false;
  R.owner = 0;
  for (int c = 0; c < width_; ++c) {
    if (columns_[static_cast<size_t>(c)].polygon == 0) continue;
    unlinkCell(row, cellId(row, c));
    bits_[static_cast<size_t>(cellId(row, c))] = 0;
  }
  return true;
}

void ScenePolygonGrid::markRowsDirty() {
  for (int r = 0; r < capacity_; ++r) {
    if (rows_[static_cast<size_t>(r)].owner != 0) dirty_[static_cast<size_t>(r)] = 1;
  }
}

bool ScenePolygonGrid::addPolygon(uint32_t polygon, const int32_t (&corners)[4][3], uint32_t slotBit) {
  ORIG_ADDR(0x004317c0);  // AddPolygonToScene
  int col = 0;
  while (col < width_ && columns_[static_cast<size_t>(col)].polygon != 0) ++col;
  if (col == width_) return false;  // the original then writes at index `width`, past its table
  Column& C = columns_[static_cast<size_t>(col)];
  C.polygon = polygon;
  C.slotBit = static_cast<uint8_t>(slotBit & 1);

  // `CalculateQuadBounds` (0x48c790): min and max of the four corners, after int -> float conversion (`FILD`, stored as float).
  float lo[3], hi[3];
  for (int a = 0; a < 3; ++a) lo[a] = hi[a] = static_cast<float>(corners[0][a]);
  for (int v = 1; v < 4; ++v) {
    for (int a = 0; a < 3; ++a) {
      const float x = static_cast<float>(corners[v][a]);
      if (x < lo[a]) {
        lo[a] = x;
      } else if (x > hi[a]) {
        hi[a] = x;
      }
    }
  }
  lo[1] = static_cast<float>(static_cast<double>(lo[1]) - static_cast<double>(verticalMargin));

  // Both nodes of each axis go to the head (low, then high right after); the sort below moves them into place.
  for (int a = 0; a < 3; ++a) {
    const int low = nodeId(col, a, 0), high = nodeId(col, a, 1);
    int& head = heads_[static_cast<size_t>(a)];
    node(low) = Node{lo[a], kNil, high};
    node(high) = Node{hi[a], low, head};
    if (head != kNil) node(head).prev = high;
    head = low;
  }
  // The low node is now the head, so the original's two "toward head" loops never run (the high node only has predecessors with
  // smaller or equal keys). What remains: the high node moves toward the tail while its next key is strictly smaller, then the low one.
  for (int a = 0; a < 3; ++a) {
    int& head = heads_[static_cast<size_t>(a)];
    for (int type = 1; type >= 0; --type) {
      const int x = nodeId(col, a, type);
      while (true) {
        const int y = node(x).next;
        if (y == kNil || !(node(y).key < node(x).key)) break;
        const int before = node(x).prev, after = node(y).next;
        if (before != kNil) node(before).next = y;
        if (after != kNil) node(after).prev = x;
        node(x).prev = y;
        node(x).next = after;
        node(y).prev = before;
        node(y).next = x;
        if (head == x) head = y;
      }
    }
  }
  markRowsDirty();
  return true;
}

void ScenePolygonGrid::unlinkNode(int axis, int id) {
  const int prev = node(id).prev, next = node(id).next;
  if (prev == kNil) {
    heads_[static_cast<size_t>(axis)] = next;
  } else {
    node(prev).next = next;
  }
  if (next != kNil) node(next).prev = prev;
}

bool ScenePolygonGrid::removePolygon(uint32_t polygon) {
  ORIG_ADDR(0x00431a60);  // RemoveScenePolygon
  int col = 0;
  while (col < width_ && columns_[static_cast<size_t>(col)].polygon != polygon) ++col;
  if (col == width_) return false;
  columns_[static_cast<size_t>(col)].polygon = 0;
  for (int r = 0; r < capacity_; ++r) {
    if (rows_[static_cast<size_t>(r)].owner == 0) continue;
    unlinkCell(r, cellId(r, col));
    bits_[static_cast<size_t>(cellId(r, col))] = 0;
  }
  for (int a = 0; a < 3; ++a) {
    unlinkNode(a, nodeId(col, a, 0));
    unlinkNode(a, nodeId(col, a, 1));
  }
  markRowsDirty();
  return true;
}

void ScenePolygonGrid::removeAll() {
  ORIG_ADDR(0x004316c0);  // RemoveAllScenePolygons
  for (int c = 0; c < width_; ++c) {
    if (columns_[static_cast<size_t>(c)].polygon != 0) removePolygon(columns_[static_cast<size_t>(c)].polygon);
  }
}

int ScenePolygonGrid::sortAndCull(int row, const float (&position)[3], float radius) {
  ORIG_ADDR(0x00431d40);  // SortAndCullPolygons (key compares as on the x87)
  if (row < 0 || row >= capacity_ || rows_[static_cast<size_t>(row)].owner == 0) return kNil;
  Row& R = rows_[static_cast<size_t>(row)];
  if (dirty_[static_cast<size_t>(row)]) {
    dirty_[static_cast<size_t>(row)] = 0;
    R.visibleHead = kNil;
    for (int a = 0; a < 3; ++a) {
      R.lower[a].prev = kNil;
      R.lower[a].next = heads_[static_cast<size_t>(a)];
      R.upper[a].prev = kNil;
      R.upper[a].next = heads_[static_cast<size_t>(a)];
    }
    for (int c = 0; c < width_; ++c) {
      if (columns_[static_cast<size_t>(c)].polygon == 0) continue;
      cells_[static_cast<size_t>(cellId(row, c))] = Cell();
      bits_[static_cast<size_t>(cellId(row, c))] = 0;
    }
  }
  for (int a = 0; a < 3; ++a) {
    const double p = position[a], r = radius;
    R.lower[a].key = static_cast<float>(p - r);
    R.upper[a].key = static_cast<float>(r + p);
  }
  for (int a = 0; a < 3; ++a) {
    Cursor& L = R.lower[a];
    Cursor& U = R.upper[a];
    // Lower bound toward the head crosses column high bounds (type 1); upper bound toward the tail crosses low bounds (type 0).
    while (L.prev != kNil && L.key < node(L.prev).key) {
      const int n = L.prev;
      L.prev = node(n).prev;
      L.next = n;
      if (n % 2 != 0) toggleBit(row, n / 6, a);
    }
    while (U.next != kNil && node(U.next).key < U.key) {
      const int n = U.next;
      U.prev = n;
      U.next = node(n).next;
      if (n % 2 != 1) toggleBit(row, n / 6, a);
    }
    while (L.next != kNil && node(L.next).key < L.key) {
      const int n = L.next;
      L.next = node(n).next;
      L.prev = n;
      if (n % 2 != 0) toggleBit(row, n / 6, a);
    }
    while (U.prev != kNil && U.key < node(U.prev).key) {
      const int n = U.prev;
      U.prev = node(n).prev;
      U.next = n;
      if (n % 2 != 1) toggleBit(row, n / 6, a);
    }
  }
  return R.visibleHead;
}

bool ScenePolygonGrid::next(int& cursor, uint32_t& polygon, uint32_t& slotBit) const {
  ORIG_ADDR(0x004320c0);  // GetNextVisiblePolygon
  if (cursor == kNil) return false;
  const int col = cursor % width_;
  cursor = cells_[static_cast<size_t>(cursor)].next;
  polygon = columns_[static_cast<size_t>(col)].polygon;
  slotBit = columns_[static_cast<size_t>(col)].slotBit;
  return true;
}

}  // namespace omikron::game
