#pragma once

#include <cstdint>
#include <functional>

#include "game/perso.h"

namespace omikron::game {

// Offset of the current camera (`CameraObject + 0x7C`), read at initialization and rewritten every frame.
struct CameraOffset {
  float x = 0, y = 0, z = 0;
};

// Mouse settings (`g_wTurnSensitivityPercent` 0x90e1ac, `g_nCameraPitchSpeed` 0x90e1ae, next byte = invert); defaults
// from `InitializeSaveDefaults`.
struct MouseSettings {
  int16_t turnSensitivityPercent = 20;
  int16_t pitchSpeed = 15;
  bool invertPitch = false;  // `g_nCameraPitchSpeed._2_1_ != 0`
};

// Player controller in free first-person movement (shooting, `Meca.CTL`): the globals 0x6579b0..0x657a1b (27 words,
// zeroed by `InitializePlayerController`) written by the `MD*` messages and consumed each frame by
// `UpdatePlayerController` (`Shooting` state).
class PlayerController {
 public:
  // `g_dwPlayerControlFlags` bits.
  static constexpr uint32_t kRun = 0x01, kStrafe = 0x02, kMove = 0x04, kYaw = 0x08, kJump = 0x10, kSlow = 0x20, kNoBob = 0x40, kStepA = 0x80, kStepB = 0x100,
                            kAim = 0x200, kRecoil = 0x400, kLock = 0x800, kNoPitch = 0x1000;

  // `g_pPlayerController` (0x6579cc): the controlled `Perso` (nullptr: none).
  Perso* controlled = nullptr;
  uint32_t flags = 0;          // `g_dwPlayerControlFlags` 0x6579b0
  float strafeAccel = 0;       // `g_flPlayerStrafeAccel` 0x6579b4
  float moveInput = 0;         // 0x6579b8: sign and magnitude of the forward / back input
  float jumpValue = 0;         // 0x6579c0: copy of `jumpPower` at jump start
  float moveSpeed = 0;         // `g_flPlayerMoveSpeed` 0x6579c4
  float jumpPower = 0;         // 0x6579d4: jump stat x 0.39
  float inputAccel = 0;        // 0x6579d8: acceleration of one input
  float jumping = 0;           // 0x6579f8: 1.0 during a controller jump
  float pitchDegrees = 0;      // `g_flCameraPitchDegrees` 0x657a10
  float viewAngleTarget = 0;   // `g_flViewAngleTarget`: target pitch, radians
  MouseSettings mouse;
  // Controller sounds (short ids in the `SCPTDATA` scene; class 5 -> 0x45 / 0x46 / 0x44, else 0xA1 / 0xA2 / 0xBF):
  // `g_wPlayerStepSoundIdB` 0x657a16 (step of bit 0x80), `g_wPlayerStepSoundIdA` 0x657a18 (step of bit 0x100),
  // `g_wPlayerHitRecoilSoundId` 0x657a14 (`StartPlayerHitRecoil`).
  int16_t stepSoundB = 0, stepSoundA = 0, hitSound = 0;
  // `PlaySound3D(FindRecordByShortId(SCPTDATA, id), 0, NULL, &g_dwPlayerControlFlags)`: wired by the session (kept by `initialize`).
  std::function<void(int16_t id)> playSound;
  float strafeSpeed = 0;       // `g_flPlayerStrafeSpeed` 0x6579bc
  float cycleLength = 0;       // 0x6579c8: walk animation length in frames (step phase)
  float cameraSpeed = 0;       // `g_flPlayerCameraSpeed` 0x6579d0: top speed
  float bodyHeight = 0;        // 0x6579dc: character's `flBoundMax`
  float capsuleTop = 0;        // 0x6579e0: character's `flCapsuleTop`, copied at end of frame
  float deceleration = 0;      // 0x6579e4: 20 % of top speed
  CameraOffset cameraOffset;   // 0x6579e8 / ec / f0: camera offset at initialization
  float recoilTimer = 0;       // 0x6579f4
  float prevViewYaw = 0;       // `g_flPlayerPrevViewYaw` 0x6579fc: heading that orients movement
  float maxYawRate = 0;        // 0x657a00
  float yawRate = 0;           // 0x657a04
  float recoilPitch = 0;       // 0x657a08
  float recoilYaw = 0;         // 0x657a0c

  // `IsPlayerJumpActive` (0x47cf00): 1 without a controller, else the jump bits (0x10 and 0x800).
  bool jumpActive() const { return controlled == nullptr || (flags & 0x810) != 0; }
  // `ApplyPlayerViewPitchInput(forward)` (0x47cfc0): `forward` 0 = back, 1 = forward; in aim mode, tilts the view.
  void viewPitchInput(int forward, float dt);
  // `ApplyPlayerStrafeInput(right)` (0x47cf70).
  void strafeInput(int right);
  // `StartPlayerJump` (0x47d2e0).
  void startJump();
  // `SetPlayerTargetMode(on)` (0x47ceb0).
  void setTargetMode(bool on);
  // `RotateCameraByMouse(dx, dy)` (0x47d370): turns the controlled character's heading and tilts the view.
  void rotateByMouse(int dx, int dy, float dt, bool gameplaySuspended);
  // `SetViewAngleDegrees` (0x47c260).
  void setViewAngleDegrees(float degrees);

  class Host {
   public:
    virtual ~Host() = default;
    // `SetCameraOffset(g_pCurrentCamera, offset)` (0x4135a0).
    virtual void setCameraOffset(const CameraOffset& offset) = 0;
    // `OffsetObjectPosition(root, delta)` on the root node of the controlled character's model.
    virtual void offsetNode(const Perso& perso, float dx, float dy, float dz) = 0;
  };
  // Stats and camera offset read by `InitializePlayerController`.
  struct InitStats {
    int32_t speedStat = 0;     // stat 3
    int32_t jumpStat = 0;      // stat 0x24, index 3 (0 if missing)
    int32_t yawStat = 0;       // stat 0x24, index 1 (0 if missing)
    int32_t classStat = 0;     // stat 7 (class 5 freezes the pitch)
    CameraOffset cameraOffset; // `GetCameraOffsetPtr(g_pCurrentCamera)`
  };
  // `InitializePlayerController(perso, cycle)` (0x47cc70): zeroes the block and sets it from the character's stats.
  void initialize(Perso& perso, float cycle, const InitStats& stats);
  // `UpdatePlayerController` (0x47d4d0): one frame. A step bit being set plays its sound (`playSound`).
  void update(Perso& perso, float dt, Host& host);

 private:
  bool inputsFree() const { return controlled != nullptr && (flags & kLock) == 0 && controlled->moveState == 0; }
  void clampPitch();
};

}  // namespace omikron::game
