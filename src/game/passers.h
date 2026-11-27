#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "core/game_random.h"
#include "formats/animation.h"
#include "formats/iam_area.h"
#include "formats/opt.h"
#include "formats/three_do.h"
#include "game/character_host.h"
#include "game/collision_entries.h"
#include "game/perso.h"
#include "game/scene_nodes.h"
#include "game/sky.h"
#include "game/skeleton_pose.h"

namespace omikron::game {

// An area's crowd and traffic (`LoadPersoControlBanks` 0x453450 and what follows). The original names are misleading
// ("Passer", "PersoControl", "UpdatePlayerState" for a vehicle). There are (1) up to 200 passers (`SpawnPasser`, models
// `PSH_*` for men, `FSH_*` for women) walking along the segments of the area's `.OPT`, and (2) up to 40 traffic objects
// (`CreatePasserObject`: `sli_fn` cars and motorbikes; object 0 is the one the camera follows) on the same segments.
// Both share one table of 240 slots (0xC0 bytes), each linked to an 8-byte list node; a segment (node, point) keeps the
// list of its slots, newest first. Everything is registered in the collision table as an instance object
// (`AddDynamicCollision`): that is how a passer pushes the player.
//
// Original pointers become indices (slot, list node, node, lane, point). Not covered here: the render scene
// (`InitObjectInstance`, `AttachObjectInstance`, `LightInstance`, `Piedg` / `Piedd`), sounds (`PlayFootstepSounds`,
// voices, `sliderm01.wav`), render object data (`BuildObjectLodChains`), the camera and control of object 0
// (`g_pCameraObject`).
// `BuildOrientationMatrix` (0x453330): yaw matrix looking towards `(x, z)`; if `y` is not zero, pitch of `y / scale`.
Mat3 buildOrientationMatrix(float x, float y, float z, float scale);

// What the traffic objects' camera states ask of the rest of the engine (camera, player, areas); the base class does
// nothing. `GameSession` wires it to its systems; the camera itself (`g_pCurrentCamera`) is `CameraSystem`, via the host.
class TrafficCameraHost {
 public:
  using Vec3 = formats::Vec3;
  virtual ~TrafficCameraHost() = default;
  // `g_pPlayerPerso` (nullptr: no player).
  virtual Perso* player() { return nullptr; }
  // `GetActiveSceneIndex` (-1: none).
  virtual int activeSceneIndex() { return -1; }
  // `GetCameraMode(g_pCurrentCamera)` and `SetCameraMode(mode, &CameraModeDescriptor_00930800)`.
  virtual int cameraMode() { return 0; }
  virtual void setCameraMode(const CameraModeRequest&) {}
  // `SetScreenFadeMode`: 1 fade to black (out), 0 fade in.
  virtual void setScreenFadeMode(int /*fadeOut*/) {}
  // `SetPersoVisibility(g_pPlayerPerso, v)`.
  virtual void setPlayerVisible(bool) {}
  // The player's scene node: `RestoreObjectRendering(node, 8)`, `OffsetObjectPosition`, `SetObjectWorldMatrix` then
  // `ApplyToObjectChildren`.
  virtual void showPlayerModel() {}
  virtual void offsetPlayerNode(const Vec3&) {}
  virtual void setPlayerNodeMatrix(const Mat3&) {}
  // `MoveCharacterWithCollision(g_pPlayerPerso, ...)` (no caller in this system reads the result).
  virtual void movePlayerWithCollision() {}
  // `g_nPersoPositionInterpolating = 0`.
  virtual void resetPositionInterpolation() {}
  // `SwitchSceneArea(id)` (0x40e630): loads the area of rank `id` among the visible scenes; returns its record (>= 0, what
  // the camera descriptor receives) or -1, and its position (the record's first three words).
  virtual int switchSceneArea(int /*areaId*/, Vec3* /*position*/) { return -1; }
  // `g_pPersoControlSceneHandle == g_pActiveScene`: the crowd's scene is the active one.
  virtual bool pathSceneActive() { return true; }
  // Area of `g_pActiveScene` and of the character's scene (`Perso+0x19C`, `pNode->pContainer`); 0xFFFFFFFF: none.
  virtual uint32_t activeSceneArea() { return 0xFFFFFFFFu; }
  virtual uint32_t persoSceneArea(const Perso&) { return 0xFFFFFFFFu; }
  // `DispatchObjectTick` (0x42a340): one round of scene object timers (called while the player is paused).
  virtual void dispatchObjectTick() {}
  // `PickObjectInBox(-1, player position)`: the object under the player has a name starting with 'X' or equal to "OP"
  // (`g_dwPlayerOnSpecialObject`).
  virtual bool playerOnSpecialObject(const Vec3& /*position*/) { return false; }
};

class PasserSystem : public PathHooks {
 public:
  using Vec3 = formats::Vec3;
  static constexpr int kSlotCount = 0xF0;        // slot table (`g_pPersoControlSlotTable`)
  static constexpr int kPasserCount = 200;       // passer table (`g_pPersoBankAlloc`, 0x48 bytes)
  static constexpr int kTrafficCount = 0x28;     // traffic objects (`g_pPersoControlBanks`, 0x18 bytes)
  static constexpr int kInstanceBase = 0x10000;  // collision id of a slot: kInstanceBase + index (characters use 1 to 100)

