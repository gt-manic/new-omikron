#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>

#include "formats/animation.h"
#include "formats/camera_record.h"
#include "game/character_host.h"

namespace omikron::game {

// The game camera: four `CameraObject`s (two alternating on each mode change, one for transition blending, one for saving), the mode
// descriptor and the transition state. Covers `SetCameraMode` (0x414bf0), `UpdateCameraByMode` (0x414520), `UpdateCameraObject`
// (0x417cf0) and `UpdateCameraAudioSwitch` (0x4187b0). Parts not ported are counted in `CameraSystem::unsupported()`.

using CameraVec3 = formats::Vec3;

// `CameraFlags` (`CameraObject + 0x164`).
enum CameraFlag : uint32_t {
  kCameraForceSnap = 0x1,
  kCameraSuspendUpdate = 0x2,
  kCameraEnableCollision = 0x4,
  kCameraCollisionPushOut = 0x8,
  kCameraResolveHeightTrace = 0x10,
  kCameraPositionBindingDirty = 0x20,
  kCameraRotationBindingDirty = 0x40,
  kCameraMouseLookActive = 0x80,
  kCameraClampPivotMinHeight = 0x100,
  kCameraDampPivot = 0x200,
  kCameraDampAimPoint = 0x400,
  kCameraEnableAudioSwitch = 0x800,
  kCameraIgnoreCollision = 0x1000,
  kCameraRequestSaveThumbnail = 0x2000,
  kCameraEnableIdleSway = 0x4000,
  kCameraFirstPersonRecenterArmed = 0x8000,
};

// `CameraMode`: the modes the engine names.
enum CameraModeId : int {
  kCameraDefaultFollow = 0,
  kCameraMouseLook = 3,
  kCameraCharacterAction = 4,
  kCameraFollowTarget = 8,
  kCameraAimAtTarget = 9,
  kCameraSceneAreaSwitch = 10,
  kCameraCustomState = 0xC,
  kCameraPlacedSceneCamera = 0xD,
  kCameraDuelFight = 0xE,
  kCameraHoldCurrent = 0x10,
  kCameraAttachToPlayer = 0x11,
  kCameraJumpAirborne = 0x12,
  kCameraHardFallLanding = 0x13,
  kCameraScriptedPaletteReset = 0x14,
  kCameraDuelState = 0x15,
};

// `CameraObject` (0x168 bytes): the original layout, so a memory dump of the original compares byte for byte.
struct CameraObject {
  int32_t id = 0;                                  // +0x00: 1 and 2 alternate, 3 = blend object, 4 = save object
  uint32_t appliedState = 0;                       // +0x04: address of the state applied in mode 0xC (script camera state, 0x4e6c40)
  int32_t field08 = -1;                            // +0x08: tag of the applied state
  int32_t mode = -1;                               // +0x0C: `CameraMode`
  int32_t field10 = -1;                            // +0x10: camera scene slot (-1: none)
  CameraVec3 pivotTarget = {0, 0, 0};              // +0x14: target camera position
  CameraVec3 aimTarget = {0, 0, 0};                // +0x20: target aim point
  float roll = 0;                                  // +0x2C
  float fov = 0;                                   // +0x30
  CameraVec3 pivot = {0, 0, 0};                    // +0x34
  CameraVec3 aimPoint = {0, 0, 0};                 // +0x40
  CameraVec3 smoothedAngles = {0, 0, 0};          // +0x4C: smoothed angles of the position-bound object, degrees
  int32_t aimBindMode = -1;                        // +0x58
  int32_t persoIndex = -1;                         // +0x5C
  int32_t field60 = -1;                            // +0x60
  CameraVec3 field64 = {0, 0, 0};                  // +0x64
  CameraVec3 aimOffset0 = {0, 0, 0};               // +0x70
  CameraVec3 savedPosition = {0, 0, 0};            // +0x7C: aim relative to the bound object (aim binding)
  int32_t aimSmoothing = 0;                        // +0x88
  int32_t pivotBindMode = -1;                      // +0x8C
  int32_t persoIndex2 = -1;                        // +0x90
  int32_t field94 = -1;                            // +0x94
  CameraVec3 aimOffset1 = {0, 0, 0};               // +0x98
  CameraVec3 aimOffset2 = {0, 0, 0};               // +0xA4
  CameraVec3 facingDirection = {0, 0, 0};          // +0xB0: position relative to the bound object (position binding)
  int32_t pivotSmoothing = 0;                      // +0xBC
  int32_t angleSmoothing = 0;                      // +0xC0
  float shakeDuration = 0;                         // +0xC4
  float shakeElapsed = 0;                          // +0xC8
  float shakeAmplitude = 0;                        // +0xCC
  int32_t collisionMode = 0;                       // +0xD0: start of the 0x25 words `SetCameraMode` clears
  CameraVec3 collisionPrev = {0, 0, 0};            // +0xD4
  CameraVec3 saved0 = {0, 0, 0};                   // +0xE0
  CameraVec3 saved1 = {0, 0, 0};                   // +0xEC
  CameraVec3 savedFacing = {0, 0, 0};              // +0xF8
  CameraVec3 savedAim = {0, 0, 0};                 // +0x104
  CameraVec3 angleDelta = {0, 0, 0};               // +0x110: smoothed-angle change this frame, in [-180, 180]
  float maxDistance = 0;                           // +0x11C
  int32_t collisionResult = 0;                     // +0x120
  int32_t savedPivotSmoothing = 0;                 // +0x124
  int32_t savedAimSmoothing = 0;                   // +0x128
  float collisionPushScale = 0;                    // +0x12C
  float followBlendUpper = 0;                      // +0x130
  float followBlendLower = 0;                      // +0x134
  float followPivotYOffset = 0;                    // +0x138
  float followAimYOffset = 0;                      // +0x13C
  float followRecoveryDistance = 0;                // +0x140
  float followVerticalRecoveryDistance = 0;        // +0x144
  float followCollisionDistance = 0;               // +0x148
  float followTraceDistance = 0;                   // +0x14C
  float followTargetY = 0;                         // +0x150
  float followResolvedY = 0;                       // +0x154
  float followPrevResolvedY = 0;                   // +0x158
  float minHeight = 0;                             // +0x15C
  int32_t heightTraceActive = 0;                   // +0x160: `ResolveCameraHeightTrace` tracking active
  uint32_t flags = 0;                              // +0x164: `CameraFlags`
};
static_assert(sizeof(CameraObject) == 0x168);
static_assert(offsetof(CameraObject, collisionMode) == 0xD0);
static_assert(offsetof(CameraObject, flags) == 0x164);
static_assert(offsetof(CameraObject, facingDirection) == 0xB0);
static_assert(offsetof(CameraObject, followTargetY) == 0x150);

// The 0x30-byte camera state `ApplyCameraState` (0x4146c0) applies: entries of the 22-mode table (0x4c20c8) and the one script
// opcodes fill from a scene camera record (0x4e6c40).
struct CameraState {
  int32_t field08 = -1;                // +0x00: tag (the record's tag id, -1 for the table)
  CameraVec3 position = {0, 0, 0};     // +0x04
  CameraVec3 target = {0, 0, 0};       // +0x10
  float roll = 0;                      // +0x1C: degrees, normalized to [-180, 180] when applied
  float fov = 0;                       // +0x20: degrees
  int16_t mode = 0;                    // +0x24
  int16_t pivotBindMode = -1;          // +0x26: position binding
  int16_t aimBindMode = -1;            // +0x28: aim binding
  int16_t aimSmoothing = 0;            // +0x2A
  int16_t positionSmoothing = 0;       // +0x2C
  int16_t angleSmoothing = 0;          // +0x2E
};
static_assert(sizeof(CameraState) == 0x30);

// `SetTagCameraEntity` (0x404940), `WaitTagCameraEntity`, `SetTagCameraSceneWait`: a scene record copied into the script camera state.
CameraState cameraStateFromRecord(const formats::CameraRecord& record);
// The predefined mode table (0x4c20c8, stride 0x30); nullptr for `mode` outside 0 to 0x15.
const CameraState* predefinedCameraState(int mode);

// `CameraTransitionState_004e7b28` (0x48 bytes).
struct CameraTransition {
  int32_t active = 0;
  int32_t updateSourceCamera = 0;
  float duration = 0;
  float elapsed = 0;
  float blendFactor = 0;
  float easingRate = 0;
  float cameraDistance = 0;
  float blendMoveDistance = 0;
  int32_t easingMode = -1;
  int32_t endCommand = -1;
  float midThreshold = 0;
  float coeffLowerConst = 0, coeffLowerLinear = 0, coeffLowerQuad = 0;
  float coeffUpperConst = 0, coeffUpperLinear = 0, coeffUpperQuad = 0;
};

// A character as the camera reads it (`GetPersoByIndex`, `g_pPlayerPerso`).
struct CameraPerso {
  bool valid = false;
  CameraVec3 position = {0, 0, 0};  // +0xF4
  CameraVec3 rotation = {0, 0, 0};  // +0x1A0 pitch, +0x1A4 heading, +0x1A8 roll, degrees
  float boundMax = 0;               // +0x114
  float yaw = 0;                    // +0x1A4
  int state = 0;                    // +0x194 (`PersoState`)
  bool hasHead = false;             // +0x10: the head node exists
  CameraVec3 rootPosition = {0, 0, 0};  // world position of the model root node (`**(Perso + 8) + 0x24`), modes 4 and 5
  CameraVec3 target = {0, 0, 0};        // +0x1B0 to +0x1B8, read by type-1 binding (`BindCameraToPersoWorldPosition`)
};

// Character model nodes as camera bindings of types 1 to 3 read them, after `ApplyToObjectChildren` on the root node (`Perso + 8`).
struct CameraPersoNodes {
  bool valid = false;                       // the character has a root node
  CameraVec3 headRenderPosition = {0, 0, 0};  // head node (`Perso + 0x10`): position after child kinematics (+0x2C)
  CameraVec3 headObjectPosition = {0, 0, 0};  // ... and its object position (`**(Perso + 0x10) + 0x24`)
  float rootHeading = 0;                    // degrees: `atan2(Z, X) x 180 / pi + 90` of (0, 0, -1) by its world matrix (+0x5C)
};

// The camera placed by a scene camera montage (`g_pSceneActiveCamera`, mode 0xD).
struct CameraSceneState {
  CameraVec3 position = {};
  CameraVec3 target = {};
  float roll = 0;
  float fov = 0;
};

// What the camera asks of the rest of the engine.
class CameraHost {
 public:
  virtual ~CameraHost() = default;
  // `g_pSceneActiveCamera`: the montage camera playing in the active scene. False: none (mode 0xD keeps its position).
  virtual bool sceneCamera(CameraSceneState& /*state*/) { return false; }
  virtual CameraPerso perso(int /*index*/) { return {}; }  // `GetPersoByIndex`
  virtual CameraPerso player() { return {}; }              // `g_pPlayerPerso`
  virtual CameraPersoNodes persoNodes(int /*index*/) { return {}; }  // `ApplyToObjectChildren(Perso + 8)`, then head and root reads
  // `GetSceneRecordAt` (0x41cff0): scene object position (`**(record + 4) + 0x24`) and angles in degrees (record + 0x50).
  // Deviation: false when out of the 48-record table or without a node; the original dereferences null.
  virtual bool sceneObject(int /*index*/, CameraVec3& /*position*/, CameraVec3& /*rotation*/) { return false; }
  virtual int activeSceneIndex() { return -1; }            // `GetActiveSceneIndex`
  virtual bool sceneEntryActive(int /*index*/) { return false; }  // `IsSceneEntryActiveByIndex`: entry is in the chain (state 2)
  // `PickObjectInBox(-1, x, y, z, ...)`: the object below the point. False when nothing is hit (outputs unchanged).
  virtual bool pickBelow(const CameraVec3& /*point*/, float& /*distance*/, bool& /*liquid*/) { return false; }
  // `IntersectSegmentObjects(from, to, ...)`: first hit point and whether the object is liquid (0x20000000). False: no hit.
  virtual bool intersectSegment(const CameraVec3& /*from*/, const CameraVec3& /*to*/, CameraVec3& /*hit*/, bool& /*liquid*/) { return false; }
  bool segmentBlocked(const CameraVec3& from, const CameraVec3& to) {
    CameraVec3 hit;
    bool liquid = false;
    return intersectSegment(from, to, hit, liquid);
  }
  // `ArmThumbnailRefresh` (0x433320), on camera flag 0x2000 set by mode 0x14: the next world frame becomes the save thumbnail.
  // Its other callers (`PublishCameraState`, `CameraAudioSwitchAndPublish`) are not ported.
  virtual void armThumbnailRefresh() {}
  // `ExecuteScenarCommand(CompleteCameraWait, slot)`: the pool tag context waiting on the transition resumes.
  virtual void completeCameraWait(int /*poolSlot*/) {}
  // `ApplyObjectRenderFlags` / `ClearObjectRenderFlags(player node, 0x100, 8)`: node flag 0x08000000 (animated colors) on the player model.
  virtual void setPlayerUnderwater(bool /*underwater*/) {}
  // Object pointers kept in `persoIndex` / `persoIndex2` by modes 8, 9, 10 and binding types 5 and 9 (slider, traffic, track points):
  // `ReadObjectWorldPosition` (0x438310) / `ReadObjectAimDirection` (0x438390), false without a node; raw type-9 track point
  // (integer position, degrees).
  virtual bool objectWorldPosition(int /*ref*/, CameraVec3& /*position*/) { return false; }
  virtual bool objectAimDirection(int /*ref*/, CameraVec3& /*direction*/) { return false; }
  virtual bool rawTrackPoint(int /*ref*/, CameraVec3& /*position*/, int16_t& /*angle*/) { return false; }
  // `g_pDuelPersoA` and `g_pDuelPersoB` both set: a fight is on.
  virtual bool duelActive() { return false; }
  // `UpdateDuelCameraRig` (0x446500): duel rig position and target; it also affects the simulation (a fighter's fall). False: no rig.
  virtual bool updateDuelCameraRig(CameraVec3& /*position*/, CameraVec3& /*target*/) { return false; }
};

class CameraSystem {
 public:
  explicit CameraSystem(CameraHost& host) : host_(host) {
    for (CameraObject& c : objects_) c.field10 = 0;  // the original's uninitialized memory
    initialize();
  }

