#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/result.h"
#include "formats/mpt.h"
#include "game/random_source.h"

namespace omikron::game {

// Navigation map of the current area (`MAP2D\<name>.MPT`, `LoadMap2D`) and what the original builds on it: point <-> tile
// conversions, tile types (characters occupy a tile by writing 0x80), layers, tile line traces, door tiles, patrol routes, the
// path cost field (two-buffer breadth-first search) and walk directions. One map is loaded at a time (the last area whose
// `LoadSceneSlotAsync` step 3 found a name).
//
// Tile ints are the original's: a tile index packs the row in the high word and the column in the low word
// (`WorldPointToTileIndex`, `MapPointToTile`).
class NavMap {
 public:
  // Doors are pairs of SCX objects of the map's area (`GetDoorPairState`, `ActivateSceneObjectById`).
  class Host {
   public:
    virtual ~Host() = default;
    // `GetDoorPairState(g_pMapLayerData, idA, idB)` (0x44a0f0): 0x10 open, 0x30 closed, 0x40 / 0xC0 moving, 0 unknown.
    virtual int doorPairState(int /*idA*/, int /*idB*/) { return 0; }
    // `FindPlayerSlotByOwnerObject(g_dwTransitionMapHandle) != 0`: the map's area has a scene entry.
    virtual bool ownerLoaded() { return false; }
    // `ActivateSceneObjectById(id, g_dwTransitionMapHandle, -1, 0)`.
    virtual void activateDoorObject(int /*id*/) {}
  };

  NavMap() = default;
  void setHost(Host* host) { host_ = host != nullptr ? host : &defaultHost_; }
  RandomSource* random = nullptr;

  // `LoadMap2D` (0x434e30). `areaId`: `g_dwTransitionMapHandle`. Both path-field buffers are filled with 0xFF; the field must be
  // rebuilt.
  void load(formats::MptFile file, uint32_t areaId);
  // `UnloadMap2D` (0x434dd0).
  void unload();
  // `g_pMap2DFileData != 0`.
  bool loaded() const { return loaded_; }
  uint32_t areaId() const { return areaId_; }
  float cellSize() const { return cellSize_; }  // `g_flCellSize`
  int layerCount() const { return static_cast<int>(file_.layers.size()); }
  const formats::MptLayer& layer(int index) const { return file_.layers[static_cast<size_t>(index)]; }
  formats::MptLayer& layerMutable(int index) { return file_.layers[static_cast<size_t>(index)]; }

  // --- Tiles ---
  // `GetTileType` (signed byte), `SetTileType`.
  int tileType(int layer, int x, int y) const;
  void setTileType(int layer, int x, int y, int type);
  // `FindMapLayerAtPoint`: the layer containing (x, z) whose floor is closest above y (vertical axis points down), excluding
  // `exclude`; -1 if none.
  int findLayerAtPoint(float x, float y, float z, int exclude) const;
  // `WorldPointToTileIndex`: (row << 16) + column, truncated, no bounds check.
  int worldPointToTileIndex(int layer, float x, float z) const;
  // Same without packing, as state 0xC of `UpdatePersoCombatState` computes it inline (`(x - origin) / cell`, `__ftol`).
  void worldPointToTile(int layer, float x, float z, int& col, int& row) const;
  // `MapPointToTile`: as above but -1 outside the layer bounds (half a cell of slack).
  int mapPointToTile(int layer, float x, float z) const;
  // `GetTileCenter`: world center of the tile.
  void tileCenter(int layer, int tx, int ty, float out[2]) const;
  // `IsPointWithinTileBounds`: `tile[0]` / `tile[2]` (tile x and z) within one cell of (x, z) on each axis.
  bool isPointWithinTileBounds(const float tile[3], float x, float z) const;
  // `IsTileBlocked`: 1 outside the grid (rows and columns 0 included) or for types 0x80, 0, 2, 3; else 0.
  int isTileBlocked(int layer, int x, int y) const;
  // `GetMapCellPassability`: 0 blocked, 1 free, 2 occupied (0x80); a door tile (0x10 | k) is free only if the door is open.
  int cellPassability(int layer, int type) const;
  // `GetTileCollisionKind`.
  static int tileCollisionKind(int type);
  // `TraceTileLine`: 0 if a tile blocks (stored in `blockedTile`), 2 if only occupied tiles are crossed, else 1.
  // `passability`: the callback is `GetMapCellPassability` (else `GetTileCollisionKind`).
  int traceTileLine(int layer, const int from[2], const int to[2], bool passability);
  // `FindWalkableNearPoint`: spiral search (four one-cell rings) for a free tile around `p` = (x, y, z, w), moving `p` there.
  // `layer` -1: the layer is looked up.
  bool findWalkableNearPoint(int layer, float p[4]);

