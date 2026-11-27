#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "core/result.h"
#include "game/async_files.h"
#include "formats/scx.h"
#include "formats/three_do.h"
#include "game/scene_nodes.h"
#include "game/scene_slots.h"
#include "game/sky.h"

namespace omikron::game {

// Scene graph. The game keeps two scene entries (`g_dwSceneEntryTable` 0x9103e0, 0x84 bytes each), one per loaded area
// slot: the area, the decor 3D scene (reduced here to its node tree, see `SceneNodeTree`), the scripted scene
// `SCPTDATA\<effects>.SCX` whose objects (doors, triggers, animations) carry command sequences, and a state: 0 free,
// 1 loaded but outside the active chain, 2 in the chain. The chain (`g_pActiveScene`, linked by `scene+0x17C`) holds at
// most both scenes, in draw order. `RenderGameFrame` plays the scripts of each loaded scene, then each object
// `ActivateSceneObjectById` bound to a tag context issues `TransitionScene` once its script ends.
//
// Not ported here: decor geometry and rendering (only the node tree), instanced characters, paths, camera editings, the
// temporary instance pool (`scene+0x54`), the render duplicate suppressor.

// Source of scripted scenes.
class ScxSource {
 public:
  virtual ~ScxSource() = default;
  virtual Result<std::shared_ptr<const formats::Scx>> scx(const std::string& fileName) = 0;
};

// `SCPTDATA\<name>` of the game installation.
class GameScxSource : public ScxSource {
 public:
  explicit GameScxSource(const GameFiles& files) : files_(files) {}
  Result<std::shared_ptr<const formats::Scx>> scx(const std::string& fileName) override;

 private:
  const GameFiles& files_;
  std::vector<std::pair<std::string, std::shared_ptr<const formats::Scx>>> cache_;
};

// Source of 3DO decors (`Load3DSceneFile`): only the node tree the sequence commands move is used here.
class DecorSource {
 public:
  virtual ~DecorSource() = default;
  virtual Result<std::shared_ptr<const formats::ThreeDoModel>> decor(const std::string& fileName) = 0;
};

// `MESHES\DECORS\<name>` of the game installation.
class GameDecorSource : public DecorSource {
 public:
  explicit GameDecorSource(const GameFiles& files) : files_(files) {}
  Result<std::shared_ptr<const formats::ThreeDoModel>> decor(const std::string& fileName) override;