  // `InitializeCameraSystem` (0x413970).
  void initialize();

  // `SetCameraMode(request.mode, &CameraModeDescriptor_00930800)` (0x414bf0). The caller owns the descriptor and resets it afterwards.
  void setCameraMode(const CameraModeRequest& request);
  // `SetCameraFlag(g_pCurrentCamera, flag, value)` (0x4137d0).
  void setFlag(uint32_t flag, bool value) {
    if (value)
      current().flags |= flag;
    else
      current().flags &= ~flag;
  }
  // The part of `RenderGameFrame` feeding the underwater sway: `SetEnvironmentMapCenter(g_flEnvMapCenterU, ...)` (read next frame),
  // then `g_flEnvMapCenterU += dt x 0.0004` (back to 1.0 past 1.0). Call after `updateAudioSwitch`.
  void advanceEnvironmentMap(float dt);
  // `UpdateCameraAudioSwitch` (0x4187b0), once per frame (`dt`: `g_flFrameDeltaTime`).
  void updateAudioSwitch(float dt);

  // `StartCameraShakeEffect(g_pCurrentCamera, duration, amplitude)` (0x414db0): `duration` in frames, amplitude to inches (x 0.39370078).
  void startShake(float duration, int amplitude);
  // `g_pCurrentCamera` and `g_pActiveCameraObject` (null before the first mode change).
  CameraObject& current() { return objects_[currentIndex_]; }
  const CameraObject& current() const { return objects_[currentIndex_]; }
  const CameraObject* active() const { return activeIndex_ < 0 ? nullptr : &objects_[static_cast<size_t>(activeIndex_)]; }
  const CameraObject& blend() const { return objects_[2]; }
  const CameraTransition& transition() const { return transition_; }
  // `g_adwGameCameraState`: the state published to rendering (`CopyCameraState`: pivotTarget, aimTarget, roll, fov).
  struct Published {
    CameraVec3 position = {0, 0, 0}, target = {0, 0, 0};
    float roll = 0, fov = 0;
  };
  const Published& published() const { return published_; }
  float waterSurfaceY() const { return waterSurfaceY_; }
  int audioSwitchState() const { return audioSwitchState_; }

