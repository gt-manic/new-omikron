#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "formats/ctl.h"
#include "formats/effects.h"
#include "formats/scene_effects.h"
#include "formats/three_do.h"
#include "game/random_source.h"
#include "game/skeleton_pose.h"

namespace omikron::game {

// Scene effects: scene paths and their emission points, emitters, particles and the sprites `SubmitBillboardQuads` draws. This is
// the chain that gives the loading vortex its particles (`SCPTDATA\Grid.sfx`), shots their impacts and signs their sparks:
//
//   `LoadEffectFile` 0x44F630 (`load`) -> `BuildSceneSoundEmitters` 0x44F840 (paths active from the start) / `ActivateObjectPathsById`
//     0x451470 (`activateObjectPaths`: those of a scene object that starts)
//   -> `UpdateActiveScenePaths` 0x451600 (`updatePaths`: each active path advances and spawns its effect at its point every frame:
//     `SpawnObjectEffect` 0x46E3A0)
//   -> `Update3DSoundEmitters` 0x46DB80 (`updateEmitters`: an emitter spawns the particles of its effect slot, then each particle
//     lives: position, size, roll, color, sprite frame)
//   -> `SubmitBillboardQuads` 0x4969C0 (`render/billboards`): one quad per sprite.
//
// The original has two effect banks (`DAT_00536ba4`, numbers 1 and 2); `g_dwActiveSceneBankIndex` is the one `LoadEffectFile` last
// loaded with paths, where `ActivateObjectPathsById` and `SetScenePathActiveById` search. A bank's paths, emitters and particles only
// talk to that bank: their sprites are linked to the bank's scene.
//
// Emitters attached to scene objects (`BuildSceneSoundEmitters` for the 0x10-byte `.sfx` entries, `UpdateObjectProximitySounds`):
// `buildObjectEmitters` / `updateObjectEmitters`. Body animation effects (`UpdateObjectSfxEffects`, `InstantiateEffectInSlot`):
// `updateObjectSfx` / `instantiate`.
//
// The GLOBAL bank (index 0 of `g_pEffectSlotTable`, `shoot2.sfx`, loaded by `InitializeTagSpawnScene` 0x4222D0 through
// `ParseEffectFile` 0x44EDF0, freed by `ReleaseEffectFile` 0x44F1C0): `loadGlobal` / `unloadGlobal` and the shot entry points,
// `spawnById` (`SpawnEffectById`), `spawnByDescriptor` (`SpawnEffectByDescriptorPointer`), `emitTrail` (`EmitProjectileTrailEffect`),
// `triggerImpact` (`TriggerProjectileImpactEffect`) and `spawnAtScenePosition` (`SpawnEffectAtScenePosition`). Its sprites come from
// `shoot2.scx` (`LoadScptDataScene`); they are linked to the scene ACTIVE when the emitter spawns its particles (`g_pActiveScene`).
//
// Sounds (emitter `PlaySound3D`, looping voices of object emitters) are played by `game/game_audio`.

// A scene sprite (an entry of its `ScxSprite` table and the `.3DO` model of its `SPRn` block).
struct EffectSpriteModel {
  uint16_t type = 0;  // `ScxSprite::type`: what effect slots refer to
  std::shared_ptr<const formats::ThreeDoModel> model;  // the quad (one face per sprite frame) and its textures
};

// A sprite pool slot (`g_pSpriteBufferPool`, 0x800 slots of 0x40 bytes): `AllocateSpriteSlot` 0x48EBF0.
struct EffectSprite {
  bool used = false;                   // +0x04 != 0
  int scene = -1;                      // +0x00: area whose sprite list holds it (-1: none, `LinkSpriteToList`)
  const EffectSpriteModel* model = nullptr;  // +0x04
  std::array<float, 3> position = {};  // +0x08 / +0x0C / +0x10
  int16_t blend = 0;                   // +0x14: blend type (`StoreSpriteTypeValue`)
  uint16_t frame = 0xFFFF;             // +0x16: model face (0xFFFF: not drawn)
  float scaleX = 1, scaleY = 1;        // +0x18 / +0x1C
  float roll = 0;                      // +0x20: radians
  float alpha = 0.9f;                  // +0x24: opacity (x 255 = maximum triangle alpha)
  float uOffset = 0, vOffset = 0;      // +0x28 / +0x2C
  uint32_t color = 0xFFFFFF;           // +0x30
  int older = -1;                      // +0x3C: sprite linked before it (the list head is the newest)
  int newer = -1;                      // +0x38
};

class EffectSystem {
 public:
  using SpriteList = std::vector<EffectSpriteModel>;
  static constexpr int kBankCount = 2;           // banks 1 and 2 of the original
  static constexpr size_t kSpritePool = 0x800;   // `AllocSpriteBuffer(0x800)`
  static constexpr size_t kEmitterCount = 100;   // 0x54D3B0 .. 0x54ECB0, 0x40 bytes
  static constexpr size_t kParticleCount = 1000; // 0x53BA70 .. 0x54D3B0, 0x48 bytes
  static constexpr size_t kObjectEmitterCount = 0x100;  // 0x534F50 .. 0x536B50, 0x1C bytes (`g_pSoundEmitterSlots`)

