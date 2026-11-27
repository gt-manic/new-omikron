#include <doctest/doctest.h>

#include <bit>
#include <vector>

#include "game/camera.h"

using namespace omikron;
using namespace omikron::game;

namespace {

struct FakeCameraHost : CameraHost {
  CameraPerso follower, thePlayer;
  int activeIndex = 3;
  bool entryActive = true;
  std::vector<int> waits;
  float wallZ = 1e9f;  // a flat wall at z = wallZ: segments crossing it stop there
  bool intersectSegment(const CameraVec3& from, const CameraVec3& to, CameraVec3& hit, bool& liquid) override {
    liquid = false;
    if (from[2] < wallZ && wallZ <= to[2]) {
      const float k = (wallZ - from[2]) / (to[2] - from[2]);
      hit = {from[0] + (to[0] - from[0]) * k, from[1] + (to[1] - from[1]) * k, wallZ};
      return true;
    }
    return false;
  }
  CameraPerso second;  // character 4
  CameraVec3 trackPosition = {0, 0, 0}, objectPosition = {0, 0, 0}, objectDirection = {0, 0, 1};
  int16_t trackAngle = 0;
  bool objectsKnown = false;
  CameraPerso perso(int index) override { return index == 3 ? follower : index == 4 ? second : CameraPerso{}; }
  // Scene object 5 (`GetSceneRecordAt`): its position and placement angles; other indices do not exist.
  bool sceneObjectPresent = true;
  CameraVec3 sceneObjectPosition = {0, 0, 0};
  CameraVec3 sceneObjectRotation = {0, 0, 0};
  bool sceneObject(int index, CameraVec3& position, CameraVec3& rotation) override {
    if (index != 5 || !sceneObjectPresent) return false;
    position = sceneObjectPosition;
    rotation = sceneObjectRotation;
    return true;
  }
  CameraPersoNodes nodes;  // head and root nodes of character 3
  CameraPersoNodes persoNodes(int index) override { return index == 3 ? nodes : CameraPersoNodes{}; }
  bool objectWorldPosition(int, CameraVec3& p) override {
    p = objectPosition;
    return objectsKnown;
  }
  bool objectAimDirection(int, CameraVec3& d) override {
    d = objectDirection;
    return objectsKnown;
  }
  bool rawTrackPoint(int, CameraVec3& p, int16_t& a) override {
    p = trackPosition;
    a = trackAngle;
    return objectsKnown;
  }
  CameraPerso player() override { return thePlayer; }
  int activeSceneIndex() override { return activeIndex; }
  bool sceneEntryActive(int) override { return entryActive; }
  void completeCameraWait(int slot) override { waits.push_back(slot); }
  int thumbnails = 0;  // `ArmThumbnailRefresh` calls
  void armThumbnailRefresh() override { ++thumbnails; }
};

CameraState customState(int tag, int16_t pivotBind = -1, int16_t aimBind = -1) {
  CameraState s;
  s.field08 = tag;
  s.position = {1, 2, 3};
  s.target = {4, 5, 6};
  s.roll = 190;
  s.fov = 75;
  s.mode = kCameraCustomState;
  s.pivotBindMode = pivotBind;
  s.aimBindMode = aimBind;
  s.aimSmoothing = 3;
  s.positionSmoothing = 8;
  s.angleSmoothing = 5;
  return s;
}

CameraModeRequest customRequest(const CameraState& state, float duration = 0, int endCommand = -1) {
  CameraModeRequest r;
  r.state = &state;
  r.mode = kCameraCustomState;
  r.persoIndex = r.persoIndex2 = 3;
  r.transitionDuration = duration;
  r.easing = 1;
  r.endCommand = endCommand;
  r.field10 = 0;
  return r;
}

}  // namespace

