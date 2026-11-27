#include "game/player_controller.h"

#include <cmath>
#include <cstdlib>

#include "core/orig_addr.h"

namespace omikron::game {

void PlayerController::clampPitch() {
  if (45.0f < pitchDegrees) pitchDegrees = 45.0f;
  if (pitchDegrees < -45.0f) pitchDegrees = -45.0f;
}

// The constant is 0.01745328, not pi / 180 rounded to float.
void PlayerController::setViewAngleDegrees(float degrees) {
  ORIG_ADDR(0x0047c260);  // SetViewAngleDegrees
  viewAngleTarget = static_cast<float>(static_cast<double>(degrees) * 0.01745328);
}

// Bit 0x04 is set by `MDAV` / `MDAR`. No-op without a controller, with the one-frame lock (0x800) or a nonzero move state.
void PlayerController::viewPitchInput(int forward, float dt) {
  ORIG_ADDR(0x0047cfc0);  // ApplyPlayerViewPitchInput
  if (!inputsFree()) return;
  if (flags & kAim) {
    pitchDegrees = forward != 0 ? dt + dt + pitchDegrees : dt * -2.0f + pitchDegrees;
    clampPitch();
    setViewAngleDegrees(pitchDegrees);
    return;
  }
  if (forward != 0) {
    if (0.0f < moveSpeed) moveSpeed = 0.0f;
    moveInput = -inputAccel;
    flags |= kMove;
    return;
  }
  if (moveSpeed < 0.0f) moveSpeed = 0.0f;
  flags |= kMove;
  moveInput = inputAccel;
}

// Bit 0x02 is set by `MDDG` / `MDDD`.
void PlayerController::strafeInput(int right) {
  ORIG_ADDR(0x0047cf70);  // ApplyPlayerStrafeInput
  if (!inputsFree()) return;
  strafeAccel = right != 0 ? -inputAccel : inputAccel;
  flags |= kStrafe;
}

void PlayerController::startJump() {
  ORIG_ADDR(0x0047d2e0);  // StartPlayerJump
  if (inputsFree() && jumping == 0.0f) {
    jumping = 1.0f;
    jumpValue = jumpPower;
    flags |= kJump | kLock;
  }
}

void PlayerController::setTargetMode(bool on) {
  ORIG_ADDR(0x0047ceb0);  // SetPlayerTargetMode
  pitchDegrees = 0.0f;
  if (on)
    flags |= kAim;
  else
    flags &= ~kAim;
}

// Heading -= dx x sensitivity x 0.01; pitch (clamped to +-45 degrees) += dy x speed x 0.01 x dt, sign set by the
// inversion; class 5 freezes the pitch at 0. Trap: 0.01 is a 4-byte float (0.00999999977648), though the decompiler
// shows a double. Products are computed in double, then stored as float.
void PlayerController::rotateByMouse(int dx, int dy, float dt, bool gameplaySuspended) {
  ORIG_ADDR(0x0047d370);  // RotateCameraByMouse
  if (controlled == nullptr || gameplaySuspended) return;
  constexpr double kHundredth = static_cast<double>(0.01f);
  controlled->yaw = static_cast<float>(static_cast<double>(controlled->yaw) - static_cast<double>(mouse.turnSensitivityPercent) * kHundredth * dx);
  if (flags & kNoPitch) {
    pitchDegrees = 0.0f;
    return;
  }
  const double sign = mouse.invertPitch ? 1.0 : -1.0;
  pitchDegrees = static_cast<float>(static_cast<double>(mouse.pitchSpeed) * kHundredth * (sign * dy) * static_cast<double>(dt) + static_cast<double>(pitchDegrees));
  clampPitch();
  setViewAngleDegrees(pitchDegrees);
}

namespace {

float f(double v) { return static_cast<float>(v); }
constexpr double kRad = 0.017453292519943295;

// `DAT_004cf7d0`: 30 records (stat 3 threshold, speed, acceleration). The original reads past the table when the stat exceeds 200.
constexpr int32_t kSpeedTable[30][3] = {{50, 9, 7},    {55, 9, 8},    {60, 10, 8},   {65, 10, 9},   {70, 11, 9},   {75, 11, 10},  {80, 12, 10},  {85, 12, 11},  {90, 13, 11},  {95, 13, 12},
                                        {100, 14, 12}, {105, 14, 13}, {115, 15, 13}, {120, 15, 14}, {125, 16, 15}, {130, 16, 15}, {135, 17, 16}, {140, 17, 16}, {145, 18, 17}, {150, 18, 17},
                                        {155, 19, 18}, {160, 19, 18}, {165, 20, 19}, {170, 20, 20}, {175, 20, 20}, {180, 21, 21}, {185, 22, 22}, {190, 22, 22}, {195, 23, 23}, {200, 24, 23}};

}  // namespace

// Zeroes the 27-word block (flags included), then: top speed = (stat 3 record speed x 30 / 100 + 5) x 1.3, deceleration
// = 20 % of it, input acceleration = record value x 0.043333333, jump = stat 0x24[3] x 0.39 (4-byte float constants),
// yaw cap = stat 0x24[1] (3.0 if not positive). Class 5 also sets bit 0x1000 (frozen pitch).
void PlayerController::initialize(Perso& perso, float cycle, const InitStats& stats) {
  ORIG_ADDR(0x0047cc70);  // InitializePlayerController
  const MouseSettings keep = mouse;
  const float viewTarget = viewAngleTarget;
  auto sound = std::move(playSound);
  *this = PlayerController();
  mouse = keep;
  playSound = std::move(sound);
  viewAngleTarget = viewTarget;
  controlled = &perso;
  cycleLength = cycle;
  bodyHeight = perso.boundMax;
  size_t row = 0;
  while (row < 29 && kSpeedTable[row][0] < stats.speedStat) ++row;
  cameraSpeed = f(static_cast<double>(static_cast<float>((kSpeedTable[row][1] * 30) / 100 + 5)) * static_cast<double>(1.3f));
  deceleration = f(static_cast<double>(cameraSpeed) * static_cast<double>(0.2f));
  inputAccel = f(static_cast<double>(static_cast<float>(kSpeedTable[row][2])) * static_cast<double>(0.043333333f));
  jumpPower = f(static_cast<double>(static_cast<float>(stats.jumpStat)) * static_cast<double>(0.39f));
  maxYawRate = static_cast<float>(stats.yawStat);
  if (maxYawRate <= 0.0f) maxYawRate = 3.0f;
  if (stats.classStat == 5) {
    stepSoundB = 0x45, stepSoundA = 0x46, hitSound = 0x44;
    flags |= kNoPitch;
  } else {
    stepSoundB = 0xA1, stepSoundA = 0xA2, hitSound = 0xBF;
    flags &= ~kNoPitch;
  }
  cameraOffset = stats.cameraOffset;
}

// Per frame: heading += `yawRate` x dt (wrapped to [0, 360]); pitch -> camera offset; jump countdown; forward and side
// speeds; view recoil after a hit (bit 0x400); character and root node move along the previous heading, with the walk
// bob (cosine of the animation phase); step bits 0x80 / 0x100 and their sounds. x87 results are stored as float where
// the original stores them.
void PlayerController::update(Perso& p, float dt, Host& host) {
  ORIG_ADDR(0x0047d4d0);  // UpdatePlayerController
  if (controlled == nullptr) return;
  uint32_t bits = flags;
  float stepMark = 0.0f;  // fVar9
  float step = f(static_cast<double>(inputAccel) * dt);  // local_10
  float top = cameraSpeed;  // local_8
  float yawBefore = prevViewYaw;  // local_c
  if (flags & kSlow) top = f(static_cast<double>(cameraSpeed) * 0.5);
  if (!(flags & kYaw)) yawRate = 0.0f;
  float yaw = f(static_cast<double>(yawRate) * dt + p.yaw);
  p.yaw = yaw;
  if (360.0f < yaw) p.yaw = f(static_cast<double>(yaw) - 360.0);
  if (p.yaw < 0.0f) p.yaw = f(static_cast<double>(p.yaw) - -360.0);
  setViewAngleDegrees(pitchDegrees);
  CameraOffset offset;
  offset.x = cameraOffset.x;
  offset.y = f(std::sin(static_cast<double>(pitchDegrees) * kRad) * cameraOffset.z + cameraOffset.y);
  offset.z = f(std::cos(static_cast<double>(pitchDegrees) * kRad) * cameraOffset.z);
  host.setCameraOffset(offset);
  if (0.0f < jumpValue) {
    jumpValue = f(static_cast<double>(jumpValue) - step);
    if (jumpValue < 0.0f) jumpValue = 0.0f;
  }
  if ((bits & kJump) == 0) {
    prevViewYaw = p.yaw;
    if ((bits & kMove) == 0) {
      if (0.0f < moveSpeed) {
        moveSpeed = f(static_cast<double>(moveSpeed) - deceleration);
        if (moveSpeed < 0.0f) moveSpeed = 0.0f;
      }
      if (moveSpeed < 0.0f) {
        moveSpeed = f(static_cast<double>(moveSpeed) + deceleration);
        if (0.0f < moveSpeed) moveSpeed = 0.0f;
      }
    } else if ((bits & kRun) == 0) {
      if (std::fabs(moveSpeed) <= top) {
        moveSpeed = f(static_cast<double>(moveInput) * dt + moveSpeed);
        if (top < std::fabs(moveSpeed)) {
          const bool negative = moveSpeed <= 0.0f;
          moveSpeed = top;
          if (negative) moveSpeed = -top;
        }
      } else if (moveSpeed <= 0.0f) {
        moveSpeed = f(static_cast<double>(moveSpeed) - static_cast<double>(step) * -2.0);
      } else {
        moveSpeed = f(static_cast<double>(moveSpeed) - (static_cast<double>(step) + step));
      }
    } else {
      moveSpeed = f(static_cast<double>(moveInput) * dt + moveSpeed);
      if (f(static_cast<double>(top) + top) < std::fabs(moveSpeed)) moveSpeed = f(static_cast<double>(top) + top);
    }
    if ((bits & kStrafe) == 0) {
      if (0.0f < strafeSpeed) {
        strafeSpeed = f(static_cast<double>(strafeSpeed) - (static_cast<double>(deceleration) + deceleration));
        if (strafeSpeed < 0.0f) strafeSpeed = 0.0f;
      }
      if (strafeSpeed < 0.0f) {
        strafeSpeed = f(static_cast<double>(deceleration) + deceleration + strafeSpeed);
        if (0.0f < strafeSpeed) strafeSpeed = 0.0f;
      }
    } else {
      strafeSpeed = f(static_cast<double>(strafeSpeed) - static_cast<double>(strafeAccel) * dt * -2.0);
      if (top < std::fabs(strafeSpeed)) {
        const bool negative = strafeSpeed <= 0.0f;
        strafeSpeed = top;
        if (negative) strafeSpeed = -top;
      }
    }
  }
  if ((bits & kRecoil) != 0) {
    recoilTimer = f(static_cast<double>(recoilTimer) - dt);
    if (0.0f < recoilTimer) {
      if (2.0f <= recoilTimer) {
        p.rotX = f(static_cast<double>(p.rotX) - static_cast<double>(recoilYaw) * dt);
        p.rotZ = f(static_cast<double>(p.rotZ) - static_cast<double>(recoilPitch) * dt);
      } else {
        p.rotX = f(static_cast<double>(recoilYaw) * dt + p.rotX);
        p.rotZ = f(static_cast<double>(recoilPitch) * dt + p.rotZ);
      }
    } else {
      bits &= 0xfbffu;
      p.rotX = 0.0f;
      p.rotZ = 0.0f;
    }
  }
  const float c = f(std::cos(static_cast<double>(yawBefore) * kRad));
  const double s = std::sin(static_cast<double>(yawBefore) * kRad);
  const float dx = f((static_cast<double>(c) * strafeSpeed - s * moveSpeed) * dt);
  const float dz = f((s * strafeSpeed + static_cast<double>(c) * moveSpeed) * dt);
  double bob;  // fVar11
  float animTime = p.anim ? p.anim->time() : 0.0f;
  float animPrev = p.anim ? p.anim->prevTime() : 0.0f;
  if ((bits & kNoBob) == 0) {
    if ((strafeSpeed == 0.0f && moveSpeed == 0.0f) || (bits & kJump) != 0) {
      animTime = animPrev = 1.0f;  // `Perso + 0xBC` and `+0xC0`
      if (p.anim) {
        p.anim->setTime(1.0f);
        p.anim->setPrevTime(1.0f);
      }
    } else {
      stepMark = 1.4013e-45f;
    }
    const float low = f(std::cos(static_cast<double>(animPrev) * 720.0 / cycleLength * kRad) * 3.0);
    const float phase = f(static_cast<double>(animTime) * 720.0 / cycleLength);
    bob = std::cos(static_cast<double>(phase) * kRad) * 3.0 - low;
  } else {
    bob = 0.0;
    stepMark = dz;
  }
  p.position[0] = f(static_cast<double>(dx) + p.position[0]);
  p.position[1] = f(static_cast<double>(p.position[1]) - static_cast<double>(jumpValue) * dt);
  p.position[2] = f(static_cast<double>(dz) + p.position[2]);
  host.offsetNode(p, dx, f(bob - static_cast<double>(jumpValue) * dt), dz);
  if ((bits & kJump) == 0) {
    jumping = f(static_cast<double>(jumping) - dt);
    if (jumping < 0.0f) jumping = 0.0f;
  } else if ((bits & kLock) == 0 && p.moveState == 0) {
    bits &= ~static_cast<uint32_t>(kJump);
  }
  if (stepMark != 0.0f) {
    const uint32_t before = bits;
    const float quarter = f(static_cast<double>(cycleLength) * 0.25);
    const float phase = animTime;
    if (quarter <= phase) {
      if (quarter + quarter <= phase) {
        if (f(static_cast<double>(quarter) * 3.0) <= phase) {
          if (phase < f(static_cast<double>(quarter) * 4.0) && (bits & kStepB) == 0) bits = (bits & 0xff7fu) | kStepB;
        } else if ((bits & kStepA) == 0) {
          bits = (bits & 0xfeffu) | kStepA;
        }
      } else if ((bits & kStepB) == 0) {
        bits = (bits & 0xff7fu) | kStepB;
      }
    } else if ((bits & kStepA) == 0) {
      bits = (bits & 0xfeffu) | kStepA;
    }
    // The newly set bit plays its step: 0x100 -> `g_wPlayerStepSoundIdA`, 0x80 -> `g_wPlayerStepSoundIdB`.
    if (playSound) {
      if ((bits & kStepB) && !(before & kStepB)) playSound(stepSoundA);
      if ((bits & kStepA) && !(before & kStepA)) playSound(stepSoundB);
    }
  }
  capsuleTop = p.capsuleTop;
  flags = bits & 0x17f0u;
}

}  // namespace omikron::game
