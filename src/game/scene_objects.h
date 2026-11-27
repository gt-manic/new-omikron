#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "core/result.h"
#include "formats/iam_state.h"
#include "formats/three_do.h"
#include "game/object_lists.h"
#include "game/perso.h"
#include "game/scene_graph.h"
#include "game/scene_slots.h"

namespace omikron::game {

// Scene object models (`LoadObjectModel`: `MESHES\OBJETS\<name>`).
class ObjectModelSource {
 public:
  virtual ~ObjectModelSource() = default;
  virtual Result<std::shared_ptr<const formats::ThreeDoModel>> object(const std::string& fileName) = 0;
};

class GameObjectModelSource : public ObjectModelSource {
 public:
  explicit GameObjectModelSource(const GameFiles& files) : files_(files) {}
  Result<std::shared_ptr<const formats::ThreeDoModel>> object(const std::string& fileName) override;

 private:
  const GameFiles& files_;
  // Weak: the model dies when the game drops it (its textures then leave the pool, `ReleaseSceneHandle`).
  std::vector<std::pair<std::string, std::weak_ptr<const formats::ThreeDoModel>>> cache_;
};

// Scene objects (`g_dwPersoMeshRecords`, 0x4e7ea0, 48 records of 0x60 bytes). Object placements of areas and linked scenes
// (`ScenePlacement`) whose scenario 2-bit field has bit 1 load with their area (`LoadSceneObjects`, step 6 of `LoadSceneSlotAsync`)
// into a free slot of `g_wObjectSlotIdTable` (`SceneSlots::objectSlotIds`); bit 2 links them to the scene (`LinkSceneChildToParent`:
// they exist in the world, state 2). A state-2 object nobody holds can be targeted (`FindNearestSceneObject`); a player who takes it
// (`AttachObjectRecordToPersoRef`) holds it until putting it back (`DetachObjectRecordFromPersoRef`, back to its placement) or
// storing it (`UnloadSceneObjectRecord`).
//
// Not ported: the object light (`RegisterObjectLight`), model render flags, area-less records (`LoadObjectModel(.., -1)`,
// objects spawned by scenario scripts: `SpawnScenarioObject`).
class SceneObjects : public ObjectHooks {
 public:
  static constexpr int kCount = 0x30;

  // A record (`g_dwPersoMeshRecords + i * 0x18`).
  struct Record {
    uint8_t state = 0;        // +0x5e: 0 free, 1 loaded outside the scene, 2 linked to the scene
    uint8_t held = 0;         // +0x5c: 0 placed (targetable), 1 no area, 2 held by a character
    bool ownsNode = false;    // +0x5d
    int entry = -1;           // +0x10: scene entry whose node pool holds the model (-1: none)
    int scene = -1;           // the model's scene in the entry's node pool
    int node = -1;            // +0x04: the model's main node
    int muzzle = -1;          // +0x0C: the "tir" node (weapon muzzle), detached from its model on load (-1: none)
    formats::Vec3 position = {};  // +0x38: placement position (`SetSceneObjectTransform`)
    formats::Vec3 rotation = {};  // +0x44: its angles, degrees
  };

  SceneObjects(SceneGraph& graph, SceneSlots& slots, formats::ScenarioState& scenario, ObjectModelSource& models) : graph_(graph), slots_(slots), scenario_(scenario), models_(models) {}

  const Record& record(int index) const { return records_[static_cast<size_t>(index)]; }
  Record& record(int index) { return records_[static_cast<size_t>(index)]; }
  // `GetSceneRecordAt(i)`: the index is valid (the original has no bounds check).
  static bool valid(int index) { return index >= 0 && index < kCount; }

  // `FindSceneEntityById` (0x409f50): definition of object `id` (area then linked scene of each slot), nullptr if none.
  const formats::SceneObjectDef* definition(int id) const { return findDefinition(id); }
  // World position of the object's main node (`**(record + 4) + 0x24`).
  formats::Vec3 position(int index);

  // `FindNearestSceneObject` (0x41c810): the placed object (state 2, not held) nearest the player in X and Z. `index`: -1 if none;
  // `distance`: -1 without object; `scratch` (`DAT_0053b078`): squared distance kept from the last call, so the target only changes
  // when the player gets closer to another; `nearestId` (`g_nNearestSceneObjectId`): last target.
  void findNearest(Perso& player, int& index, float& distance, float& scratch, int nearestId);

