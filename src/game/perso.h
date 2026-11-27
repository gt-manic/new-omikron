#pragma once

#include <array>
#include <optional>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "core/result.h"
#include "formats/ctl.h"
#include "formats/iam_scene.h"
#include "formats/iam_state.h"
#include "formats/three_do.h"
#include "game/animation_state.h"
#include "game/character_control.h"
#include "game/collision_entries.h"
#include "game/scene_polygons.h"
#include "game/scene_graph.h"
#include "game/scene_slots.h"

namespace omikron::game {

// `PersoState`: a character's state machine state, `Perso+0x194`.
enum class PersoState : int32_t {
  Idle = 0,
  Active,
  DuelAI,
  Shooting,
  ScriptControlled,
  SceneReinit,
  GotoMovement,
  CameraFollow,
  PathMove,
  ScriptPause,
  Cutscene,
  KnockedDown,
  Climbing,
  Falling,
  Swimming,
  CombatComplete,
  Dead,
  DeathHandled,
};

// Named model nodes that `LoadPersoModel` finds by substring under the root (`FindObjectByNameSubstring`), in offset order:
// the limbs combat tests (`StartPersoDuel` puts the first 14 except face, shoulder and belly into the collision grid).
enum PersoPart : int {
  PartVisage,    // +0x0C
  PartTete,      // +0x10
  PartBuste,     // +0x14
  PartEpauleg,   // +0x18
  PartBrasd,     // +0x1C
  PartBrasg,     // +0x20
  PartAvantd,    // +0x24
  PartAvantg,    // +0x28
  PartMaing,     // +0x2C
  PartMaind,     // +0x30
  PartCuisseg,   // +0x34
  PartCuissed,   // +0x38
  PartJambeg,    // +0x3C
  PartJambed,    // +0x40
  PartPiedg,     // +0x44
  PartPiedd,     // +0x48
  PartVentre,    // +0x4C
  kPartCount
};

// A slot of the character array (`Perso`, 0x520 bytes, `GetPersoByIndex(i)` = 0x009106A0 + i x 0x520, 100 slots).
// Only the fields the ported systems use are mirrored.
struct Perso {
  // --- Identity and model ---
  int16_t id = -1;                        // character record (`g_nPersoSlotIds[slot]`)
  std::shared_ptr<const formats::ThreeDoModel> model;
  int homeEntry = -1;                     // scene entry whose node pool holds the model (`LoadPersoModel`, `sceneEntryId`)
  int scene = -1;                         // +0x00: the model's own scene in that pool
  int root = -1;                          // +0x08: root node (the root with the most triangles + quads)
  std::array<int, kPartCount> parts = [] { std::array<int, kPartCount> a; a.fill(-1); return a; }();  // +0x0C to +0x4C (-1: absent)
  // +0x54: fire nodes, named "Tire*" (at most 4, in traversal order; -1 ends the list). Only the Mécaflics `MCG_FN`, `MCGB_FN`,
  // `MCGV_FN` (one), `DE3_FN`, `SPV_FNM` and Astaroth `AST_FNM` (two) have them. Hidden on load with their "Vise*" aim node:
  // `SpawnProjectile` / `AddFireProjectile` clone their geometry.
  std::array<int, 4> fireNodes = {-1, -1, -1, -1};
  // +0x64 + 12 x i: fire direction of node i, `normalize(position(Tire) - position(Vise))` at load (object positions, +0x24).
  std::array<formats::Vec3, 4> fireDirections = {};
  // The model's node copy already installed in each entry's pool. A model that changes scene leaves its copy dormant in the old
  // one; `PersoSystem::moveModel` wakes it on return instead of adding another, so pools do not grow on each round trip.
  // Port-specific: the original has one model, in a scene of its own.
  struct ModelCopy {
    int scene = -1;
    int root = -1;
    std::array<int, kPartCount> parts = [] { std::array<int, kPartCount> a; a.fill(-1); return a; }();
    std::array<int, 4> fireNodes = {-1, -1, -1, -1};
  };
  std::array<ModelCopy, 2> copies;
  int entry = -1;                         // +0x19C: scene entry the character belongs to (-1: none yet, the chain head will be used)
  bool cloned = false;                    // +0x51A: the model is a clone of an already loaded one (destroyed on unload)
  uint8_t active = 0;                     // +0x51B: 0 free, 1 loaded off-scene (minimal update), 2 linked to the scene (full update)
  bool rootProjected = false;             // (*+0x08)+0x1C: root projected in its scene's last render; NPC shadows need it