 private:
  const GameFiles& files_;
  std::vector<std::pair<std::string, std::weak_ptr<const formats::ThreeDoModel>>> cache_;  // weak: dies when the game drops it (`ReleaseSceneHandle`)
};

// Sequence commands (the 60 `Script_*` functions and their `Script_Reinit_*`). By default none does anything and every
// command ends on its first pass, so an object plays one step per frame.
class ScriptHandlers {
 public:
  virtual ~ScriptHandlers() = default;
  // `Script_Reinit_*`: resets the command's run state (state parameters in `scene.params`).
  virtual void reinit(formats::Scx& /*scene*/, formats::ScxObject& /*object*/, formats::ScxCommand& /*command*/) {}
  // `Script_*`: 1 while the command still runs (animation, wait), 0 when done, 0xFF on script error.
  virtual uint8_t play(formats::Scx& /*scene*/, formats::ScxObject& /*object*/, formats::ScxCommand& /*command*/, float /*dt*/) { return 0; }
};

// Character system calls (`InstantiateScenePersoModels`, `UnloadScenePersos`). `includeArea`: also the area's
// characters, not only the linked scene's.
class PersoHooks {
 public:
  virtual ~PersoHooks() = default;
  virtual void instantiate(uint32_t /*areaId*/, int32_t /*linkedSceneId*/, bool /*includeArea*/) {}
  // `LoadSceneSlotAsync` step 5: characters of the area of `slot` and its linked scene.
  virtual void instantiateSlot(int /*slot*/, uint32_t /*areaId*/) {}
  virtual void unloadScene(uint32_t /*areaId*/, int32_t /*linkedSceneId*/, bool /*includeArea*/) {}
  // Entry `entry` is about to be freed with its node tree: character models living there must move (in the original a
  // model is a scene of its own).
  virtual void entryFreed(int /*entry*/) {}
};

// Scene object system calls (`LoadSceneObjects` 0x409fc0 / `UnloadSceneObjects` 0x40a200: slot load step 6 and linked
// scene load / unload). `includeArea`: also the area's placements, not only the linked scene's.
class ObjectHooks {
 public:
  virtual ~ObjectHooks() = default;
  virtual void loadObjects(uint32_t /*areaId*/, int32_t /*linkedSceneId*/, bool /*includeArea*/) {}
  // `LoadSceneSlotAsync` step 6: objects of the area of `slot` and its linked scene.
  virtual void loadSlot(int /*slot*/, uint32_t /*areaId*/) {}
  virtual void unloadObjects(uint32_t /*areaId*/, int32_t /*linkedSceneId*/, bool /*includeArea*/) {}
};

// Steps 7 and 8 of `LoadSceneSlotAsync` (crowd animation bank and paths, `game/passers`) and freeing an entry's crowd
// (`FreePersoControl`).
class PathHooks {
 public:
  virtual ~PathHooks() = default;
  // `LoadAnimationBank(name + ".ANI")`: file name under `ANIMS\`.
  virtual bool loadAnimationBank(const std::string& /*file*/) { return true; }
  // `LoadScenePaths(name + ".OPT", area)`: file name under `TRAJECTOIRES\`.
  virtual bool loadScenePaths(const std::string& /*file*/, uint32_t /*areaId*/, const formats::Area& /*area*/) { return true; }
  virtual void freePersoControl() {}
};

// Camera set by a scene camera editing (`DAT_00531220`, filled by `PlayCameraEditing`, pointed to by `g_pSceneActiveCamera`).
// One for the whole game: it keeps its last value across scenes.
struct SceneCamera {
  formats::Vec3 position = {};  // +0x14
  formats::Vec3 target = {};    // +0x20
  float roll = 0;               // +0x2C
  float fov = 0;                // +0x30
};

class SceneGraph : public SceneHooks {
 public:
  explicit SceneGraph(ScxSource& source, ScriptHandlers* handlers = nullptr) : source_(source), handlers_(handlers ? handlers : &defaultHandlers_) {}

  // 3DO decors loaded by `loadDecor`; without a source, entries have no nodes (sequence commands then use the stand-in
  // nodes of `ScriptEffects`).
  void setDecorSource(DecorSource* source) { decors_ = source; }
  // `g_dwDisplayMode` (`GameSettings::windowMode`, read once by `InitializeRenderer`): non-zero, `Parse3DOScene` hides
  // nodes of `AAPKAYL` (`formats::aapkaylHiddenNodes`).
  void setDisplayMode(uint32_t mode) { displayMode_ = mode; }
  void setPersoHooks(PersoHooks* hooks) { persos_ = hooks; }
  void setPathHooks(PathHooks* hooks) { paths_ = hooks; }
  void setObjectHooks(ObjectHooks* hooks) { objects_ = hooks; }
  // `MESHES\MISC`: sky loaded by step 4 of `LoadSceneSlotAsync` (without a source, areas have no sky).
  void setMiscMeshSource(MiscMeshSource* source) { miscMeshes_ = source; }
  // `g_pSkyScene` / `g_pSkyNode`: sky of the current area.
  SkyMesh& sky() { return sky_; }
  const SkyMesh& sky() const { return sky_; }
  // `ReleaseSkyMesh` (`SwitchAreaSlot`: neither area has a sky).
  void releaseAreaScene() override { sky_.release(); }
  // Sky block of `RenderGameFrame`: the dome follows the camera and attaches to the active scene.
  void placeSky(const formats::Vec3& camera, bool followEnabled) { sky_.update(camera, followEnabled, chain_.empty() ? -1 : static_cast<int64_t>(chain_.front())); }