  // `rand()` callers (return addresses, the trace event identifier).
  static constexpr uint32_t kRandJitterX = 0x46E429, kRandJitterY = 0x46E445, kRandJitterZ = 0x46E461;  // `SpawnObjectEffect`: emitter direction (flag 0x40)
  static constexpr uint32_t kRandCount = 0x46DDB6;                                                      // particle count (flag 0x80)
  static constexpr uint32_t kRandCone = 0x46DE4C, kRandAzimuth = 0x46DE66;                              // particle direction
  static constexpr uint32_t kRandLifetime = 0x46DF5B, kRandRoll = 0x46DFCB;                             // lifetime (flag 0x100) and initial roll (flag 0x10)
  static constexpr uint32_t kRandOffset = 0x44FA80;  // `BuildSceneSoundEmitters`: initial elapsed time of a periodic object emitter

  RandomSource random;

  // An object of the area's 3D scene (a `.3DO` node, in scene object array order) as `BuildSceneSoundEmitters` reads it: the first
  // four letters of its name (`object+0x10`, little-endian word) and its 0x40000000 flag (`object+0x00`).
  struct SceneObjectKey {
    uint32_t nameKey = 0;
    bool emitter = false;
  };

  // `LoadEffectFile` + `BuildSceneSoundEmitters` for area `areaId`: the bank takes the first free number (false: none); its paths
  // are read, those active from the start (set 1, object -1) start. `sprites`: sprite table of the area's scripted scene
  // (`Scx::sprites` and their blocks). `displayMode` (`GetDisplayMode`): non-zero, `BuildSceneSoundEmitters` returns before binding
  // scene objects to emitters and activating paths. `objects`: object array of the area's 3D scene (empty: no object emitter).
  // `animationIds`: editor numbers of the scripted scene's animations (`ScxAnim::editorNumber`, the 16-bit word `FindSoundEntryById`
  // 0x4A5D30 compares), to bind the file's animation effect records (`LoadEffectFile`) to animations.
  bool load(uint32_t areaId, std::shared_ptr<const formats::SceneEffects> effects, std::vector<EffectSpriteModel> sprites, uint32_t displayMode = 0, const std::vector<SceneObjectKey>& objects = {},
            const std::vector<int16_t>& animationIds = {});
  // The bank's sprites, paths and emitters go away (`ReleaseAllEffectSprites` 0x46E580, `ReleaseEffectFile` 0x44F1C0).
  void unload(uint32_t areaId);
  bool loaded(uint32_t areaId) const { return bankOf(areaId) >= 0; }

  // `ActivateObjectPathsById(0, objectId)` (0x451470): paths of the active bank waiting for this scene object.
  void activateObjectPaths(int objectId);
  // `SetScenePathActiveById(id, active)` (0x41BD40; opcodes `EnableTagPath` / `DisableTagPath`).
  void setPathActive(int pathId, bool active);

  // Resolution of a type-2 parent (`FindSceneResource(2, code)`: root node of the character model whose name starts with these
  // three letters): its position and world matrix. Without a resolver (or if it returns false), the parent is absent: origin and identity.
  struct ParentFrame {
    std::array<float, 3> position = {};
    Mat3 matrix = kIdentity3;
  };
  std::function<bool(int code, ParentFrame& out)> persoParent;