  // --- State ---
  PersoState state = PersoState::Idle;    // +0x194
  PersoState prevState = PersoState::Idle;  // +0x198
  formats::Vec3 saved = {0, 0, 0};        // +0xE8: last safe position
  formats::Vec3 position = {0, 0, 0};     // +0xF4
  formats::Vec3 velocity = {0, 0, 0};     // +0xD8
  float gravity = 0;                      // +0xE4
  float groundLevel = 0;                  // +0x100
  float clamp = 0;                        // +0x104
  float capsuleTop = 0, capsuleMid = 0;   // +0x108 / +0x10C (Ghidra names; `MDJUMP03` takes the fall height `capsuleTop - boundMax`)
  float boundMin = 0, boundMax = 0;       // +0x110 / +0x114: vertical extent of the model's contact spheres
  float fallAccum = 0, fallPeak = 0;      // +0x118 / +0x11C
  float rotX = 0, yaw = 0, rotZ = 0;      // +0x1A0 / +0x1A4 / +0x1A8, degrees
  float aimAngle = 0;                     // +0x1AC
  formats::Vec3 target = {0, 0, 0};       // +0x1B0
  float unk1bc = 0, unk1c0 = 0;           // +0x1BC / +0x1C0
  float approachYaw = 0, approachPitch = 0;  // +0x1C4 / +0x1C8: yaw (deg) to target and pitch from `MoveCharacterTowardTarget`
  Mat3 worldMatrix = kIdentity3;          // +0x120: orientation, rebuilt each frame by `UpdateAllCharacters`
  Mat3 headMatrix = kIdentity3;           // +0x144: head orientation when looking freely
  // The matrix the root node points to instead of `worldMatrix` (`SetObjectWorldMatrix(root, another object's matrix)`: the player
  // boarding the slider, `ExecuteMdActionCommand`, `SeatPlayerInSlider`); the animation rotates its root motion by it. A copy
  // refreshed each frame by its owner; absent: the character's own matrix.
  std::optional<Mat3> boundMatrix;
  const Mat3& rootMatrix() const { return boundMatrix ? *boundMatrix : worldMatrix; }
  int controlSlot = -1;                   // +0x18C
  int lookAtTarget = -1;                  // +0x190
  int16_t polygonRow = -1;                // +0x50C: script polygon grid row (`RegisterPolygonOwnerSlot`), player only
  int16_t gridCell = -1;                  // +0x50E
  int16_t collisionId = -1;               // +0x510: collision object (`AddCollisionObject`), player only
  int16_t collisionEntryId = -1;          // +0x512: static collision entry (`AddStaticCollision`) of a scene-linked non-player
  int16_t renderMeshId = -1;              // +0x514
  uint32_t flags = 0;                     // +0x508: bit 0 commanded rotation (`MDROT000`), bit 1 dive (`MDDIVBEG`)
  int16_t cameraCategory = 0;             // +0x516: 0 adventure, 1 shoot, 2 fight (`MDCAMADV` / `MDCAMSHT` / `MDCAMFGT`)
  // +0x518 to +0x51D. +0x51D (Ghidra's `bNoColInterp` is a misnomer): set by `ScanScenarioZones` (0x467770) while the character is
  // in an active script quad; `ApplyCharacterPhysics` does not turn the character's heading while it is set.
  uint8_t moveState = 0, headLook = 0, needsUpdate = 0, quadActivated = 0;
  int objectRecord = -1;                  // +0xA4 (`pObjectRecord`): record of the held object (`AttachObjectRecordToPersoRef`), -1: none
  int scriptArea = -1, scriptObject = -1;  // +0xAC (`pScript`): scripted-scene object (area, id) driving the character in ScriptControlled
  int pendingScriptArea = -1, pendingScriptObject = -1;  // +0xB0 (`pPendingScript`): set aside while talking (`StartPersoSpeechMorph`)
  std::array<float, 4> fireCooldowns = {};  // +0x94 to +0xA0: per "Tire" node fire delay, counts down by `dt`

  // Motion graph (`pAnimBank`, +0xB4) and its driver (`controlSlot`, host included), created by `CharacterUpdater::startControl`.
  std::shared_ptr<const formats::CtlFile> ctl;
  std::unique_ptr<ControlHost> controlHost;
  std::unique_ptr<CharacterControl> control;