  // Mirror node (`g_pMirrorNode` 0x534f48, a decor node with flag 0x100000): set by `Parse3DOScene` (last one of its decor),
  // cleared by `ReleaseSceneHandle` when its decor goes, saved (`g_pSavedMirrorNode`) and restored by `SetMirrorNodeActive`
  // (0x41e1d0, opcodes 0x86 / 0x87). `RenderSceneWithReflection` draws the reflection of the scene holding it. Identified by
  // entry, index and decor parse serial, so a saved copy whose decor was freed points to nothing.
  struct MirrorNode {
    int entry = -1;
    int node = -1;
    uint64_t serial = 0;
  };
  // The active mirror if it still points to a node of its entry's loaded decor (null otherwise).
  const MirrorNode* activeMirror() const;
  // `SetMirrorNodeActive`: 0 saves the active node away, 1 restores the saved one (which also stays saved).
  void setMirrorVisible(bool visible);

  // Scene entry (`g_dwSceneEntryTable`).
  struct Entry {
    uint32_t areaId = kNoArea;           // +0x00
    uint8_t state = 0;                   // +0x6E: 0 free, 1 loaded, 2 in the chain
    std::string decor;                   // 3DO decor name
    SceneNodeTree nodes;                 // scene+0x04: decor nodes (empty without `DecorSource`)
    bool hasNodes = false;               // the decor was loaded
    std::optional<formats::Scx> scene;   // +0x08: area scripted scene (mutable copy: holds object run state)
    float sceneTime = 0;                 // scene+0x58
    bool cameraActive = false;           // scene+0x178 (`SetSceneActiveCamera`): a camera editing plays (cleared each frame)
    bool pathsLoaded = false;            // +0x6C: `LoadScenePaths` loaded the crowd (`FreePersoControl` frees it)
    uint64_t loadOrder = 0;              // `LoadDecorMesh` rank: order the original filled the material pool
  };
  // Scene object table (`g_pSceneObjectTable` 0x910500, 3 words per tag context slot).
  struct Binding {
    int32_t flag = 0;
    int32_t area = -1;
    formats::ScxObject* object = nullptr;  // nullptr: free (`INT_00910508`)
  };
  static constexpr size_t kBindingCount = 32;

  const Entry& entry(int index) const { return entries_[static_cast<size_t>(index)]; }
  // Mutable scripted scene of an entry (nullptr if none).
  formats::Scx* entryScene(int index) { return entries_[static_cast<size_t>(index)].scene ? &*entries_[static_cast<size_t>(index)].scene : nullptr; }
  SceneNodeTree& entryNodes(int index) { return entries_[static_cast<size_t>(index)].nodes; }
  // Entry at the head of the active chain (`g_pActiveScene`), -1 if empty.
  int activeEntry() const { return chain_.empty() ? -1 : findEntry(chain_.front()); }
  // Areas of the active chain, head first.
  const std::vector<uint32_t>& chain() const { return chain_; }
  const std::array<Binding, kBindingCount>& bindings() const { return bindings_; }
  // `g_pCurrentScene` / `g_pOtherScene`: area of the current scene and of the OTHER loaded scene (`kNoArea`: none).
  uint32_t currentScene = kNoArea;
  uint32_t otherScene = kNoArea;
  // Errors met during load steps or activation (where the original crashes or reads out of bounds).
  const std::vector<std::string>& errors() const { return errors_; }