  // `rand()` callers (address after the call in `Runtime.exe`), ids of the draws compared against traces.
  static constexpr uint32_t kRandListEntry = 0x0043460f;   // `GetRandomEntryByType`
  static constexpr uint32_t kRandPasserKind = 0x00453f40;  // `SpawnPasser`: man or woman
  static constexpr uint32_t kRandPasserSpeed = 0x004537a6; // `LoadPersoControlBanks`: speed factor
  static constexpr uint32_t kRandTrafficKind = 0x004546e9; // `CreatePasserObject`: car or motorbike

  // `Slot::flags` bits (+0xB4).
  enum SlotFlag : uint32_t {
    Contact = 0x1,      // an obstacle is within the radius
    InUse = 0x2,        // the slot is taken
    Active = 0x8,       // placed on a segment: updated every frame
    Backward = 0x10,    // segment travelled in reverse (T5 reference counts)
    Swapping = 0x20,    // swapping places with the passer ahead
    Halted = 0x80,      // a halt (T2 event) is in progress
    Standing = 0x100,   // the stop animation (type 0xB) is playing; otherwise the walk (type 9)
  };

  // `Slot::flags` bits touched only by the camera state machine of `UpdateTrafficObject` (names are ours).
  enum CameraSlotFlag : uint32_t {
    InstanceActive = 0x4,  // `SetSceneObjectInstanceActive` / `IsSceneObjectInstanceActive`: the slider waits for the player
                           // (the only way `ExecuteMdActionCommand` sees it)
    CameraMarked = 0x200,  // `MarkInstanceCameraFollow`: the camera follows this object
    Arrived = 0x400,       // crossed the 117 threshold to the target on a reversed segment: arrives once direction flips back
  };

  // `TrafficObject::state` (`GetInstanceState` / `SetInstanceState`, +0x08). Only the camera object (the slider,
  // `g_pCameraObject`) leaves state 0.
  enum TrafficState : int {
    Free = 0,       // free traffic (`UpdateTrafficMovement`)
    Parked = 1,     // the slider has arrived: waits 600 frames, then rejoins traffic
    Called = 2,     // called from the Sneak screen: drives to the player, the camera follows it (mode 8)
    DoorOpen = 3,   // doors open, the player walks up (`StartCameraFollow`, `ExecuteMdActionCommand`)
    Boarded = 4,    // the player has boarded, the slider screen is open (`EnterSliderInterfaceMode`)
    Seated = 5,     // the player is seated, camera attached (`SeatPlayerInSlider`)
    Driving = 6,    // the slider drives to another destination with the player
    Leaving = 7,    // the player got out (`ExitSliderInterfaceMode`): the slider waits to be far away before vanishing
  };

  struct ListNode {  // `g_pPersoControlBankBuffer`, 8 bytes
    int slot = -1;
    int next = -1;
  };

  struct Skin {  // one 0x58-byte block of `LoadPerso3DObject`
    std::string file;
    std::shared_ptr<const formats::ThreeDoModel> model;
    int quota = 0;                       // +0x54: slots still to serve
    std::array<float, 4> radii = {};     // top-level object radii (`*(object + 0x58)`), most polygons first (blocks [1] to [4])
    int objects = 0;
    // Instance rendering (`RenderObjectInstances`): the model's node tree (a scene), the object roots in the order of
    // `radii`, and the LOD chain built by `BuildObjectLodChains` (0x453910): objects from index `param_2` (0 for passers
    // and motorbikes, 1 for sliders, whose first object is excluded) with table thresholds (passers: 10, 20, 30, 40 m;
    // traffic: 20, 30, 40, 50 m).
    std::shared_ptr<SceneNodeTree> tree;
    std::array<int, 4> roots = {-1, -1, -1, -1};
    struct Lod {
      int node = -1;
      float threshold = 0;
    };
    std::vector<Lod> chain;
    int footLeft = -1, footRight = -1;   // "Piedg" / "Piedd" nodes of object 1 (`SpawnPasser`): the shadow sits between them
  };