  // Skeleton animation (`SetObjectAnimation` & co), created with the model.
  std::unique_ptr<AnimationState> anim;

  bool loaded() const { return active != 0; }
};

// Character models: `MESHES\Persos\<name>` (`LoadPersoModel`).
class PersoModelSource {
 public:
  virtual ~PersoModelSource() = default;
  virtual Result<std::shared_ptr<const formats::ThreeDoModel>> model(const std::string& fileName) = 0;
};

class GamePersoModelSource : public PersoModelSource {
 public:
  explicit GamePersoModelSource(const GameFiles& files) : files_(files) {}
  Result<std::shared_ptr<const formats::ThreeDoModel>> model(const std::string& fileName) override;

 private:
  const GameFiles& files_;
  std::vector<std::pair<std::string, std::weak_ptr<const formats::ThreeDoModel>>> cache_;  // weak: a dropped model dies, its textures leave the pool
};

// The character array and what loads, links to the scene and unloads characters (`LoadPersoModel`, `SetPersoPosition`,
// `AttachPersoToAreaScene`, `DetachPersoFromAreaScene`, `UnloadPersoScene`, `InstantiateScenePersoModels`, `UnloadScenePersos`).
// Models live in the node pool of the owning scene entry (own scene, then linked to the decor scene).
// Not ported here: geometry and textures, shadows, lights, instance-object static collisions (`AddDynamicCollision`), sound
// emitters, camera bindings, animation banks and the `.CTL` driver, bank sharing between characters.
class PersoSystem : public PersoHooks {
 public:
  static constexpr int kCount = 100;

  PersoSystem(SceneGraph& graph, SceneSlots& slots, formats::ScenarioState& scenario, PersoModelSource& models)
      : graph_(graph), slots_(slots), scenario_(scenario), models_(models) {}

  // `GetPersoByIndex`.
  Perso& at(int slot) { return persos_[static_cast<size_t>(slot)]; }
  const Perso& at(int slot) const { return persos_[static_cast<size_t>(slot)]; }
  // The node tree of scene entry `entry` (the pool where models live).
  SceneNodeTree& entryNodes(int entry) { return tree(entry); }
  // `GetPersoSlotIndex` (0x41c350).
  int indexOf(const Perso& p) const { return static_cast<int>(&p - persos_.data()); }
  // `OffsetObjectPosition(perso->node, delta)`: moves the model's root node (no-op without a node).
  void offsetNode(int slot, const formats::Vec3& delta);
  // `SetObjectWorldPosition(perso->node, position)` (no-op without a node).
  void setNodePosition(int slot, const formats::Vec3& position);
  // `perso->field2_0x8->pObject->worldPosition`: the root node's world position as scripts read it (zero without a node).
  formats::Vec3 nodePosition(int slot);
  // The same for a named node (`Perso + 0x0C ...`); zero without the node.
  formats::Vec3 partPosition(int slot, int part);
  // `SetObjectWorldMatrix(named node, 0)`: the named node loses its external matrix.
  void clearPartMatrix(int slot, int part);
  // `SetObjectWorldMatrix(Perso+0x10, Perso+0x144)`: the `Tete` node takes `headMatrix` as external matrix. The original stores
  // a POINTER, so `syncPose` copies `headMatrix` for as long as the node has it (until `clearPartMatrix(PartTete)`).
  void pointHeadMatrix(int slot);
  // Step 8 of `UpdateAllCharacters`, before the angles: `ResetXForm(head, 4)` of `slot` (local head rotation back to identity,
  // in the pose too; the animation rewrites it next frame), then `ApplyToObjectChildren` on its model and `target`'s (after
  // `syncPose`). Returns its head world matrix (`+0x5C`) and position (`+0x2C`) and the target's head position; false, touching
  // nothing, when either has no head node.
  struct HeadLookPose {
    Mat3 headRotation = kIdentity3;
    formats::Vec3 headPosition = {}, targetHeadPosition = {};
  };
  bool prepareHeadLook(int slot, int target, HeadLookPose& out);
  // Pose of "Tire" node `fireNodes[index]` for a shot: world position (+0x2C), world matrix (+0x5C) and parent node name (looked
  // up by `FindEffectDescriptor`). `apply`: copy the animation pose into the nodes and redo the kinematics first
  // (`ApplyToObjectChildren(Perso+0x08)`); otherwise the last computed values. False without the node.
  struct FirePose {
    formats::Vec3 position = {0, 0, 0};
    Mat3 rotation = kIdentity3;
    std::string parentName;
  };
  bool firePose(int slot, int index, bool apply, FirePose& out);
  // `ApplyToObjectChildren(root)` then the root's world matrix (`flWorldRot0`); identity without a node.
  Mat3 rootWorldRotation(int slot);
  // `g_nActiveSceneIndex` / `g_pPlayerPerso`: the player's slot (-1: none).
  int activeSceneIndex = -1;
  // Script polygon grid where the player is registered as owner (`RegisterPolygonOwnerSlot` / `ResetScenePolygonCulling` in
  // `LoadAndActivateSceneByIndex`); without it the player has no row and `ScanScenarioZones` tests nothing.
  ScenePolygonGrid* polygons = nullptr;
  // Radius `SortAndCullPolygons` reads from the row owner (`*(float *)(*root + 0x58)`): the root node's local bounding sphere.
  float polygonRadius(int slot);
  // Character collision tables (`g_apCollisionObjects`, `g_pCollisionEntries`): scene-linked non-players have an entry
  // (id = slot + 1), the player an object (`Perso.collisionId`).
  CollisionEntries collisions;
  // The collision part of `LoadAndActivateSceneByIndex` (0x419e10): `slot` becomes the player (-1: none). The old player loses
  // its collision object; the new one loses its static entry and gets an object. Driver, rendering and polygon masks not ported.
  void activate(int slot);
  Perso* player() { return activeSceneIndex >= 0 ? &at(activeSceneIndex) : nullptr; }

