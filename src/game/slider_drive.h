#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "formats/animation.h"
#include "game/passers.h"
#include "game/perso.h"

namespace omikron::game {

// Manual slider driving: the Sneak slider tab's "Manual" button (element 0xE, `AttachCameraFollowRig`, 0x49d4a0) calls
// `StartCameraFollow(g_pCameraObject, g_pPlayerPerso)`; while `g_dwCameraFollowEnabled` is set, `RenderGameFrame` calls
// `UpdateCameraSystem` instead of `UpdateAllCharacters`. Ghidra names these globals "camera" (`g_flCameraPosX`,
// `g_flCameraVelocityX`, `g_flCameraYaw`...): they are the VEHICLE's position, velocity and heading, which `UpdateChaseCamera`
// copies into the camera object (the slider) and the player.
// Inputs are the frame's (`g_dwPolledInputState`): bits 4 / 8 forward / back, 1 / 2 turn, 0x20 ("back") gets off when the slider
// is nearly stopped.
class SliderDrive {
 public:
  using Vec3 = formats::Vec3;

  // Original state (globals 0x008f5da0-0x008f5e08 and 0x00539970-0x0053999c).
  struct State {
    bool enabled = false;          // `g_dwCameraFollowEnabled` (0x8f5e04)
    bool released = true;          // `g_nCameraFollowActive` (0x539988): 0 while driving, 1 after `AttachCameraToPlayer`
    int target = -1;               // `g_pCameraFollowTarget` (0x8f5da0): followed camera object (`cameraObjectIndex`), -1: none
    float posX = 0;                // `g_flCameraPosX` (0x8f5da4)
    float followY = 0;             // `g_flCameraFollowY` (0x8f5da8): vehicle height
    float posZ = 0;                // `g_flCameraPosZ` (0x8f5dac)
    float velX = 0;                // `g_flCameraVelocityX` (0x8f5db0)
    float velZ = 0;                // `g_flCameraVelocityZ` (0x8f5db8)
    float speed = 0;               // `g_flCameraDistance` (0x8f5dbc): signed speed (negative in reverse)
    float accel = 0;               // `_DAT_008f5dcc`: frame thrust
    float steerDrift = 0;          // `_DAT_008f5dd0`: steering times speed (above 0.769 the vehicle drifts)
    float yaw = 0;                 // `g_flCameraYaw` (0x8f5dd8): heading, degrees
    float roll = 0;                // `_DAT_008f5ddc`: roll, degrees in [0, 360) (0-11 right, 349-360 left)
    uint32_t input = 0;            // `g_dwCameraInputState` (0x8f5de0)
    int timer = 0;                 // `g_nCameraFollowTimer` (0x8f5df0)
    float bob = 0;                 // `_DAT_008f5e00`: idle bobbing phase (`UpdateCameraFollow`)
    int countdown = 0;             // `g_nCameraFollowCountdown` (0x8f5e08): push-back frames after a hit (set to 0x28)
    int collisionTarget = -1;      // `g_pCameraCollisionTarget` (0x8f5de4)
    float cruise = 0;              // `_DAT_0053997c`: previous frame's speed
    float yawRate = 0;             // `_DAT_008f5e18`: heading drift damped by `UpdateAutoCamera`, clamped to +-2.5, walls set +-2
    float autoOffX = 0;            // `g_flAutoCameraOffsetX` (0x8f5d80): per-frame lateral offset pulling the vehicle back into its lane
    float autoOffZ = 0;            // `g_flAutoCameraVelocityZ` (0x8f5d84)
    float laneNormalX = 0;         // `_DAT_008f5de8`: lane edge normal of the last correction (never reset)
    float laneNormalZ = 0;         // `_DAT_008f5dec`
    int reverseLatch = 0;          // `g_nCameraZoomDirection` (0x539978): 1 / -1 when the key opposes the direction of travel
    PersoState savedPlayerState = PersoState::Idle;  // `g_nSavedCameraFollowState` (0x53999c)
    int savedInstanceState = 0;    // `g_nCameraFollowInstanceState` (0x539970)
  };

  // Ground under a point (`PickObjectInBox(-1, x, y, z, ...)`): distance and hit object name (`*(object) + 0x10`).
  struct Ground {
    float distance = 0;
    std::string name;
  };
  // Traffic object or passer, read from its slot: world position (+0x24), direction (+0x18), `+0x34` (in 1/256:
  // `GetObjectViewDistance`, a traffic object's speed) and its instance object's radius (`GetInstanceObjectRadius`, `*(object) + 0x58`).
  struct Body {
    Vec3 position = {0, 0, 0};
    Vec3 direction = {0, 0, 0};
    float width = 0;
    float radius = 0;
  };