  struct Slot {  // 0xC0 bytes
    Vec3 position = {};     // +0x00: position on the path
    Vec3 from = {};         // +0x0C: start of the current segment
    Vec3 direction = {};    // +0x18: segment direction (unit)
    Vec3 visual = {};       // +0x24: object position (the path minus 117 or 39 depending on kind)
    float remaining = 0;    // +0x30: distance left on the segment (in 1/256)
    float width = 0;        // +0x34: footprint (drawn speed for a passer)
    float speed = 0;        // +0x38
    float radius = 0;       // +0x3C: proximity radius
    int listNode = -1;      // +0x40: this slot's list node
    int ahead = -1;         // +0x44: the blocking slot, -1: none
    int node = -1;          // +0x48: current segment (T0)
    int lane = -1;          // +0x4C: current lane (T3)
    // Render instance (+0x50 to +0x8B): only position, animation and matrix matter to the logic.
    Vec3 localPosition = {};                       // +0x60
    const formats::AnimBank* animation = nullptr;  // +0x6C: object class (the bank played)
    float animationTime = 0;                       // +0x74
    Mat3 matrix = kIdentity3;                      // +0x8C
    int pending = -1;                              // +0xB0: halt record (T2 pool)
    int event = -1;                                // +0xB0 before allocation: the T2 event `FollowPathStep` just triggered
    uint32_t flags = 0;                            // +0xB4
    int collisionIndex = -1;                       // +0xB8: collision table entry
    int pointIndex = 0;                            // +0xBA: current point index (from 1)
    const Skin* skin = nullptr;                    // the instance's model
    int object = 0;                                // which of the model's objects (1 to 4)
    int kind = 0;                                  // 0 free, 1 passer, 2 traffic object
    int owner = -1;                                // passer or traffic object index
    uint32_t attachSeq = 0;                        // `AttachObjectInstance` order: last attached is drawn first
    uint32_t hostArea = 0xFFFFFFFFu;               // hosting scene's area if not the crowd's (`kCrowdScene`): see `hostedInstances`
    bool seen = false;                             // `instance+0x00` bit 0: seen (not culled) by the last render (`RenderObjectInstances`)
    bool cameraModel = false;                      // `MarkObjectAsCameraTarget`: object 1 of the slider block, no LOD chain
  };

  struct Passer {  // 0x48 bytes
    const char* name = nullptr;                        // +0x00: first name drawn from the list
    int slot = -1;                                     // +0x04
    const formats::AniAnimation* animation = nullptr;  // +0x08: animation playing
    float time = 0;                                    // +0x0C: current frame
    float frames = 0;                                  // +0x10: animation length
    int bankClass = 0;                                 // +0x14: 1 men, 2 women
    float travelled = 0;                               // +0x18: accumulated animation displacement
    float lift = 0;                                    // +0x1C: vertical object offset (its radius)
    Vec3 swap = {};                                    // +0x20: place-swap vector (x, z, length)
    float animationSpeed = 0;                          // +0x38: animation speed factor
    // Shadow (+0x3C: clone of the `shadows.3DO` node, linked to the crowd's scene): its pose, refreshed by `update` for
    // each active passer.
    Vec3 shadowPosition = {};
    Mat3 shadowRotation = kIdentity3;
    Vec3 shadowNormal = {0, -1, 0};                    // normal of the polygon under the feet (diagnostics)
    bool shadowHidden = false;                         // `SuppressObjectRendering(shadow, 4)`: node flag 0x40
    bool shadowPlaced = false;                         // the pose has been computed at least once
  };

  struct TrafficObject {  // 0x18 bytes
    int slot = -1;
    int voice = -1;       // +0x14 (short)
    int isSlider = 0;     // +0x16 (short)
    int state = 0;        // +0x08: `TrafficState`, `UpdateTrafficObject` state machine
    float travelled = 0;  // +0x0C
  };

  // A halt in progress (T2 pool of `INT_00539928`, 0x30 bytes).
  struct Pending {
    bool used = false;
    Vec3 position = {};
    const formats::AniAnimation* first = nullptr;    // [4]: halt animation, looked up by id
    const formats::AniAnimation* second = nullptr;   // [5]: entry animation, the type 0xE node of the same name
    const formats::AniAnimation* third = nullptr;    // [6]: exit animation, the type 0x10 node
    int phase = 0;                                   // [7]: 0 approaching, 1 to 3 halted
    int event = -1;                                  // [8]: T2 event
    int eventId = 0;                                 // [9]
    float angle = 0;                                 // [10]: degrees (rotation around X)
    int counter = 0;                                 // [11]: countdown in frames
  };

