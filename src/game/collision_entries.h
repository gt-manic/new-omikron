#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "formats/animation.h"
#include "formats/three_do.h"
#include "game/skeleton_pose.h"

namespace omikron::game {

// Character collision tables: `g_apCollisionObjects` (movers: the player) and `g_pCollisionEntries` (what pushes them: other
// characters attached to the scene via `AddStaticCollision`, instance objects via `AddDynamicCollision`).
//
// An entry holds a COPY of its character's position, refreshed only by `SetCollisionEntryPosition` (called by `SetPersoPosition`,
// `SetCharacterPosition`, `TranslateCharacter`, `PlaceCharacterAtPosition` for non-player characters). A character that walks
// without one of those calls keeps its old position in the table.
class CollisionEntries {
 public:
  using Vec3 = formats::Vec3;

  struct Entry {
    int id = 0;          // +0x00 object id (0: free)
    uint32_t flags = 0;  // +0x04 bit 0 instance object (capsule), bit 1 pushed at last resolve
    Vec3 position = {0, 0, 0};  // +0x08
  };
  // Root-node bounding radius (object+0x58), orientation matrix (object+0x9c) and the model's touch spheres.
  struct Body {
    float radius = 0;
    const Mat3* matrix = nullptr;
    const formats::ThreeDoModel* model = nullptr;
  };
  // Finds the object for an id (`instance`: the entry is an instance object); false skips the entry.
  using BodyLookup = std::function<bool(int id, bool instance, Body& out)>;

  // `InitializeCollisionBuffers(1, 0x140)` (0x41fa00): 320 entries; the original has a single collision object, the player.
  explicit CollisionEntries(size_t entryCapacity = 0x140, size_t objectCapacity = 8) : entries_(entryCapacity), objects_(objectCapacity, 0) {}

  // Returns the entry index, -1 if full.
  int addStatic(int id, const Vec3& position);
  int addDynamic(int id);
  void remove(int id);
  // -1: no effect.
  void setPosition(int index, const Vec3& position);
  // The entry pushed the last resolved object.
  bool pushed(int index) const;
  // The object index is what `Perso.collisionId` stores.
  int addObject(int id);
  void removeObject(int index);
  int objectId(int index) const { return index >= 0 && static_cast<size_t>(index) < objects_.size() ? objects_[static_cast<size_t>(index)] : 0; }

  const Entry& entry(size_t index) const { return entries_[index]; }
  size_t capacity() const { return entries_.size(); }
  size_t count() const { return count_; }
  // `g_pCurrentCollisionObject`: id of the last instance object that pushed.
  int currentCollisionObject() const { return currentObject_; }

  // `ResolveCollisions`: the offset (Y = 0) to add to `position` to push object `objectIndex` out of nearby entries' spheres.
  // `objectIndex == -1`: no effect, `out` untouched.
  void resolve(int objectIndex, const Vec3& position, const BodyLookup& bodyOf, Vec3& out);

 private:
  static bool resolveSphere(const Body& mover, const Body& other, const Entry& e, const Vec3& position, Vec3& out);
  static bool resolveCapsule(const Body& mover, const Body& other, const Entry& e, const Vec3& position, Vec3& out);

  std::vector<Entry> entries_;
  std::vector<int> objects_;
  size_t count_ = 0;
  int currentObject_ = 0;
};

}  // namespace omikron::game