  // Position of scene object `object` (index in `SceneObjectKey`) of the area: `object+0x24`, read every frame (scripts move it).
  // False: the object no longer exists.
  std::function<bool(uint32_t areaId, int object, std::array<float, 3>& position)> objectPosition;
  // What `RenderGameFrame` gives `UpdateObjectProximitySounds`: position of the camera viewing the scene (`g_adwGameCameraState` + 0x14,
  // or the editing camera outside the game) and the active scene's far distance (`GetSceneFarClip(g_pActiveScene)`, scene+0x154).
  // False: no camera, the function returns.
  std::function<bool(std::array<float, 3>& cameraPosition, float& farClip)> listener;

  // `g_pActiveScene`: area of the scene the game draws (the one receiving global bank sprites). False: none.
  std::function<bool(uint32_t& areaId)> activeScene;
  // Sounds (`PlaySound3D`, `FreeSoundVoice`): `scene` is the area whose WAV table holds short id `soundId` (`FindRecordByShortId`), or
  // `kGlobalSoundScene` (the `SCPTDATA` scene, `g_pObjectVoiceRecordList`); null `position`: unpositioned voice. Returns the voice
  // index (-1: none). Without a host, nothing plays.
  static constexpr uint32_t kGlobalSoundScene = 0xFFFFFFFEu;
  std::function<int(uint32_t scene, int16_t soundId, bool loop, const std::array<float, 3>* position, float minDistance, float maxDistance, uint32_t owner)> playSound;
  std::function<void(int voice)> freeVoice;

  // --- Global bank (`shoot2.sfx`, index 0) --------------------------------------------------------------------------
  // `ParseEffectFile`: the file's effect slots and `shoot2.scx` sprites. Replaces the previous bank (freed by `ReleaseEffectFile` =
  // `unloadGlobal`).
  void loadGlobal(std::shared_ptr<const formats::SceneEffects> effects, std::vector<EffectSpriteModel> sprites);
  // Heap bytes following the global file buffer (`LoadFileToMemory` reads it into an exact-size `malloc`): `globalOverflowHeap[0]` is
  // the first byte past the file end; it completes the slot after the table (`SceneEffects::overflowSlot`) from `overflowFileBytes`
  // (for `shoot2.sfx`: `flags` at +0xC, direction, delays...). The content varies between runs (e.g. flag 0x40 and a particle delay
  // that differs per replay: an emitter that never dies). Empty by default: the slot is zero-filled (an emitter with no draw and no
  // particle, freed at the next update). Read by `loadGlobal`: set before loading.
  std::optional<std::array<uint8_t, 0x50>> globalOverflowHeap;
  // `ReleaseEffectFile`: `ReleaseAllEffectSprites(0)` frees the bank's emitters and the sprites of ALL particles (the loop does not
  // test the owner), then the file.
  void unloadGlobal();
  bool globalLoaded() const { return banks_[0].used; }
  // `SpawnEffectById` (0x44EF00): effect `id` at `position`, oriented by `matrix` (`node+0x38`; null: the slot's direction), `flags`
  // (non-zero: no sound). The original compares the loop index to the counter's address, not its value: a missing id spawns the
  // slot after the table (`SceneEffects::overflowSlot`); always true with a loaded bank.
  bool spawnById(int id, const std::array<float, 3>& position, const Mat3* matrix, uint32_t flags);
  // `SpawnEffectByDescriptorPointer` (0x44EF80): the weapon descriptor's spawn effect (`spawnId`), same quirks.
  bool spawnByDescriptor(const formats::EffectDescriptor* descriptor, const std::array<float, 3>& position, const Mat3* matrix, uint32_t flags);
  // `EmitProjectileTrailEffect` (0x44F030): trail effect (`trailId`), no sound, same quirks.
  bool emitTrail(const formats::EffectDescriptor* descriptor, const std::array<float, 3>& position, const Mat3* matrix);
  // `TriggerProjectileImpactEffect` (0x44F0D0): impact effect (`impactId`); this one checks that it found the slot.
  bool triggerImpact(const formats::EffectDescriptor* descriptor, const std::array<float, 3>& position, const Mat3* matrix);
  // `SpawnEffectAtScenePosition` (0x44F4B0): effect `id` (non-zero, present) at `position` (copied), `flags` & 0xFF, no matrix.
  bool spawnAtScenePosition(int id, const std::array<float, 3>& position, uint32_t flags);