  PasserSystem(const GameFiles& files, PersoModelSource& models, CollisionEntries& collisions);

  // --- Settings and collaborators --------------------------------------------------------------------------------------
  // `g_dwGameSettings._2_1_` (3 by default, `InitializeSaveDefaults`): passer spacing is the file's times (5 - setting).
  int trafficSetting = 3;
  // Per-caller `rand()`; without it, the game stream.
  std::function<int(uint32_t caller)> randomFn;
  GameRandom* random = nullptr;
  // `g_dwPathObjectCounter` (0x4c8854): 0x31415927 at startup, shared with `CallSliderToPosition` and `PlaceSliderOnPathNode`.
  uint32_t pathCounter = 0x31415927;

  // --- Loading ---------------------------------------------------------------------------------------------------------
  // `LoadAnimationBank` (0x434010): `ANIMS\<name>` (step 7 of `LoadSceneSlotAsync`).
  bool loadAnimationBank(const std::string& name) override;
  const formats::AniFile* animationBank() const { return ani_ ? &*ani_ : nullptr; }
  // `GetPersoBankEntry` (0x434530): nullptr and an error logged when missing.
  const formats::AniClass* bankClass(int id);
  // `GetRandomEntryByType` (0x4345e0).
  const formats::AniAnimation* randomEntry(const formats::AniClass* bank, uint32_t kind);

  // `LoadScenePaths` (0x41b420, step 8): `TRAJECTOIRES\<name>`, then `LoadPersoControlBanks`.
  bool loadScenePaths(const std::string& name, uint32_t areaId, const formats::Area& area) override;
  // `FreePersoControl` (0x4548c0): frees everything.
  void freePersoControl() override;
  bool loaded() const { return file_.has_value(); }
  const std::vector<std::string>& errors() const { return errors_; }

  // --- State (read) ----------------------------------------------------------------------------------------------------
  const formats::OptFile* file() const { return file_ ? &*file_ : nullptr; }
  const std::vector<Slot>& slots() const { return slots_; }
  const std::vector<ListNode>& listNodes() const { return nodes_; }
  const std::vector<Passer>& passers() const { return passers_; }
  const std::array<TrafficObject, kTrafficCount>& traffic() const { return traffic_; }
  int passerCount() const;
  int trafficCount() const;
  // An instance to draw (`RenderObjectInstances`). In the original's order: from the last instance attached to the scene
  // to the first.
  struct RenderInstance {
    const Skin* skin = nullptr;
    int model = -1;                        // node of the instance's object (`instance+0x08`) in `skin->tree`
    bool lodChain = true;                  // `instance+0x20`: `skin->chain` (null for the slider toggled by `MarkObjectAsCameraTarget`)
    Vec3 position = {};                    // `instance+0x10`
    const Mat3* matrix = nullptr;          // `instance+0x0C` (the slot's matrix)
    const formats::AnimBank* animation = nullptr;
    float time = 0;
    int slot = -1;
  };
  std::vector<RenderInstance> renderInstances() const;
  // Instances attached to a scene other than the crowd's: the camera object copy (`g_CameraSceneNode`,
  // `slot == kSlotCount`) that `ReleaseTrafficScene` attaches to the ACTIVE scene, and the camera object's slot that
  // `UpdateCameraSystem` moves to the active scene then to the player's every driving frame (it stays there after getting
  // out, until traffic is freed). `renderInstances` omits them; each is drawn with the scene of area `areaId`, or with the
  // active scene (`active`) if its area is no longer loaded (`loaded` false).
  static constexpr uint32_t kCrowdScene = 0xFFFFFFFFu;
  std::vector<RenderInstance> hostedInstances(uint32_t areaId, bool active, const std::function<bool(uint32_t)>& loaded) const;
  // `DetachObjectInstance` + `AttachObjectInstance(scene, camera object instance)`: moves it to the head of area `areaId`'s scene.
  void attachCameraInstance(uint32_t areaId);
  // `RenderObjectInstances` clears then sets bit 0 of each instance's state (seen this frame); the shadow is only drawn for
  // a seen instance (`update`).
  void setInstanceSeen(int slot, bool seen) {
    if (slot == kSlotCount) {
      if (saved_) saved_->slot.seen = seen;
      return;
    }
    slots_[static_cast<size_t>(slot)].seen = seen;
  }
  // Shadows to draw, most recently linked (highest passer index) first: each is the root node of `shadowTree()` placed at
  // its position and rotation.
  struct RenderShadow {
    Vec3 position = {};
    Mat3 rotation = kIdentity3;
    int passer = -1;
  };
  std::vector<RenderShadow> renderShadows() const;
  // `InitShadowScene` (0x419060) -> `LoadShadowSceneMesh` (0x41d080): `shadows.3DO`, loaded on first need (crowd,
  // character shadows).
  void loadShadowMesh();
  SceneNodeTree* shadowTree() const { return shadowTree_.get(); }
  int shadowRoot() const { return shadowRoot_; }
  // `MESHES\MISC` (the shadow, `shadows.3DO`); no source, no shadow.
  MiscMeshSource* miscMeshes = nullptr;
  // `PickObjectInBox` under a point: hit polygon normal and distance (`AlignObjectToGround`); without it, flat ground is
  // assumed under the feet.
  std::function<bool(float x, float y, float z, Vec3& normal, float& distance)> pickGround;
  // `g_bCharacterRenderActive` ("Display Shadow" option).
  bool displayShadows = true;
  const std::vector<Skin>& pshSkins() const { return psh_; }
  const std::vector<Skin>& fshSkins() const { return fsh_; }
  const std::vector<Skin>& slideSkins() const { return slide_; }
  const std::vector<Skin>& motorSkins() const { return motor_; }
  // List heads of a segment (T0) and a point (T1), -1: empty.
  int nodeHead(int node) const { return nodeHeads_[static_cast<size_t>(node)]; }
  int pointHead(int point) const { return pointHeads_[static_cast<size_t>(point)]; }
  int laneHead(int lane) const { return laneHeads_[static_cast<size_t>(lane)]; }
  size_t nodeCount() const { return nodeHeads_.size(); }
  size_t pointCount() const { return pointHeads_.size(); }
  size_t laneCount() const { return laneHeads_.size(); }


