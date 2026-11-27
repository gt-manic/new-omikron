#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "formats/iam_state.h"

namespace omikron::game {

// The scenario object lists (`DAT_0069bd60`, four 12-byte descriptors: capacity, count, id pointer, pointer to 0x38-byte entries):
// 0 carried inventory (18 slots), 1 the chest (256), 2 the hint log (9), with ids in the scenario state (`+0x350`, `+0x374`, `+0x574`),
// and 3 the active area's shop stock (16 ids from the area record). Only ids are kept here: the 0x38-byte entries only serve display
// and object flags (see `flagsOf`). An inserted object goes first and the others move down one slot.
class ObjectLists {
 public:
  static constexpr int kCount = 4;

  explicit ObjectLists(formats::ScenarioState& state) : state_(state) {}

  // `RecountObjectList` (0x409b00): sets the capacity, then counts objects up to the first empty slot.
  void recount(int list, int capacity);
  // Shop stock of the active area (`LoadAreaResource` calls `RecountObjectList(3, 0x10)` and `LoadObjectListEntries(3)`).
  void setStock(const std::array<int16_t, 16>& stock);
  int count(int list) const { return lists_[static_cast<size_t>(list)].count; }
  int capacity(int list) const { return lists_[static_cast<size_t>(list)].capacity; }
  int16_t slot(int list, size_t index) const;
  // Index of `id` among the first `count` slots, -1 if absent.
  int find(int list, int id) const;
  // `IsObjectListFull` (0x4096d0).
  bool full(int list) const { return count(list) == capacity(list); }
  // `InsertObjectEntry` (0x409cb0), identifier part: false when the list is full.
  bool insert(int list, int id);
  // `HandleObjectRemoveTag` (0x40a5a0): removes the first occurrence of `id`.
  bool remove(int list, int id);
  // `RemoveObjectListEntryAt` (0x409dc0): the following entries move up, the last slot becomes empty.
  void removeAt(int list, int index);
  // `RemoveTaggedObjectsByFlag` (0x40a6a0): `id` -1 removes the objects with flag 2 (movable, see `flagsOf`), otherwise every `id`.
  void removeTagged(int list, int id);

  // Object header: the first 0x18 bytes of an `IAM\OBJECT` record, what `RemoveObjectFromList` and `ApplyInventoryStatModifiers` read.
  struct Header {
    uint16_t id = 0, type = 0, flags = 0, statId = 0, effectAmount = 0, value = 0, quantity = 0;
  };
  // Header of object `id` in `IAM\OBJECT`, nullptr if absent; `removeTagged` reads its flags (`+0x04`).
  std::function<const Header*(int id)> catalog;
  // `ApplyInventoryStatModifiers` (0x409780): effect of a used or picked-up object on the active character's stats.
  std::function<void(const Header&)> applyModifiers;
  // `RemoveObjectFromList` (0x4098e0): true when the object goes into the list; false when it is consumed (types 0xC and 0xD,
  // ammunition for a weapon already carried, a weapon already carried), its effect then applied. An arriving weapon (types 2-6)
  // removes the ammunition (type + 5) already in the list.
  bool acceptsInsertion(int list, const Header& object);

 private:
  void write(int list, size_t index, int16_t id);
  struct List {
    int16_t capacity = 0;
    int16_t count = 0;
  };
  formats::ScenarioState& state_;
  std::array<List, kCount> lists_;
  std::array<int16_t, 16> stock_ = [] { std::array<int16_t, 16> a; a.fill(-1); return a; }();
};

}  // namespace omikron::game
