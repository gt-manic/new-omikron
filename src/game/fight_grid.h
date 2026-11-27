#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "game/collision_world.h"

namespace omikron::game {

// Fight collision grid (`AllocateCollisionGrid(2, 0x19, 0x19)`, 0x45b600, called by `Initialize3DEngine`): one cell per
// fighter. A cell holds the fighter's root node, its partner cell's key (`SetGridCellKey`), the current move's attack nodes
// (up to 25, `RebuildCollisionCellContents`) and its nodes' boxes (up to 25, `StartPersoDuel`). `CollideObjectWithGrid`
// tests the attack nodes' bounding spheres against the partner's bounding boxes and records touching pairs (at most 16 per
// frame, `g_dwFightCollisionCount`).
//
// Nodes belong to character models: world matrix (node+0x5C) and position (node+0x2C) come from
// `SceneNodeTree::applyTransforms` (`ApplyToObjectChildren`).
class FightGrid {
 public:
  static constexpr int kCellCount = 2;      // `_g_wCollisionGridDim`
  static constexpr int kObjectSlots = 25;   // `_g_wCollisionGridHeight`
  static constexpr int kBoxSlots = 25;      // `_g_wCollisionGridLayerBHeight`
  static constexpr int kMaxPairs = 16;
  static constexpr uint16_t kNoKey = 0xFFFF;

  struct Cell {
    bool used = false;                      // `*cellule != 0`
    ObjectRef object;                       // the fighter's root node
    uint16_t key = kNoKey;                  // +0x0C: partner cell
    uint16_t visited = 0;                   // +0x0E: `CollideObjectWithGrid` already ran on this cell this frame
    std::function<void()> sync;             // copies the fighter's pose into its model nodes before any update
    std::array<ObjectRef, kObjectSlots> objects;  // layer B: attack nodes
    std::array<ObjectRef, kBoxSlots> boxes;       // layer B "alt": boxes
  };
  struct Pair {
    int cell = 0;
    ObjectRef node, box;
  };

  const Cell& cell(int i) const { return cells_[static_cast<size_t>(i)]; }
  Cell& cell(int i) { return cells_[static_cast<size_t>(i)]; }

  // `AllocateGridCell` (0x45b760): the first free cell takes `object`; both lists are cleared, key 0xFFFF (visited flag
  // untouched). -1 if none is free (the original then writes past its table).
  int allocate(const ObjectRef& object);
  // `SetGridCellKey`, `ClearGridCellObjects`, `AddGridCellObject` (first free layer B slot), `AddGridCellBox` (same for boxes).
  void setKey(int cell, uint16_t key) { cells_[static_cast<size_t>(cell)].key = key; }
  void clearObjects(int cell) { cells_[static_cast<size_t>(cell)].objects.fill({}); }
  void addObject(int cell, const ObjectRef& node);
  void addBox(int cell, const ObjectRef& box);
  // `ClearGridEntries` (0x45b690): frees every used cell; remaining cells pointing at them lose their key.
  void clearEntries();
  // `ResetGridCellFlags` (0x45b6f0, start of `UpdateAllCharacters`): drops all pairs and clears each used cell's visited flag.
  void resetFlags();
  // `ApplyGridCellChildren` (0x45b920): updates the partner cell's nodes unless it already ran this frame.
  void applyChildren(int cell);
  // `CollideObjectWithGrid` (0x45b960).
  void collide(int cell);

  // `g_dwFightCollisionCount` (16 bits) and the pairs `g_pFightCollisionPairs`.
  uint16_t collisionCount = 0;
  std::vector<Pair> pairs;

  // `CheckSphereInBox` (0x45bb20): the sphere (center, radius) touches the bounding box of node `box`.
  static bool sphereInBox(const Vec3& center, float radius, const ObjectRef& box);
  // Squared distance from the center to the box (0 inside): what `CheckSphereInBox` compares to the squared radius.
  static double boxDistance2(const Vec3& center, const ObjectRef& box);

 private:
  std::array<Cell, kCellCount> cells_;
};

}  // namespace omikron::game
