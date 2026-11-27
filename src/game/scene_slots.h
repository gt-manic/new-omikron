#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "core/result.h"
#include "formats/iam_area.h"
#include "formats/iam_container.h"
#include "formats/iam_global.h"
#include "formats/iam_scene.h"
#include "formats/iam_state.h"
#include "vm/tag_interpreter.h"

namespace omikron::game {

// Scene slot registry. The game keeps two slots, each holding:
//   - the loaded area (`IAM\AREA` record, `g_pSceneSlotData`), id `g_dwSceneSlotRecordId`;
//   - the area's linked scene (`IAM\SCENE` record, `g_pSceneSlotRef`), id from the scenario's area -> linked scene table
//     (`GetLinkedSceneId`), -1 if none: `g_nSceneSlotLinkedId`;
//   - the tag context of each record's entry script, whose pointer the original stores at record+0x00.
// The tables are 4-word-per-slot arrays at 0x0069bc40; Ghidra split slot 1 into `g_nSceneSlotId` (area id) and
// `g_nSceneLoadSlot` (linked scene id). Misleading original names: `GetSceneRef` returns an AREA record,
// `FindSceneObjectByTag` finds a ZONE, `ResolveTaggedObjectId` returns a character's runtime slot.

using Status = std::optional<Error>;  // empty: success

constexpr int kSceneSlotCount = 2;
constexpr uint32_t kNoArea = 0xFFFFFFFFu;

// Source of area and scene records. Each call returns a fresh copy: the original reloads a record every time and then
// edits it (character slot ids in the spawns).
class SceneSource {
 public:
  virtual ~SceneSource() = default;
  virtual Result<std::shared_ptr<formats::Area>> area(uint32_t areaId) = 0;
  virtual Result<std::shared_ptr<formats::Scene>> scene(int32_t sceneId) = 0;
};

// Records read from the game installation (`IAM\AREA`, `IAM\SCENE`).
class GameSceneSource : public SceneSource {
 public:
  explicit GameSceneSource(const GameFiles& files) : files_(files) {}
  Result<std::shared_ptr<formats::Area>> area(uint32_t areaId) override;
  Result<std::shared_ptr<formats::Scene>> scene(int32_t sceneId) override;

 private:
  const GameFiles& files_;
  std::optional<formats::IamContainer> areas_, scenes_;
};

// What the registry asks of other systems (assets, characters, objects, collisions). Defaults do nothing and async loading
// is always complete.
class SceneHooks {
 public:
  virtual ~SceneHooks() = default;
  // `LoadSceneSlotAsync` steps 1 to 8: decor, effects, 2D map, misc mesh, characters, objects, animations, paths.
  virtual void loadAssets(int /*step*/, int /*slot*/, uint32_t /*areaId*/, const formats::Area& /*area*/, const formats::Scene* /*linkedScene*/) {}
  // `IsAsyncFileLoadComplete`: checked before steps 2 to 8.
  virtual bool assetsLoaded() { return true; }
  // `SetAsyncLoadChunkSize(mode)` / `GetAsyncFileType` (`game/async_files`): 1 before an area load, 2 before music, 0 after.
  virtual void setAsyncChunkSize(uint32_t /*mode*/) {}
  virtual int asyncFileType() { return -1; }
  // `LoadSceneSlotAsync` step 9: object colors, size, render flags of the slot (+0x90, +0xA0, +0xB0).
  virtual void areaSettingsApplied(int /*slot*/, const formats::Area& /*area*/) {}
  // `AddSceneZonesToCollision` (0x406560).
  virtual void zonesChanged(int /*activeSlot*/) {}
  // `UnloadScenePersos` / `UnloadSceneObjects` / `RemoveSceneSlotFromSceneGraph` for an area and its linked scene.
  virtual void unloadSlotContent(uint32_t /*areaId*/, int32_t /*linkedSceneId*/, bool /*persosAndObjects*/) {}
  // `LoadTagLinkedScene`: the linked scene was just loaded into `areaId`'s slot (`InstantiateScenePersoModels` then only
  // handles the linked scene).
  virtual void linkedSceneLoaded(uint32_t /*areaId*/, int32_t /*sceneId*/) {}
  // `UnloadPersoScene(slot)`: a character of an unloaded scene (never the active character).
  virtual void unloadPersoScene(int /*persoSlot*/) {}
  // `LoadAreaResource` on the active slot: the area's shop (object list 3, `shopStock`).
  virtual void shopStockLoaded(const formats::Area& /*area*/) {}
  // `SwitchAreaSlot`: the refreshed area keeps its colors / neither area has a sky.
  virtual void areaColorsRefreshed(uint32_t /*areaId*/, const formats::Area& /*area*/) {}
  virtual void releaseAreaScene() {}
  // `AddZoneToScene`: `GetPersoIdBySlot` and `GetInventorySlotItem`.
  virtual int16_t persoIdBySlot(int32_t /*slot*/) { return 0; }
  virtual int16_t inventorySlotItem(int32_t /*slot*/) { return 0; }