  // `AttachObjectRecordToPersoRef` (0x41c490): the character holds the object in its left hand (`PartMaing`).
  void attach(Perso& p, int index);
  // `DetachObjectRecordFromPersoRef` (0x41c540): mode 0 puts the object back at its placement in the character's scene; otherwise it
  // returns to its model. False if the character holds nothing.
  bool detach(Perso& p, int mode);
  // `SetSceneObjectTransform` (0x41cf50): node position and angles (degrees).
  void setTransform(int index, const formats::Vec3& position, const formats::Vec3& rotation);
  // `ReadObjectBoundingBoxTop` (0x41d050): max Y of the node's local bounding box (`GetObjectBoundingBox`: min +0x5C,
  // max +0x68), 0 without node.
  float boxTop(int index);
  // `LinkSceneChildToParent` (0x41cbe0): the node is detached then linked to its entry's scene (in the world); state becomes 2.
  void linkToScene(int index);
  // `RelinkPersoMeshNode` (0x41cc20): the node is linked to its own scene (out of the world); state back to 1.
  void relink(int index);
  // `UnloadSceneObjectRecord` (0x41cb30).
  void unloadRecord(int index);
  // `RegisterZone(objectId)` then `LoadObjectModel(record, name)` of command `SpawnScenarioObject`: the first free slot gets the id,
  // `fileName` loads into the node pool of `entry` (the holder's). Returns the record index (-1: no slot or model not found).
  int spawn(int objectId, const std::string& fileName, int entry);
  // `RegisterZone(objectId)` then `LoadObjectModel(record, name, area)` of command `UseObjectFromList`: loads into the entry of `areaId`
  // (the active slot's area), placed (+0x5c = 0) until a character takes it. Returns the record index (-1: no slot, no entry, no model).
  int spawnInArea(int objectId, const std::string& fileName, uint32_t areaId);
  // The part of `SwapActiveScene` (0x40e260) that makes player `p` drop its object before unloading (`GameSession::swapActiveScene`):
  // the placement in `areaId` (then its linked scene) is looked up by record slot (`LookupSceneRecordById`); mode 0 if bit 1 of its
  // 2-bit field is set, else mode 1; without placement, mode 0 (`UnloadPersoScene`).
  void dropForSceneSwap(Perso& p, uint32_t areaId);
  // `ClearInventorySlot(index)`: frees the id slot.
  void freeSlot(int index) {
    if (index >= 0 && static_cast<size_t>(index) < slots_.objectSlotIds.size()) slots_.objectSlotIds[static_cast<size_t>(index)] = -1;
  }

  // Links the "tir" node of the object held by `p` to its hand and returns its world position (`AddFireProjectile`: `LinkObjectToParent`,
  // `ApplyToObjectChildren`, read of `node + 0x2C`). `p`'s pose must already be in the nodes. False without object or "tir" node.
  bool linkMuzzle(Perso& p, formats::Vec3& position);
  // The "tir" node of the object held by `p` and its tree (null / -1: none): the source of a projectile clone (`AddFireProjectile`).
  std::pair<SceneNodeTree*, int> muzzleNode(const Perso& p) {
    if (!valid(p.objectRecord)) return {nullptr, -1};
    const Record& r = records_[static_cast<size_t>(p.objectRecord)];
    if (r.muzzle < 0 || r.entry < 0) return {nullptr, -1};
    return {&tree(r.entry), r.muzzle};
  }
  // The object held by `p` has a "tir" node (`*(record + 0xC) != 0`).
  bool hasMuzzle(const Perso& p) const { return valid(p.objectRecord) && records_[static_cast<size_t>(p.objectRecord)].muzzle >= 0; }
  // `DetachObjectFromParent(*(record + 0xC))`.
  void unlinkMuzzle(Perso& p);
  // Name of the held object (`*(record + 4)` -> `object + 0x10`), empty without object.
  std::string heldName(const Perso& p);

  // Scenario command `UseInventoryItem` (0x4067d0, case 0xA) for held object `index`: the object enters inventory list 0 unless consumed
  // and if there is room; its record is unloaded, its slot freed, and bit 1 of its placement's 2-bit field (active area or linked scene)
  // is cleared so it is gone on the next area load. False if the inventory is full.
  bool useInventoryItem(int index, ObjectLists& lists);

  // --- ObjectHooks ---
  void loadObjects(uint32_t areaId, int32_t linkedSceneId, bool includeArea) override;
  void loadSlot(int slot, uint32_t areaId) override;
  void unloadObjects(uint32_t areaId, int32_t linkedSceneId, bool includeArea) override;

  const std::vector<std::string>& errors() const { return errors_; }

 private:
  void loadPlacements(uint32_t areaId, std::vector<formats::ScenePlacement>& placements);
  void unloadPlacements(const std::vector<formats::ScenePlacement>& placements);
  // `LoadObjectModel` (0x41c980).
  bool loadModel(int index, const std::string& fileName, uint32_t areaId);
  bool loadModelInEntry(int index, const std::string& fileName, int entry, bool areaOwned);
  // `FindSceneEntityById` (0x409f50): definition of object `id` among loaded slots (area then linked scene), nullptr if none.
  const formats::SceneObjectDef* findDefinition(int id) const;
  SceneNodeTree& tree(int entry) { return graph_.entryNodes(entry); }
  void fail(std::string m) { errors_.push_back(std::move(m)); }

  SceneGraph& graph_;
  SceneSlots& slots_;
  formats::ScenarioState& scenario_;
  ObjectModelSource& models_;
  std::array<Record, kCount> records_;
  std::vector<std::string> errors_;
};

}  // namespace omikron::game