TEST_CASE("Camera: preset mode table (0x4c20c8) and scene record state") {
  const CameraState* follow = predefinedCameraState(0);
  REQUIRE(follow != nullptr);
  CHECK(follow->position[2] == doctest::Approx(-118.11023712158203));
  CHECK(follow->fov == 75.0f);
  CHECK(follow->aimSmoothing == 3);
  CHECK(follow->positionSmoothing == 8);
  CHECK(follow->angleSmoothing == 8);
  CHECK(predefinedCameraState(8)->pivotBindMode == 5);
  CHECK(predefinedCameraState(0x16) == nullptr);
  CHECK(predefinedCameraState(-1) == nullptr);

  formats::CameraRecord record;
  record.tag = 4421;
  record.position[0] = 100;
  record.target[2] = -7;
  record.roll = -3;
  record.fov = 74;
  record.mode = 12;
  record.pivotBindMode = -1;
  record.aimBindMode = 0;
  record.aimSmoothing = 4;
  record.positionSmoothing = 6;
  record.angleSmoothing = 2;
  const CameraState s = cameraStateFromRecord(record);
  CHECK(s.field08 == 4421);
  CHECK(s.position[0] == 100.0f);
  CHECK(s.target[2] == -7.0f);
  CHECK(s.roll == -3.0f);
  CHECK(s.fov == 74.0f);
  CHECK(s.aimBindMode == 0);
  CHECK(s.positionSmoothing == 6);
}

TEST_CASE("Camera: SetCameraMode alternates the two objects and applies the state") {
  FakeCameraHost host;
  CameraSystem camera(host);
  CHECK(camera.current().id == 1);
  CHECK(camera.current().mode == -1);

  const CameraState a = customState(10), b = customState(11, 0, -1);
  camera.setCameraMode(customRequest(a));
  CHECK(camera.current().id == 2);
  CHECK(camera.active()->id == 1);
  CHECK(camera.current().mode == kCameraCustomState);
  CHECK(camera.current().field08 == 10);
  CHECK(camera.current().pivotTarget == CameraVec3{1, 2, 3});  // binding -1: world position
  CHECK(camera.current().aimTarget == CameraVec3{4, 5, 6});
  CHECK(camera.current().roll == -170.0f);                     // 190 - 360
  CHECK(camera.current().aimSmoothing == 3);
  CHECK(camera.current().pivotSmoothing == 8);
  CHECK(camera.current().angleSmoothing == 5);
  CHECK((camera.current().flags & kCameraForceSnap) != 0);
  CHECK(camera.current().persoIndex2 == 3);

  // Same state requested again: nothing changes, the object stays.
  camera.setCameraMode(customRequest(a));
  CHECK(camera.current().id == 2);

  // Another state: the object alternates; a bound position (0) goes to the offset, not the position.
  camera.setCameraMode(customRequest(b));
  CHECK(camera.current().id == 1);
  CHECK(camera.current().pivotBindMode == 0);
  CHECK(camera.current().facingDirection == CameraVec3{1, 2, 3});
}

TEST_CASE("Camera: without a change the end command resumes at once") {
  FakeCameraHost host;
  CameraSystem camera(host);
  const CameraState a = customState(10);
  camera.setCameraMode(customRequest(a));
  CHECK(host.waits.empty());
  camera.setCameraMode(customRequest(a, 20, 5));
  REQUIRE(host.waits.size() == 1);
  CHECK(host.waits[0] == 5);
  CHECK(camera.transition().active == 0);
}

TEST_CASE("Camera: a transition lasts its duration then sends CompleteCameraWait") {
  FakeCameraHost host;
  CameraSystem camera(host);
  const CameraState a = customState(10), b = customState(11);
  camera.setCameraMode(customRequest(a));
  camera.setCameraMode(customRequest(b, 3, 7));
  CHECK(camera.transition().active == 1);
  CHECK(camera.transition().endCommand == 7);
  for (int i = 0; i < 3; ++i) camera.updateAudioSwitch(1.0f);  // elapsed 1, 2, 3: <= duration
  CHECK(host.waits.empty());
  CHECK(camera.transition().active == 1);
  camera.updateAudioSwitch(1.0f);  // 4 > 3
  REQUIRE(host.waits.size() == 1);
  CHECK(host.waits[0] == 7);
  CHECK(camera.transition().active == 0);
  CHECK(camera.transition().endCommand == -1);
}