  // World hooks are wired to `passers` at construction; tests can replace them.
  SliderDrive(PasserSystem& passers, TrafficCameraHost& host);

  // `PickObjectInBox(-1, x, y, z, ...)` (false: nothing below).
  std::function<bool(float x, float y, float z, Ground& out)> pick;
  // Traffic objects (`g_pTrafficObjects`, 0x8f5e3c, 0x28 entries of 0x18 bytes): empty without traffic; false for an entry
  // without instance or model.
  std::function<bool(int index, Body& out)> trafficBody;
  // `SetObjectViewDistance(traffic object, v)`: `+0x34` = v * 256.
  std::function<void(int index, float width)> setTrafficWidth;
  // Passers (`g_pPassers`, 0x8f5e94, 200 entries of 0x48 bytes, slot at `+0x04`): false at the first passer without a slot
  // (end of list).
  std::function<bool(int index, Body& out)> passerBody;
  // Radius of the camera object's instance object (`GetInstanceObjectRadius(GetObjectEmbeddedInstance(g_pCameraFollowTarget))`).
  std::function<float()> targetRadius;
  // `SuppressObjectRendering(g_pPlayerPerso->+0x08, 8)`.
  std::function<void(Perso&)> hidePlayerModel;
  // `ScanScenarioZones(g_pPlayerPerso)` (0x467770).
  std::function<void(Perso&)> scanZones;
  // `ReassignPersoSceneFromPick(g_pPlayerPerso)` (0x459aa0).
  std::function<void(Perso&)> reassignScene;
  // `g_dwPolledInputState` (0x4e9718): the frame's inputs.
  std::function<uint32_t()> inputs;
  // `IntersectSegmentObjects(from, to, hit, -1, ...)` (0x444810): first point where the segment hits geometry (false: none,
  // `hit` untouched).
  std::function<bool(const Vec3& from, const Vec3& to, Vec3& hit)> segment;
  // `GetObjectMatrix(g_pCameraObject)`: the camera object's (slider's) matrix; false without camera object.
  std::function<bool(Mat3& out)> cameraMatrix;

  // `AttachCameraFollowRig` (0x49d4a0) then `StartCameraFollow` (0x457040): false without camera object or player.
  bool start();
  // `StopCameraFollow` (0x4570e0).
  void stop() { s_.enabled = false; }
  bool enabled() const { return s_.enabled; }
  // `UpdateCameraSystem` (0x458150), `dt` = `g_flFrameDeltaTime`.
  void update(float dt);

  // Steps, public for tests (`dt` is already the half step `UpdateCameraSystem` passes them).
  void updateMotion(float dt);  // `UpdateCameraMotion` (0x4573e0)
  void updateChase();           // `UpdateChaseCamera` (0x457f50)
  void attachToPlayer();        // `AttachCameraToPlayer` (0x4570f0)
  void updateFollow(float dt);  // `UpdateCameraFollow` (0x458600)
  void resolveCollision();      // `ResolveCameraCollision` (0x458880)
  int findSightBlocker();       // `FindCameraSightBlocker` (0x458490): passer index + 1, 0: none
  void avoidBlocker(int passer);  // `AdjustCameraFollowObstruction` (0x459970) (`passer`: index + 1)
  void updateAutoCamera();      // `UpdateAutoCamera` (0x458c70)
  void computeObstruction();    // `ComputeCameraObstruction` (0x459bd0)
  State& state() { return s_; }
  const State& state() const { return s_; }
  const std::string& lastError() const { return error_; }

 private:
  // `InitCameraFollow` (0x457270).
  void init();
  // `SetCameraMode(mode, &CameraModeDescriptor_00930800)`: fields the caller does not write keep their last value.
  void setCameraMode(int mode, int ref, int ref2, float transition, int easing);
  // Places the player node at its position (`SetObjectWorldPosition(Perso+0x08, position)`).
  void placePlayerNode(Perso& p, const Vec3& before);
  // `ComputeCameraObstacleDistance` (0x4583d0): weighted (x, 2 z) distance from the vehicle to a traffic object, 0 beyond
  // 1.5 times its radius.
  static float obstacleDistance(float x, float z, const Body& obstacle);
  // `FindClearCameraPos` (0x459810): lane edge between `from` (off lane) and `to`, by bisection (four probes); `out`: (x, z).
  void findClearPos(const float from[2], const float to[2], float out[2]);

  PasserSystem& passers_;
  TrafficCameraHost& host_;
  CameraModeRequest descriptor_;  // no shared descriptor (`PasserSystem::descriptor`)
  State s_;
  std::string error_;
};

}  // namespace omikron::game