  // `IsAsyncFileLoadComplete`, checked before steps 2 to 8 of `LoadSceneSlotAsync`. A replay can hook the frame the original
  // finished a step; unset, everything is ready at once.
  std::function<bool()> assetsReady;
  bool assetsLoaded() override { return (!asyncFiles || asyncFiles->complete()) && (!assetsReady || assetsReady()); }
  // The original's async reads: the step-1 decor is queued there outside mode 0; unset, everything is read at once.
  AsyncFiles* asyncFiles = nullptr;
  void setAsyncChunkSize(uint32_t mode) override {
    if (asyncFiles) asyncFiles->setChunkSize(mode);
  }
  int asyncFileType() override { return asyncFiles ? asyncFiles->fileType() : -1; }
  // `LoadMap2D` (step 3 of `LoadSceneSlotAsync`, when the area names a map): `NavMap::load`.
  std::function<void(const std::string& file, uint32_t areaId)> mapLoader;
  // `ExecuteScenarCommand(TransitionScene, index)`: `AreaTransition::transitionScene`.
  std::function<void(int)> transitionScene;
  // `LoadAreaResource` on the active slot: the area's shop stock (object list 3).
  std::function<void(const formats::Area&)> shopStock;
  void shopStockLoaded(const formats::Area& area) override {
    if (shopStock) shopStock(area);
  }
  // `AddZoneToScene` (0x409420): the zone script's second local is `GetPersoIdBySlot` (0x40aee0, `g_nPersoSlotIds`, -1
  // outside 0..99) or `GetInventorySlotItem` (0x409630, `g_wObjectSlotIdTable`, -1 outside 0..49) by zone type; tables of
  // `SceneSlots`. Unset: 0.
  std::function<int16_t(int32_t)> persoId;
  std::function<int16_t(int32_t)> inventoryItem;
  int16_t persoIdBySlot(int32_t slot) override { return persoId ? persoId(slot) : static_cast<int16_t>(0); }
  int16_t inventorySlotItem(int32_t slot) override { return inventoryItem ? inventoryItem(slot) : static_cast<int16_t>(0); }
  // `SwitchSceneSlot`: `RecountObjectList(3, 0x10)` + `LoadObjectListEntries(3)` on the area becoming active.
  void activeAreaObjectListChanged(const formats::Area& area) override {
    if (shopStock) shopStock(area);
  }
  // `AddSceneZonesToCollision` (0x406560): hook to `ScenarioEngine::zonesChanged` when the graph manages the slots.
  std::function<void(int)> onZonesChanged;
  void zonesChanged(int activeSlot) override {
    if (onZonesChanged) onZonesChanged(activeSlot);
  }
  // `ActivateObjectPathsById(0, objectId)`
  std::function<void(int32_t)> objectPathsActivated;
  // `LoadSceneEffects` after `LoadSCXScene`: load the sibling effect file (`LoadEffectFile`, `BuildSceneSoundEmitters`) and
  // the scene sprites (`file`: SCX name under `SCPTDATA`).
  std::function<void(uint32_t areaId, const std::string& file, const formats::Scx& scene)> effectsLoaded;
  // `RemoveSceneSlotFromSceneGraph` -> `ReleaseCharacterEffectResources` (0x44fb30): the area effect bank goes away.
  std::function<void(uint32_t areaId)> effectsUnloaded;
  // `PlayMusicTrack` (music of the area becoming active, opcode 0x67, `InitializeScenario`).
  std::function<void(int16_t track, int32_t mode)> areaMusic;
  void playAreaMusic(int16_t track, int32_t mode) override {
    if (areaMusic) areaMusic(track, mode);
  }

  // --- Loading (steps 1 and 2 of `LoadSceneSlotAsync`) --------------------------------------------------------
  void loadAssets(int step, int slot, uint32_t areaId, const formats::Area& area, const formats::Scene* linkedScene) override;
  // `LoadDecorMesh`: takes a free entry, or else a loaded entry outside the chain (unloading it).
  bool loadDecor(uint32_t areaId, const std::string& decor);
  // `AddSceneSlotToSceneGraph`, graph part: the entry joins the chain.
  void addSceneSlot(uint32_t areaId);
  void loadScenePaths(uint32_t areaId, const formats::Area& area);
  // `LoadSceneEffects`, graph part: the area's scripted scene.
  void loadEffects(uint32_t areaId, const std::string& file);
  void unloadSlotContent(uint32_t areaId, int32_t linkedSceneId, bool persosAndObjects) override;
  void linkedSceneLoaded(uint32_t areaId, int32_t sceneId) override;

  // --- Active scene list -----------------------------------------------------------------------------------------------
  void addSceneToActiveList(int32_t areaId) override;
  void removeSceneFromActiveList(int32_t areaId) override;
  void flipActiveSceneOrder() override;