  // --- Scene graph (active scene list, scene objects), for area transitions (`game/area_transition`) ---------------
  // `AddSceneToActiveList` (0x419af0): inserts the area's scene if it has one and it is not active yet.
  // `RemoveSceneFromActiveList` (0x419a90): removes and destroys it if present.
  virtual void addSceneToActiveList(int32_t /*areaId*/) {}
  virtual void removeSceneFromActiveList(int32_t /*areaId*/) {}
  // `ActivateAreaTransitionScene` (0x41dc10, misnamed twin of `ActivateSceneObjectByName`): makes `areaId`'s scene current,
  // restarts the scripts of object `objectId` and marks it (bit 2 of +0x5c = bit 0 of `flag`). `tableSlot` != -1 stores
  // (`flag`, area, object) in the scene object table at that index (the caller's pool slot). When the object's script ends,
  // `RenderGameFrame` clears the entry and runs `TransitionScene(tableSlot)`: the scene graph must then call
  // `AreaTransition::transitionScene(tableSlot)`.
  virtual void activateSceneObject(int32_t /*objectId*/, int32_t /*areaId*/, int32_t /*tableSlot*/, int32_t /*flag*/) {}
  // `CheckObjectPlayerSlotFlags` (0x41d9c0): does the area object have one of its four player flags (+0x5E to +0x61)?
  virtual bool objectHasPlayerSlotFlags(int32_t /*objectId*/, int32_t /*areaId*/) { return false; }
  // `SetCameraMode(0xD, ...)` of opcodes 0x39 and 0x3A: camera transition, duration >= 0 (easing 1, field +0x10 = -1).
  virtual void startTransitionCamera(int32_t /*duration*/) {}
  // `ExecuteScenarOpcode` / `SwitchSceneSlot`: `FlipActiveSceneOrder` (0x419b50, reverses the active scene chain); music of
  // the newly active area; `RecountObjectList(3, 0x10)` and `LoadObjectListEntries(3)` on the area's shop list.
  virtual void flipActiveSceneOrder() {}
  // `PlayMusicTrack(track, mode)`: non-zero mode loops with a 2 s fade-in (1 for area music; opcode 0x67 passes its operand).
  virtual void playAreaMusic(int16_t /*track*/, int32_t /*mode*/ = 1) {}
  virtual void activeAreaObjectListChanged(const formats::Area& /*area*/) {}
};

class SceneSlots {
 public:
  struct Slot {
    std::shared_ptr<formats::Area> area;          // `g_pSceneSlotData`
    std::shared_ptr<formats::Scene> linkedScene;  // `g_pSceneSlotRef`
    uint32_t areaId = kNoArea;                    // `g_dwSceneSlotRecordId`
    int32_t linkedSceneId = -1;                   // `g_nSceneSlotLinkedId`
    vm::TagContext* areaContext = nullptr;        // pointer stored at area record+0x00
    vm::TagContext* sceneContext = nullptr;       // same for the linked scene
  };

  SceneSlots(SceneSource& source, formats::ScenarioState& scenario, vm::TagVm& vm, SceneHooks* hooks = nullptr);

  // `IAM\GLOBAL` event table (`AddZoneToScene` fallback).
  void setGlobal(std::shared_ptr<const formats::Global> global) { global_ = std::move(global); }

  SceneHooks& hooks() { return *hooks_; }
  const Slot& slot(int index) const { return slots_[static_cast<size_t>(index)]; }
  int activeSlot = 0;            // `g_nActiveSceneSlot`
  int32_t previousAreaId = -1;   // `g_nPrevSceneSlotId`
  int32_t musicTrack = 0;        // `g_nScenarioMusicTrackId`: active area track last started
  int loadStep = 0;              // `LoadSceneSlotAsync` step (0: idle); word at `g_szModelPathBuffer + 0x64`
  // `g_nPersoSlotIds` (0x69bc80): character id of each of the 100 runtime slots (-1: free).
  std::array<int16_t, 100> persoSlotIds{};
  // `g_wObjectSlotIdTable` (0x4e6ca0): `IAM\OBJECT` id of each of the 50 scene object slots (-1: free), indexed like
  // `SceneObjects` and inventory cells (`GetInventorySlotItem`).
  std::array<int16_t, 50> objectSlotIds{};

  // Reset of `SeedScenarioStart` / `LoadScenarioStart`: both slots empty, all character slots free, `ResetObjectSlotIdTable`
  // (all 50 object slots free).
  void reset();

  // --- Queries ---------------------------------------------------------------------------------------
  // `GetSceneRef` (0x40b060): the loaded AREA record for this id, or nullptr.
  formats::Area* areaRecord(uint32_t areaId) const;
  // `FindEntityInSceneSlot` (0x40b220): camera `id` in each occupied slot's area then linked scene (slot 0 first), then in
  // `IAM\GLOBAL`; nullptr if none.
  const formats::CameraRecord* findCameraEntity(int16_t id) const;
  // `MapLinkedSceneIdToRef` (0x40b160): the loaded linked scene record for this id, or nullptr.
  formats::Scene* linkedSceneRecord(int32_t linkedSceneId) const;