TEST_CASE("Camera: a transition cut by a new change resumes its context") {
  FakeCameraHost host;
  CameraSystem camera(host);
  const CameraState a = customState(10), b = customState(11), c = customState(12);
  camera.setCameraMode(customRequest(a));
  camera.setCameraMode(customRequest(b, 30, 4));
  camera.updateAudioSwitch(1.0f);
  camera.setCameraMode(customRequest(c));
  REQUIRE(host.waits.size() == 1);
  CHECK(host.waits[0] == 4);
  CHECK(camera.active()->id == 4);  // the backup object
}

TEST_CASE("Camera: default follow derives from the character height") {
  FakeCameraHost host;
  host.follower.valid = true;
  host.follower.boundMax = 40.0f;
  host.follower.position = {10, 20, 30};
  host.thePlayer = host.follower;
  CameraSystem camera(host);
  CameraModeRequest r;
  r.mode = kCameraDefaultFollow;
  r.persoIndex = r.persoIndex2 = 3;
  camera.setCameraMode(r);
  const CameraObject& c = camera.current();
  CHECK(c.mode == 0);
  CHECK(c.followPivotYOffset == std::bit_cast<float>(0xbf333333u) * 40.0f);
  CHECK(c.saved0[1] == -c.followPivotYOffset);
  CHECK(c.followTargetY == 40.0f);
  CHECK(c.followResolvedY == 20.0f);
  CHECK(c.maxDistance == 5.0f);
  CHECK(c.collisionResult == 8);
  CHECK((c.flags & 0x1c) == 0x1c);
  CHECK(c.aimSmoothing == 3);
  CHECK(c.pivotSmoothing == 8);
}

TEST_CASE("Camera: during a duel any mode other than 0xE is refused") {
  FakeCameraHost host;
  host.thePlayer.valid = true;
  host.thePlayer.state = 2;  // DuelAI
  CameraSystem camera(host);
  const CameraState a = customState(10);
  camera.setCameraMode(customRequest(a));
  CHECK(camera.current().id == 1);
  CHECK(camera.current().mode == -1);
  CameraModeRequest duel;
  duel.mode = kCameraDuelFight;
  duel.persoIndex = duel.persoIndex2 = 3;
  camera.setCameraMode(duel);
  CHECK(camera.current().mode == kCameraDuelFight);
}

TEST_CASE("Camera: a scene leaving the chain returns the camera to default follow") {
  FakeCameraHost host;
  host.follower.valid = true;
  host.follower.boundMax = 40.0f;
  host.thePlayer = host.follower;
  CameraSystem camera(host);
  const CameraState a = customState(10);
  CameraModeRequest r = customRequest(a);
  r.field10 = 1;
  camera.setCameraMode(r);
  host.entryActive = true;
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().mode == kCameraCustomState);
  host.entryActive = false;
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().mode == kCameraDefaultFollow);
  CHECK(camera.current().persoIndex2 == 3);
}