  // --- Scene objects ---------------------------------------------------------------------------------------------------
  void activateSceneObject(int32_t objectId, int32_t areaId, int32_t tableSlot, int32_t flag) override;
  bool objectHasPlayerSlotFlags(int32_t objectId, int32_t areaId) override;
  // `SetCameraMode(0xD, &CameraModeDescriptor_00930800)` of opcodes 0x39 / 0x3A (`ActivateTagAreaScene` 0x4030e0,
  // `LoadTagAreaScene` 0x4031e0) when the activated object has a camera editing key: switch to the active scene's editing
  // over `duration` frames (easing 1, field +0x10 at -1). Hooked to `CharacterHost::setCameraMode`.
  std::function<void(int32_t duration)> transitionCamera;
  void startTransitionCamera(int32_t duration) override {
    if (transitionCamera) transitionCamera(duration);
  }
  // `SwapSceneObject` (0x41ba80), scene part: object `objectId` of area `areaId` targets node `nodeHandle` (a character
  // model root) instead of the node of its first body command (code 0x02......); the current scene becomes the area's,
  // the sequence restarts (`ProcessSceneScriptReinit`), bit 2 of +0x5C is cleared and the object's paths activate.
  // `tableSlot` != -1 also registers it in the scene object table (it issues `TransitionScene` when done). Returns the
  // object, or nullptr (and an error) if the area or object is missing.
  formats::ScxObject* bindObjectToNode(int32_t objectId, int32_t areaId, int nodeHandle, int tableSlot = -1);
  // `ResetSceneObjectFlags` (0x44aa20): clears the object's activity and instruction counter (if it still exists).
  void resetObject(int32_t objectId, int32_t areaId);
  // nullptr if absent.
  formats::ScxObject* findObject(int32_t objectId, int32_t areaId);
  // `ProcessSceneScriptReinit`: restarts an object's sequence if neither it nor its partner plays.
  void reinit(formats::Scx& scene, formats::ScxObject& object);
  // `g_pSceneActiveCamera`: camera of the editing playing in the active scene, nullptr otherwise. Camera mode 0xD copies it.
  const SceneCamera* activeSceneCamera() const { return sceneCameraActive_ ? &sceneCamera_ : nullptr; }
  // `Script_PlayScript` (0x44c860), without camera commands 0x1000001 / 0x1000002 (in no game file): one sequence step;
  // 0 done, 2 inactive, 4 waiting for its partner, else the activity (0xFF: error).
  uint8_t playScript(formats::Scx& scene, formats::ScxObject& object, float dt);

  // Graph part of `RenderGameFrame`: scripts of each loaded scene, then bound objects whose script ended
  // (`GetScriptInstructionCount == 0`) issue `TransitionScene`.
  void update(float dt);

  // `FindSceneEntryById` / `FindOtherSceneEntry`: the area's entry / another occupied entry, -1 if none.
  int findEntry(uint32_t areaId) const;
  int findOtherEntry(uint32_t areaId) const;

 private:
  // `PlayCameraEditing`: editing camera at `time`. False if no key covers that time (the original warns).
  bool playCameraEditing(const formats::ScxCameraFile& file, const formats::ScxCameraEditing& editing, float time);
  void releaseBindings(uint32_t areaId);
  void freeEntry(Entry& entry);
  void chainInsert(uint32_t areaId);
  void chainDelete(uint32_t areaId);
  // `SuppressDuplicateSceneObjects` (`hide`) / `RestoreDuplicateSceneObjects`: objects of `target`'s decor named like an
  // object of `reference`'s decor get (lose) the 0x40 bit that skips rendering.
  void markDuplicateObjects(uint32_t reference, uint32_t target, bool hide);
  void fail(std::string message) { errors_.push_back(std::move(message)); }

  ScxSource& source_;
  DecorSource* decors_ = nullptr;
  uint32_t displayMode_ = 0;
  MirrorNode mirror_, savedMirror_;  // `g_pMirrorNode`, `g_pSavedMirrorNode`
  void parseMirror(int entryIndex);
  PersoHooks* persos_ = nullptr;
  PathHooks* paths_ = nullptr;
  ObjectHooks* objects_ = nullptr;
  MiscMeshSource* miscMeshes_ = nullptr;
  SkyMesh sky_;
  ScriptHandlers defaultHandlers_;
  ScriptHandlers* handlers_;
  std::array<Entry, 2> entries_;
  uint64_t decorLoads_ = 0;  // `LoadDecorMesh` count (`Entry::loadOrder`)
  std::vector<uint32_t> chain_;
  std::array<Binding, kBindingCount> bindings_;
  SceneCamera sceneCamera_;
  bool sceneCameraActive_ = false;  // `g_pSceneActiveCamera != 0`
  std::vector<std::string> errors_;
};

}  // namespace omikron::game
