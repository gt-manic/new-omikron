#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace omikron::game {

// Sweep and prune of scenario quads (action zones): a grid where each column is a scene quad (an active zone) and each row an
// owner (the player character). `Initialize3DEngine` allocates it with width 0x100 and capacity 1.
//   - each column's (min, max) bounds on the three axes are nodes of three doubly linked lists sorted by key (`g_pPolygonListHeads`);
//   - each row keeps, per axis, two cursors (low and high bound of its own box) that move along those lists frame to frame;
//   - a cursor crossing a column bound toggles that axis bit of the (row, column) cell; at mask 7 the boxes overlap and the cell
//     enters the row's visible list (at the head), otherwise it leaves.
// The visible list ORDER depends on the crossing history, so lists, compares and ties are reproduced exactly, with indices for
// pointers.
//
// Also: `ResetScenePolygonCulling` (0x431c70), `RemoveAllScenePolygons` (0x4316c0), `GetNextVisiblePolygon` (0x4320c0).
class ScenePolygonGrid {
 public:
  static constexpr int kNil = -1;  // the original's null pointer (cell, node)

  // `AllocatePolygonBuffers(width, capacity)` (0x431500).
  explicit ScenePolygonGrid(uint16_t width = 0x100, uint16_t capacity = 1);

  // Zone depth subtracted from the low Y bound (`g_flZoneDepthApplied`, 0x52b90c, set from `g_flZoneDepth` = 0x419D7AF6, never
  // changed). `DrawShapeEdges` subtracts it too.
  float verticalMargin = 19.673f;

  uint16_t width() const { return width_; }
  uint16_t capacity() const { return capacity_; }

  // `RegisterPolygonOwnerSlot` (0x431ba0): first free row (non-zero owner); false when all are taken. The row cursors start at
  // the current list heads; its cells are cleared (bits are already zero).
  bool registerOwner(uint32_t owner, int16_t& row);

  // Frees the row (owner zero) and clears its cells. False if the row does not exist or has no owner.
  bool resetCulling(int row);

  // `AddPolygonToScene` (0x4317c0): first free column, quad bounds (`CalculateQuadBounds`, low Y minus `verticalMargin`), the six
  // nodes inserted at the list heads then sorted by swaps. `polygon` is the non-zero id `next` returns; `slotBit` (bit 0) is the
  // zone's scene slot. False when all columns are taken (the original then writes past its table). Marks occupied rows dirty.
  bool addPolygon(uint32_t polygon, const int32_t (&corners)[4][3], uint32_t slotBit);

  // `RemoveScenePolygon` (0x431a60): frees the polygon's column (false if absent) and marks occupied rows dirty.
  bool removePolygon(uint32_t polygon);
  void removeAll();

  // `SortAndCullPolygons` (0x431d40): a dirty row gets its cursors back at the list heads and its cells cleared; then its bounds
  // are set to `position ± radius` and its cursors advance. Returns the visible list head (kNil: none). `radius` is the float the
  // original reads at owner+0x58.
  int sortAndCull(int row, const float (&position)[3], float radius);

  // The polygon of the current cell and its column bit; advances the cursor. False at the end of the list.
  bool next(int& cursor, uint32_t& polygon, uint32_t& slotBit) const;

  // Number of occupied columns.
  size_t polygonCount() const;

 private:
  struct Node {  // column bound node: key and links in its axis list
    float key = 0;
    int prev = kNil, next = kNil;
  };
  struct Column {
    uint32_t polygon = 0;  // 0: free
    uint8_t slotBit = 0;   // bit of `g_pPolygonBuffer`
    Node node[3][2];       // [axis][0: low bound, 1: high bound]
  };
  struct Cursor {  // row bound: its key and neighbours in the axis list
    float key = 0;
    int prev = kNil, next = kNil;
  };
  struct Row {
    uint32_t owner = 0;  // 0: free
    Cursor lower[3], upper[3];
    int visibleHead = kNil;  // first visible cell (row+0x64)
  };
  struct Cell {  // link in a row's visible cell list
    int prev = kNil, next = kNil;
  };

  static int nodeId(int col, int axis, int type) { return col * 6 + axis * 2 + type; }
  Node& node(int id) { return columns_[static_cast<size_t>(id / 6)].node[(id / 2) % 3][id % 2]; }
  const Node& node(int id) const { return columns_[static_cast<size_t>(id / 6)].node[(id / 2) % 3][id % 2]; }
  int cellId(int row, int col) const { return row * width_ + col; }
  void unlinkCell(int row, int cell);
  void insertCell(int row, int cell);
  void toggleBit(int row, int col, int axis);
  void unlinkNode(int axis, int id);
  void markRowsDirty();

  uint16_t width_, capacity_;
  std::vector<Column> columns_;
  std::vector<Row> rows_;
  std::vector<uint8_t> dirty_;
  std::vector<Cell> cells_;
  std::vector<uint8_t> bits_;  // one 3-bit mask per cell
  std::array<int, 3> heads_ = {kNil, kNil, kNil};
};

}  // namespace omikron::game