  // `FindPersoByHandle` (0x41c300): the loaded character whose root is node `node` of entry `entry`'s pool, -1 otherwise.
  int findByHandle(int entry, int node) const;

  // `FindPersoById` (0x40b190) without the active scenario: the record in the tables of the two loaded area slots, or nullptr.
  const formats::ScenePerso* findFicheConst(int16_t persoId) const;

  // `FindPersoById` for writing: the 0x114-byte record (the scenario state's for the active character or -1, otherwise the area's
  // or linked scene's). Empty if no record matches (the original returns 0 and crashes).
  std::span<uint8_t> ficheBytes(int16_t persoId);
  // `SetObjectSubtreeInvisible` (0x436f20) / `ClearObjectSubtreeInvisible` (0x436f50) on the model root (`SetPersoModelRootInvisible`,
  // 0x41ced0): sets / clears bit 0x2 on every subtree node, one of the bits rendering skips (mask 0x800043).
  void setModelSkipsRender(int slot, bool hidden);
  // `HideObjectSubtreeUnlessPinned` (0x436ce0) / `RevealObjectSubtreeUnlessPinned` (0x436d20) on `Perso+0x08`: the same, except for
  // nodes with bit 0x200000 ("pinned"): the player's hand and held weapon (`LoadObjectModel`) stay drawn when FPS shooting hides the body.
  void setModelHiddenUnlessPinned(int slot, bool hidden);
  // `SuppressObjectRendering(Perso+0x08, 8)` (0x436e70) / `RestoreObjectRendering(Perso+0x08, 8)` (0x436ed0): sets / clears bit 0x40
  // (render mask 0x800043) on every subtree node. `hidden`: the model is not drawn (the player in the slider).
  void setModelRenderSuppressed(int slot, bool hidden);

  // `ResetSceneObjectFlags(pScript)` then `pScript = 0` (`LoadPersoAnimBank`, `LoadAndActivateSceneByIndex`, `SwapSceneObject`).
  void resetScript(int slot);
  // `GetScriptInstructionCount(pScript)`: the driving object's activity (0: sequence done), -1 without one (or gone with its scene).
  int scriptInstructionCount(const Perso& p) const;
  // `pScript = 0` without touching the object (`RunCharacterScriptState`).
  void clearScript(Perso& p) {
    p.scriptArea = p.scriptObject = -1;
  }
  // `SwapSceneObject` (0x41ba80): object `objectId` of area `areaId`'s scripted scene takes control of `slot`'s model
  // (ScriptControlled). False, with an error logged, if area, object or character is missing or the model is not in that scene's pool.
  bool swapSceneObject(int slot, int32_t objectId, int32_t areaId, int tableSlot = -1);