TEST_CASE("Camera: UpdateCameraObject with a camera bound to a character (binding type 0)") {
  FakeCameraHost host;
  host.follower.valid = true;
  host.follower.position = {100, 50, -30};
  host.follower.rotation = {0, 0, 0};
  CameraSystem camera(host);
  CameraState s = customState(20, 0, 0);
  s.position = {0, 10, 0};  // relative position offset
  s.target = {1, 2, 3};     // relative target offset
  s.roll = 0;
  camera.setCameraMode(customRequest(s));
  CHECK((camera.current().flags & kCameraForceSnap) != 0);

  // First frame after the change: ForceSnap cancels smoothing; target = object position minus the rotated offset (identity here).
  camera.updateAudioSwitch(1.0f);
  CameraObject& c = camera.current();
  CHECK((c.flags & kCameraForceSnap) == 0);
  CHECK(c.field64 == CameraVec3{100, 50, -30});
  CHECK(c.aimTarget == CameraVec3{99, 48, -33});
  CHECK(c.pivotTarget == CameraVec3{100, 40, -30});
  CHECK((c.flags & (kCameraPositionBindingDirty | kCameraRotationBindingDirty)) != 0);  // the bound position just changed (0 -> 100...)

  // Next frame, character still: no dirty bit, nothing moves.
  camera.updateAudioSwitch(1.0f);
  CHECK((camera.current().flags & (kCameraPositionBindingDirty | kCameraRotationBindingDirty)) == 0);
  CHECK(camera.current().aimTarget == CameraVec3{99, 48, -33});

  // The character moves 30 along X: the target closes 1/3 (3-frame smoothing) toward the new position, the position 1/8.
  host.follower.position = {130, 50, -30};
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().aimTarget[0] == doctest::Approx(99.0 + 30.0 / 3.0));
  CHECK(camera.current().pivotTarget[0] == doctest::Approx(100.0 + 30.0 / 8.0));
  CHECK((camera.current().flags & kCameraPositionBindingDirty) != 0);
}

TEST_CASE("Camera: UpdateCameraObject with an unbound camera, floor and shake") {
  FakeCameraHost host;
  CameraSystem camera(host);
  const CameraState s = customState(30);
  camera.setCameraMode(customRequest(s));
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().pivotTarget == CameraVec3{1, 2, 3});
  CHECK(camera.current().aimTarget == CameraVec3{4, 5, 6});

  // Floor: the position is raised to the minimum.
  camera.current().flags |= kCameraClampPivotMinHeight;
  camera.current().minHeight = 7.0f;
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().pivotTarget[1] == 7.0f);

  // Shake: a vertical offset shared by position and target, which dies out at the end.
  camera.current().flags &= ~kCameraClampPivotMinHeight;
  camera.current().pivotTarget = {1, 2, 3};
  camera.current().aimTarget = {4, 5, 6};
  camera.current().shakeDuration = 2.0f;
  camera.current().shakeAmplitude = 10.0f;
  camera.updateAudioSwitch(1.0f);
  const float shift = camera.current().pivotTarget[1] - 2.0f;
  CHECK(shift != 0.0f);
  CHECK(camera.current().aimTarget[1] - 5.0f == doctest::Approx(shift));
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().shakeDuration == 0.0f);
  CHECK(camera.current().shakeAmplitude == 0.0f);
}

TEST_CASE("Camera: InitializeCameraSystem leaves the objects' smoothed angles in place") {
  FakeCameraHost host;
  host.follower.valid = true;
  host.follower.rotation = {0, 200, 0};
  CameraSystem camera(host);
  const CameraState s = customState(20, 0, 0);
  camera.setCameraMode(customRequest(s));
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().smoothedAngles[1] == 200.0f);
  camera.initialize();
  CHECK(camera.current().id == 1);  // the current camera restarts from the first object
  CHECK(camera.current().mode == -1);
  const CameraState b = customState(21, 0, 0);
  camera.setCameraMode(customRequest(b));
  CHECK(camera.current().id == 2);  // object 2 keeps its smoothed angles, as the original does
  CHECK(camera.current().smoothedAngles[1] == 200.0f);
  CHECK(camera.current().aimTarget == CameraVec3{0, 0, 0});  // while its default values are back
}