  // --- Camera object: the slider (`UpdateTrafficObject` states) ----------------------------------------------------------
  // Traffic object 0 is the vehicle the player calls from the Sneak screen and boards (`g_pCameraObject`). While called,
  // the camera follows it (mode 8); it survives area changes (`ReleasePasserControlScene` / `FreePersoControl` copy it to
  // `g_CameraSceneNode`, `CreatePasserObject(0)` takes it back).
  // The global camera descriptor (`CameraModeDescriptor_00930800`: fields the caller does not write keep their last value)
  // is `CharacterGlobals`' when the session wires it; its "character indices" for modes 8, 9 and 10 are traffic object
  // pointers in the original, `kObjectRef + index` here.
  TrafficCameraHost* camera = nullptr;
  CameraModeRequest* descriptor = nullptr;
  static constexpr int kSavedCamera = kTrafficCount;  // `g_pCameraObject` points at the static copy `g_CameraSceneNode`
  static constexpr int kObjectRef = 0x40000000;
  // The "record pointer" `SwitchSceneArea` returns for camera mode 10 (type 9 link, raw track point): `kShortKeyRef +
  // address id` of the destination shortkey.
  static constexpr int kShortKeyRef = 0x20000000;
  // `g_dwPlayerOnSpecialObject` (0x8f5e38): the player stands on a road object (name "X..." or "OP"); recomputed every
  // frame by `update`.
  bool onSpecialObject = false;
  // `g_nSceneAreaTransitionId` (0x6a17cc): the area picked in the Sneak screen (-1: none), loaded by state 6 on arrival
  // (`SwitchSceneArea`).
  int areaTransitionId = -1;
  // `g_flPasserPosX`, `g_flPlayerFollowY`, `g_flCameraFollowZ`: where the slider is put back when it leaves the scene (set
  // by `InitCameraFollow`).
  Vec3 followPosition = {};