  // Parts of the original this module does not port, counted by name.
  const std::map<std::string, int>& unsupported() const { return unsupported_; }

 private:
  void applyCameraState(CameraObject& camera, const CameraState& state);
  bool checkCameraStateChanged(int& mode, const CameraModeRequest& request) const;
  void initializeTransition(const CameraModeRequest& request);
  bool canTransitionProceed(const CameraModeRequest& request);
  void updateCameraByMode(CameraObject& camera);
  void updateObject(CameraObject& camera, float dt);
  bool updateBinding(CameraObject& camera, int side);
  void bindToObject(CameraObject& camera, int side);
  void resolveAimPoint(CameraObject& camera);
  void resolvePivot(CameraObject& camera);
  void applyShake(CameraObject& camera, float dt);
  double frameDt_ = 1.0;  // `g_flFrameDeltaTime` copy at 0x4c30dc (0 when paused), for the exponential approaches
  void applyIdleSway(CameraObject& camera);
  void computeAimAngleToTarget(CameraObject& camera);
  void bindToPersoWorldPosition(CameraObject& camera, int side);    // type 1
  void bindToPersoChildOffsetPosition(CameraObject& camera, int side);  // type 2
  void bindToPersoChildMatrixPosition(CameraObject& camera, int side);  // type 3
  void bindToSceneEntity(CameraObject& camera, int side);  // type 4
  void bindToObjectAndAngle(CameraObject& camera, int side);
  void bindBetweenObjects(CameraObject& camera, int side);
  void bindToRawTrack(CameraObject& camera, int side);
  void computeEasingCoefficients(float dt);
  float evaluateEasing();
  void blendTransforms();
  void resolveHeightTrace(CameraObject& camera);
  void traceLine(CameraObject& camera);
  void pushOutOfCollision(CameraObject& camera);
  void updateCollision(CameraObject& camera);
  void blendToDefault(CameraObject& camera);
  float blendFactor(const CameraObject& camera) const;
  int collisionSmoothing(const CameraObject& camera) const;
  void configureDefaultFollow(CameraObject& camera);
  void configurePersoSpecialState(CameraObject& camera, bool duelState = false);
  void computeTwoPersoDistanceScale(CameraObject& camera);
  void flipFacingDirection(CameraObject& camera);
  void swapSavedTransform(CameraObject& camera, bool save);
  void resetTransition();
  void unsupported(const char* name) { ++unsupported_[name]; }

  CameraHost& host_;
  std::array<CameraObject, 4> objects_;
  int currentIndex_ = 0;
  int activeIndex_ = -1;
  CameraTransition transition_;
  Published published_;
  float waterSurfaceY_ = 0;
  float envMapU_ = 0;            // `g_flEnvMapCenterU` (0x4e9750)
  float envMapCenterRead_ = 0;   // 0x907304: the value `SetEnvironmentMapCenter` stored last frame
  int audioSwitchState_ = 0;
  bool stateChangePending_ = false;  // `g_nCameraStateChangePending`: only initialization writes it
  std::map<std::string, int> unsupported_;
};

}  // namespace omikron::game