  // `UpdateObjectSfxEffects` (0x4A4130): what scene body animation `animation` gives the host for the frame (command
  // `Script_SelectBodyAnimation` / `...RelativeBodyAnimation`).
  struct ObjectSfxContext {
    float frameCount = 0;                           // `GetAnimationFrameCount` of the animation's bank
    float dt = 0;                                   // `g_flFrameDeltaTime`
    std::array<float, 3> offset = {};               // third parameter: frame displacement (`ComputeAnimationFrameDisplacement`)
    // `LocateSubtreeObjectByHandle` 0x438190 + `GetCinSfxObjectWorldPosition` 0x4A4050: node of the animated character's subtree whose
    // track is `handle`. 0: absent; 1: no parent (its position `object+0x24`); 2: with parent (position after
    // `ApplyToObjectChildren`, `node+0x2C`).
    std::function<int(int handle, std::array<float, 3>& position)> locate;
  };
  // False on a script error (`ReportScriptError`: descriptor or node missing; text in `errors()`). True without an effect block for
  // this animation.
  bool updateObjectSfx(uint32_t areaId, size_t animation, const ObjectSfxContext& context);
  // `InstantiateEffectInSlot` (0x44F560): effect `effectId` from the bank of the last scene whose file had animation records, at
  // `position`; `flags`: low byte (non-zero: no sound). Without an active scene, the global bank (`shoot2.sfx`). False: no bank or
  // no slot with this id.
  bool instantiate(int effectId, const std::array<float, 3>& position, uint32_t flags);

  // One frame: `UpdateObjectProximitySounds`, `UpdateActiveScenePaths` then `Update3DSoundEmitters`, `dt` = `g_flFrameDeltaTime`.
  void update(float dt);
  void updateObjectEmitters(float dt);
  void updatePaths(float dt);
  void updateEmitters(float dt);

  // `SpawnObjectEffect` for slot `slotId` of the area's bank at `position` (nothing if the slot does not exist). `flags`: parameter 5
  // (bit 0: sound timer -1).
  bool spawn(uint32_t areaId, int slotId, const std::array<float, 3>& position, uint32_t flags = 0);

  // --- Read by the renderer -----------------------------------------------------------------------------------------
  // Sprites linked to the area's scene, newest to oldest (`SubmitBillboardQuads` order).
  std::vector<const EffectSprite*> spritesOf(uint32_t areaId) const;
  // Number of sprites linked to a scene.
  size_t spriteCount(uint32_t areaId) const;