  // `GetCameraObject` / `SetCameraObject`: -1 none, 0 to 39 a current traffic object, `kSavedCamera` the copy that survived
  // the previous area.
  int cameraObjectIndex() const { return cameraObject_; }
  // `ReadObjectWorldPosition` / `ReadObjectAimDirection` (0x438310 / 0x438390) on the "object" the camera keeps in
  // `persoIndex` (`kObjectRef + index`): the original's object is the slot itself, whose +0x24 is `Slot::visual` and +0x18
  // `Slot::direction`. False if `ref` designates none.
  bool objectPosition(int ref, Vec3& out) const;
  bool objectDirection(int ref, Vec3& out) const;
  bool hasCameraObject() const { return cameraObject_ != -1; }
  // `g_pCameraFollowObject`: traffic object the camera follows (-1: none), valid 90 frames; camera object states 1 to 7
  // renew it.
  int cameraFollowObject() const { return cameraFollow_; }
  void setCameraObject(int index) { cameraObject_ = index; }
  const TrafficObject* cameraObject() const;
  const Slot* cameraSlot() const;
  // Mutable camera object slot: manual driving (`SliderDrive`) writes the vehicle's position, matrix and direction.
  Slot* cameraSlotForDrive() { return cameraSlotMutable(); }
  // `SetObjectViewDistance(object, v)`: slot +0x34 (manual slider driving rewrites it after a crash).
  void setSlotWidth(int slot, float width) { slots_[static_cast<size_t>(slot)].width = width; }
  // `GetInstanceState` / `SetInstanceState` of the camera object (0 if none).
  int cameraState() const;
  void setCameraState(int state);
  // `MarkInstanceCameraFollow(object, v)`: slot bit `CameraMarked`. `SetSceneObjectInstanceActive`: bit `InstanceActive`.
  void markCameraFollow(bool on);
  void setInstanceActive(bool on);
  // `MarkObjectAsCameraTarget`: toggles between the vehicle model and the camera target model.
  void toggleCameraTarget();
  // `CallSliderToPosition` (0x452570): sends the slider (with the player, if already driving) to `target`. True if the
  // transition started.
  bool performSceneAreaTransition(const Vec3& target);
  // `StartSliderCall` (0x49d350, outside the menu): position of area `areaId` (-1: the player's), then
  // `performSceneAreaTransition`.
  bool startSceneAreaTransition(int areaId);
  // `SeatPlayerInSlider` (0x468fa0): the player is put in the slider (track 0x3D of its graph, PathMove state); the camera
  // object goes to state 5.
  void attachCameraToObject(Perso& player);
  // Slider branch of `ExecuteMdActionCommand` (0x46aec0): the player boards the waiting slider. True if boarded
  // (GotoMovement state, table 0x3C).
  bool boardSlider(Perso& player);
  // `FindNearbyPersoForInteraction` (0x452280), the `ExecuteMdActionCommand` branch after the slider (not shooting): the
  // passer stopped in phase 2 of its halt (flag 0x80) nearest the player, within 117 units, that the player faces and that
  // faces the player, becomes the target (`g_pInteractionTargetPerso`) and `talkZone` gets 0xD (man) or 0xE (woman). True
  // if a target is taken; false if there already is one or there are no passers.
  bool findNearbyPersoForInteraction(const Perso& player);
  // `ExecuteScenarCommand(AddZoneToScene, {0xD or 0xE, player slot})`: the `IAM\GLOBAL` scripts that make the passer talk
  // (`LoadTagDialog`).
  std::function<void(int zone)> talkZone;
  // `g_pInteractionTargetPerso` (0x53992c): index of the passer the player talks to (-1: none). Its halt does not run down
  // meanwhile.
  int interactionTarget() const { return interactionTarget_; }
  // `EnterSliderInterfaceMode` (0x46b7f0) without the screen: true when the camera object exists and waits for the player
  // (state 3, goes to 4), false with an error message otherwise.
  bool enterSlider();
  // `ExitSliderInterfaceMode` (0x46b890), the camera object part (after placing the player): state 5 -> 7, or 7 -> 5 -> 7.
  bool exitSliderCamera(Perso& player);
  // `UpdateObjectAnimation` (0x45c680), player states GotoMovement (`seated` false) and PathMove (true): the slider
  // instance takes bank `slf_112` (boarding) or `slf_113` (seated) as object class (`SetInstanceObjectClass`) at the
  // player's `time` (`BindInstanceAnimationTrack`); its local position is the object's plus the bank's root displacement
  // between 0 and `time`, minus 33.149605 in Y.
  void animateCameraObject(bool seated, float time);
  const std::string& lastCameraError() const { return cameraError_; }

