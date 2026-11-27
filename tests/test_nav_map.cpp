#include <doctest/doctest.h>

#include <cstring>
#include <vector>

#include "formats/mpt.h"
#include "game/nav_map.h"

using namespace omikron;
using namespace omikron::game;

namespace {

void put32(std::vector<uint8_t>& out, int32_t v) {
  uint8_t b[4];
  std::memcpy(b, &v, 4);
  out.insert(out.end(), b, b + 4);
}

void putf(std::vector<uint8_t>& out, float v) {
  uint8_t b[4];
  std::memcpy(b, &v, 4);
  out.insert(out.end(), b, b + 4);
}

// A one-layer map of 5 x 4 cells (cell size 39): the first row and column are blocked (type 0), the rest is free (1) except a wall
// at (3, 2); one two-cell path; the layer's 16 door slots.
std::vector<uint8_t> buildMpt() {
  std::vector<uint8_t> f;
  put32(f, 39);
  put32(f, 1);
  put32(f, 0);  // no passage between layers
  putf(f, 100.0f);  // x of cell (0, 0)
  putf(f, 0.0f);
  putf(f, 0.0f);
  putf(f, 50.0f);  // floor
  putf(f, 200.0f);  // z of cell (0, 0)
  putf(f, 0.0f);
  put32(f, 5);
  put32(f, 4);
  for (int y = 0; y < 4; ++y) {
    for (int x = 0; x < 5; ++x) f.push_back((x == 0 || y == 0 || (x == 3 && y == 2)) ? 0 : 1);
  }
  put32(f, 1);  // one path
  put32(f, 2);  // two cells
  put32(f, 7);  // id
  put32(f, 0);  // flags
  f.insert(f.end(), {1, 1, 0, 0});
  f.insert(f.end(), {2, 1, 0, 0});
  for (int i = 0; i < 16; ++i) {
    put32(f, -1);
    put32(f, -1);
    put32(f, -1);
  }
  return f;
}

NavMap loadedMap() {
  auto mpt = formats::parseMpt(buildMpt());
  REQUIRE(mpt.ok());
  NavMap map;
  map.load(std::move(mpt.value()), 1);
  return map;
}

}  // namespace

TEST_CASE("MPT: a one-layer map is read with its cells, path and doors") {
  const auto mpt = formats::parseMpt(buildMpt());
  REQUIRE(mpt.ok());
  CHECK(mpt.value().cellSize == 39);
  REQUIRE(mpt.value().layers.size() == 1);
  const formats::MptLayer& l = mpt.value().layers[0];
  CHECK(l.width == 5);
  CHECK(l.height == 4);
  CHECK(l.origin[0] == 100.0f);
  CHECK(l.origin[3] == 50.0f);
  CHECK(l.origin[4] == 200.0f);
  REQUIRE(l.tiles.size() == 20);
  CHECK(l.tiles[0] == 0);
  CHECK(l.tiles[6] == 1);
  REQUIRE(l.points.size() == 1);
  CHECK(l.points[0].id == 7);
  REQUIRE(l.points[0].cells.size() == 2);
  CHECK(l.points[0].cells[1].x == 2);
  CHECK(mpt.value().doors.size() == 16);
}

TEST_CASE("MPT: a truncated file is rejected") {
  std::vector<uint8_t> f = buildMpt();
  f.resize(f.size() - 5);
  CHECK_FALSE(formats::parseMpt(f).ok());
  f.resize(6);
  CHECK_FALSE(formats::parseMpt(f).ok());
}

TEST_CASE("Nav map: cell types, blocking and layer of a point") {
  NavMap map = loadedMap();
  CHECK(map.loaded());
  CHECK(map.cellSize() == 39.0f);
  CHECK(map.tileType(0, 1, 1) == 1);
  CHECK(map.tileType(0, 0, 3) == 0);
  CHECK(map.isTileBlocked(0, 3, 2) == 1);   // a wall
  CHECK(map.isTileBlocked(0, 2, 2) == 0);   // a free cell
  CHECK(map.isTileBlocked(0, 9, 9) == 1);   // outside the grid
  CHECK(map.isTileBlocked(0, 0, 1) == 1);   // column 0 counts as outside the grid
  map.setTileType(0, 2, 2, 0x80);
  CHECK(map.isTileBlocked(0, 2, 2) == 1);   // occupied by a character
  CHECK(map.findLayerAtPoint(120.0f, 40.0f, 220.0f, -1) == 0);
  CHECK(map.findLayerAtPoint(5000.0f, 40.0f, 220.0f, -1) == -1);
  CHECK(map.findLayerAtPoint(120.0f, 60.0f, 220.0f, -1) == -1);  // below the floor (the vertical axis points down)
}

TEST_CASE("Nav map: the cell line trace sees a wall") {
  NavMap map = loadedMap();
  const int a[2] = {1, 2};
  const int b[2] = {4, 2};
  CHECK(map.traceTileLine(0, a, b, true) == 0);  // the wall at (3, 2) cuts the line
  const int c[2] = {1, 1};
  const int d[2] = {4, 1};
  CHECK(map.traceTileLine(0, c, d, true) == 1);  // row 1 is free
  // An occupied cell (byte 0x80, read signed: 0xFFFFFF80) is not seen as occupied by the trace: `GetMapCellPassability` tests unsigned.
  map.setTileType(0, 2, 1, 0x80);
  CHECK(map.traceTileLine(0, c, d, true) == 1);
}

TEST_CASE("Nav map: the path field leads to the seed (double buffered)") {
  NavMap map = loadedMap();
  map.initializePathField(0, 1, 1);
  while (!map.propagatePathField()) {
  }
  // The field was just completed in one buffer: until `initializePathField` is called again, directions read the other (empty, 0xFF).
  CHECK(map.pickWalkDirection(0, 3, 1) == -1);
  map.initializePathField(0, 1, 1);  // the field just computed becomes the grid read
  const int dir = map.pickWalkDirection(0, 3, 1);
  CHECK(dir == 0x10e);  // the left cell (270 degrees) is closer to the seed
}