  // --- Tests and diagnostics ----------------------------------------------------------------------------------------
  struct PathInfo {
    int id = 0;
    bool active = false;
    int node = -1;
    std::array<float, 3> position = {};
    float time = 0;
    int pass = 0;
    uint32_t flags = 0;
  };
  std::vector<PathInfo> paths(uint32_t areaId) const;
  size_t emitterCount() const;
  // Scene object emitters (`g_pSoundEmitterSlots`): effect slot, object, remaining time, period and time since the last shot.
  struct ObjectEmitterInfo {
    int slotId = 0;
    int object = -1;
    float timer = 0, repeat = 0, elapsed = 0;
  };
  std::vector<ObjectEmitterInfo> objectEmitters(uint32_t areaId) const;
  size_t particleCount() const { return particleCount_; }
  size_t spritePoolUsed() const { return spritePoolUsed_; }
  int activeBank() const { return activeBank_; }
  // --- Move object voices (`RegisterObjectVoice` 0x45b3b0, `UpdateRegisteredObjectVoices` 0x45adf0) ---
  // A voice (`formats::CtlVoice`) of a character move: a sprite of the `SCPTDATA` scene (`g_pObjectVoiceRecordList`, scene 0x930780:
  // `aventure.scx`, `fight.scx` or `shoot2.scx`) placed at a body point, its sprites taken from the effect sprite pool, and a sound
  // (unpositioned `PlaySound3D`, `game/object_voices`). 100 records of 0x24 bytes (0x5399C8 .. 0x53A7D8).
  static constexpr size_t kVoiceCount = 100;
  static constexpr uint32_t kRandVoiceRoll = 0x45B505;  // `RegisterObjectVoice`: initial angle (flag 4)
  // `SetObjectVoiceUpdateContext`: the sprite list (table of the `SCPTDATA` scene loaded by `LoadScptDataScene` / `InitShadowScene`).
  void setVoiceSprites(std::vector<EffectSpriteModel> sprites);
  // `GetObjectVoiceAttachment` + `ComputeEmitterOffsetFromListener`: world position (+0x2C / +0x30 / +0x34) of attach node `node` of
  // character `slot`; false without a node.
  std::function<bool(int slot, int node, std::array<float, 3>& position)> voiceNode;
  // `ReadPersoControlAnimationPointers(…, &pAnimationClip)`: current move of character `slot` (voice flag 0x10).
  std::function<formats::CtlRef(int slot)> voiceClip;
  // `RegisterObjectVoice(perso, move, index, started, noSprite)`: `animTime` = `Perso + 0xBC`. Returns 1, 0xFFFFFF00 (table full) or
  // 0xFFFFFF01 (sprite missing from the scene).
  uint32_t registerVoice(int slot, formats::CtlRef clip, const formats::CtlVoice& voice, float animTime, bool started, bool noSprite);
  // `SetObjectVoiceUpdateContext(g_pActiveScene, camera position, …)` then `UpdateRegisteredObjectVoices`: `dt` is
  // `g_flFrameDeltaTime` (`SetObjectVoiceDeltaTime`, used for move sample replay, is not ported), `listener` the current camera
  // object's position (`GetCameraPosition(g_pCurrentCamera)`, `+0x14`, not the published state; `g_flListener3DPosition`, kept for
  // the next frame's registrations).
  void updateVoices(float dt, const std::array<float, 3>& listener);
  struct VoiceInfo {
    int slot = -1;
    formats::CtlVoice voice;
    float elapsed = 0;
    int sprite = -1;
    uint16_t flags = 0;
  };
  std::vector<VoiceInfo> voices() const;
  const EffectSprite* sprite(int index) const { return index >= 0 && static_cast<size_t>(index) < sprites_.size() && sprites_[static_cast<size_t>(index)].used ? &sprites_[static_cast<size_t>(index)] : nullptr; }

  // What is not ported and the original would have done: (kind, count).
  const std::map<std::string, size_t>& unsupported() const;
  // Error names: a sprite referenced by a slot and missing from the scene ("sprite non existant").
  const std::vector<std::string>& errors() const { return errors_; }

  // For tests (`tests/test_path_tangent.cpp`, machine-code references): isolated, already resolved paths. A node (or path) with
  // parent 1 refers to the listed path with that id; any other non-zero parent is ignored (world frame). Returns, for path `index`,
  // `GetPathTangent`, `ComputeInterpolatedPathAngle` (ignoring flag 0x80) and `ComputePathNodeOrientationMatrix(1, path)` (which
  // reads the angle only with flag 0x80).
  struct PathProbe {
    formats::SfxPath def;  // id, parent, flags
    std::vector<formats::SfxNode> nodes;
    int node = 0;                        // current node (`+0x18`)
    std::array<float, 3> position = {};  // `+0x1C`
  };
  struct PathProbeResult {
    std::array<float, 3> tangent = {};
    float angle = 0;
    Mat3 matrix = kIdentity3;
  };
  PathProbeResult probePath(const std::vector<PathProbe>& paths, size_t index) const;