  // --- Loading ---
  // `LoadPersoModel(slot, name, entry)`: loads `MESHES\Persos\<file>` into entry `entry`'s pool (-1: chain head). False if missing.
  bool load(int slot, const std::string& fileName, int entry);
  // `SetPersoPosition(slot, position, yaw)`.
  void setPosition(int slot, const formats::Vec3& position, float yaw);
  // `AddMeshToRenderBuffer` (0x443370): the smallest free mesh id (freed characters' ids no longer count).
  int addRenderMesh() const;
  // `PlaceCharacterAtPosition` (0x41bf50), without the final `MoveCharacterWithCollision` (the caller's): moves the character and
  // its model to `target` (target height minus `boundMax`); the player also gets velocity, X rotation, move state and fall reset.
  // The target's integers are a shortkey's.
  void placeAtPosition(int slot, const formats::Vec3& target, float angle);
  // `ResetCharacterMovementState` (0x41c140), without the final `MoveCharacterWithCollision` or the position interpolation reset
  // (the caller's): the player's physical position, safe position included, becomes its model root's (a cutscene may have moved
  // it); velocity, X rotation, move state and fall are reset.
  void resetMovement(int slot);
  // `AttachPersoToAreaScene` (0x41cca0): links the model to the entry's scene (the chain head if the character has none yet).
  bool attach(int slot);
  // Copies the animation pose (kept apart in `SkeletonPose`) into the model's nodes and sets the character's orientation on the root
  // (`SetObjectWorldMatrix`). Needed before reading a limb position (`ApplyToObjectChildren`) outside a duel.
  void syncPose(const Perso& p);
  // The pose the speech stream forces on `slot`'s skeleton instead of its animation (`UpdateMusicStream`: `InitializeAnimationTracks`
  // on the stream's bank then `ApplyAnimationCallbackToTree`, key 1 of each track); `nullptr` removes it. The original has a
  // single stream, so one character at a time.
  void setSpeechPose(int slot, std::shared_ptr<const formats::AnimBank> bank);
  // `syncPose` for every scene-linked character (`active == 2`); call before projecting a scene.
  void prepareRender();
  // `DetachPersoFromAreaScene` (0x41cdd0).
  void detachFromScene(int slot);
  // `UnloadPersoScene` (0x41ad60).
  void unload(int slot);

  // --- PersoHooks ---
  // `InstantiateScenePersoModels` (0x40bb90) / `UnloadScenePersos` (0x40bec0).
  void instantiate(uint32_t areaId, int32_t linkedSceneId, bool includeArea) override;
  void instantiateSlot(int slot, uint32_t areaId) override;
  void unloadScene(uint32_t areaId, int32_t linkedSceneId, bool includeArea) override;
  // `SceneGraph::freeEntry`: models whose nodes live in the freed tree are recreated in the pool of the character's entry, else
  // in the other occupied entry (without one the nodes are lost: no model until the character is unloaded).
  void entryFreed(int entry) override;
  // Moves `slot`'s model into entry `dest`'s node pool (see perso.cpp).
  void moveModel(int slot, int dest, bool freed, bool keepNodeState = false);
  // A character whose nodes were lost with the last freed pool (`entryFreed`, no other occupied entry) gets a fresh model copy in
  // the chain head's pool. The original's model is a separate scene that outlives areas (`SwitchSceneArea` unloads both slots with
  // the player detached). No-op if the nodes exist.
  void reinstallModel(int slot);

  const std::vector<std::string>& errors() const { return errors_; }

 private:
  void installNodes(Perso& p, int pool, bool reuse = false);
  // The model's "Tire" / "Vise" nodes (`LoadPersoModel`): `fireNodes`, `fireDirections`, hidden subtrees.
  void installFireNodes(Perso& p, SceneNodeTree& nodes);
  void instantiateSpawns(uint32_t areaId, std::vector<formats::SceneSpawn>& spawns);
  void unloadSpawns(const std::vector<formats::SceneSpawn>& spawns);
  formats::ScenePerso* findFiche(int16_t persoId);
  SceneNodeTree& tree(int entry) { return graph_.entryNodes(entry); }
  int speechSlot_ = -1;
  std::shared_ptr<const formats::AnimBank> speechBank_;
  int headEntry() const;
  void fail(std::string m) { errors_.push_back(std::move(m)); }

  SceneGraph& graph_;
  SceneSlots& slots_;
  formats::ScenarioState& scenario_;
  PersoModelSource& models_;
  std::array<Perso, kCount> persos_;
  formats::ScenePerso activeFiche_;  // `FindPersoById`: copy of the active character's record (scenario state)
  std::vector<std::string> errors_;
};

}  // namespace omikron::game