  struct ZoneHit {
    int slot;
    bool inLinkedScene;  // else in the area
    size_t index;
    const formats::SceneZone* zone;
  };
  // `FindSceneObjectByTag` (0x406760): the zone with this tag, over both slots (area then linked scene).
  std::optional<ZoneHit> findZoneByTag(int32_t tag) const;

  // `ResolveTaggedObjectId` (0x40d760): runtime slot of `persoId` from the spawns of `areaId` then its linked scene, else its
  // index in `persoSlotIds`, else -1.
  // Deviation: fails where the original would dereference a missing record.
  Result<int32_t> resolvePersoSlot(int32_t persoId, uint32_t areaId) const;
  // `ResolveObjectPersoSlot` (0x40b7f0, scenario command 0x33): `persoSlotIds` index of the first character of class
  // `classId` (record +0xB0) in the occupied slots; -1 if none, if it has no id or no slot.
  int32_t resolveObjectPersoSlot(int32_t classId) const;

  // `FindSceneRecordByShortKey` (0x40e5e0): shortkey with address `addressId` in the occupied slots' area records, or nullptr.
  const formats::SceneShortKey* findShortKey(int32_t addressId) const;

  // `FindObjectInScene` (0x40d6a0, actually searches SPAWNS): the spawn of `persoId` in slot `sceneSlot` (area, then linked
  // scene), mutable since `SwapTagActiveCharacter` rewrites slot and id. nullptr if the slot is empty or none matches.
  formats::SceneSpawn* findSpawn(int sceneSlot, int32_t persoId);

  // Placement of object `objectId` in `areaId` then its linked scene (`HandleObjectSelectTag` 0x40a910), or nullptr.
  formats::ScenePlacement* findPlacement(uint32_t areaId, int32_t objectId);
  // Placement whose runtime slot (first word) is `slotIndex` (`ClearTagActiveObject` 0x40aaf0), same tables.
  formats::ScenePlacement* findPlacementBySlot(uint32_t areaId, int slotIndex);
  // `FindScenePlacementByFlagsIndex` (0x40a2c0): placement whose 2-bit field index (+0x16) is `flagsIndex`, not the object id.
  formats::ScenePlacement* findPlacementByFlags(uint32_t areaId, int flagsIndex);

  // --- Slot lifecycle --------------------------------------------------------------------------------
  // `LoadAreaResource` (0x40cc90, registry part): loads `areaId` into `slot`, its linked scene if any, and starts
  // `LoadSceneSlotAsync` (`loadStep = 1`).
  Status loadArea(uint32_t areaId, int slot);
  // `LoadSceneResource` (0x40c120, registry part).
  Status loadScene(int slot, int32_t linkedSceneId);
  // `ActivateSceneSlot` (0x40bfb0): creates the entry script contexts of the area and its linked scene, with parameter 1.
  Status activate(uint32_t areaId, int slot);
  // `ReleaseSceneTagContexts` (0x40c090) and `ReleaseSceneSlotResources` (0x40d850).
  void releaseTagContexts(int slot);
  void release(int slot);
  // `SwitchAreaSlot` (0x402b70).
  Status switchAreaSlot(int slot, uint32_t areaId);
  // `ExecuteScenarOpcode` command 9 `SwitchSceneSlot`: makes the other slot active. `areaId` becomes the previous area even
  // when the switch fails; false (nothing else changes) if the other slot is empty.
  bool switchActiveSlot(int32_t areaId);
  // `LoadSceneSlotAsync` (0x40c7e0): advances the slot's load; true when done (or nothing to load), false while it continues
  // or if the slot is empty.
  Result<bool> loadSlotAsync(int slot);

  // `AddZoneToScene` (0x409420): prepares the script context of event `eventId` (from the linked scene, else the area, else
  // `IAM\GLOBAL`) with its local variables. Type 0x19 events run at once.
  Status addZone(int32_t eventId, int sceneSlot, int32_t persoParam);

  // Opcodes 0x47 `LoadTagLinkedScene` (0x403950) and 0x48 `UnloadTagLinkedScene` (0x403af0): `areaId`'s linked scene.
  Status loadLinkedScene(uint32_t areaId, int32_t sceneId);
  Status unloadLinkedScene(uint32_t areaId, vm::TagContext& caller);

  // A context freed elsewhere (`AdvanceTagContextState`): the registry drops its reference.
  void forgetContext(const vm::TagContext* ctx);

 private:
  Slot* slotOfArea(uint32_t areaId);
  Slot* slotOfLinkedScene(int32_t linkedSceneId);
  Status createEntryContext(int slot, std::shared_ptr<formats::Scene> record, vm::TagContext*& out);
  Result<int32_t> linkedSceneOf(uint32_t areaId) const;

  SceneSource& source_;
  formats::ScenarioState& scenario_;
  vm::TagVm& vm_;
  SceneHooks* hooks_;
  SceneHooks defaultHooks_;
  std::shared_ptr<const formats::Global> global_;
  std::array<Slot, kSceneSlotCount> slots_;
};

}  // namespace omikron::game