 private:
  // A scene resource (`FindSceneResource` 0x450FC0): what a path or node parent refers to.
  struct Resource {
    int type = 0;     // 0 none, 1 path, 2 character, 3 fixed frame
    int path = -1;    // type 1: path index in the bank
    int code = 0;     // type 2: the three letters
    bool valid = false;
  };
  struct NodeRuntime {
    Resource parent;  // +0x20
  };
  struct GroupRuntime {
    formats::SfxNodeGroup def;
    std::vector<NodeRuntime> nodes;
  };
  struct PathRuntime {
    formats::SfxPath def;     // current state: time, pass, flags
    int group = -1;           // +0x14
    int node = -1;            // +0x18: index of the current node in its group
    std::array<float, 3> position = {};  // +0x1C
    Resource parent;          // +0x28 / +0x30
  };
  struct Bank {
    uint32_t areaId = 0;
    bool used = false;
    std::shared_ptr<const formats::SceneEffects> data;
    std::vector<EffectSpriteModel> sprites;
    std::vector<PathRuntime> paths;
    std::vector<GroupRuntime> groups;
    bool hasPaths = false;
    bool global = false;  // `shoot2.sfx` bank (`loadGlobal`): emitters without scene (null pointer), sounds from the `SCPTDATA` scene
    formats::SfxSlot overflow;  // global bank: the slot after the table, completed by `globalOverflowHeap`
  };
  struct Emitter {
    float soundTimer = 0, spriteTimer = 0;  // +0x00 / +0x04
    const formats::SfxSlot* slot = nullptr;  // +0x08
    int bank = -1;                           // +0x3C
    std::array<float, 3> position = {};      // +0x0C
    Mat3 matrix = kIdentity3;                // +0x18
  };
  struct ObjectEmitter {  // 0x1C bytes (`g_pSoundEmitterSlots`)
    const formats::SfxSlot* slot = nullptr;  // +0x00
    int object = -1;                         // +0x04: scene object (index in the area's object array)
    uint32_t areaId = 0;                     // +0x08: the scene
    bool hasScene = false;
    float timer = 0;                         // +0x0C: remaining lifetime (zero: free slot)
    float repeat = 0;                        // +0x10: period
    float elapsed = 0;                       // +0x14: time since the last shot
    int voice = -1;                          // +0x18 (short, 0xFFFF: none): 3D voice looping the slot's sound
  };
  struct AnimSfxBlock {  // 0x54-byte block of a scene animation (`GetSoundEntryData`)
    int32_t recordId = 0;                                       // +0x00
    bool active1 = false, flagFire1 = false;                    // +0x04 / +0x08
    int32_t effect1 = 0, handle1 = 0;                           // +0x0C / +0x10
    float time1 = 0, start1 = 0, end1 = 0;                      // +0x14 / +0x18 / +0x1C
    std::array<float, 3> position1 = {};                        // +0x20
    bool active2 = false, flagFire2 = false;                    // +0x2C / +0x30
    int32_t effect2 = 0, handle2 = 0;                           // +0x34 / +0x38
    float time2 = 0, start2 = 0, end2 = 0;                      // +0x3C / +0x40 / +0x44
    std::array<float, 3> position2 = {};                        // +0x48
  };
  struct Particle {  // 0x48 bytes (`g_dwObject3DTable`)
    float lifetime = 0, elapsed = 0;   // +0x00 / +0x04
    std::array<float, 3> velocity = {};  // +0x08
    float acceleration = 0;            // +0x14: added to the vertical speed (+0x0C) every frame
    int sprite = -1;                   // +0x18
    float alphaRate = 0;               // +0x1C
    std::array<float, 3> color = {};   // +0x20: R, G, B as floats
    std::array<float, 3> colorRate = {};  // +0x2C
    int next = -1;                     // +0x38: particle born after it
    float rollRate = 0;                // +0x3C: radians per frame
    float scaleRate = 0;               // +0x40
    uint16_t frames = 0;               // +0x44: sprite face count
    bool used = false;
  };