  // --- Patrol routes and links between layers ---
  // `FindMapLayerPointEntry`: id <= 0: the free route whose first tile is nearest (x, z) (words 0 to 999999); else route `id`
  // if free.
  formats::MptPoint* findPointEntry(int layer, int x, int z, int id);
  // `GetMapPointNodeWorldPosition`: marks the route busy, returns the tile value and its world center; 0 if invalid.
  int pointNodeWorldPosition(formats::MptPoint* point, int layer, int cell, float out[2]);
  // `AdvanceMapPointCursor` and `ClearMapPointBusyFlag`.
  int advancePointCursor(formats::MptPoint* point, int cursor);
  static void clearPointBusy(formats::MptPoint* point);
  // `FindNearestTypedObject`: the link from layer `layer` to layer `target` nearest (x, z).
  const formats::MptLink* findNearestLink(int layer, int target, const float position[3]) const;

  // --- Doors ---
  // `EnterDoorCell` / `LeaveDoorCell` / `UpdateDoorCellTriggers`.
  uint32_t enterDoorCell(int layer, int type, uint32_t flags);
  void leaveDoorCell(int layer, int type);
  void updateDoorCellTriggers();
  const formats::MptDoorSlot& doorSlot(int index) const { return file_.doors[static_cast<size_t>(index)]; }

  // --- Path cost field ---
  // `InitializePathField`: writes a new field into the current buffer (seed at (x, y)); the grid read by the directions then
  // becomes the other buffer (the previous field).
  void initializePathField(int layer, int x, int y);
  // `PropagatePathField`: processes up to 100 queued tiles; true when the queue emptied first (field complete), false if 100
  // tiles were processed.
  bool propagatePathField();
  // `PickWalkDirection`: angle (degrees) of the lowest-cost neighbor in `g_pPathFieldGrid`, -1 if none.
  // `PickDownhillDirection`: the highest; `best` is in/out.
  int pickWalkDirection(int layer, int x, int y);
  int pickDownhillDirection(int layer, int x, int y, uint32_t& best);
  bool mapReloadFlag() const { return mapReloadFlag_; }
  void clearMapReloadFlag() { mapReloadFlag_ = false; }

  // `g_flLastPathTileX` / `g_flGameTime` (misnamed in Ghidra) at 0x90e0e8 / 0x90e0ec: current tile center left by
  // `MoveCharacterAlongPath`.
  float lastPathTile[2] = {0, 0};
  // `_DAT_0052ba4c` / `_DAT_0052ba54`: last blocking tile of `traceTileLine` (column, row x width); `_DAT_0052c404` /
  // `_DAT_0052c400`: first contact with an occupied tile.
  int blockedTile[2] = {0, 0};
  int contactTile[2] = {0, 0};

  const std::vector<std::string>& errors() const { return errors_; }

 private:
  struct DefaultHost : Host {};
  int rand(uint32_t caller) { return random != nullptr ? random->rand(caller) : 0; }
  // Cost-field byte read by the directions. Deviation: 0xFF outside the buffer; the original would read past it.
  uint8_t gridAt(size_t offset) const;

  Host* host_ = &defaultHost_;
  DefaultHost defaultHost_;
  formats::MptFile file_;
  bool loaded_ = false;
  uint32_t areaId_ = 0;
  float cellSize_ = 0;
  bool mapReloadFlag_ = false;
  std::vector<std::string> errors_;

  // Path field: two buffers of the largest layer's size, the layer and size of the field being built, and a circular queue of
  // byte pairs (0x800 bytes).
  std::array<std::vector<uint8_t>, 2> buffers_;
  int bufferIndex_ = 0;                   // `g_dwPathFieldBufferIndex`
  int fieldLayer_ = -1;                   // layer of the field being built (`g_pPathFieldTileData`)
  int fieldWidth_ = 0, fieldHeight_ = 0;  // low bytes of width and height
  int buildBuffer_ = -1;                  // `g_pPathFieldBuffer`: buffer being filled (-1: none)
  int gridBuffer_ = -1;                   // `g_pPathFieldGrid`: buffer read by the directions (-1: none)
  std::array<uint8_t, 0x800> queue_ = {};
  size_t readPtr_ = 0, writePtr_ = 2;     // queue offsets
  bool wrapped_ = false;
  uint8_t cost_ = 0;
};

}  // namespace omikron::game