TEST_CASE("Camera: follow camera is pushed by a wall then comes back") {
  FakeCameraHost host;
  CameraSystem camera(host);
  const CameraState s = customState(40);
  camera.setCameraMode(customRequest(s));
  camera.updateAudioSwitch(1.0f);
  CameraObject& c = camera.current();
  c.flags |= kCameraEnableCollision | kCameraCollisionPushOut;
  c.collisionPushScale = 1.0f;
  c.followRecoveryDistance = 4.0f;
  c.followVerticalRecoveryDistance = 4.0f;
  c.pivotTarget = {0, 0, 100};
  c.aimTarget = {0, 0, 0};

  // A wall 60 from the target: the camera sits against it, the follow distance is 60.
  host.wallZ = 60.0f;
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().collisionMode == 1);
  CHECK(camera.current().followCollisionDistance == doctest::Approx(60.0));
  CHECK(camera.current().pivotTarget[2] == doctest::Approx(60.0));

  // The wall goes away: the ideal position (binding is free) is checked (mode 2), then the distance returns to 100 by quarters.
  host.wallZ = 1e9f;
  camera.current().pivotTarget = {0, 0, 100};
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().collisionMode == 2);
  const float first = camera.current().followCollisionDistance;
  camera.current().pivotTarget = {0, 0, 100};
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().followCollisionDistance > first);
  CHECK(camera.current().followCollisionDistance <= 100.0f);
}

TEST_CASE("Camera: TraceCameraLine brings the position back to the first obstacle") {
  FakeCameraHost host;
  CameraSystem camera(host);
  const CameraState s = customState(41);
  camera.setCameraMode(customRequest(s));
  camera.updateAudioSwitch(1.0f);
  camera.current().flags |= kCameraEnableCollision;  // no push or sway: TraceCameraLine
  camera.current().pivotTarget = {0, 0, 100};
  camera.current().aimTarget = {0, 0, 0};
  host.wallZ = 30.0f;
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().pivotTarget[2] == doctest::Approx(30.0));
}

TEST_CASE("Camera: binding types 5, 6 and 9") {
  FakeCameraHost host;
  host.follower.valid = true;
  host.second.valid = true;
  host.follower.position = {0, 0, 0};
  host.second.position = {10, 0, 10};
  host.objectsKnown = true;
  CameraSystem camera(host);

  // Type 6 (between two characters) on the position: the midpoint and the heading from one to the other.
  CameraState between = customState(50, 6, -1);
  CameraModeRequest r = customRequest(between);
  r.field60 = 4;
  camera.setCameraMode(r);
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().aimOffset1 == CameraVec3{5, 0, 5});
  CHECK(camera.current().aimOffset2[1] == doctest::Approx(135.0));

  // Type 9 (track point) on the target: integer position and heading.
  host.trackPosition = {100, 0, -50};
  host.trackAngle = 90;
  const CameraState track = customState(51, -1, 9);
  camera.setCameraMode(customRequest(track));
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().field64 == CameraVec3{100, 0, -50});
  CHECK(camera.current().aimOffset0 == CameraVec3{0, 90, 0});

  // Type 5 (object position and direction) on the target: heading = atan2(z, x) + 90 degrees.
  host.objectPosition = {1, 2, 3};
  host.objectDirection = {0, 0, 2};
  const CameraState object = customState(52, -1, 5);
  camera.setCameraMode(customRequest(object));
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().field64 == CameraVec3{1, 2, 3});
  CHECK(camera.current().aimOffset0[1] == doctest::Approx(180.0));
}