  int bankOf(uint32_t areaId) const;
  // `FindSceneResource` for a parent of type `type` and id `id`, in the bank.
  Resource findResource(const Bank& bank, int type, int id) const;
  // `ResolvePathNodeResources` 0x451220 / `ActivatePathRuntimeState` 0x451340.
  void resolvePath(Bank& bank, int pathIndex, int depth = 0);
  void activatePath(Bank& bank, int pathIndex, int depth = 0);
  float groupLength(const GroupRuntime& group) const;
  // `GetPathPosition` (0x450330): position of a group node for a path (`path` -1: no path).
  std::array<float, 3> pathNodePosition(const Bank& bank, int path, const GroupRuntime& group, int node, int depth = 0) const;
  void pointAndMatrix(const Bank& bank, const Resource& resource, std::array<float, 3>& point, Mat3& matrix, int depth) const;
  std::array<float, 3> pathTangent(const Bank& bank, int pathIndex, int depth) const;
  // `GetPathDistance` (0x450530) between first and last node (positions without path) below 1.968504: the path is closed (neighbours
  // are taken across the loop).
  bool pathClosed(const Bank& bank, const GroupRuntime& group, int depth) const;
  // `CalculatePathAngle` 0x450630 (tilt at node `node`) and `ComputeInterpolatedPathAngle` 0x450830 (the path's, flags 0x80 / 0x100),
  // in degrees.
  float pathAngle(const Bank& bank, int pathIndex, int node, int depth) const;
  float interpolatedPathAngle(const Bank& bank, int pathIndex, int depth) const;
  // `SeekPathPositionByDistance` 0x450E50 / `AdvancePath` 0x450D60.
  void seekPath(Bank& bank, int pathIndex);
  bool advancePath(Bank& bank, int pathIndex);
  // `FindObjectSfxDescriptor` (0x44F370).
  bool findSfxDescriptor(AnimSfxBlock& block) const;
  // `BuildSceneSoundEmitters` (0x44F840): the object emitter part.
  bool buildObjectEmitters(Bank& bank, const std::vector<SceneObjectKey>& objects);
  // `SpawnObjectEffect` (0x46E3A0).
  void spawnEmitter(int bank, const formats::SfxSlot& slot, const std::array<float, 3>& position, uint32_t flags, const Mat3* matrix = nullptr);
  // Global bank entry point lookup: slot with id `id`, or (`overflow`) the slot after the table when missing.
  const formats::SfxSlot* findGlobalSlot(int id, bool overflow) const;
  void releaseParticles();

  // Sprite pool.
  int allocateSprite(const EffectSpriteModel* model);
  void releaseSprite(int sprite);
  void linkSprite(int scene, int sprite);
  void unlinkSprite(int sprite);

  std::array<Bank, kBankCount + 1> banks_;  // 1 and 2; 0: global bank (`shoot2.sfx`)
  int activeBank_ = 1;                      // g_dwActiveSceneBankIndex
  std::vector<EffectSprite> sprites_ = std::vector<EffectSprite>(kSpritePool);
  std::vector<Emitter> emitters_ = std::vector<Emitter>(kEmitterCount);
  std::vector<ObjectEmitter> objectEmitters_ = std::vector<ObjectEmitter>(kObjectEmitterCount);
  // Voice record (0x24 bytes): +0x00 number (0: free), +0x02 flags (1: finished / sound played, 2: sprite linked), +0x04 move entry,
  // +0x08 elapsed time, +0x0C sprite frame count, +0x10 sprite, +0x18 attach node, +0x1C move, +0x20 character.
  struct Voice {
    uint16_t id = 0;
    uint16_t flags = 0;
    formats::CtlVoice voice;
    float elapsed = 0;
    float frames = 0;
    int sprite = -1;
    bool hasNode = false;  // +0x18 non-zero
    formats::CtlRef clip;
    int slot = -1;
  };
  std::vector<Voice> voices_ = std::vector<Voice>(kVoiceCount);
  std::vector<EffectSpriteModel> voiceSprites_;
  std::array<float, 3> voiceListener_ = {};  // g_flListener3DPosition
  // `ComputeEmitterOffsetFromListener` (0x45b070).
  std::array<float, 3> offsetFromListener(const std::array<float, 3>& node) const;
  std::map<std::pair<uint32_t, size_t>, AnimSfxBlock> animBlocks_;  // (area, animation) -> its effect block
  std::vector<formats::SfxAnimRecord> activeRecords_;                // `g_pCurrentEffectRecord` / `g_dwActiveEffectRecordCount`
  int activeSoundBank_ = -1;                                         // `g_pActiveEffectSoundBank`: area of the last file with records (-1: none)
  std::vector<Particle> particles_ = std::vector<Particle>(kParticleCount);
  std::unordered_map<uint32_t, int> sceneHeads_;  // area -> head sprite of its list
  int particleHead_ = -1, particleTail_ = -1;     // g_pActiveSoundEmitterList / g_pSoundEmitterListHead
  size_t particleCount_ = 0, spritePoolUsed_ = 0;
  float dt_ = 1.0f;

  mutable std::map<std::string, size_t> unsupported_;
  std::vector<std::string> errors_;
};

}  // namespace omikron::game