  // --- Update ----------------------------------------------------------------------------------------------------------
  // `UpdatePersoList` (0x454bb0): one frame of passers (`UpdateCharacterMove`, `FollowPathStep`, halts) and traffic
  // (`UpdatePlayerState`, state 0). Runs before the character update (`RenderGameFrame`: `UpdateProjectiles`,
  // `UpdatePersoList`, `UpdateAllCharacters`).
  void update(float dt);
  // `ExecuteScenarCommand(AddZoneToScene, event)`: 0xF (man) or 0x10 (woman) when a passer pushes the player, 0x11 for a
  // vehicle.
  std::function<void(int eventId)> addZone;
  // Traffic sound: `trafficSoundLoaded` at the end of `LoadPersoControlBanks` (the `sliderm01.wav` buffer),
  // `trafficSound` after a traffic object moves (states 0, 2 and 6: `UpdateTrafficMotorSound`), `freeVoice` when traffic
  // is freed (`ReleaseTrafficScene`, `FreePersoControl`).
  float frameDelta() const { return dt_; }  // `_DAT_0053831c`
  std::function<void()> trafficSoundLoaded;
  std::function<void(TrafficObject& object, const Slot& slot, int index)> trafficSound;
  std::function<void(int voice)> freeVoice;
  // `PlayFootstepSounds(passer animation, [time before, time after), object position)` at the end of each passer's update
  // (time before is 1 if the animation looped).
  std::function<void(const formats::AniAnimation* animation, float from, float to, const Vec3& position)> footsteps;
  const std::vector<Pending>& pending() const { return pool_; }
  // `ExecuteScenarCommand(ResolveObjectPersoSlot, {class})` (`SceneSlots::resolveObjectPersoSlot`): without it, the
  // controlled character stays -1.
  std::function<int(int classId)> resolveObjectPersoSlot;
  // `GetControlledPersoIndex` (0x457030, `g_nControlledPersoIndex` 0x4c8898): slot of the class-1 character (the male
  // passer class) in loaded areas, resolved when an area with passers loads its crowd; -1 initially and when passers are
  // freed. Dialogue and speech use it for character -1.
  int controlledPersoIndex() const { return controlledPersoIndex_; }
  // Coverage probe: called with the original address on entry of each movement function.
  std::function<void(uint32_t address)> probe;
  // List inconsistencies met (the original would corrupt its memory).
  size_t listFaults = 0;
  // `g_pPersoCollisionRecord`: the passer that just pushed the player (-1: none), valid 90 frames.
  int collisionRecord() const { return collisionRecord_; }

  // Collision body of a slot (id `kInstanceBase + index`): radius, matrix and contact sphere model (`ResolveCapsuleCollision`).
  bool body(int id, CollisionEntries::Body& out) const;

 private:
  // `LoadPersoControlBanks` (0x453450).
  bool loadPersoControlBanks(const std::string& path, uint32_t areaId, const formats::Area& area);
  // `SpawnPasser` (0x453ed0, factory of `BuildPathObjects`): passer index, -1 to stop.
  int spawnPasser(int index);
  // `CreatePasserObject` (0x4544b0).
  int createTrafficObject(int index);
  // `BuildPathObjects` (0x453b40).
  void buildPathObjects(int count, int firstNode, int spacing, const std::function<int(int)>& factory, int kind);
  // `InitializePasserControlScene` (0x4543f0).
  void initializeTrafficScene();
  // `ReleasePasserControlScene` (0x4541e0) and freeing `g_pPersoBankAlloc`.
  void releaseTraffic();
  void releasePassers();
  // `LoadPerso3DObject` (0x4539b0).
  std::vector<Skin> loadSkins(const std::vector<std::string>& names, uint32_t mask, int chainStart, const float* thresholds, uint32_t nodeFlags = 0);
  // A passer's shadow (`UpdateCrowd` 0x454BB0, then `AlignObjectToGround` 0x467F50).
  void updateShadow(Passer& p, Slot& s);
  void alignShadow(Passer& p, const Skin& skin, int model);
  // `ComputePersoBoundingRadius` (0x453d80).
  float boundingRadius(const Passer& p) const;
  int allocateSlot();
  int rand(uint32_t caller);


  // --- Camera states (traffic_camera.cpp) ------------------------------------------------------------------------------
  // `UpdateTrafficObject` (0x456530): the state machine (states 1 to 7: camera object); states 0, 2 and 6 end with
  // `updateTrafficMovement`.
  void updateTrafficObject(int index);
  // `UpdateTrafficMovement` (0x456c70).
  void updateTrafficMovement(int index);
  // `PlaceSliderOnPathNode` (0x452cc0): puts the camera object on segment `node` (swapping with the car there, or removing
  // it from its list and pushing it at the segment's head).
  void placeCameraObject(int object, int node, int point);
  // Copy to / from `g_CameraSceneNode` (`ReleasePasserControlScene`, `FreePersoControl`, `CreatePasserObject`).
  void saveCameraObject();
  int restoreCameraObject(int index, int slotIndex);
  TrafficObject* cameraTraffic();
  Slot* cameraSlotMutable();
  CameraModeRequest& desc() { return descriptor ? *descriptor : ownDescriptor_; }
  TrafficCameraHost& host() { return camera ? *camera : defaultCamera_; }
  const formats::AnimBank* cameraAnimationBank();
  const formats::AnimBank* persoAnimationBank();
  void cameraFail(std::string message) { cameraError_ = std::move(message); }