// Binding types 1 to 3 (`BindCameraToPersoWorldPosition`, `BindCameraToPersoChildOffsetPosition`,
// `BindCameraToPersoChildMatrixPosition`): a dialogue's choice-menu shot binds the camera to the player with type 1 (head
// position, character angles plus its aim angles).
TEST_CASE("Camera: binding types 1, 2 and 3 (character head and root nodes)") {
  FakeCameraHost host;
  host.follower.valid = true;
  host.follower.hasHead = true;
  host.follower.rootPosition = {1, 2, 3};
  host.follower.position = {500, 500, 500};  // binding type 1 does not read the character position
  host.follower.rotation = {0, 90, 0};
  host.follower.target = {0, 200, 0};  // 200 degrees: brought to -160 before being added
  host.nodes.valid = true;
  host.nodes.headRenderPosition = {10, 20, 30};
  host.nodes.headObjectPosition = {40, 50, 60};
  host.nodes.rootHeading = 33.0f;
  CameraSystem camera(host);

  // Type 1 on the target: the head (render position), heading = 90 + (200 - 360) = -70.
  camera.setCameraMode(customRequest(customState(60, -1, 1)));
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().field64 == CameraVec3{10, 20, 30});
  CHECK(camera.current().aimOffset0 == CameraVec3{0, -70, 0});

  // Type 1 on the position: same reads into the side 1 fields.
  camera.setCameraMode(customRequest(customState(61, 1, -1)));
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().aimOffset1 == CameraVec3{10, 20, 30});
  CHECK(camera.current().aimOffset2 == CameraVec3{0, -70, 0});

  // No head node: the root object position.
  host.follower.hasHead = false;
  camera.setCameraMode(customRequest(customState(62, -1, 1)));
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().field64 == CameraVec3{1, 2, 3});

  // Type 2: the root object position, heading only (the root node's).
  host.follower.hasHead = true;
  camera.setCameraMode(customRequest(customState(63, -1, 2)));
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().field64 == CameraVec3{1, 2, 3});
  CHECK(camera.current().aimOffset0 == CameraVec3{0, 33, 0});

  // Type 3: the head node object position, same heading.
  camera.setCameraMode(customRequest(customState(64, -1, 3)));
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().field64 == CameraVec3{40, 50, 60});
  CHECK(camera.current().aimOffset0 == CameraVec3{0, 33, 0});

  // A character without a root node: type 2 reads only the root object position and does not write the follow angles (the
  // node heading, changed here, does not reach the object).
  host.nodes.valid = false;
  host.nodes.rootHeading = 77.0f;
  camera.setCameraMode(customRequest(customState(65, -1, 2)));
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().field64 == CameraVec3{1, 2, 3});
  CHECK(camera.current().aimOffset0[1] != 77.0f);
}

// Binding type 4 (`BindCameraToSceneEntity`): the target reads scene object `persoIndex`, the position scene object
// `persoIndex2`; main node position, placement angles. Game data never reaches it (see `camera.cpp`): this test is the only check.
TEST_CASE("Camera: binding type 4 (scene object)") {
  FakeCameraHost host;
  host.sceneObjectPosition = {100, 200, 300};
  host.sceneObjectRotation = {10, 20, 30};
  CameraSystem camera(host);
  const CameraState state = customState(70, 4, 4);
  CameraModeRequest request = customRequest(state);
  request.persoIndex = 5;
  request.persoIndex2 = 5;
  camera.setCameraMode(request);
  camera.updateAudioSwitch(1.0f);
  // Both sides: the target in `field64` / `aimOffset0`, the position in `aimOffset1` / `aimOffset2`.
  CHECK(camera.current().field64 == CameraVec3{100, 200, 300});
  CHECK(camera.current().aimOffset0 == CameraVec3{10, 20, 30});
  CHECK(camera.current().aimOffset1 == CameraVec3{100, 200, 300});
  CHECK(camera.current().aimOffset2 == CameraVec3{10, 20, 30});

  // The object moves: the binding follows on the next frame.
  host.sceneObjectPosition = {400, 500, 600};
  host.sceneObjectRotation = {0, 90, 0};
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().field64 == CameraVec3{400, 500, 600});
  CHECK(camera.current().aimOffset2 == CameraVec3{0, 90, 0});

  // Missing object (the original would dereference a null pointer): the follow fields keep their value.
  host.sceneObjectPresent = false;
  host.sceneObjectPosition = {7, 7, 7};
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.current().field64 == CameraVec3{400, 500, 600});
}

