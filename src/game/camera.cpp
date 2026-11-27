#include "game/camera.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "core/orig_addr.h"
#include "game/animation_math.h"
#include "game/collision_math.h"

namespace omikron::game {

namespace {

float f(double v) { return static_cast<float>(v); }
float bits(uint32_t v) { return std::bit_cast<float>(v); }

constexpr int kPersoStateDuelAI = 2, kPersoStateKnockedDown = 11, kPersoStateFalling = 13, kPersoStateSwimming = 14;
constexpr int kCameraModeCount = 0x16;

// The 22 predefined modes (0x4c20c8, stride 0x30): tag, position, target, roll, fov, then the six `short`s. Only `SetCameraMode` reads it.
constexpr uint32_t kModeTable[kCameraModeCount][12] = {
    {0xFFFFFFFF, 0x00000000, 0x00000000, 0xC2EC3871, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x42960000, 0x00000000, 0x00030000, 0x00080008},
    {0xFFFFFFFF, 0x41C3468D, 0x41EC3871, 0xC0972E5D, 0x00000000, 0x40972E5D, 0x419D7AF6, 0x00000000, 0x42960000, 0x00000001, 0x00000000, 0x00000000},
    {0xFFFFFFFF, 0x00000000, 0x00000000, 0xC21D7AF6, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x42960000, 0x00010002, 0x00000001, 0x00100008},
    {0xFFFFFFFF, 0x00000000, 0x40A00000, 0x40DC78F2, 0x00000000, 0x407BF7F0, 0x421D7AF6, 0x00000000, 0x42960000, 0x00010003, 0x00040001, 0x00000000},
    {0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x4444D9B3, 0x00000000, 0x42960000, 0x00000004, 0x00000000, 0x00000000},
    {0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x42960000, 0x00000005, 0x00000000, 0x00000000},
    {0xFFFFFFFF, 0x00000000, 0x421D7AF6, 0xC2C4D9B3, 0x00000000, 0x411D7AF6, 0x00000000, 0x00000000, 0x42960000, 0x00000006, 0x00030000, 0x00080010},
    {0xFFFFFFFF, 0x00000000, 0xC2C4D9B3, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x42960000, 0x00000007, 0x00030000, 0x00080010},
    {0xFFFFFFFF, 0x00000000, 0x42EC3871, 0xC389CB97, 0x00000000, 0x429D7AF6, 0x00000000, 0x00000000, 0x42960000, 0x00050008, 0x00000005, 0x00080008},
    {0xFFFFFFFF, 0x431D7AF6, 0x426C3871, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x42960000, 0x00050009, 0x00000005, 0x00000000},
    {0xFFFFFFFF, 0xC39D7AF6, 0x431D7AF6, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x42960000, 0x0005000A, 0x00000009, 0x00100008},
    {0xFFFFFFFF, 0x00000000, 0x00000000, 0xC344D9B3, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x42960000, 0x0004000B, 0x00000004, 0x00000000},
    {0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0xFFFF000C, 0x0000FFFF, 0x00000000},
    {0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0xFFFF000D, 0x0000FFFF, 0x00000000},
    {0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x0008000E, 0x00000008, 0x00000000},
    {0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0xFFFF000F, 0x0000FFFF, 0x00000000},
    {0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0xFFFF0010, 0x0000FFFF, 0x00000000},
    {0xFFFFFFFF, 0xC21D7AF6, 0x429D7AF6, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x42960000, 0x00000011, 0x00050000, 0x00000000},
    {0xFFFFFFFF, 0x00000000, 0x42EC3871, 0xC07BF7F0, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x42960000, 0x00000012, 0x00030000, 0x00080008},
    {0xFFFFFFFF, 0x00000000, 0x42EC3871, 0xC07BF7F0, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x42960000, 0x00000013, 0x00030000, 0x00080008},
    {0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x42960000, 0xFFFF0014, 0x0000FFFF, 0x00000000},
    {0xFFFFFFFF, 0x00000000, 0x429D7AF6, 0xC19D7AF6, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x42960000, 0x00000015, 0x00000000, 0x00000000},
};

// Float constants of the original (0x4bc0e0 and following).
const float kLowerFollowFactor = bits(0xbf333333);   // 0x4bc0e4: -0.7
const float kFollowHeadFactor = bits(0x3f333333);    // 0x4bc0f0: 0.7
const float kGroundProbeDepth = bits(0x42c4d9b3);    // 0x4bc0e8: 98.42519
const float kWaterLowering = bits(0xc19d7af6);       // 0x4bc0ec: -19.68504

// The 0x25 words cleared by `SetCameraMode`, `UpdateCameraByMode`, `InitializeCameraObjectDefaults` (`nCollisionMode` to `flags`, excluded).
void clearCollisionWords(CameraObject& c) {
  static_assert(offsetof(CameraObject, flags) - offsetof(CameraObject, collisionMode) == 0x25 * 4);
  std::memset(reinterpret_cast<unsigned char*>(&c) + offsetof(CameraObject, collisionMode), 0, 0x25 * 4);
}

}  // namespace

namespace {

using V = CameraVec3;
V sub(const V& a, const V& b) { return {f(static_cast<double>(a[0]) - b[0]), f(static_cast<double>(a[1]) - b[1]), f(static_cast<double>(a[2]) - b[2])}; }
V add(const V& a, const V& b) { return {f(static_cast<double>(a[0]) + b[0]), f(static_cast<double>(a[1]) + b[1]), f(static_cast<double>(a[2]) + b[2])}; }
V scale(const V& a, float s) { return {f(static_cast<double>(a[0]) * s), f(static_cast<double>(a[1]) * s), f(static_cast<double>(a[2]) * s)}; }
// Length as the original computes it: x2 + z2 + y2 in extended precision.
double lengthOf(const V& v) { return std::sqrt(static_cast<double>(v[0]) * v[0] + static_cast<double>(v[2]) * v[2] + static_cast<double>(v[1]) * v[1]); }
// `(v x num) / den` per component, stored as float.
V scaleDiv(const V& v, float num, float den) { return {f(static_cast<double>(v[0]) * num / den), f(static_cast<double>(num) * v[1] / den), f(static_cast<double>(num) * v[2] / den)}; }
constexpr double kRadians = 0.017453292519943295;
Mat3 rotationOf(const V& degrees) { return buildRotationMatrix(f(degrees[0] * kRadians), f(degrees[1] * kRadians), f(degrees[2] * kRadians)); }

}  // namespace

const CameraState* predefinedCameraState(int mode) {
  static const std::array<CameraState, kCameraModeCount> states = [] {
    std::array<CameraState, kCameraModeCount> a;
    for (int i = 0; i < kCameraModeCount; ++i) std::memcpy(&a[static_cast<size_t>(i)], kModeTable[i], sizeof(CameraState));
    return a;
  }();
  return mode >= 0 && mode < kCameraModeCount ? &states[static_cast<size_t>(mode)] : nullptr;
}

// Shared by the three opcodes (also 0x404af0, 0x405630): integer position, target, roll and fov converted to floats.
CameraState cameraStateFromRecord(const formats::CameraRecord& r) {
  ORIG_ADDR(0x00404940);  // SetTagCameraEntity
  CameraState s;
  s.field08 = r.tag;
  for (int a = 0; a < 3; ++a) {
    s.position[static_cast<size_t>(a)] = static_cast<float>(r.position[a]);
    s.target[static_cast<size_t>(a)] = static_cast<float>(r.target[a]);
  }
  s.roll = static_cast<float>(r.roll);
  s.fov = static_cast<float>(r.fov);
  s.mode = static_cast<int16_t>(r.mode);
  s.pivotBindMode = r.pivotBindMode;
  s.aimBindMode = r.aimBindMode;
  s.aimSmoothing = r.aimSmoothing;
  s.positionSmoothing = r.positionSmoothing;
  s.angleSmoothing = r.angleSmoothing;
  return s;
}

// Includes `InitializeCameraObjectDefaults` (0x413ac0). Trap: it does NOT write the scene slot (`field10`), smoothed angles or shake,
// and `InitializeCameraSystem` keeps the active object, water surface, audio state and published state.
void CameraSystem::initialize() {
  ORIG_ADDR(0x00413970);  // InitializeCameraSystem
  for (size_t i = 0; i < objects_.size(); ++i) {
    CameraObject& c = objects_[i];
    c.id = static_cast<int32_t>(i) + 1;
    c.pivotTarget = c.aimTarget = c.pivot = c.aimPoint = c.field64 = c.savedPosition = c.facingDirection = {0, 0, 0};
    c.aimOffset0 = c.aimOffset1 = c.aimOffset2 = {0, 0, 0};
    c.field08 = c.mode = c.aimBindMode = c.persoIndex = c.field60 = c.pivotBindMode = c.persoIndex2 = c.field94 = -1;
    c.appliedState = 0;
    c.roll = c.fov = 0;
    c.aimSmoothing = c.pivotSmoothing = c.angleSmoothing = 0;
    clearCollisionWords(c);
    c.flags = 0;
  }
  currentIndex_ = 0;
  transition_ = CameraTransition{};
  stateChangePending_ = false;
}

void CameraSystem::resetTransition() {
  transition_.active = 0;
  transition_.duration = 0;
  transition_.elapsed = 0;
  transition_.blendFactor = 0;
  transition_.easingRate = 0;
  transition_.easingMode = -1;
  transition_.endCommand = -1;
  transition_.updateSourceCamera = 0;
}

// An unbound side (-1: world) stores the state in the object's position or target, a bound one in the relative offset.
// Trap: the flags reset to `ForceSnap` are the CURRENT camera's, not `camera`'s.
void CameraSystem::applyCameraState(CameraObject& camera, const CameraState& state) {
  ORIG_ADDR(0x004146c0);  // ApplyCameraState
  camera.field08 = state.field08;
  camera.mode = state.mode;
  camera.pivotBindMode = state.pivotBindMode;
  camera.aimBindMode = state.aimBindMode;
  if (state.pivotBindMode == -1)
    camera.pivotTarget = state.position;
  else
    camera.facingDirection = state.position;
  if (state.aimBindMode == -1)
    camera.aimTarget = state.target;
  else
    camera.savedPosition = state.target;
  float roll = state.roll;
  if (180.0f < roll) roll = f(static_cast<double>(roll) - 360.0);
  if (roll <= -180.0f) roll = f(static_cast<double>(roll) - -360.0);
  camera.roll = roll;
  camera.pivotSmoothing = state.positionSmoothing;
  camera.angleSmoothing = state.angleSmoothing;
  camera.aimSmoothing = state.aimSmoothing;
  CameraObject& g = current();
  g.flags = 0;
  g.flags |= kCameraForceSnap;
  camera.fov = state.fov;
}

// For mode 0xC, `mode` becomes the state's own (unless 0xC or 0x14). During a duel (player in DuelAI) any mode but 0xE is refused.
bool CameraSystem::checkCameraStateChanged(int& mode, const CameraModeRequest& request) const {
  ORIG_ADDR(0x004147f0);  // CheckCameraStateChanged
  if (stateChangePending_) return true;
  if (mode == 0xC && request.state != nullptr && request.state->mode != 0xC && request.state->mode != 0x14) mode = request.state->mode;
  const CameraPerso player = host_.player();
  if (player.valid && player.state == kPersoStateDuelAI && mode != 0xE) return false;
  const CameraObject& cur = current();
  if (mode != cur.mode) return true;
  if (request.state != nullptr && cur.field08 != request.state->field08) return true;
  if (request.persoIndex != cur.persoIndex) return true;
  if (request.persoIndex2 != cur.persoIndex2) return true;
  if (request.field60 != cur.field60) return true;
  return request.field94 != cur.field94;
}

// Easings 2 and 4 always pass; otherwise refused on zero duration, on an obstacle between the player and an active mode-8 object,
// or for mode 0x15 beyond 393.70078 from the player.
bool CameraSystem::canTransitionProceed(const CameraModeRequest& request) {
  ORIG_ADDR(0x00414960);  // CanCameraTransitionProceed
  if (request.easing != 2 && request.easing != 4) {
    if (request.transitionDuration <= 0.0f) return false;
    const CameraObject* active = this->active();
    const CameraPerso player = host_.player();
    if (active != nullptr && active->mode == 8 && player.valid) {
      if (host_.segmentBlocked(player.position, active->pivotTarget)) return false;
    }
    if (request.mode == kCameraDuelState && player.valid && active != nullptr) {
      const float dx = f(static_cast<double>(player.position[0]) - active->pivotTarget[0]);
      const float dy = f(static_cast<double>(player.position[1]) - active->pivotTarget[1]);
      const float dz = f(static_cast<double>(player.position[2]) - active->pivotTarget[2]);
      if (393.70078 < std::sqrt(static_cast<double>(dz) * dz + static_cast<double>(dy) * dy + static_cast<double>(dx) * dx)) return false;
    }
  }
  return true;
}

// A running transition is cut: the blend object is copied into the save object (which becomes active) and its tag context resumes.
// Then the new transition starts or, if refused, hands control back to its context.
void CameraSystem::initializeTransition(const CameraModeRequest& request) {
  ORIG_ADDR(0x00414a90);  // InitializeCameraTransitionState
  if (transition_.active != 0) {
    CameraObject& saved = objects_[3];
    const CameraObject& blend = objects_[2];
    saved.pivotTarget = blend.pivotTarget;
    saved.aimTarget = blend.aimTarget;
    saved.smoothedAngles = blend.smoothedAngles;
    saved.roll = blend.roll;
    saved.fov = blend.fov;
    activeIndex_ = 3;
    if (transition_.endCommand != -1) host_.completeCameraWait(transition_.endCommand);
    transition_.active = 0;
    transition_.duration = 0;
    transition_.elapsed = 0;
    transition_.blendFactor = 0;
    transition_.easingRate = 0;
    transition_.easingMode = -1;
    transition_.endCommand = -1;
    transition_.updateSourceCamera = 0;
  }
  if (!canTransitionProceed(request)) {
    if (request.endCommand != -1) {
      host_.completeCameraWait(request.endCommand);
      transition_.active = 0;
      transition_.duration = 0;
      transition_.elapsed = 0;
      transition_.blendFactor = 0;
      transition_.easingRate = 0;
      transition_.easingMode = -1;
      transition_.endCommand = -1;
      transition_.updateSourceCamera = 0;
    }
    return;
  }
  transition_.easingMode = request.easing;
  transition_.active = 1;
  transition_.duration = request.transitionDuration;
  transition_.elapsed = 0;
  transition_.blendFactor = 0;
  transition_.updateSourceCamera = request.updateSource;
  transition_.endCommand = request.endCommand;
  const CameraPerso player = host_.player();
  if (player.valid && (player.state == kPersoStateSwimming || player.state == kPersoStateFalling || player.state == kPersoStateKnockedDown)) transition_.updateSourceCamera = 1;
}

// `save`: direction and relative aim go to the saved copies and take `saved0` / `saved1` (with smoothing); otherwise the reverse.
void CameraSystem::swapSavedTransform(CameraObject& c, bool save) {
  ORIG_ADDR(0x00416640);  // SwapCameraSavedTransform
  if (save) {
    c.savedFacing = c.facingDirection;
    c.facingDirection = c.saved0;
    c.savedAim = c.savedPosition;
    c.savedPosition = c.saved1;
    c.savedPivotSmoothing = c.pivotSmoothing;
    c.savedAimSmoothing = c.aimSmoothing;
    return;
  }
  c.facingDirection = c.savedFacing;
  c.savedPosition = c.savedAim;
  c.pivotSmoothing = c.savedPivotSmoothing;
  c.aimSmoothing = c.savedAimSmoothing;
}

// Without a change, the end command fires at once. Otherwise the two objects alternate (current becomes active), the transition starts,
// the state applies (descriptor for 0xC, else the table), the follow words are cleared and `UpdateCameraByMode` configures the follow.
void CameraSystem::setCameraMode(const CameraModeRequest& request) {
  ORIG_ADDR(0x00414bf0);  // SetCameraMode
  int mode = static_cast<int16_t>(request.mode);
  if (!checkCameraStateChanged(mode, request)) {
    if (request.endCommand != -1) {
      host_.completeCameraWait(request.endCommand);
      resetTransition();
    }
    return;
  }
  CameraObject& old = current();
  if ((old.flags & kCameraEnableIdleSway) != 0 && old.collisionMode != 0) {
    swapSavedTransform(old, false);
    old.collisionMode = 0;
  }
  if (old.id == 1) {
    activeIndex_ = 0;
    currentIndex_ = 1;
  } else if (old.id == 2) {
    activeIndex_ = 1;
    currentIndex_ = 0;
  }
  initializeTransition(request);
  if (static_cast<int16_t>(mode) != kCameraHoldCurrent) {
    CameraObject& cam = current();
    if (static_cast<int16_t>(mode) == kCameraCustomState) {
      if (request.state == nullptr) {
        unsupported("SetCameraMode(0xC without state)");
        return;
      }
      applyCameraState(cam, *request.state);
      cam.appliedState = 0x004e6c40;  // the script camera state
    } else if (const CameraState* table = predefinedCameraState(static_cast<int16_t>(mode))) {
      applyCameraState(cam, *table);
    } else {
      unsupported("SetCameraMode(mode outside table)");
    }
    clearCollisionWords(cam);
    cam.field10 = request.field10;
    cam.persoIndex2 = request.persoIndex2;
    cam.field94 = request.field94;
    cam.persoIndex = request.persoIndex;
    cam.field60 = request.field60;
    updateCameraByMode(cam);
  }
  if (transition_.active != 0) objects_[2].flags = current().flags & kCameraEnableAudioSwitch;
}

// Default follow around character `persoIndex2` (`flFollowPivotYOffset` = -0.7 x `boundMax`).
void CameraSystem::configureDefaultFollow(CameraObject& c) {
  ORIG_ADDR(0x00413c00);  // ConfigureDefaultFollowCamera
  const CameraPerso perso = host_.perso(c.persoIndex2);
  if (!perso.valid) return;
  const float offset = f(static_cast<double>(perso.boundMax) * kLowerFollowFactor);
  c.saved0 = {0, -offset, bits(0xc19d7af6)};
  c.saved1 = {0, -offset, 0};
  c.followPivotYOffset = offset;
  c.followAimYOffset = offset;
  c.collisionPushScale = bits(0x3f99999a);
  c.followBlendUpper = bits(0x3f99999a);
  c.followBlendLower = bits(0x3f000000);
  c.followTargetY = perso.boundMax;
  c.followResolvedY = perso.position[1];
  c.followRecoveryDistance = 8.0f;
  c.followVerticalRecoveryDistance = 4.0f;
  c.maxDistance = 5.0f;
  c.collisionResult = 8;
  c.flags = (c.flags & 0xfffff9ffu) | 0x1c;
}

// Follow of a swimming, falling or knocked-down player. A downward probe (`PickObjectInBox` from 2.5 m above) gives `minHeight`;
// a liquid hit (0x20000000) also gives the water surface.
void CameraSystem::configurePersoSpecialState(CameraObject& c, bool duelState) {
  ORIG_ADDR(0x00413cd0);  // ConfigurePersoSpecialStateCamera
  const CameraPerso perso = host_.perso(c.persoIndex2);
  if (!perso.valid) return;
  c.followTargetY = perso.boundMax;
  c.followResolvedY = perso.position[1];
  c.flags = (c.flags & 0xfffff9ffu) | 4;
  c.followRecoveryDistance = 8.0f;
  c.followVerticalRecoveryDistance = 4.0f;
  const float probeY = f(static_cast<double>(perso.position[1]) - kGroundProbeDepth);
  float distance = c.minHeight;
  bool liquid = false;
  if (host_.pickBelow({perso.position[0], probeY, perso.position[2]}, distance, liquid)) c.minHeight = distance;
  if (liquid) waterSurfaceY_ = f((static_cast<double>(perso.position[1]) - kGroundProbeDepth) + c.minHeight);
  // `duelState`: `ConfigureDuelStateCamera` (0x413ef0, mode 0x15), same probe and setup but only for the knocked-down state (0xB).
  if (duelState ? perso.state == kPersoStateKnockedDown : (perso.state == kPersoStateSwimming || perso.state == kPersoStateKnockedDown)) {
    if (liquid) c.minHeight = f(((static_cast<double>(perso.position[1]) - perso.boundMax) + c.minHeight) - kWaterLowering);
    c.followPivotYOffset = 0;
    c.followAimYOffset = 0;
    c.saved0 = {0, bits(0xc21d7af6), 0};
    c.saved1 = {0, 0, 0};
    c.collisionPushScale = 1.5f;
    c.followBlendLower = -1.0f;
    c.followBlendUpper = bits(0x3f99999a);
    c.maxDistance = 5.0f;
    c.collisionResult = 8;
    c.flags |= 0x4800;
  } else if (!duelState && perso.state == kPersoStateFalling) {
    const float offset = f(static_cast<double>(perso.boundMax) * kLowerFollowFactor);
    c.saved0 = {0, -offset, bits(0xc19d7af6)};
    c.saved1 = {0, -offset, 0};
    c.followPivotYOffset = offset;
    c.followAimYOffset = offset;
    c.collisionPushScale = bits(0x3f99999a);
    c.followBlendLower = bits(0x3f000000);
    c.followBlendUpper = bits(0x3f99999a);
    c.maxDistance = 5.0f;
    c.collisionResult = 8;
    c.flags = (c.flags & 0xfffff7ffu) | 0x1008;
  }
}

// Relative aim and position scale with the distance between `persoIndex2` and `field94`, 0.016933333 per unit.
void CameraSystem::computeTwoPersoDistanceScale(CameraObject& c) {
  ORIG_ADDR(0x00414100);  // ComputeTwoPersoCameraDistanceScale
  const CameraPerso a = host_.perso(c.persoIndex2);
  const CameraPerso b = host_.perso(c.field94);
  if (!a.valid || !b.valid) return;
  const float dx = f(static_cast<double>(b.position[0]) - a.position[0]);
  const float dy = f(static_cast<double>(b.position[1]) - a.position[1]);
  const float dz = f(static_cast<double>(b.position[2]) - a.position[2]);
  const float d = f(std::sqrt(static_cast<double>(dx) * dx + static_cast<double>(dz) * dz + static_cast<double>(dy) * dy));
  const float k = bits(0x3c8ab7c6);  // 0x4bc0f4: 0.016933333
  c.savedPosition[2] = f(static_cast<double>(c.savedPosition[2]) * d);
  c.savedPosition[0] = f(static_cast<double>(d) * c.savedPosition[0] * k);
  c.savedPosition[2] = f(static_cast<double>(c.savedPosition[2]) * k);
  c.facingDirection[2] = f(static_cast<double>(c.facingDirection[2]) * d);
  c.facingDirection[0] = f(static_cast<double>(d) * c.facingDirection[0] * k);
  c.facingDirection[2] = f(static_cast<double>(c.facingDirection[2]) * k);
}

// `facingDirection.x` flips sign when the active object is to the player's right (heading gap between 10 and 170 degrees).
void CameraSystem::flipFacingDirection(CameraObject& c) {
  ORIG_ADDR(0x00414420);  // FlipCameraFacingDirection
  const CameraPerso player = host_.player();
  const CameraObject* active = this->active();
  if (!player.valid || active == nullptr) return;
  const float dx = f(static_cast<double>(active->pivotTarget[0]) - player.position[0]);
  const double dz = static_cast<double>(active->pivotTarget[2]) - player.position[2];
  float angle = f(std::atan2(dz, static_cast<double>(dx)) * 57.29577951308232 - -90.0);
  angle = f(static_cast<double>(angle) - player.yaw);
  if (180.0f < angle) angle = f(static_cast<double>(angle) - 360.0);
  if (angle < -180.0f) angle = f(static_cast<double>(angle) - -360.0);
  if (0.0f < angle && angle < 170.0f && 10.0f < angle) c.facingDirection[0] = -c.facingDirection[0];
}

// Binding type 5: object position (`ReadObjectWorldPosition`) and heading from its normalized aim (`atan2(z, x)` degrees + 90).
// Not checked against the original at runtime.
void CameraSystem::bindToObjectAndAngle(CameraObject& c, int side) {
  ORIG_ADDR(0x004156f0);  // BindCameraToPersoPositionAndAngle
  const int ref = side == 0 ? c.persoIndex : c.persoIndex2;
  CameraVec3 position, direction;
  if (!host_.objectWorldPosition(ref, position) || !host_.objectAimDirection(ref, direction)) {
    unsupported("BindCameraToPersoPositionAndAngle (object)");
    return;
  }
  (side == 0 ? c.field64 : c.aimOffset1) = position;
  const float length = f(lengthOf(direction));
  direction = {f(static_cast<double>(direction[0]) / length), f(static_cast<double>(direction[1]) / length), f(static_cast<double>(direction[2]) / length)};
  (side == 0 ? c.aimOffset0 : c.aimOffset2) = CameraVec3{0.0f, f(std::atan2(static_cast<double>(direction[2]), static_cast<double>(direction[0])) * 57.29577951308232 - -90.0), 0.0f};
}

// Binding type 6: midpoint of `persoIndex` and `field60`, heading from one to the other. Not checked against the original at runtime.
void CameraSystem::bindBetweenObjects(CameraObject& c, int side) {
  ORIG_ADDR(0x00415540);  // BindCameraBetweenObjects
  const CameraPerso first = host_.perso(c.persoIndex);
  const CameraPerso second = host_.perso(c.field60);
  if (!first.valid || !second.valid) return;
  CameraVec3 middle = {f((static_cast<double>(second.position[0]) + first.position[0]) * 0.5), f((static_cast<double>(second.position[1]) + first.position[1]) * 0.5),
                       f((static_cast<double>(second.position[2]) + first.position[2]) * 0.5)};
  (side == 0 ? c.field64 : c.aimOffset1) = middle;
  CameraVec3 d = sub(second.position, first.position);
  const float length = f(std::sqrt(static_cast<double>(d[0]) * d[0] + static_cast<double>(d[2]) * d[2] + static_cast<double>(d[1]) * d[1]));
  d = {f(static_cast<double>(d[0]) / length), f(static_cast<double>(d[1]) / length), f(static_cast<double>(d[2]) / length)};
  (side == 0 ? c.aimOffset0 : c.aimOffset2) = CameraVec3{0.0f, f(std::atan2(static_cast<double>(d[2]), static_cast<double>(d[0])) * 57.29577951308232 - -90.0), 0.0f};
}

// Binding type 9: a raw track point (integer position, integer heading in degrees). Not checked against the original at runtime.
void CameraSystem::bindToRawTrack(CameraObject& c, int side) {
  ORIG_ADDR(0x00415850);  // BindCameraToRawTrackPosition
  CameraVec3 position;
  int16_t angle = 0;
  if (!host_.rawTrackPoint(side == 0 ? c.persoIndex : c.persoIndex2, position, angle)) {
    unsupported("BindCameraToRawTrackPosition (point)");
    return;
  }
  (side == 0 ? c.field64 : c.aimOffset1) = position;
  (side == 0 ? c.aimOffset0 : c.aimOffset2) = CameraVec3{0.0f, static_cast<float>(angle), 0.0f};
}

// Modes 8, 9, 10 with binding 5. With a track-point aim (binding 9), the camera moves to the other side when the angle between object
// and aim directions is positive, collision off; otherwise (not mode 9) the object follow is set up (probe, offsets 78.74 and 39.37,
// collision flags). Not checked against the original at runtime.
void CameraSystem::computeAimAngleToTarget(CameraObject& c) {
  ORIG_ADDR(0x004141f0);  // ComputeCameraAimAngleToTarget
  CameraVec3 position;
  if (!host_.objectWorldPosition(c.persoIndex2, position)) {
    unsupported("ComputeCameraAimAngleToTarget (object)");
    return;
  }
  if (c.aimBindMode == 9) {
    CameraVec3 target, direction;
    int16_t angle = 0;
    if (!host_.rawTrackPoint(c.persoIndex, target, angle) || !host_.objectAimDirection(c.persoIndex2, direction)) {
      unsupported("ComputeCameraAimAngleToTarget (track point)");
      return;
    }
    const double toTarget = std::atan2(static_cast<double>(target[2]) - position[2], static_cast<double>(f(static_cast<double>(target[0]) - position[0])));
    const double facing = std::atan2(static_cast<double>(direction[2]), static_cast<double>(direction[0]));
    double d = static_cast<double>(f(toTarget * 57.29577951308232 - -90.0)) - (facing * 57.29577951308232 - -90.0);
    if (180.0 < d) d -= 360.0;
    if (d < -180.0) d -= -360.0;
    if (0.0 < d) c.facingDirection[0] = -c.facingDirection[0];
    c.flags &= ~kCameraEnableCollision;
    return;
  }
  if (c.mode == kCameraAimAtTarget) return;
  float distance = c.followTargetY;
  bool liquid = false;
  if (host_.pickBelow(position, distance, liquid)) c.followTargetY = distance;
  c.collisionPushScale = bits(0x3f99999a);
  c.followBlendUpper = bits(0x3f99999a);
  c.followResolvedY = position[1];
  c.followPivotYOffset = bits(0xc29d7af6);
  c.followAimYOffset = bits(0xc21d7af6);
  c.followRecoveryDistance = 8.0f;
  c.followVerticalRecoveryDistance = 4.0f;
  c.saved0 = {0, bits(0x429d7af6), bits(0xc19d7af6)};
  c.saved1 = {0, bits(0x421d7af6), 0};
  c.followBlendLower = 0.5f;
  c.maxDistance = 5.0f;
  c.collisionResult = 8;
  c.flags |= 0xc;
}

// Modes 8 / 9 / 10 (`ComputeCameraAimAngleToTarget`) and 0x11 (`ResolveCameraPivotFromBinding`) are not checked against the original
// at runtime.
void CameraSystem::updateCameraByMode(CameraObject& c) {
  ORIG_ADDR(0x00414520);  // UpdateCameraByMode
  clearCollisionWords(c);
  const auto follow = [&] {
    const CameraPerso player = host_.player();
    if (!player.valid) return;
    if (player.state != kPersoStateSwimming && player.state != kPersoStateFalling && player.state != kPersoStateKnockedDown)
      configureDefaultFollow(c);
    else
      configurePersoSpecialState(c);
  };
  const auto characterAction = [&] {
    const CameraPerso perso = host_.perso(c.persoIndex2);
    if (!perso.valid) return;
    const float factor = perso.hasHead ? kFollowHeadFactor : 0.0f;
    c.facingDirection[1] = f(static_cast<double>(factor) * perso.boundMax);
  };
  switch (c.mode) {
    case kCameraDefaultFollow:
      follow();
      return;
    case 1:
      flipFacingDirection(c);
      return;
    case kCameraCharacterAction: {
      characterAction();
      c.savedPosition[1] = c.facingDirection[1];
      characterAction();
      return;
    }
    case 5:
      characterAction();
      return;
    case kCameraFollowTarget:
    case kCameraAimAtTarget:
    case kCameraSceneAreaSwitch:
      computeAimAngleToTarget(c);
      return;
    case kCameraScriptedPaletteReset:
      c.flags |= kCameraRequestSaveThumbnail;
      [[fallthrough]];
    case kCameraCustomState:
      if (c.pivotBindMode == 0)
        follow();
      else if (c.pivotBindMode == 5)
        computeAimAngleToTarget(c);
      else if (c.pivotBindMode == 6)
        computeTwoPersoDistanceScale(c);
      return;
    case kCameraAttachToPlayer:
      resolvePivot(c);
      c.pivotTarget = c.pivot;
      c.pivotBindMode = -1;
      c.flags = (c.flags & ~kCameraEnableCollision) | kCameraFirstPersonRecenterArmed;
      return;
    case kCameraDuelState:
      configurePersoSpecialState(c, true);
      return;
    default:
      return;
  }
}

// Binding type 0: position and angles of `persoIndex` (side 0, aim) or `persoIndex2` (side 1, position) go to the side's follow fields.
void CameraSystem::bindToObject(CameraObject& c, int side) {
  ORIG_ADDR(0x00414f30);  // BindCameraToObject
  const CameraPerso perso = host_.perso(side == 0 ? c.persoIndex : c.persoIndex2);
  if (!perso.valid) return;
  // Modes 4 and 5 (first-person shooting) read the model root node position, not the character's.
  const CameraVec3 position = (c.mode == kCameraCharacterAction || c.mode == 5) ? perso.rootPosition : perso.position;
  if (side == 0) {
    c.field64 = position;
    c.aimOffset0 = perso.rotation;
  } else {
    c.aimOffset1 = position;
    c.aimOffset2 = perso.rotation;
  }
}

// Binding type 1 (e.g. dialogue choice-menu shots): the head node position after `ApplyToObjectChildren(root)` (node +0x2C), or the
// root object's without a head; angles = character angles (+0x1A0) plus aim angles (+0x1B0, minus 360 when 180 or more).
void CameraSystem::bindToPersoWorldPosition(CameraObject& c, int side) {
  ORIG_ADDR(0x00415050);  // BindCameraToPersoWorldPosition
  const int index = side == 0 ? c.persoIndex : c.persoIndex2;
  const CameraPerso perso = host_.perso(index);
  if (!perso.valid) return;
  CameraVec3 position = perso.rootPosition;
  if (perso.hasHead) {
    const CameraPersoNodes nodes = host_.persoNodes(index);
    if (nodes.valid) position = nodes.headRenderPosition;
  }
  CameraVec3 angles = perso.target;
  for (size_t a = 0; a < 3; ++a) {
    if (180.0f <= angles[a]) angles[a] = f(static_cast<double>(angles[a]) - 360.0);
    angles[a] = f(static_cast<double>(perso.rotation[a]) + angles[a]);
  }
  if (side == 0) {
    c.field64 = position;
    c.aimOffset0 = angles;
  } else {
    c.aimOffset1 = position;
    c.aimOffset2 = angles;
  }
}

// Types 2 and 3: position of the root node's object (type 2) or the head node's (type 3); angle is `(0, root heading, 0)` when the
// character has a root node (otherwise the follow fields keep their value).
void CameraSystem::bindToPersoChildOffsetPosition(CameraObject& c, int side) {
  ORIG_ADDR(0x004151e0);  // BindCameraToPersoChildOffsetPosition
  const int index = side == 0 ? c.persoIndex : c.persoIndex2;
  const CameraPerso perso = host_.perso(index);
  if (!perso.valid) return;
  const CameraPersoNodes nodes = host_.persoNodes(index);
  if (side == 0) c.field64 = perso.rootPosition;
  else c.aimOffset1 = perso.rootPosition;
  if (!nodes.valid) return;
  if (side == 0) c.aimOffset0 = {0, nodes.rootHeading, 0};
  else c.aimOffset2 = {0, nodes.rootHeading, 0};
}

void CameraSystem::bindToPersoChildMatrixPosition(CameraObject& c, int side) {
  ORIG_ADDR(0x00415320);  // BindCameraToPersoChildMatrixPosition
  const int index = side == 0 ? c.persoIndex : c.persoIndex2;
  const CameraPerso perso = host_.perso(index);
  if (!perso.valid || !perso.hasHead) return;  // Deviation: the original reads the head node unchecked
  const CameraPersoNodes nodes = host_.persoNodes(index);
  if (side == 0) c.field64 = nodes.headObjectPosition;
  else c.aimOffset1 = nodes.headObjectPosition;
  if (!nodes.valid) return;
  if (side == 0) c.aimOffset0 = {0, nodes.rootHeading, 0};
  else c.aimOffset2 = {0, nodes.rootHeading, 0};
}

// Binding type 4: `GetSceneRecordAt(persoIndex)` (side 0) or `(persoIndex2)` (side 1); its main node position and placement angles
// go to the side's follow fields as is. Unreachable in practice: no camera record uses it; only predefined state 0xB does, and its sole
// caller `ActivateSceneObjectCamera` (0x41dd50) has no caller.
void CameraSystem::bindToSceneEntity(CameraObject& c, int side) {
  ORIG_ADDR(0x00415460);  // BindCameraToSceneEntity
  CameraVec3 position, rotation;
  if (!host_.sceneObject(side == 0 ? c.persoIndex : c.persoIndex2, position, rotation)) return;
  (side == 0 ? c.field64 : c.aimOffset1) = position;
  (side == 0 ? c.aimOffset0 : c.aimOffset2) = rotation;
}

// `side` 0: aim binding (`aimBindMode`, position `field64`, angles `aimOffset0`); 1: position binding (`pivotBindMode`, `aimOffset1`,
// `aimOffset2`). Returns 1 for a known type (0 to 6, 9). The side's dirty bit (0x20 aim, 0x40 position) is set when position or angles
// moved by more than 0.1, cleared otherwise.
bool CameraSystem::updateBinding(CameraObject& c, int side) {
  ORIG_ADDR(0x00415a10);  // UpdateCameraBinding
  const int mode = side == 0 ? c.aimBindMode : c.pivotBindMode;
  const CameraVec3 oldPosition = side == 0 ? c.field64 : c.aimOffset1;
  const CameraVec3 oldAngles = side == 0 ? c.aimOffset0 : c.aimOffset2;
  bool known = false;
  switch (mode) {
    case 0:
      bindToObject(c, side);
      known = true;
      break;
    case 5:
      bindToObjectAndAngle(c, side);
      known = true;
      break;
    case 6:
      bindBetweenObjects(c, side);
      known = true;
      break;
    case 9:
      bindToRawTrack(c, side);
      known = true;
      break;
    case 1:
      bindToPersoWorldPosition(c, side);
      known = true;
      break;
    case 2:
      bindToPersoChildOffsetPosition(c, side);
      known = true;
      break;
    case 3:
      bindToPersoChildMatrixPosition(c, side);
      known = true;
      break;
    case 4:
      bindToSceneEntity(c, side);
      known = true;
      break;
    default:
      break;
  }
  const CameraVec3& position = side == 0 ? c.field64 : c.aimOffset1;
  const CameraVec3& angles = side == 0 ? c.aimOffset0 : c.aimOffset2;
  const uint32_t dirty = side == 0 ? kCameraPositionBindingDirty : kCameraRotationBindingDirty;
  const float limit = bits(0x3dcccccd);  // 0.1
  const float dx = f(static_cast<double>(position[0]) - oldPosition[0]);
  const float dy = f(static_cast<double>(position[1]) - oldPosition[1]);
  const float dz = f(static_cast<double>(position[2]) - oldPosition[2]);
  bool still = std::sqrt(static_cast<double>(dz) * dz + static_cast<double>(dy) * dy + static_cast<double>(dx) * dx) <= static_cast<double>(limit);
  if (still) {
    for (size_t a = 0; a < 3; ++a) {
      const float d = f(static_cast<double>(angles[a]) - oldAngles[a]);
      if (!(d <= limit && -limit <= d)) still = false;
    }
  }
  if (still)
    c.flags &= ~dirty;
  else
    c.flags |= dirty;
  return known;
}

// Aim point = bound object position minus `savedPosition` rotated by its angles; reached at once (delay 0, forced by `ForceSnap` and
// `MouseLookActive`) or by x += (target - x) / n per frame (n = 1 counts as 2).
void CameraSystem::resolveAimPoint(CameraObject& c) {
  ORIG_ADDR(0x00415d10);  // ResolveCameraAimPointFromBinding
  int n = c.aimSmoothing;
  if (n == 1) n = 2;
  if ((c.flags & 0x81) != 0) n = 0;
  if (!updateBinding(c, 0)) return;
  constexpr double kDegrees = 0.017453292519943295;
  const Mat3 m = buildRotationMatrix(f(c.aimOffset0[0] * kDegrees), f(c.aimOffset0[1] * kDegrees), f(c.aimOffset0[2] * kDegrees));
  const CameraVec3 turned = collision::transformVector(c.savedPosition, m);
  CameraVec3 w = {f(static_cast<double>(c.field64[0]) - turned[0]), f(static_cast<double>(c.field64[1]) - turned[1]), f(static_cast<double>(c.field64[2]) - turned[2])};
  if (n == 0) {
    c.aimPoint = w;
    return;
  }
  for (size_t a = 0; a < 3; ++a) {
    w[a] = f(static_cast<double>(w[a]) - c.aimPoint[a]);
    c.aimPoint[a] = f(static_cast<double>(w[a]) * frameDt_ / static_cast<float>(n) + c.aimPoint[a]);
  }
}

namespace {
// Wraps an angle into [-180, 180] like the original's two `while` loops (up first, then down).
float wrapAngle(float v) {
  while (v < -180.0f) v = f(static_cast<double>(v) - -360.0);
  while (180.0f < v) v = f(static_cast<double>(v) - 360.0);
  return v;
}
}  // namespace

// `smoothedAngles` move toward `aimOffset2` by 1/n of the shortest path per frame (n = `angleSmoothing`, 1 counts as 2, 0: at once;
// a gap of 0.1 degree or less is copied). Position = `aimOffset1` minus `facingDirection` rotated by the smoothed angles, reached the
// same way over `pivotSmoothing` frames. `angleDelta` gets this frame's angle change.
void CameraSystem::resolvePivot(CameraObject& c) {
  ORIG_ADDR(0x00415e60);  // ResolveCameraPivotFromBinding
  const CameraVec3 previous = c.smoothedAngles;
  int nPosition = c.pivotSmoothing;
  if (nPosition == 1) nPosition = 2;
  int nAngle = c.angleSmoothing;
  if (nAngle == 1) nAngle = 2;
  if ((c.flags & 0x81) != 0) nPosition = nAngle = 0;
  if (!updateBinding(c, 1)) return;
  if (nAngle == 0) {
    c.smoothedAngles = c.aimOffset2;
  } else {
    CameraVec3 d;
    for (size_t a = 0; a < 3; ++a) d[a] = wrapAngle(f(static_cast<double>(c.aimOffset2[a]) - c.smoothedAngles[a]));
    for (size_t a = 0; a < 3; ++a) {
      if (std::fabs(d[a]) <= bits(0x3dcccccd))
        c.smoothedAngles[a] = c.aimOffset2[a];
      else
        c.smoothedAngles[a] = f(static_cast<double>(d[a]) * frameDt_ / static_cast<float>(nAngle) + c.smoothedAngles[a]);
    }
  }
  constexpr double kDegrees = 0.017453292519943295;
  const Mat3 m = buildRotationMatrix(f(c.smoothedAngles[0] * kDegrees), f(c.smoothedAngles[1] * kDegrees), f(c.smoothedAngles[2] * kDegrees));
  const CameraVec3 turned = collision::transformVector(c.facingDirection, m);
  CameraVec3 w = {f(static_cast<double>(c.aimOffset1[0]) - turned[0]), f(static_cast<double>(c.aimOffset1[1]) - turned[1]), f(static_cast<double>(c.aimOffset1[2]) - turned[2])};
  if (nPosition == 0) {
    c.pivot = w;
  } else {
    for (size_t a = 0; a < 3; ++a) {
      w[a] = f(static_cast<double>(w[a]) - c.pivot[a]);
      c.pivot[a] = f(static_cast<double>(w[a]) * frameDt_ / static_cast<float>(nPosition) + c.pivot[a]);
    }
  }
  for (size_t a = 0; a < 3; ++a) c.angleDelta[a] = wrapAngle(f(static_cast<double>(c.smoothedAngles[a]) - previous[a]));
}

// Underwater only (`g_nCameraAudioSwitchState` == 1): phase a = U x 3.14 x 14, U = environment map center; fov 70 + 20 sin(a) cos(3a),
// roll 5 cos(a) sin(2a) (constants at 0x4bc140..0x4bc168).
void CameraSystem::applyIdleSway(CameraObject& c) {
  ORIG_ADDR(0x00417fc0);  // ApplyCameraIdleSway
  if (audioSwitchState_ != 1) return;
  const double a = static_cast<double>(envMapCenterRead_) * static_cast<double>(bits(0x4048f5c3)) * 14.0;
  const double cosine3 = std::cos(a * 3.0), sine = std::sin(a), sine2 = std::sin(a + a), cosine = std::cos(a);
  c.fov = f(70.0 - sine * cosine3 * -20.0);
  c.roll = f(cosine * sine2 * 5.0);
}

// End of `RenderGameFrame` (0x4200f0, at 0x420801..0x420896): `SetEnvironmentMapCenter` stores U before it advances by dt x 0.0004
// (0x4bc214); past 1.0 it drops by 1.0.
void CameraSystem::advanceEnvironmentMap(float dt) {
  envMapCenterRead_ = envMapU_;
  const double step = static_cast<double>(dt) * static_cast<double>(bits(0x39d1b717));  // extended precision until the sum
  envMapU_ = f(static_cast<double>(envMapU_) + step);
  if (!(envMapU_ <= 1.0f)) envMapU_ = f(static_cast<double>(envMapU_) - 1.0);
}

// Easing coefficients (constant, linear, quadratic, on each side of the mid threshold): 0 and 2 linear, 1 bell (quadratic both sides,
// threshold at half duration), 3 quadratic, 4 arch. Easings 2 and 4 derive the duration from the camera distance (`flCameraDistance`,
// `flEasingRate`); a zero distance or rate ends them at once (the end command is sent).
void CameraSystem::computeEasingCoefficients(float dt) {
  ORIG_ADDR(0x00418100);  // ComputeCameraDistanceEasingCoefficients
  CameraTransition& t = transition_;
  t.coeffLowerConst = t.coeffLowerLinear = t.coeffLowerQuad = 0;
  t.coeffUpperConst = t.coeffUpperLinear = t.coeffUpperQuad = 0;
  if (t.easingMode == 2 || t.easingMode == 4) {
    const CameraObject* active = this->active();
    const CameraObject& cur = current();
    if (active == nullptr) return;
    const double d = lengthOf(sub(cur.pivotTarget, active->pivotTarget));
    const float distance = f(d);
    if (distance == 0.0f || t.easingRate == 0.0f) {
      if (t.endCommand != -1) host_.completeCameraWait(t.endCommand);
      t.active = 0;
      t.updateSourceCamera = 0;
      t.duration = 0;
      t.elapsed = 0;
      t.blendFactor = 0;
      t.easingRate = 0;
      t.easingMode = -1;
      t.endCommand = -1;
      return;
    }
    const float previous = t.cameraDistance;
    t.cameraDistance = distance;
    t.easingRate = f(static_cast<double>(f(static_cast<double>(t.easingRate) * (static_cast<double>(previous) / distance))) / dt);
    if (t.easingMode == 2)
      t.duration = f(1.0 / t.easingRate);
    else
      t.duration = f(2.0 / t.easingRate);
  }
  t.midThreshold = t.duration;
  switch (t.easingMode) {
    case 0:
    case 2:
      t.coeffLowerLinear = t.duration;
      return;
    case 1: {
      t.coeffUpperConst = -1.0f;
      t.midThreshold = f(static_cast<double>(t.duration) * 0.5);
      const float quad = f(static_cast<double>(t.duration) * t.duration * 0.5);
      t.coeffLowerQuad = quad;
      t.coeffUpperLinear = f(static_cast<double>(t.duration) * 0.25);
      t.coeffUpperQuad = -quad;
      return;
    }
    case 3:
      t.coeffLowerQuad = t.duration;
      return;
    case 4:
      t.coeffLowerLinear = f(1.0 / t.easingRate);
      t.coeffLowerQuad = -f(4.0 / (static_cast<double>(t.easingRate) * t.easingRate));
      return;
    default:
      return;
  }
}

// Blend factor = constant + t / linear + t^2 / quadratic, with the coefficients of the side of the mid threshold holding the elapsed
// time; `flEasingRate` keeps the change since last frame.
float CameraSystem::evaluateEasing() {
  ORIG_ADDR(0x00418310);  // EvaluateCameraDistanceEasing
  CameraTransition& t = transition_;
  const float square = f(static_cast<double>(t.elapsed) * t.elapsed);
  const float previous = t.blendFactor;
  if (t.midThreshold < t.elapsed) {
    t.blendFactor = t.coeffUpperConst;
    if (t.coeffUpperLinear != 0.0f) t.blendFactor = f(static_cast<double>(t.elapsed) / t.coeffUpperLinear + t.coeffUpperConst);
    if (t.coeffUpperQuad != 0.0f) t.blendFactor = f(static_cast<double>(square) / t.coeffUpperQuad + t.blendFactor);
  } else {
    t.blendFactor = t.coeffLowerConst;
    if (t.coeffLowerLinear != 0.0f) t.blendFactor = f(static_cast<double>(t.elapsed) / t.coeffLowerLinear + t.coeffLowerConst);
    if (t.coeffLowerQuad != 0.0f) t.blendFactor = f(static_cast<double>(square) / t.coeffLowerQuad + t.blendFactor);
  }
  t.easingRate = f(static_cast<double>(t.blendFactor) - previous);
  return t.blendFactor;
}

// The blend object takes position, aim, roll and fov from the current camera at weight t and the active object at 1 - t; the distance
// moved this frame goes to the transition, and the blended position and aim become the object's (what `CopyCameraState` publishes).
void CameraSystem::blendTransforms() {
  ORIG_ADDR(0x00418410);  // BlendCameraTransforms
  CameraObject& blend = objects_[2];
  const CameraObject& cur = current();
  const CameraObject* active = this->active();
  if (active == nullptr) return;
  const float t = transition_.blendFactor;
  const float u = f(1.0 - static_cast<double>(t));
  blend.pivot = add(scale(cur.pivotTarget, t), scale(active->pivotTarget, u));
  blend.aimPoint = add(scale(cur.aimTarget, t), scale(active->aimTarget, u));
  blend.roll = f(static_cast<double>(cur.roll) * t + static_cast<double>(active->roll) * u);
  blend.fov = f(static_cast<double>(active->fov) * u + static_cast<double>(cur.fov) * t);
  transition_.blendMoveDistance = f(lengthOf(sub(blend.pivot, blend.pivotTarget)));
  blend.pivotTarget = blend.pivot;
  blend.aimTarget = blend.aimPoint;
}

void CameraSystem::startShake(float duration, int amplitude) {
  ORIG_ADDR(0x00414db0);  // StartCameraShakeEffect
  CameraObject& c = current();
  c.shakeDuration = duration;
  c.shakeAmplitude = f(static_cast<double>(amplitude) * static_cast<double>(bits(0x3ec99326)));  // 0.39370078
}

// Shifts position and aim vertically by amplitude x (remaining / duration) x sin(80 x remaining, degrees) x dt; stops at the duration.
void CameraSystem::applyShake(CameraObject& c, float dt) {
  ORIG_ADDR(0x00418030);  // ApplyCameraShakeOffset
  const float remaining = f(static_cast<double>(c.shakeDuration) - c.shakeElapsed);
  const double s = std::sin(static_cast<double>(f(static_cast<double>(remaining) * 80.0)) * 0.017453292519943295);
  const float lift = f(static_cast<double>(c.shakeAmplitude) * (static_cast<double>(remaining) / c.shakeDuration) * s * dt);
  c.pivot[1] = f(static_cast<double>(lift) + c.pivot[1]);
  c.aimPoint[1] = f(static_cast<double>(lift) + c.aimPoint[1]);
  c.shakeElapsed = f(static_cast<double>(dt) + c.shakeElapsed);
  if (c.shakeDuration <= c.shakeElapsed) c.shakeDuration = c.shakeElapsed = c.shakeAmplitude = 0;
}


// Active when `followResolvedY` drops below the bound object's height minus 1.968504. Two downward probes (below position and aim)
// decide whether to rise above the ground (`followTargetY` + offset - ground distance) or return to the bound height, by eighths
// except on the first frame (`ForceSnap`).
void CameraSystem::resolveHeightTrace(CameraObject& c) {
  ORIG_ADDR(0x00416450);  // ResolveCameraHeightTrace
  if (c.followResolvedY < f(static_cast<double>(c.aimOffset1[1]) - static_cast<double>(bits(0x3ffbf7f0)))) c.heightTraceActive = 1;
  if (c.heightTraceActive == 0) return;
  bool liquid = false;
  float below = c.followTraceDistance;
  if (!host_.pickBelow(c.pivotTarget, below, liquid)) return;
  c.followTraceDistance = below;
  const float lowest = f(static_cast<double>(c.pivotTarget[1]) + below);
  float aimBelow = 0;
  if (!host_.pickBelow(c.aimPoint, aimBelow, liquid)) return;
  const bool snap = (c.flags & kCameraForceSnap) != 0;
  if (lowest < static_cast<double>(aimBelow) + c.aimPoint[1]) {
    const float height = f((static_cast<double>(c.followTargetY) + c.facingDirection[1]) - below);
    c.pivot[1] = snap ? height : f(static_cast<double>(c.pivotTarget[1]) - static_cast<double>(height) * 0.125 * frameDt_);
    return;
  }
  float height = f((static_cast<double>(c.aimOffset1[1]) - c.facingDirection[1]) - c.pivotTarget[1]);
  if (!snap) height = f(static_cast<double>(height) * 0.125 * frameDt_ + c.pivotTarget[1]);
  c.pivot[1] = height;
  c.heightTraceActive = 0;
}

// The aim-to-position segment pulls the position to the first obstacle (except a liquid object when `IgnoreCollision` is set).
void CameraSystem::traceLine(CameraObject& c) {
  ORIG_ADDR(0x00416570);  // TraceCameraLine
  CameraVec3 hit;
  bool liquid = false;
  if (!host_.intersectSegment(c.aimPoint, c.pivot, hit, liquid)) return;
  if ((c.flags & kCameraIgnoreCollision) != 0 && liquid) return;
  c.pivot = hit;
}

// Last collision distance to the aim over the saved direction-to-aim gap, clamped to [`followBlendLower`, `followBlendUpper`];
// a negative lower bound gives 0.
float CameraSystem::blendFactor(const CameraObject& c) const {
  ORIG_ADDR(0x00416750);  // GetCameraBlendFactor
  if (c.followBlendLower < 0.0f) return 0.0f;
  const double saved = lengthOf(sub(c.savedFacing, c.savedAim));
  const double prev = lengthOf(sub(c.collisionPrev, c.aimPoint));
  const float ratio = f(prev / saved);
  if (c.followBlendUpper <= ratio) return 1.0f;
  if (ratio <= c.followBlendLower) return 0.0f;
  return f((static_cast<double>(ratio) - c.followBlendLower) / (static_cast<double>(c.followBlendUpper) - c.followBlendLower));
}

// Smoothing duration during a collision: `collisionResult` frames (kept in mode 2), reduced as the smoothed angles move (down to 0 at
// `maxDistance`); 0 if the position is not moving away. Trap: `ftol` after `FIMUL`.
int CameraSystem::collisionSmoothing(const CameraObject& c) const {
  ORIG_ADDR(0x00416860);  // ComputeCameraCollisionOffset
  if (c.collisionMode == 2) return c.collisionResult;
  const float now = f(lengthOf(sub(c.pivot, c.aimPoint)));
  const float before = f(lengthOf(sub(c.collisionPrev, c.aimPoint)));
  if (!(static_cast<double>(now) - static_cast<double>(bits(0x3d4ccccd)) <= before)) return 0;
  float biggest = std::fabs(c.angleDelta[0]);
  if (biggest < std::fabs(c.angleDelta[1])) biggest = std::fabs(c.angleDelta[1]);
  if (biggest < std::fabs(c.angleDelta[2])) biggest = std::fabs(c.angleDelta[2]);
  if (0.0f <= biggest && biggest < c.maxDistance) return static_cast<int>((static_cast<double>(c.maxDistance) - biggest) / c.maxDistance * c.collisionResult);
  return 0;
}

// Direction and aim offsets return toward `saved0` / `saved1` by the blend factor, smoothing takes the collision duration, then the
// bindings are recomputed.
void CameraSystem::blendToDefault(CameraObject& c) {
  ORIG_ADDR(0x00416990);  // BlendCameraToDefault
  const float t = blendFactor(c);
  const float u = f(1.0 - static_cast<double>(t));
  c.facingDirection = add(scale(c.savedFacing, t), scale(c.saved0, u));
  c.savedPosition = add(scale(c.savedAim, t), scale(c.saved1, u));
  c.pivotSmoothing = c.aimSmoothing = collisionSmoothing(c);
  resolveAimPoint(c);
  resolvePivot(c);
}

// Swimming camera (sway on): a segment from the aim to the position pushed by `collisionPushScale`. On a hit the offset is saved and
// blended to the defaults (mode 1); otherwise, in mode 1 or 2, the saved offset is checked free (mode 2) and then restored (mode 0).
void CameraSystem::updateCollision(CameraObject& c) {
  ORIG_ADDR(0x00416ad0);  // UpdateCameraCollision
  V w = sub(c.pivot, c.aimPoint);
  const float scaled = f(static_cast<double>(c.collisionPushScale) * lengthOf(w));
  const float distance = f(lengthOf(w));
  w = scaleDiv(w, scaled, distance);
  w = add(c.aimPoint, w);
  V hit;
  bool liquid = false;
  if (!host_.intersectSegment(c.aimPoint, w, hit, liquid)) {
    if (c.collisionMode == 0) return;
    if (c.collisionMode != 2) c.collisionMode = 2;
    const V back = sub(c.field64, collision::transformVector(c.savedAim, rotationOf(c.aimOffset0)));
    V target = sub(c.aimOffset1, collision::transformVector(c.savedFacing, rotationOf(c.smoothedAngles)));
    target = sub(target, back);
    const float pushed = f(static_cast<double>(c.collisionPushScale) * lengthOf(target));
    const float length = f(lengthOf(target));
    target = add(scaleDiv(target, pushed, length), back);
    if (host_.intersectSegment(back, target, hit, liquid)) {
      blendToDefault(c);
      return;
    }
    swapSavedTransform(c, false);
    c.collisionMode = 0;
  } else {
    if ((c.flags & kCameraIgnoreCollision) != 0 && liquid) return;
    c.collisionPrev = hit;
    if (c.collisionMode != 1) {
      if (c.collisionMode == 0) {
        c.savedFacing = c.facingDirection;
        c.facingDirection = c.saved0;
        c.savedAim = c.savedPosition;
        c.savedPosition = c.saved1;
        c.savedPivotSmoothing = c.pivotSmoothing;
        c.savedAimSmoothing = c.aimSmoothing;
      }
      c.collisionMode = 1;
    }
    const float t = blendFactor(c);
    const float u = f(1.0 - static_cast<double>(t));
    c.facingDirection = add(scale(c.savedFacing, t), scale(c.saved0, u));
    c.savedPosition = add(scale(c.savedAim, t), scale(c.saved1, u));
    c.pivotSmoothing = c.aimSmoothing = collisionSmoothing(c);
  }
  resolveAimPoint(c);
  resolvePivot(c);
}

// Follow camera: a segment from the aim toward the position, stretched by `collisionPushScale`. On a hit (modes 0 -> 1, 2 -> 1) the
// distance follows the obstacle (by 1/`followRecoveryDistance` when growing); otherwise mode 1 checks the ideal position is free
// (mode 2) and mode 2 returns to the wanted distance (mode 0 when reached). The height blends camera and followed heights by the
// distance ratio, then approaches by 1/`followVerticalRecoveryDistance` except on the first frame.
void CameraSystem::pushOutOfCollision(CameraObject& c) {
  ORIG_ADDR(0x00417070);  // PushCameraOutOfCollision
  V w = sub(c.pivot, c.aimPoint);
  const float distance = f(lengthOf(w));                                              // local_14
  const float pushed = f(static_cast<double>(c.collisionPushScale) * distance);       // local_10
  w = scaleDiv(w, pushed, f(lengthOf(w)));
  w = add(c.aimPoint, w);
  CameraVec3 hit;
  bool liquid = false;
  float t = 0;
  const bool blocked = host_.intersectSegment(c.aimPoint, w, hit, liquid);
  if (!blocked) {
    if (c.collisionMode == 1) {
      const V back = sub(c.field64, collision::transformVector(c.savedPosition, rotationOf(c.aimOffset0)));
      V ideal = sub(c.aimOffset1, collision::transformVector(c.facingDirection, rotationOf(c.smoothedAngles)));
      ideal = sub(ideal, back);
      const float scaled = f(static_cast<double>(c.collisionPushScale) * lengthOf(ideal));
      ideal = scaleDiv(ideal, scaled, f(lengthOf(ideal)));
      w = add(ideal, back);
      if (!host_.intersectSegment(back, w, hit, liquid)) {
        c.collisionMode = 2;
      } else {
        if ((c.flags & kCameraIgnoreCollision) != 0 && liquid) return;
        V p = sub(c.pivot, c.aimPoint);
        const float length = f(lengthOf(p));
        p = scaleDiv(p, c.followCollisionDistance, length);
        w = add(c.aimPoint, p);
        const float resolved = c.followResolvedY, previous = c.followPrevResolvedY;
        c.pivot[0] = w[0];
        w[1] = f(static_cast<double>(c.pivotTarget[1]) + (static_cast<double>(resolved) - previous));
        c.pivot[1] = w[1];
        c.pivot[2] = w[2];
        c.aimPoint[1] = f(static_cast<double>(c.aimTarget[1]) + (static_cast<double>(resolved) - previous));
      }
    }
    if (c.collisionMode != 2) return;
    if (distance <= c.followCollisionDistance) {
      c.collisionMode = 0;
      return;
    }
    const float grown = f((static_cast<double>(distance) - c.followCollisionDistance) * frameDt_ / c.followRecoveryDistance + c.followCollisionDistance);
    c.followCollisionDistance = grown;
    V p = sub(c.pivot, c.aimPoint);
    p = scaleDiv(p, grown, f(lengthOf(p)));
    w = add(c.aimPoint, p);
    const float half = f(static_cast<double>(distance) * 0.5);
    t = half < grown ? f((static_cast<double>(grown) - half) / (static_cast<double>(distance) - half)) : 0.0f;
  } else {
    if ((c.flags & kCameraIgnoreCollision) != 0 && liquid) return;
    w = hit;
    if (c.collisionMode == 0) {
      c.followCollisionDistance = distance;
      c.collisionMode = 1;
    } else if (c.collisionMode == 2) {
      c.collisionMode = 1;
    }
    w = sub(w, c.aimPoint);
    float follow = f(lengthOf(w) / c.collisionPushScale);
    if (c.followCollisionDistance < follow && (c.flags & kCameraForceSnap) == 0)
      follow = f((static_cast<double>(follow) - c.followCollisionDistance) * frameDt_ / c.followRecoveryDistance + c.followCollisionDistance);
    c.followCollisionDistance = follow;
    w = scaleDiv(w, follow, f(lengthOf(w)));
    w = add(c.aimPoint, w);
    const float half = f(static_cast<double>(distance) * 0.5);
    t = half < follow ? f((static_cast<double>(follow) - half) / (static_cast<double>(distance) - half)) : 0.0f;
  }
  // Height between the camera's (t = 1, far from the obstacle) and the followed one (t = 0), then vertical approach.
  const bool snap = (c.flags & kCameraForceSnap) != 0;
  w[1] = f(static_cast<double>(c.pivot[1]) * t + (static_cast<double>(c.followPivotYOffset) + c.aimOffset1[1]) * (1.0 - t));
  if (!snap) w[1] = f((static_cast<double>(w[1]) - c.pivotTarget[1]) * frameDt_ / c.followVerticalRecoveryDistance + c.pivotTarget[1]);
  const float aimY = f(static_cast<double>(c.aimPoint[1]) * t + (static_cast<double>(c.followAimYOffset) + c.aimOffset1[1]) * (1.0 - t));
  c.aimPoint[1] = aimY;
  if (!snap) c.aimPoint[1] = f((static_cast<double>(aimY) - c.aimTarget[1]) * frameDt_ / c.followVerticalRecoveryDistance + c.aimTarget[1]);
  c.pivot = w;
}

// `pivotTarget` / `aimTarget` go to `pivot` / `aimPoint`, which bindings, duel rig, shake, sway, collision, floor and damping modify
// before they are stored back (`SetCameraPosition`, `SetCameraAimPoint`).
void CameraSystem::updateObject(CameraObject& c, float dt) {
  ORIG_ADDR(0x00417cf0);  // UpdateCameraObject
  if ((c.flags & kCameraForceSnap) == 0 && (c.flags & kCameraSuspendUpdate) != 0) return;
  if (c.mode == kCameraPlacedSceneCamera) {
    // Mode 0xD: copies the active scene montage camera (`g_pSceneActiveCamera`) as is; no binding, collision or damping.
    CameraSceneState scene;
    if (host_.sceneCamera(scene)) {
      c.pivotTarget = scene.position;
      c.roll = scene.roll;
      c.aimTarget = scene.target;
      c.fov = scene.fov;
    }
  } else {
    c.pivot = c.pivotTarget;
    c.aimPoint = c.aimTarget;
    if ((c.flags & kCameraEnableIdleSway) == 0 || c.collisionMode == 0) {
      if (c.aimBindMode != -1) resolveAimPoint(c);
      if (c.pivotBindMode != -1) resolvePivot(c);
    }
    if (c.mode == kCameraDuelFight && host_.duelActive()) {
      CameraVec3 position, target;
      if (host_.updateDuelCameraRig(position, target)) {
        c.pivot = position;
        c.aimPoint = target;
      } else {
        unsupported("UpdateDuelCameraRig");
      }
      c.roll = 0;
      c.fov = 75.0f;
    }
    if (0.0f < c.shakeDuration) applyShake(c, dt);
    if ((c.flags & kCameraEnableIdleSway) != 0) applyIdleSway(c);
    if ((c.flags & kCameraEnableCollision) != 0) {
      c.followPrevResolvedY = c.followResolvedY;
      c.followResolvedY = c.aimOffset1[1];
      if ((c.flags & kCameraResolveHeightTrace) != 0 && c.collisionMode == 0) resolveHeightTrace(c);
      if ((c.flags & kCameraCollisionPushOut) == 0) {
        if ((c.flags & kCameraEnableIdleSway) == 0)
          traceLine(c);
        else
          updateCollision(c);
      } else {
        pushOutOfCollision(c);
      }
    }
    if ((c.flags & kCameraClampPivotMinHeight) != 0 && c.pivot[1] < c.minHeight) c.pivot[1] = c.minHeight;
    const uint32_t flags = c.flags;
    if ((flags & kCameraDampPivot) != 0 && (flags & kCameraForceSnap) == 0 && c.pivotBindMode != -1 && (flags & kCameraRotationBindingDirty) == 0) {
      for (size_t a = 0; a < 3; ++a) {
        const float d = f(static_cast<double>(f(static_cast<double>(c.pivot[a]) - c.pivotTarget[a])) * bits(0x3e99999a));
        c.pivot[a] = f(static_cast<double>(c.pivotTarget[a]) + d);
      }
    }
    c.pivotTarget = c.pivot;  // SetCameraPosition
    // `DampCameraAimPointTowardTarget` (0x4178e0): same damping for the aim point (aim binding, dirty bit 0x20).
    if ((c.flags & kCameraDampAimPoint) != 0 && (c.flags & kCameraForceSnap) == 0 && c.aimBindMode != -1 && (c.flags & kCameraPositionBindingDirty) == 0) {
      for (size_t a = 0; a < 3; ++a) {
        const float d = f(static_cast<double>(f(static_cast<double>(c.aimPoint[a]) - c.aimTarget[a])) * bits(0x3e99999a));
        c.aimPoint[a] = f(static_cast<double>(c.aimTarget[a]) + d);
      }
    }
    c.aimTarget = c.aimPoint;  // SetCameraAimPoint (the damping function always returns 1)
  }
  if ((c.flags & kCameraForceSnap) != 0) c.flags &= ~kCameraForceSnap;
}

void CameraSystem::updateAudioSwitch(float dt) {
  ORIG_ADDR(0x004187b0);  // UpdateCameraAudioSwitch
  frameDt_ = dt;
  const auto updateObject = [&](CameraObject& c) { this->updateObject(c, dt); };
  const auto audio = [&](const CameraObject& c) {
    if ((c.flags & kCameraEnableAudioSwitch) == 0) {
      if (audioSwitchState_ != 0) {
        host_.setPlayerUnderwater(false);
        audioSwitchState_ = 0;
      }
      return;
    }
    const float y = c.pivotTarget[1];
    if (audioSwitchState_ == 1) {
      if (y < waterSurfaceY_) {
        host_.setPlayerUnderwater(false);
        audioSwitchState_ = 0;
      }
    } else if (waterSurfaceY_ < y) {
      host_.setPlayerUnderwater(true);
      audioSwitchState_ = 1;
    }
  };
  if (!stateChangePending_) updateObject(current());
  const CameraObject* shown = &current();
  bool blended = false;
  if (transition_.active == 0) {
    audio(current());
  } else {
    if (transition_.updateSourceCamera == 0 && activeIndex_ >= 0) updateObject(objects_[static_cast<size_t>(activeIndex_)]);
    if (transition_.elapsed == 0.0f) computeEasingCoefficients(dt);
    transition_.elapsed = f(static_cast<double>(transition_.elapsed) + dt);
    if (transition_.elapsed <= transition_.duration) {
      transition_.blendFactor = evaluateEasing();
      blendTransforms();
      CameraObject& blend = objects_[2];
      audio(blend);
      if ((blend.flags & kCameraRequestSaveThumbnail) != 0) {
        host_.armThumbnailRefresh();  // `ArmThumbnailRefresh` (0x433320), then the flag clears
        blend.flags &= ~kCameraRequestSaveThumbnail;
      }
      shown = &blend;
      blended = true;
    } else {
      if (transition_.endCommand != -1) host_.completeCameraWait(transition_.endCommand);
      resetTransition();
      audio(current());
    }
  }
  if (!blended && (shown->flags & kCameraRequestSaveThumbnail) != 0) {
    host_.armThumbnailRefresh();
    current().flags &= ~kCameraRequestSaveThumbnail;
  }
  // `CopyCameraState(&g_adwGameCameraState, shown)` (0x418bf0).
  published_.position = shown->pivotTarget;
  published_.target = shown->aimTarget;
  published_.roll = shown->roll;
  published_.fov = shown->fov;

  // Back to mode 0: an armed mode 0x11 whose target went too far (60-frame transition), or a camera bound to a scene that left
  // the chain (no transition).
  const CameraObject& cur = current();
  const double dx = static_cast<double>(f(static_cast<double>(cur.aimTarget[0]) - cur.pivotTarget[0]));
  const double dy = static_cast<double>(f(static_cast<double>(cur.aimTarget[1]) - cur.pivotTarget[1]));
  const double dz = static_cast<double>(f(static_cast<double>(cur.aimTarget[2]) - cur.pivotTarget[2]));
  const bool recenter = (cur.flags & kCameraFirstPersonRecenterArmed) != 0 && cur.mode == kCameraAttachToPlayer && 236.22047 < std::sqrt(dx * dx + dz * dz + dy * dy);
  CameraModeRequest request;
  if (!recenter) {
    if (cur.field10 == -1 || host_.sceneEntryActive(cur.field10)) return;
    request.persoIndex = request.persoIndex2 = host_.activeSceneIndex();
    request.transitionDuration = 0.0f;
  } else {
    request.persoIndex = request.persoIndex2 = host_.activeSceneIndex();
    request.transitionDuration = 60.0f;
  }
  request.easing = 1;
  request.field10 = -1;
  request.mode = kCameraDefaultFollow;
  setCameraMode(request);
}

}  // namespace omikron::game
