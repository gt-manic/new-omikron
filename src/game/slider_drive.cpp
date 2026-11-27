#include "game/slider_drive.h"

#include <cmath>

#include "core/orig_addr.h"
#include "game/animation_math.h"

namespace omikron::game {

namespace {

float f(double v) { return static_cast<float>(v); }

constexpr double kDegrees = 0.017453292519943295;   // `double` at 0x004bc658
constexpr double kRadians = 57.29577951308232;      // `double` at 0x004bc5f0
constexpr float kFloatMax = 3.4028235e+38f;
constexpr float kCockpitHeight = 33.149605f;        // 0x004bc5e8: the player sits 33.15 below the vehicle
constexpr float kProbeDepth = 39.37008f;            // 0x004bc6a8: ground probe depth for walls and lane edges

// Traffic lanes: `strncmp(name, "X", 1)` or `strncmp(name, "OP", 2)` zero (strings at 0x004c8d6c..0x004c8d98).
bool isLane(const std::string& name) { return name.compare(0, 1, "X") == 0 || name.compare(0, 2, "OP") == 0; }

}  // namespace

SliderDrive::SliderDrive(PasserSystem& passers, TrafficCameraHost& host) : passers_(passers), host_(host) {
  const auto bodyOf = [this](int slot, Body& out) {
    if (slot < 0 || static_cast<size_t>(slot) >= passers_.slots().size()) return false;
    const PasserSystem::Slot& s = passers_.slots()[static_cast<size_t>(slot)];
    if (s.skin == nullptr || s.object < 1 || s.object > 4) return false;  // no embedded instance or model object (`instance+8`)
    out.position = s.visual;
    out.direction = s.direction;
    out.width = s.width;
    out.radius = s.skin->radii[static_cast<size_t>(s.object - 1)];
    return true;
  };
  trafficBody = [this, bodyOf](int index, Body& out) { return bodyOf(passers_.traffic()[static_cast<size_t>(index)].slot, out); };
  setTrafficWidth = [this](int index, float width) {
    const int slot = passers_.traffic()[static_cast<size_t>(index)].slot;
    if (slot >= 0) passers_.setSlotWidth(slot, width);
  };
  passerBody = [this](int index, Body& out) {
    if (static_cast<size_t>(index) >= passers_.passers().size()) return false;
    const int slot = passers_.passers()[static_cast<size_t>(index)].slot;
    if (slot < 0) return false;
    const PasserSystem::Slot& s = passers_.slots()[static_cast<size_t>(slot)];
    out.position = s.visual;
    out.direction = s.direction;
    out.width = s.width;
    return true;
  };
  cameraMatrix = [this](Mat3& out) {
    const PasserSystem::Slot* cs = passers_.cameraSlot();
    if (cs == nullptr) return false;
    out = cs->matrix;
    return true;
  };
  targetRadius = [this] {
    const int camera = passers_.cameraObjectIndex();
    const int slot = camera == PasserSystem::kSavedCamera ? PasserSystem::kSlotCount : camera >= 0 ? passers_.traffic()[static_cast<size_t>(camera)].slot : -1;
    CollisionEntries::Body body;
    return slot >= 0 && passers_.body(PasserSystem::kInstanceBase + slot, body) ? body.radius : 0.0f;
  };
}

void SliderDrive::setCameraMode(int mode, int ref, int ref2, float transition, int easing) {
  CameraModeRequest& d = passers_.descriptor != nullptr ? *passers_.descriptor : descriptor_;
  d.persoIndex = ref;
  d.persoIndex2 = ref2;
  d.transitionDuration = transition;
  if (easing != -2) d.easing = easing;  // -2: keep the field
  d.field10 = -1;
  d.mode = mode;
  host_.setCameraMode(d);
}

void SliderDrive::placePlayerNode(Perso& p, const Vec3& before) {
  host_.offsetPlayerNode({f(static_cast<double>(p.position[0]) - before[0]), f(static_cast<double>(p.position[1]) - before[1]), f(static_cast<double>(p.position[2]) - before[2])});
}

// Saves the player state and switches it to CameraFollow (7), hides its model (mode 8), sets the camera object to state 3,
// runs `InitCameraFollow`, toggles the slider model (`MarkObjectAsCameraTarget`) and marks the object followed.
// `StartCameraFollow` is also called by `Initialize3DEngine`, debug builds only.
bool SliderDrive::start() {
  ORIG_ADDR(0x0049d4a0);  // AttachCameraFollowRig
  Perso* player = host_.player();
  if (!passers_.hasCameraObject() || player == nullptr) return false;
  ORIG_ADDR(0x00457040);  // StartCameraFollow
  s_.released = false;
  s_.savedPlayerState = player->state;
  s_.savedInstanceState = passers_.cameraState();
  player->state = PersoState::CameraFollow;
  if (hidePlayerModel) hidePlayerModel(*player);
  passers_.setCameraState(3);
  s_.bob = 0.0f;
  init();
  s_.countdown = 0;
  s_.enabled = true;
  passers_.toggleCameraTarget();
  s_.timer = 0;
  passers_.markCameraFollow(true);
  return true;
}

// The vehicle starts at the camera object's position, heading from its direction (`FPATAN` of +0x18 / +0x20); speeds,
// thrust, roll and inputs zeroed; the start position is kept (`g_flPasserPosX`, `g_flPlayerFollowY`, `g_flCameraFollowZ`: state 7
// puts the slider back there when the player walks away). Not ported, written and never read: `_DAT_008f5e1c`,
// `_DAT_008f5df4..fc`, `_DAT_008f5e0c`, `_DAT_008f5e10/14`, `_DAT_008f5dc0..c8`, `_DAT_008f5db4`, `_DAT_008f5dd4`.
void SliderDrive::init() {
  ORIG_ADDR(0x00457270);  // InitCameraFollow
  s_.target = passers_.cameraObjectIndex();
  const PasserSystem::Slot* cs = passers_.cameraSlot();
  if (cs == nullptr) return;
  const Vec3 position = cs->visual;
  const double heading = std::atan2(static_cast<double>(cs->direction[0]), static_cast<double>(cs->direction[2]));
  s_.yawRate = 0.0f;
  s_.velX = 0.0f;
  s_.velZ = 0.0f;
  s_.speed = 0.0f;
  passers_.followPosition = position;
  s_.posX = position[0];
  s_.accel = 0.0f;
  s_.roll = 0.0f;
  s_.steerDrift = 0.0f;
  s_.input = 0;
  s_.followY = position[1];
  s_.posZ = position[2];
  s_.yaw = f(heading * kRadians - -180.0);
}

// The time step is halved while driving. The camera follows the camera object (mode 8, no transition); while the player is in
// CameraFollow, the camera object goes back to state 3, the player node takes its matrix and mode 8 is requested EVERY frame.
// Then inputs, `UpdateCameraMotion`, `UpdateCameraFollow`, `UpdateChaseCamera`. With the full step: the player, put briefly on
// the ground below (distance minus 1) and turned to the vehicle heading (plus 180 in reverse), scans scenario zones; its height is
// restored, then `ReassignPersoSceneFromPick` moves it to another scene if the ground belongs to another area. The camera
// object's instance is attached to the active scene, then, with the player in CameraFollow, to the player's
// (`PasserSystem::attachCameraInstance`): it is drawn with that scene. Not ported: a no-op read of `g_pCameraCollisionTarget`.
// Deviation: without ground under the player, the original adds an uninitialized distance to its height; we leave it.
void SliderDrive::update(float dt) {
  ORIG_ADDR(0x00458150);  // UpdateCameraSystem
  Perso* player = host_.player();
  if (player == nullptr) return;
  const int cameraObject = passers_.cameraObjectIndex();
  // `g_pCameraFollowTarget` is the camera object (`ReleaseTrafficScene` and `CreateTrafficObject` reset it on each release
  // and resume): its instance moves into the active scene.
  if (s_.target != -1 && cameraObject != -1) passers_.attachCameraInstance(host_.activeSceneArea());  // detach + `AttachObjectInstance`
  const float half = f(static_cast<double>(dt) * 0.5);
  if (s_.target == cameraObject && host_.cameraMode() != 8) setCameraMode(8, PasserSystem::kObjectRef + s_.target, PasserSystem::kObjectRef + s_.target, 0.0f, -2);
  if (!s_.released) {
    if (player->state == PersoState::CameraFollow) {
      s_.target = cameraObject;
      passers_.attachCameraInstance(host_.persoSceneArea(*player));  // `AttachObjectInstance(g_pPlayerPerso->pNode->pContainer, ...)`
      passers_.setCameraState(3);
      if (const PasserSystem::Slot* cs = passers_.cameraSlot()) host_.setPlayerNodeMatrix(cs->matrix);
      setCameraMode(8, PasserSystem::kObjectRef + s_.target, PasserSystem::kObjectRef + s_.target, 0.0f, -2);
    }
    s_.input = inputs ? inputs() : 0;
    updateMotion(half);
    updateFollow(half);  // called even if the player just got off
    updateChase();
  }
  if (s_.countdown > 0) --s_.countdown;
  const float y = player->position[1];
  Ground ground;
  ground.distance = 1.0f;
  if (pick) pick(player->position[0], y, player->position[2], ground);
  player->position[1] = f((static_cast<double>(ground.distance) - 1.0) + player->position[1]);
  double heading = -static_cast<double>(s_.yaw);
  if (s_.speed < 0.0f) heading -= 180.0;
  player->yaw = f(heading);
  if (heading < 0.0) player->yaw = f(heading - -360.0);
  if (scanZones) scanZones(*player);
  player->position[1] = y;
  if (reassignScene) reassignScene(*player);
}

// Rounding follows the float stores (thrust sine stored as float, cosine not); x86emu golden
// `tests/data/slider_motion_golden.tsv`. In order:
//   - "back" (0x20) below speed 10: stop and `AttachCameraToPlayer`;
//   - thrust from forward (4) / back (8) and direction of travel (1.845 / -3.69; 3.69 / -1.845 in reverse), zero during
//     push-back (`countdown` > 0x4F) or the timer;
//   - direction latch (`reverseLatch`) when the key opposes travel;
//   - turning (1: -5, 2: 5 degrees per time unit): roll leans up to 11 (right) or 349 (left) and returns to 0 by 1.75 per unit
//     without steering; heading turns (inverted in reverse);
//   - skid: angle between heading and velocity direction (between 37 and 170 degrees);
//   - no thrust and skidding above speed 16: velocity realigns on the heading (a fifth per frame) at constant magnitude;
//   - else in a tight turn, skid or timer: thrust adds along the heading with quadratic drag (0.3076 / 256), heading follows
//     velocity;
//   - else: scalar speed takes thrust minus quadratic drag (0.1538 / 128), zeroes under a threshold with no key or on direction
//     change, and velocity follows the heading;
//   - position moves by velocity (subtracted: the vehicle's forward axis is -Z), heading brought into ]-360, 360[.
// Not ported: the two ground probes ahead of and behind the vehicle and the tilt `_CIasin` derives (`_DAT_008f5dd4`), and the
// speed copies (`_DAT_0053998c`, `_DAT_00539984`, `_DAT_008f5db4`): all write-only.
void SliderDrive::updateMotion(float dt) {
  ORIG_ADDR(0x004573e0);  // UpdateCameraMotion
  const float entrySpeed = s_.speed;
  const uint32_t in = s_.input;
  if ((in & 0x20) != 0 && std::fabs(s_.speed) < 10.0f) {
    s_.speed = 0.0f;
    attachToPlayer();
    return;
  }
  const uint32_t pedals = in & 0xC;
  bool throttle = false;
  if (pedals == 0 || static_cast<uint32_t>(s_.countdown) >= 0x50) {
    s_.accel = 0.0f;
  } else {
    throttle = true;
    if (s_.speed < 0.0f) {
      if ((in & 8) != 0) s_.accel = -1.845f;
      else if ((in & 4) != 0) s_.accel = 3.69f;
      else s_.accel = 0.615f;
    } else {
      if ((in & 4) != 0) s_.accel = 1.845f;
      else if ((in & 8) != 0) s_.accel = -3.69f;
      else s_.accel = -0.615f;
    }
  }
  if (s_.timer != 0) s_.accel = 0.0f;
  int latch = s_.reverseLatch;
  if (pedals == 0) {
    latch = 0;
  } else if ((in & 4) != 0 && (s_.speed < 0.0f || latch != 0)) {
    latch = 1;
  } else if ((in & 8) != 0 && (s_.speed > 0.0f || latch != 0)) {
    latch = -1;
  } else {
    latch = 0;
  }
  s_.reverseLatch = latch;

  float turn = (in & 3) == 0 ? 0.0f : ((in & 1) == 0 ? 5.0f : -5.0f);
  const double step = static_cast<double>(dt) * 1.75f;  // `g_flFrameDeltaTime * 1.75` (float constant at 0x004bc624)
  if (turn == 0.0f) {
    if (s_.roll != 0.0f) {
      s_.roll = s_.roll < 180.0f ? f(static_cast<double>(s_.roll) - step) : f(step + s_.roll);
      if (s_.roll < 0.0f) s_.roll = 0.0f;
      if (!(s_.roll < 360.0f)) s_.roll = 0.0f;
    }
  } else {
    if (s_.speed == 0.0f) {
      if (s_.roll <= 180.0f) {
        if (0.0f < s_.roll) {
          s_.roll = f(static_cast<double>(s_.roll) - step);
          if (s_.roll < 0.0f) s_.roll = 0.0f;
        }
      } else {
        s_.roll = f(step + s_.roll);
        if (360.0f < s_.roll) s_.roll = 0.0f;
      }
    } else if (!(turn < 0.0f)) {
      double r = s_.roll;
      if (180.0f < s_.roll) r = r - step * -2.0f;
      s_.roll = f(step + r);
      if (360.0f < s_.roll) s_.roll = f(static_cast<double>(s_.roll) - 360.0f);
      if (11.0f < s_.roll && s_.roll < 180.0f) s_.roll = 11.0f;
    } else {
      double r = s_.roll;
      if (s_.roll < 180.0f) r = r - (step + step);
      s_.roll = f(r - step);
      if (s_.roll < 0.0f) s_.roll = f(static_cast<double>(s_.roll) - -360.0f);
      if (s_.roll < 349.0f && 180.0f < s_.roll) s_.roll = 349.0f;
    }
    if (s_.speed < 0.0f) turn = -turn;
    s_.yaw = f(static_cast<double>(turn) * dt + s_.yaw);
    if (!(s_.yaw < 360.0f)) s_.yaw = f(static_cast<double>(s_.yaw) - 360.0f);
    if (s_.yaw < 0.0f) s_.yaw = f(static_cast<double>(s_.yaw) - -360.0f);
  }

  double bend = turn;
  if (180.0f < turn) bend = static_cast<double>(turn) - 360.0f;
  s_.steerDrift = f(bend * s_.speed * 0.023809524f);
  bool skid = false;
  if (s_.speed != 0.0f) {
    double h;
    if (s_.velZ == 0.0f) {
      h = s_.velX <= 0.0f ? -1.5707964f : 1.5707964f;
    } else {
      h = std::atan2(static_cast<double>(s_.velX) / s_.velZ, 1.0);
      if (s_.velZ < 0.0f) h = h < 0.0 ? h - -3.1415927f : h - 3.1415927f;
    }
    if (!(s_.yaw < 360.0f)) s_.yaw = f(static_cast<double>(s_.yaw) - 360.0f);
    else if (s_.yaw <= -360.0f) s_.yaw = f(static_cast<double>(s_.yaw) - -360.0f);
    double d = std::fabs(static_cast<double>(s_.yaw) * kDegrees - h);
    if (3.1415927f < d) d = 6.2831855f - d;
    if (0.6457718f < d || d < -0.6457718f) skid = d < 2.9670596f || d < -2.9670596f;
  }

  if (!throttle) {
    if (std::fabs(s_.speed) < 16.0f && skid && 0.0f < s_.speed) {
      skid = false;
      s_.steerDrift = 0.0f;
    }
  }
  if (!throttle && skid && !(std::fabs(s_.speed) <= 16.0f) && !(s_.speed <= 0.0f)) {
    s_.steerDrift = 0.0f;
    const double angle = static_cast<double>(s_.yaw) * kDegrees;
    s_.velX = f((std::sin(angle) * s_.cruise - s_.velX) * 0.2f + s_.velX);
    s_.velZ = f((std::cos(angle) * s_.cruise - s_.velZ) * 0.2f + s_.velZ);
    s_.speed = f(std::sqrt(static_cast<double>(s_.velX) * s_.velX + static_cast<double>(s_.velZ) * s_.velZ));
    s_.velX = f(static_cast<double>(s_.cruise) * s_.velX / s_.speed);
    s_.velZ = f(static_cast<double>(s_.cruise) * s_.velZ / s_.speed);
    s_.speed = f(std::sqrt(static_cast<double>(s_.velX) * s_.velX + static_cast<double>(s_.velZ) * s_.velZ));
  } else if (0.769f < std::fabs(s_.steerDrift) || skid || s_.timer != 0) {
    const double angle = static_cast<double>(s_.yaw) * kDegrees;
    s_.cruise = s_.speed;
    const float sine = f(std::sin(angle));
    const float pushX = f(static_cast<double>(s_.accel) * sine);
    const double cosine = std::cos(angle);
    const float pushZ = f(static_cast<double>(s_.accel) * cosine);
    const float dragX = s_.velX < 0.0f ? 0.00390625f : -0.00390625f;
    const double vx = (pushX - static_cast<double>(s_.velX) * s_.velX * -0.3076f * dragX) + s_.velX;
    const float dragZ = s_.velZ < 0.0f ? 0.00390625f : -0.00390625f;
    const double vz = (pushZ - static_cast<double>(s_.velZ) * s_.velZ * -0.3076f * dragZ) + s_.velZ;
    s_.velX = f(vx);
    s_.velZ = f(vz);
    const float slip = f(static_cast<double>(s_.velZ) * sine - static_cast<double>(s_.velX) * cosine);
    const double push = static_cast<double>(s_.speed) * s_.accel;
    if (0.0 < push) {
      s_.yaw = f(static_cast<double>(s_.yaw) - static_cast<double>(slip) * -0.0625f);
    } else if (push < 0.0) {
      const double t = static_cast<double>(turn) * dt;
      s_.yaw = f(static_cast<double>(s_.yaw) - (t + t));
    }
    const double a = static_cast<double>(s_.yaw) * kDegrees;
    const double forward = std::sin(a) * s_.velX + std::cos(a) * s_.velZ;
    const double norm = std::sqrt(static_cast<double>(s_.velX) * s_.velX + static_cast<double>(s_.velZ) * s_.velZ);
    s_.speed = f(forward < 0.0 ? -norm : norm);
  } else {
    s_.cruise = s_.speed;
    const double drag = static_cast<double>(s_.speed) * s_.speed * 0.1538f * (s_.speed < 0.0f ? -0.0078125f : 0.0078125f);
    s_.accel = f(static_cast<double>(s_.accel) - drag);
    s_.speed = f(static_cast<double>(s_.speed) + s_.accel);
    if (static_cast<double>(entrySpeed) * s_.speed <= 8.0 && pedals == 0 && s_.countdown == 0) s_.speed = 0.0f;
    if (latch != 0 && static_cast<double>(entrySpeed) * s_.speed <= 0.0 && s_.countdown == 0) s_.speed = 0.0f;
    const double angle = static_cast<double>(s_.yaw) * kDegrees;
    s_.velX = f(std::sin(angle) * s_.speed);
    s_.velZ = f(std::cos(angle) * s_.speed);
  }
  if (s_.roll < 0.0f) s_.roll = 0.0f;
  if (!(s_.roll < 360.0f)) s_.roll = 0.0f;
  s_.posX = f(static_cast<double>(s_.posX) - static_cast<double>(s_.velX) * dt);
  s_.posZ = f(static_cast<double>(s_.posZ) - static_cast<double>(s_.velZ) * dt);
  if (!(s_.yaw < 360.0f)) s_.yaw = f(static_cast<double>(s_.yaw) - 360.0f);
  else if (s_.yaw <= -360.0f) s_.yaw = f(static_cast<double>(s_.yaw) - -360.0f);
}

// While driving: the player takes the vehicle's horizontal position; the camera object sits 33.15 below the flight height
// (world position) and at flight height (its instance), its matrix composes heading and roll
// (`ComposeEulerMatrix(0, -heading, -(360 - roll))`, radians via the double 0.0174532925199), its aim direction is -Z turned by
// the heading, length 196.85 (read by camera mode 8); the player is at flight height plus 10, its safe position follows, its
// ceiling is lifted and its node moved. Not ported: `_DAT_008f5e10/14` (write-only).
void SliderDrive::updateChase() {
  ORIG_ADDR(0x00457f50);  // UpdateChaseCamera
  Perso* player = host_.player();
  PasserSystem::Slot* cs = passers_.cameraSlotForDrive();
  if (player == nullptr || cs == nullptr || s_.released) return;
  const Vec3 before = player->position;
  player->position[0] = s_.posX;
  player->position[2] = s_.posZ;
  cs->visual = {s_.posX, f(static_cast<double>(s_.followY) - -kCockpitHeight), s_.posZ};
  float tilt = f(360.0 - s_.roll);
  if (360.0f < tilt) tilt = f(static_cast<double>(tilt) - 360.0);
  cs->localPosition = {s_.posX, s_.followY, s_.posZ};
  cs->matrix = composeEulerMatrix(0.0f, f(-static_cast<double>(s_.yaw) * kDegrees), f(-static_cast<double>(tilt) * kDegrees));
  const Mat3 heading = buildRotationMatrix(0.0f, f(-static_cast<double>(s_.yaw) * kDegrees), 0.0f);
  cs->direction = transformVectorByMatrix(0.0f, 0.0f, -196.85039f, heading);
  player->position[1] = f(static_cast<double>(s_.followY) - -10.0f);
  player->saved = player->position;
  player->clamp = kFloatMax;
  placePlayerNode(*player, before);
}

// The player gets off: the vehicle is put on the ground below it (`PickObjectInBox`: flight height takes the ground distance),
// the player gets its previous state back (CameraFollow: it was in the slider screen) and the camera object its own; following
// stops; the camera object takes the vehicle position (without the 33.15 offset); the player is put 33.15 below the vehicle;
// the slider model toggles back; `SeatPlayerInSlider` seats it (track 0x3D: getting out); the camera object goes to state 7
// (player leaving); the camera returns to the player (mode 0x11, 60-frame blend).
// Deviation: without ground under the vehicle, the original adds an uninitialized distance; we keep the height.
void SliderDrive::attachToPlayer() {
  ORIG_ADDR(0x004570f0);  // AttachCameraToPlayer
  Perso* player = host_.player();
  Ground ground;
  if (pick) pick(s_.posX, s_.followY, s_.posZ, ground);
  if (player != nullptr) player->state = s_.savedPlayerState;
  passers_.setCameraState(s_.savedInstanceState);
  s_.followY = f(static_cast<double>(ground.distance) + s_.followY);
  s_.enabled = false;
  s_.released = true;
  if (PasserSystem::Slot* cs = passers_.cameraSlotForDrive()) cs->visual = {s_.posX, s_.followY, s_.posZ};
  if (player == nullptr) return;
  const Vec3 before = player->position;
  player->position[1] = f(static_cast<double>(s_.followY) - kCockpitHeight);
  player->saved = player->position;
  player->clamp = kFloatMax;
  placePlayerNode(*player, before);
  passers_.toggleCameraTarget();
  passers_.attachCameraToObject(*player);
  passers_.setCameraState(7);
  const int active = host_.activeSceneIndex();
  setCameraMode(0x11, active, active, 60.0f, 1);
}

// Float stores fix the rounding; `_DAT_00539948`, `_DAT_0053995c`, `_DAT_00539994` and `_DAT_008f5e0c` are write-only.
// x86emu golden `tests/data/slider_follow_golden.tsv`. Traffic collision (`ResolveCameraCollision`), timer countdown, ground
// under the vehicle; without ground, it drops 39 if the ground is less than 39 below. On an object whose name starts with "O",
// a passer ahead pushes it aside and slows it by a quarter (position re-steps at the new speed). Height targets 30.75 above
// ground: stopped, it is set there with bobbing (8.43 degrees of phase per time unit, amplitude 30.75 / 16); moving, it closes
// a third of the gap per time unit. `UpdateAutoCamera` (lanes) follows the first probe, `ComputeCameraObstruction` (walls)
// ends every exit path.
void SliderDrive::updateFollow(float dtHalf) {
  ORIG_ADDR(0x00458600);  // UpdateCameraFollow
  const double dt = dtHalf;
  resolveCollision();
  if (s_.timer != 0) --s_.timer;
  Ground ground;
  const bool hit = pick && pick(s_.posX, s_.followY, s_.posZ, ground);
  updateAutoCamera();
  if (!hit) {
    Ground below;
    if (pick && pick(s_.posX, f(static_cast<double>(s_.followY) - 39.0f), s_.posZ, below)) s_.followY = f(static_cast<double>(s_.followY) - 39.0f);
    computeObstruction();
    return;
  }
  if (ground.name.compare(0, 1, "O") == 0) {
    if (const int blocker = findSightBlocker()) {
      avoidBlocker(blocker);
      const double vx = s_.velX - static_cast<double>(s_.velX) * 0.25f;
      const double vz = s_.velZ - static_cast<double>(s_.velZ) * 0.25f;
      const double x1 = static_cast<double>(s_.velX) * dt + s_.posX;
      const float z1 = f(static_cast<double>(s_.velZ) * dt + s_.posZ);
      s_.velX = f(vx);
      s_.velZ = f(vz);
      s_.speed = f(s_.speed - static_cast<double>(s_.speed) * 0.25f);
      s_.posX = f(x1 - vx * dt);
      s_.posZ = f(z1 - vz * dt);
    }
  }
  const float lift = f(static_cast<double>(ground.distance) - 30.75f);
  if (s_.speed == 0.0f) {
    const double phase = dt * 8.43f + s_.bob;  // compared before rounding (`FST` then `FCOMP`)
    s_.bob = f(phase);
    if (!(phase < 360.0)) s_.bob = f(static_cast<double>(s_.bob) - 360.0f);
    const double y = lift - std::sin(static_cast<double>(s_.bob) * kDegrees) * 30.75f * 0.0625f;
    s_.followY = f(y + s_.followY);
  } else {
    s_.followY = f(static_cast<double>(lift) * dt * 0.33333334f + s_.followY);
  }
  computeObstruction();
}

// The offset on the larger axis must fit within 1.5 times the object radius, then `sqrt(dx^2 + 2 dz^2)` must be strictly
// below it; else 0. Height is ignored.
float SliderDrive::obstacleDistance(float x, float z, const Body& obstacle) {
  ORIG_ADDR(0x004583d0);  // ComputeCameraObstacleDistance
  const float dx = f(static_cast<double>(x) - obstacle.position[0]);
  const float dz = f(static_cast<double>(z) - obstacle.position[2]);
  const float ax = std::fabs(dx);
  const float az = std::fabs(dz);
  const float m = ax <= az ? az : ax;
  const double reach = static_cast<double>(obstacle.radius) * 1.5f;
  if (reach < m) return 0.0f;
  const float d = f(std::sqrt(static_cast<double>(dx) * dx - static_cast<double>(dz) * dz * -2.0f));
  return d < reach ? d : 0.0f;
}

// Nothing during the timer. The first traffic object (other than the vehicle) close enough (`ComputeCameraObstacleDistance`)
// becomes the collision target. Its velocity is `+0x34` / 256 (7 if zero) along its direction; an ellipse around it (half-axes
// 1.5 and 0.75 times its radius, oriented by its direction and the vehicle heading): if the vehicle is inside, it is moved to the
// ellipse edge, provided the ground there is a lane (name "X" or "OP"); velocity loses two thirds of the relative velocity along
// the offset, push-back lasts 40 frames (`countdown`) and the object's speed is rewritten (7 if it was zero). x86emu golden.
// Not ported: `_DAT_008f5e20/24` (write-only).
void SliderDrive::resolveCollision() {
  ORIG_ADDR(0x00458880);  // ResolveCameraCollision
  if (s_.target < 0 || s_.timer != 0) return;
  const float cx = s_.posX, cz = s_.posZ;
  int found = -1;
  Body other;
  if (trafficBody) {
    for (int i = 0; i < PasserSystem::kTrafficCount; ++i) {
      Body b;
      if (!trafficBody(i, b) || i == s_.target) continue;
      if (obstacleDistance(cx, cz, b) != 0.0f) {
        found = i;
        other = b;
        break;
      }
    }
  }
  if (found < 0) return;
  s_.collisionTarget = found;
  float speed = f(static_cast<double>(other.width) * 0.00390625);
  if (speed == 0.0f) speed = 7.0f;
  const double reach = static_cast<double>(other.radius) * 1.5f;
  float outer = f(reach * reach);
  const double half = reach * 0.5f;
  const float inner = f(half * half);
  const float ax = f(-(static_cast<double>(other.direction[0]) * speed) - s_.velX);
  const float az = f(-(static_cast<double>(other.direction[2]) * speed) - s_.velZ);
  float ex = f(static_cast<double>(s_.posX) - other.position[0]);
  float ez = f(static_cast<double>(s_.posZ) - other.position[2]);
  float dist = f(std::sqrt(static_cast<double>(ex) * ex + static_cast<double>(ez) * ez));
  const float c1 = f((static_cast<double>(other.direction[0]) * ex + static_cast<double>(other.direction[2]) * ez) / dist);
  outer = f(static_cast<double>(outer) - inner);
  float ellipse = f(static_cast<double>(c1) * c1 * outer + inner);
  const double a = static_cast<double>(s_.yaw) * kDegrees;
  const float c2 = f((std::cos(a) * -ez + std::sin(a) * -ex) / dist);
  ellipse = f(static_cast<double>(c2) * c2 * outer + inner + ellipse);
  if (static_cast<double>(ellipse) < static_cast<double>(dist) * dist) return;
  const float relative = f(std::sqrt(static_cast<double>(ax) * ax + static_cast<double>(az) * az));
  const float radius = f(std::sqrt(static_cast<double>(ellipse)));
  const float oz = f(static_cast<double>(radius) * ez / dist);
  const float ox = f(static_cast<double>(radius) * ex / dist);
  const float px = f(static_cast<double>(other.position[0]) + ox);
  const float pz = f(static_cast<double>(other.position[2]) + oz);
  Ground ground;
  if (!pick || !pick(px, s_.followY, pz, ground)) return;
  if (ground.name.compare(0, 1, "X") != 0 && ground.name.compare(0, 2, "OP") != 0) return;
  s_.posX = px;
  s_.posZ = pz;
  ex = f(static_cast<double>(s_.posX) - other.position[0]);
  ez = f(static_cast<double>(s_.posZ) - other.position[2]);
  dist = f(std::sqrt(static_cast<double>(ex) * ex + static_cast<double>(ez) * ez));
  s_.velX = f(s_.velX - static_cast<double>(relative) * ex / dist * 0.6666667f);
  s_.velZ = f(s_.velZ - static_cast<double>(relative) * ez / dist * 0.6666667f);
  const double b = static_cast<double>(s_.yaw) * kDegrees;
  const double forward = std::sin(b) * s_.velX + std::cos(b) * s_.velZ;
  const double norm = std::sqrt(static_cast<double>(s_.velX) * s_.velX + static_cast<double>(s_.velZ) * s_.velZ);
  s_.speed = f(forward < 0.0 ? -norm : norm);
  s_.countdown = 0x28;
  if (setTrafficWidth) setTrafficWidth(found, speed * 256.0f);
}

// Passers in table order, up to the first without a slot: the first within 300 of the vehicle (3D), ahead of it (cosine
// between offset and velocity, over speed, below -0.5: forward is -velocity) and standing on an object whose name starts with
// "O". Returns its index plus one, 0 otherwise. x86emu golden.
int SliderDrive::findSightBlocker() {
  ORIG_ADDR(0x00458490);  // FindCameraSightBlocker
  if (!passerBody) return 0;
  for (int i = 0; i < PasserSystem::kPasserCount; ++i) {
    Body p;
    if (!passerBody(i, p)) return 0;
    const float dx = f(static_cast<double>(p.position[0]) - s_.posX);
    const double dy = static_cast<double>(p.position[1]) - s_.followY;
    const float dz = f(static_cast<double>(p.position[2]) - s_.posZ);
    const float d = f(std::sqrt(static_cast<double>(dx) * dx + dy * dy + static_cast<double>(dz) * dz));
    if (!(d < 300.0f)) continue;
    double dot = static_cast<double>(dz) * s_.velZ + static_cast<double>(dx) * s_.velX;
    if (d != 0.0f) dot = f(dot / d);
    if (s_.speed != 0.0f) dot = dot / std::fabs(s_.speed);
    if (!(0.5f < -dot)) continue;
    Ground ground;
    if (pick && pick(p.position[0], p.position[1], p.position[2], ground) && ground.name.compare(0, 1, "O") == 0) return i + 1;
  }
  return 0;
}

// A side step (two vehicle radii, perpendicular to the vehicle-passer offset): if the points on either side, projected onto
// the passer along its direction, are not on the same side, the vehicle slides a fifteenth of the step. x86emu golden.
void SliderDrive::avoidBlocker(int passer) {
  ORIG_ADDR(0x00459970);  // AdjustCameraFollowObstruction
  const float step = f(static_cast<double>(targetRadius ? targetRadius() : 0.0f) * 2.0);
  Body p;
  if (passer == 0 || !passerBody || !passerBody(passer - 1, p)) return;
  const float ex = f(static_cast<double>(s_.posX) - p.position[0]);
  const float ez = f(static_cast<double>(s_.posZ) - p.position[2]);
  const float dist = f(std::sqrt(static_cast<double>(ex) * ex + static_cast<double>(ez) * ez));
  if (dist == 0.0f) return;
  const float nx = f(-static_cast<double>(ex) / dist);
  const float px = f(static_cast<double>(ez) / dist * step);
  const float pz = f(static_cast<double>(step) * nx);
  const float ax = f(static_cast<double>(ex) - px);
  const float az = f(static_cast<double>(ez) - pz);
  const double dirX = static_cast<double>(p.direction[0]) * dist;
  const double dirZ = static_cast<double>(p.direction[2]) * dist;
  const double side = (ax - dirX) * ((static_cast<double>(px) + ex) - dirX) + (az - dirZ) * ((static_cast<double>(pz) + ez) - dirZ);
  if (0.0 < side) return;
  s_.posX = f(static_cast<double>(s_.posX) - static_cast<double>(px) * -0.06666667f);
  s_.posZ = f(static_cast<double>(s_.posZ) - static_cast<double>(pz) * -0.06666667f);
}

// Starts at the middle of [from, to]; at each step, probes the ground under the point (39.37 below): on a lane, the half
// step goes back, otherwise it continues. The fourth argument is the integer 2, hence four probes; the x half-length is stored
// as float before being added, z is not. x86emu golden.
void SliderDrive::findClearPos(const float from[2], const float to[2], float out[2]) {
  ORIG_ADDR(0x00459810);  // FindClearCameraPos
  const double halfZ = (static_cast<double>(to[1]) - from[1]) * 0.5f;
  float hx = f((static_cast<double>(to[0]) - from[0]) * 0.5f);
  float hz = f(halfZ);
  float x = f(static_cast<double>(from[0]) + hx);
  float z = f(halfZ + from[1]);
  for (int i = 0; i < 4; ++i) {
    Ground ground;
    const bool lane = pick && pick(x, f(static_cast<double>(s_.followY) - kProbeDepth), z, ground) && isLane(ground.name);
    hx = f(static_cast<double>(hx) * 0.5f);
    hz = f(static_cast<double>(hz) * 0.5f);
    if (lane) {
      hx = -hx;
      hz = -hz;
    }
    x = f(static_cast<double>(x) + hx);
    z = f(static_cast<double>(z) + hz);
  }
  out[0] = x;
  out[1] = z;
}

// Lane keeping; the decompiler gets the `FindClearCameraPos` call order and the heading-drift conditions wrong. x86emu golden
// `tests/data/slider_steer_golden.tsv`. Four corners at 60.37 from the vehicle (front-right, front-left, rear-right, rear-left
// by heading), probed 20 below, shifted back by velocity (once above speed 18, twice above 32); a corner without ground defers to
// `ComputeCameraObstruction`. A corner is off lane when its ground is not a lane ("X" / "OP"). All on lane: lateral offset damps
// (an eighth per frame), heading drift by a sixteenth, and both apply. All off lane: the vehicle backs two steps, speed is
// divided by four and restarts along the last edge normal. Otherwise the lane edge is bisected between two corners
// (`FindClearCameraPos`, two points); the edge normal facing the vehicle pushes it back (center off lane: velocity replaced by
// 5 or 10 along the normal), lateral offset gains 2.5 along the normal, and moving forward the heading drift aims along the edge
// (at most +-2.5 degrees per frame) unless only a left corner is off lane.
void SliderDrive::updateAutoCamera() {
  ORIG_ADDR(0x00458c70);  // UpdateAutoCamera
  const float speedAbs = std::fabs(s_.speed);
  float lookX = 0.0f, lookZ = 0.0f;
  if (32.0f < speedAbs) {
    lookX = f(static_cast<double>(s_.velX) * -2.0f);
    lookZ = f(static_cast<double>(s_.velZ) * -2.0f);
  } else if (18.0f < speedAbs) {
    lookX = -s_.velX;
    lookZ = -s_.velZ;
  }
  const double a = static_cast<double>(s_.yaw) * kDegrees;
  const double sine = std::sin(a);
  const float cosine = f(std::cos(a));
  const float sA = f(sine * 60.37f);
  const float cA = f(static_cast<double>(cosine) * 60.37f);
  const float sB = f(sine * -60.37f);
  const float twoS = f(static_cast<double>(sA) * -2.0f);
  const float twoC = f(static_cast<double>(cA) * -2.0f);
  const float probeY = f(static_cast<double>(s_.followY) - 20.0f);
  // A corner off lane: false without ground (`hit` false).
  const auto probe = [&](const float p[2], bool& hit) {
    Ground ground;
    hit = pick && pick(f(static_cast<double>(lookX) + p[0]), probeY, f(static_cast<double>(lookZ) + p[1]), ground);
    return hit && !isLane(ground.name);
  };
  float p1[2], p2[2], p3[2], p4[2];
  p1[0] = f(static_cast<double>(cA) + sA + s_.posX);
  p1[1] = f(static_cast<double>(sB) + cA + s_.posZ);
  p2[0] = f(static_cast<double>(p1[0]) + twoS);
  p2[1] = f(static_cast<double>(p1[1]) + twoC);
  bool hit = false;
  const bool f1 = probe(p1, hit);
  if (!hit) return computeObstruction();
  const bool f2 = probe(p2, hit);
  if (!hit) return computeObstruction();
  float edges[2][2] = {};
  int count = 0;
  const bool cleared12 = f1 != f2;
  if (cleared12) {
    findClearPos(f1 ? p1 : p2, f1 ? p2 : p1, edges[count]);
    ++count;
  }
  p3[0] = f(static_cast<double>(sA) - cA + s_.posX);
  p3[1] = f(static_cast<double>(cA) - sB + s_.posZ);
  p4[0] = f(static_cast<double>(p3[0]) + twoS);
  p4[1] = f(static_cast<double>(p3[1]) + twoC);
  const bool f3 = probe(p3, hit);
  if (!hit) return computeObstruction();
  const bool f4 = probe(p4, hit);
  if (!hit) return computeObstruction();
  if (!f1 && !f2 && !f3 && !f4) {
    s_.autoOffX = f(s_.autoOffX - static_cast<double>(s_.autoOffX) * 0.125f);
    s_.autoOffZ = f(s_.autoOffZ - static_cast<double>(s_.autoOffZ) * 0.125f);
    const double rate = s_.yawRate - static_cast<double>(s_.yawRate) * 0.0625f;  // `FST`: the heading gets the extended value
    s_.yawRate = f(rate);
    s_.yaw = f(rate + s_.yaw);
    s_.posX = f(static_cast<double>(s_.autoOffX) + s_.posX);
    s_.posZ = f(static_cast<double>(s_.autoOffZ) + s_.posZ);
    return;
  }
  bool centerOff = false;
  if (f1 && f2 && f3 && f4) {
    s_.posX = f(s_.posX - static_cast<double>(s_.velX) * -2.0f);
    s_.posZ = f(s_.posZ - static_cast<double>(s_.velZ) * -2.0f);
    const double quarter = static_cast<double>(speedAbs) * 0.25f;
    s_.autoOffX = f(static_cast<double>(s_.laneNormalX) * quarter);
    s_.autoOffZ = f(static_cast<double>(s_.laneNormalZ) * quarter);
    s_.speed = f(static_cast<double>(s_.speed) * 0.25f);
    s_.timer = 8;
    s_.velX = s_.autoOffX;
    s_.velZ = s_.autoOffZ;
    return;
  }
  {
    Ground ground;
    const bool centerHit = pick && pick(f(static_cast<double>(lookX) + s_.posX), probeY, f(static_cast<double>(lookZ) + s_.posZ), ground);
    centerOff = !centerHit || !isLane(ground.name);
  }
  s_.timer = 8;
  const bool cleared34 = f3 != f4;
  if (cleared34) {
    findClearPos(f3 ? p3 : p4, f3 ? p4 : p3, edges[count]);
    ++count;
  }
  if (f1 && f2) {
    if (f3) {
      findClearPos(p2, p4, edges[count]);
    } else {
      findClearPos(p1, p3, edges[count]);
      if (!f4) findClearPos(p2, p4, edges[count + 1]);
    }
  } else if (f3 && f4) {
    if (f1) {
      findClearPos(p4, p2, edges[count]);
    } else {
      findClearPos(p3, p1, edges[count]);
      if (!f2) findClearPos(p4, p2, edges[count + 1]);
    }
  } else if (!cleared12) {
    if (f3) findClearPos(p3, p1, edges[count]);
    else if (f4) findClearPos(p4, p2, edges[count]);
  } else if (!cleared34) {
    if (f1) findClearPos(p1, p3, edges[count]);
    else if (f2) findClearPos(p2, p4, edges[count]);
  }
  // The edge passes through both points; its normal (dz, -dx) faces the vehicle.
  const float dx = f(static_cast<double>(edges[1][0]) - edges[0][0]);
  const float dz = f(static_cast<double>(edges[1][1]) - edges[0][1]);
  const float ndx = -dx;
  const float dz2 = f(static_cast<double>(dz) * dz);
  const float len = f(std::sqrt(static_cast<double>(ndx) * ndx + dz2));
  float nx = f(static_cast<double>(dz) / len);
  float nz = f(static_cast<double>(ndx) / len);
  {
    Ground ignored;  // `g_pCameraPickedObject`, never read afterwards
    if (pick) pick(f(edges[0][0] - static_cast<double>(nx) * -30.0f), probeY, f(edges[0][1] - static_cast<double>(nz) * -30.0f), ignored);
  }
  if ((static_cast<double>(s_.posX) - edges[0][0]) * nx + (static_cast<double>(s_.posZ) - edges[0][1]) * nz < 0.0) {
    nx = -nx;
    nz = -nz;
  }
  const float len2 = f(std::sqrt(static_cast<double>(dx) * dx + dz2));
  const float ux = f(static_cast<double>(dx) / len2);
  const float uz = f(static_cast<double>(dz) / len2);
  double baseX = s_.posX;  // `ST1`: unrounded when the center is off lane
  if (!centerOff) {
    s_.velX = f(static_cast<double>(s_.velX) - nx);
    s_.velZ = f(static_cast<double>(s_.velZ) - nz);
  } else {
    baseX = static_cast<double>(s_.posX) + s_.velX;
    s_.posZ = f(static_cast<double>(s_.posZ) + s_.velZ);
    const float push = speedAbs < 30.0f ? -5.0f : -10.0f;
    s_.velX = f(static_cast<double>(nx) * push);
    s_.velZ = f(static_cast<double>(nz) * push);
    s_.autoOffX = 0.0f;
    s_.autoOffZ = 0.0f;
  }
  s_.autoOffX = f(static_cast<double>(nx) * 2.5f + s_.autoOffX);
  s_.laneNormalX = nx;
  s_.laneNormalZ = nz;
  s_.autoOffZ = f(static_cast<double>(nz) * 2.5f + s_.autoOffZ);
  s_.posX = f(static_cast<double>(s_.autoOffX) + baseX);
  s_.posZ = f(static_cast<double>(s_.autoOffZ) + s_.posZ);

  double heading;
  if (uz != 0.0f) heading = std::atan(static_cast<double>(ux) / uz) * kRadians;
  else heading = ux < 0.0f ? 270.0 : 90.0;
  float yaw = s_.yaw;
  if (180.0f < yaw) yaw = f(static_cast<double>(yaw) - 360.0f);
  if (90.0 < std::fabs(yaw - heading)) heading = 0.0 < heading ? heading - 180.0 : heading - -180.0;
  const double delta = heading - yaw;
  const bool forward = !(s_.speed < 0.0f);
  // A corner off lane on one side only leaves the drift as is (moving forward: front-right without rear-right or front-left
  // without rear-left; the opposite in reverse).
  const bool hold = forward ? ((f1 && !f2) || (f3 && !f4)) : ((f2 && !f1) || (f4 && !f3));
  if (!hold) {
    bool clampHigh = true;
    if (std::fabs(delta) < 180.0 && forward) {
      const float t = f(delta * 0.020833334f);
      const double sum = static_cast<double>(f(static_cast<double>(t) * s_.speed * 0.028571429f)) + s_.yawRate;
      s_.yawRate = f(sum);
      if (sum < -2.5) {
        s_.yawRate = -2.5f;
        clampHigh = false;
      }
    } else if (s_.yawRate < -2.5f) {
      s_.yawRate = -2.5f;
      clampHigh = false;
    }
    if (clampHigh && 2.5f < s_.yawRate) s_.yawRate = 2.5f;
  }
  s_.yaw = f(static_cast<double>(s_.yawRate) + s_.yaw);
  if (360.0f < s_.yaw) s_.yaw = f(static_cast<double>(s_.yaw) - 360.0f);
  if (s_.yaw < 0.0f) s_.yaw = f(static_cast<double>(s_.yaw) - -360.0f);
  s_.countdown = 0;
}

// Walls; the decompiler mixes up the four sides' flags. x86emu golden. The 120-wide square around the vehicle (camera object
// matrix axes times 60): its four sides (rear, right, front, left) are traced one way then the other (`IntersectSegmentObjects`,
// the second hit replaces the first). Two sides hit give the wall (through both points) and a side index (1 to 4, chosen by the
// pair and, for rear + left or front + rear, by the distance from the point to the rear-left corner: 60); none: nothing. The four
// corners are probed 39.37 below: the first corner without ground (or whose side is the index) is the sunk corner; all grounded
// and no index: nothing. The vehicle moves by half the offset between that corner and its projection on the wall; velocity
// becomes its projection on the wall (95%); heading turns 2 degrees (drift +-2) towards the ungrounded side.
// Deviation: with one side hit, the original reads an index and a second point from stale stack; we use index 0 and a second
// point along the hit side (wall parallel to that side).
void SliderDrive::computeObstruction() {
  ORIG_ADDR(0x00459bd0);  // ComputeCameraObstruction
  Mat3 m;
  if (!cameraMatrix || !cameraMatrix(m)) return;
  const Vec3 fwd = transformVectorByMatrix(0.0f, 0.0f, 1.0f, m);
  const Vec3 right = transformVectorByMatrix(1.0f, 0.0f, 0.0f, m);
  const float fx = f(static_cast<double>(fwd[0]) * 60.0f), fz = f(static_cast<double>(fwd[2]) * 60.0f);
  const float rx = f(static_cast<double>(right[0]) * 60.0f), rz = f(static_cast<double>(right[2]) * 60.0f);
  const float y = s_.followY;
  const float backZ = f(static_cast<double>(s_.posZ) - rz);  // stored; the extended value continues for the rear-left corner
  const Vec3 c0 = {f(static_cast<double>(s_.posX) - rx - fx), y, f(static_cast<double>(s_.posZ) - rz - fz)};  // rear-left
  const Vec3 c1 = {f(static_cast<double>(rx) + s_.posX - fx), y, f(static_cast<double>(rz) + s_.posZ - fz)};  // rear-right
  const Vec3 c2 = {f(static_cast<double>(rx) + fx + s_.posX), y, f(static_cast<double>(rz) + fz + s_.posZ)};  // front-right
  const Vec3 c3 = {f(static_cast<double>(s_.posX) - rx + fx), y, f(static_cast<double>(fz) + backZ)};          // front-left
  const Vec3* corners[4] = {&c0, &c1, &c2, &c3};
  // Side k: from corner k to corner k+1, then backwards.
  bool touched[4] = {};
  Vec3 hits[4] = {};
  for (int pass = 0; pass < 2; ++pass) {
    for (int k = 0; k < 4; ++k) {
      const Vec3& a = *corners[k];
      const Vec3& b = *corners[(k + 1) % 4];
      Vec3 h;
      if (segment && segment(pass == 0 ? a : b, pass == 0 ? b : a, h)) {
        touched[k] = true;
        hits[k] = h;
      }
    }
  }
  const bool A = touched[0], B = touched[1], C = touched[2], D = touched[3];
  const auto farFromBackLeft = [&](const Vec3& h) {
    const double ex = static_cast<double>(h[0]) - c0[0], ez = static_cast<double>(h[2]) - c0[2];
    return 60.0 < std::sqrt(ex * ex + ez * ez);
  };
  int edge = 0;
  int e0 = -1, e1 = -1;
  if (B) {
    e0 = 1;
    if (A) e1 = 0, edge = 2;
    else if (C) e1 = 2, edge = 3;
    else if (D) e1 = 3, edge = farFromBackLeft(hits[3]) ? 3 : 2;
  } else if (C) {
    e0 = 2;
    if (D) e1 = 3, edge = 4;
    else if (A) e1 = 0, edge = farFromBackLeft(hits[0]) ? 2 : 1;
  } else if (D) {
    e0 = 3;
    if (A) e1 = 0, edge = 1;
  } else if (A) {
    e0 = 0;
  } else {
    return;
  }
  const float e0x = hits[e0][0], e0z = hits[e0][2];
  float e1x, e1z;
  if (e1 >= 0) {
    e1x = hits[e1][0];
    e1z = hits[e1][2];
  } else {
    // Single side hit (see the deviation above).
    const Vec3& a = *corners[e0];
    const Vec3& b = *corners[(e0 + 1) % 4];
    e1x = f(static_cast<double>(e0x) + f(static_cast<double>(b[0]) - a[0]));
    e1z = f(static_cast<double>(e0z) + f(static_cast<double>(b[2]) - a[2]));
  }
  const float groundY = f(static_cast<double>(s_.followY) - kProbeDepth);
  bool o[4];
  for (int k = 0; k < 4; ++k) {
    Ground ground;
    o[k] = pick && pick((*corners[k])[0], groundY, (*corners[k])[2], ground);
  }
  const Vec3* corner = nullptr;
  for (int k = 0; k < 4 && corner == nullptr; ++k)
    if (!o[k] || edge == k + 1) corner = corners[k];
  if (corner == nullptr) return;
  const float cx = f(static_cast<double>((*corner)[0]) - e0x);
  const float cz = f(static_cast<double>((*corner)[2]) - e0z);
  if (s_.speed == 0.0f) s_.speed = 0.01f;
  const double speedAbs = std::fabs(s_.speed);
  const float vx = f(-static_cast<double>(s_.velX) / speedAbs);
  const float vz = f(-static_cast<double>(s_.velZ) / speedAbs);
  const double wx = static_cast<double>(e1x) - e0x, wz = static_cast<double>(e1z) - e0z;
  float len = f(std::sqrt(wx * wx + wz * wz));
  if (len == 0.0f) len = 0.01f;
  const float ux = f(static_cast<double>(f(wx)) / len);
  const float uz = f(static_cast<double>(f(wz)) / len);
  const double proj = static_cast<double>(uz) * cz + static_cast<double>(ux) * cx;
  s_.posX = f(s_.posX - ((ux * proj + e0x) - (*corner)[0]) * -0.5f);
  s_.posZ = f(s_.posZ - ((uz * proj + e0z) - (*corner)[2]) * -0.5f);
  const double along = static_cast<double>(uz) * vz + static_cast<double>(ux) * vx;
  const float slideX = f(ux * along);
  const double slideZ = along * uz;
  if ((!o[0] && o[1]) || (!o[2] && o[3])) {
    s_.yaw = f(static_cast<double>(s_.yaw) - 2.0f);
    s_.yawRate = -2.0f;
  } else if ((o[0] && !o[1]) || (o[2] && !o[3])) {
    s_.yaw = f(static_cast<double>(s_.yaw) - -2.0f);
    s_.yawRate = 2.0f;
  }
  if (360.0f < s_.yaw) s_.yaw = f(static_cast<double>(s_.yaw) - 360.0f);
  else if (s_.yaw < 0.0f) s_.yaw = f(static_cast<double>(s_.yaw) - -360.0f);
  s_.velX = f(-(static_cast<double>(slideX) * speedAbs) * 95.0f * 0.01f);
  s_.velZ = f(-(slideZ * speedAbs) * 95.0f * 0.01f);
}

}  // namespace omikron::game