  // --- Movement (passer_moves.cpp) -------------------------------------------------------------------------------------
  struct Segment {  // the 7-float buffer of the path helpers: position, direction, distance left
    Vec3 position = {};
    Vec3 direction = {};
    float remaining = 0;
  };
  void followPathStep(Slot& s);
  void updateCharacterMove(Passer& p);
  void updateJumpPhysics(Passer& p);
  bool accumulatePathNodePosition(Vec3& position, int node, int pointIndex) const;
  int computeNextPathNodeHeading(Segment& out, int node, int pointIndex);
  void computePathDirection(Segment& out, int node, int pointIndex, int lane) const;
  int advanceMoveSegment(Slot& s, int node, uint32_t flags, int pointIndex);
  bool updateBankRefCounts(int lane, int dec, int inc);
  bool checkPositionProximity(Slot& s, const Vec3& position, int other);
  bool checkObjectProximity(Slot& s, const Vec3& position, int head);
  bool checkPathNodeCollisionProximity(Slot& s, const Vec3& position, int node, int mode);
  int computeTurnRate(Slot& s, const Vec3& vector, float distance, const float (&thresholds)[2]);
  void playAnimation(Passer& p, const formats::AniAnimation* animation);
  bool advanceAnimationFrame(Passer& p, Slot& s, Vec3& motion);
  void changeAnimation(Passer& p, Pending& pending);
  // `UpdateTargetAnimation` (0x4563a0).
  void updateTargetAnimation();
  // Root displacement of the passer's animation between two frames (`BindInstanceAnimationTrack`: first track with
  // position keys, oriented by the slot matrix).
  Vec3 animationMotion(const Slot& s, float lo, float hi) const;
  // List heads: 0 node, 1 point, 2 lane.
  int& head(int kind, int index);
  void removeFromList(int& head, int node);
  void pushFront(int& head, int node);
  void setEntryPosition(const Slot& s);
  void fail(std::string message) { errors_.push_back(std::move(message)); }

  const GameFiles& files_;
  PersoModelSource& models_;
  CollisionEntries& collisions_;
  std::optional<formats::AniFile> ani_;

  std::optional<formats::OptFile> file_;
  std::vector<int> nodeHeads_, pointHeads_, laneHeads_;  // list heads of T0, T1 and T3 (list nodes)
  std::vector<int> refCounts_;               // T5 reference counts (byte +3)
  std::vector<int> eventIds_;                // T2 event ids (0: consumed)
  float dt_ = 0;                             // `_DAT_0053831c`: frame duration
  int collisionRecord_ = -1;
  float collisionTimer_ = 0;                 // `_DAT_00538318`
  int cameraFollow_ = -1;                    // `g_pCameraFollowObject`: the traffic object that pushed the player
  float cameraFollowTimer_ = 0;              // `_DAT_00536c28`
  std::vector<Slot> slots_;                  // empty: nothing loaded
  std::vector<ListNode> nodes_;
  std::vector<Passer> passers_;
  std::array<TrafficObject, kTrafficCount> traffic_{};
  std::vector<Pending> pool_;
  // The camera object (see above) and the state machine's globals.
  struct SavedCamera {  // `g_CameraSceneNode` (the traffic object) and `DAT_00537748` (its slot)
    TrafficObject traffic;
    Slot slot;
    Skin skin;
  };
  const Slot* slotOfObjectRef(int ref) const;
  int cameraObject_ = -1;
  std::optional<SavedCamera> saved_;
  float cameraTimer_ = 0;                 // `_DAT_008f5e90`: 600-frame wait in state 1
  Vec3 reference_ = {};                   // `_DAT_008f5e74`: path point nearest the target (`ComputeClosestPointOnSegment`)
  Vec3 target_ = {};                      // `_DAT_008f5e80`: transition target
  CameraModeRequest ownDescriptor_;
  TrafficCameraHost defaultCamera_;
  std::optional<formats::AnimBank> cameraBank_;  // `g_pCameraAnimationBank`: `anims\slf_113.3da`
  bool cameraBankTried_ = false;
  std::optional<formats::AnimBank> persoBank_;  // `g_pPersoAnimationBank`: `anims\slf_112.3da`
  bool persoBankTried_ = false;
  std::string cameraError_;
  bool trafficBuilt_ = false;
  std::vector<Skin> psh_, fsh_, slide_, motor_;
  std::shared_ptr<SceneNodeTree> shadowTree_;  // `g_pShadowScene`: `shadows.3DO`, scale 0.07
  int shadowRoot_ = -1;
  uint32_t attachCounter_ = 0;  // attach rank of the next instance
  uint32_t nameIndex_ = 0, altNameIndex_ = 0;
  int controlledPersoIndex_ = -1;  // `g_nControlledPersoIndex`
  int interactionTarget_ = -1;     // `g_pInteractionTargetPerso`
  std::vector<std::string> errors_;
};

}  // namespace omikron::game