TEST_CASE("Camera: mode 0x11 makes the bound position fixed") {
  FakeCameraHost host;
  host.follower.valid = true;
  host.follower.position = {100, 50, -30};
  CameraSystem camera(host);
  CameraModeRequest r;
  r.mode = kCameraAttachToPlayer;
  r.persoIndex = r.persoIndex2 = 3;
  camera.setCameraMode(r);
  const CameraObject& c = camera.current();
  CHECK(c.mode == kCameraAttachToPlayer);
  CHECK(c.pivotBindMode == -1);
  CHECK((c.flags & kCameraFirstPersonRecenterArmed) != 0);
  CHECK((c.flags & kCameraEnableCollision) == 0);
  CHECK(c.pivotTarget == c.pivot);
}

TEST_CASE("Camera: transition duration follows the distance (easings 2 and 4)") {
  FakeCameraHost host;
  CameraSystem camera(host);
  const CameraState a = customState(60), b = customState(61);
  camera.setCameraMode(customRequest(a));
  camera.updateAudioSwitch(1.0f);
  CameraModeRequest r = customRequest(b, 10, 9);
  r.easing = 2;
  camera.setCameraMode(r);
  camera.current().pivotTarget = {0, 0, 0};
  const_cast<CameraObject*>(camera.active())->pivotTarget = {0, 0, 0};
  // Zero distance between the two cameras: easing 2 cancels the transition and resumes the context.
  camera.updateAudioSwitch(1.0f);
  CHECK(host.waits.size() == 1);
  CHECK(host.waits[0] == 9);
  CHECK(camera.transition().active == 0);
}

TEST_CASE("Camera: easing 1 goes through the midpoint threshold") {
  FakeCameraHost host;
  CameraSystem camera(host);
  const CameraState a = customState(70), b = customState(71);
  camera.setCameraMode(customRequest(a));
  camera.updateAudioSwitch(1.0f);
  camera.setCameraMode(customRequest(b, 10, 3));  // easing 1
  camera.updateAudioSwitch(1.0f);
  CHECK(camera.transition().midThreshold == 5.0f);
  const float early = camera.transition().blendFactor;
  for (int i = 0; i < 8; ++i) camera.updateAudioSwitch(1.0f);
  CHECK(camera.transition().blendFactor > early);
  CHECK(camera.transition().blendFactor <= 1.0f);
}

// `UpdateCameraAudioSwitch` (0x4187b0): a camera's 0x2000 flag (set by mode 0x14) requests the save thumbnail
// (`ArmThumbnailRefresh`), then clears: only once.
TEST_CASE("Camera: mode 0x14 requests the save thumbnail once") {
  FakeCameraHost host;
  host.follower.valid = true;
  host.thePlayer = host.follower;
  CameraSystem camera(host);
  CameraModeRequest r;
  r.mode = kCameraScriptedPaletteReset;
  r.persoIndex = r.persoIndex2 = 3;
  camera.setCameraMode(r);
  CHECK(host.thumbnails == 0);
  camera.updateAudioSwitch(1.0f);
  CHECK(host.thumbnails == 1);
  CHECK((camera.current().flags & kCameraRequestSaveThumbnail) == 0);
  camera.updateAudioSwitch(1.0f);
  CHECK(host.thumbnails == 1);
}

TEST_CASE("Camera: without mode 0x14 no thumbnail is requested") {
  FakeCameraHost host;
  host.follower.valid = true;
  host.thePlayer = host.follower;
  CameraSystem camera(host);
  CameraModeRequest r;
  r.mode = kCameraDefaultFollow;
  r.persoIndex = r.persoIndex2 = 3;
  camera.setCameraMode(r);
  camera.updateAudioSwitch(1.0f);
  CHECK(host.thumbnails == 0);
}
