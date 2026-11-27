#pragma once

#include <functional>
#include <string>
#include <vector>

#include "game/character_update.h"
#include "game/collision_query.h"
#include "game/scene_graph.h"

namespace omikron::game {

// Set by `InitializeSaveDefaults` (0x41f4c0).
struct PhysicsConstants {
  float slopeAngle = 30.0f;            // `_DAT_0091033c`, slope limit in degrees
  float stepHeight = 11.811024f;       // `_DAT_00910340`, 0.3 m
  float probeScale = 1.0f;             // `_DAT_00910358`, capsule sweep probe radius factor
  float climbReach = 29.527559f;       // `_DAT_00910344`, 0.75 m, height above the hand `TryClimbLedge` accepts
  float maxFallSpeed = 787.40155f;     // `flVelY` cap (20 m/s in units per second)
};

// Character physics (`FollowCharacterPath`: collisions, gravity, landing): `ResolveCollisions` (other characters),
// `ApplyCharacterPhysics`, `MoveCharacterWithCollision`, `ApplyCharacterGravity`, `CommitCharacterMovement`,
// `ResolveCharacterCollision` (sliding along walls). The scenery is the collision world (`CollisionWorld`).
class CharacterPhysics {
 public:
  CharacterPhysics(CharacterUpdater& updater, SceneGraph& graph, CollisionWorld& world);

  PhysicsConstants constants;

  // `ApplyCharacterPhysics` (0x4672d0).
  void applyCharacterPhysics(Perso& p);
  // `ResolveCollisions` (0x45e190): offset from collisions with other characters.
  Vec3 resolveCollisions(Perso& p);

  // `MoveCharacterWithCollision` (0x467030): finds the ground under the character and derives the capsule levels (`groundLevel`,
  // `clamp`, `capsuleTop`, `capsuleMid`). Returns 0 if no ground, else hit type + 1; `hitNode`, `normal` (world), `hit` are the ground's.
  int moveCharacterWithCollision(Perso& p, ObjectRef& hitNode, Vec3& normal, Vec3& hit);
  // End of `ApplyCharacterPhysics` and `ExitSliderInterfaceMode`: ground search, then cancel the step, knock out or apply gravity.
  void settleAfterMove(Perso& p, const float* verticalStep);
  // `ApplyCharacterGravity` (0x465460).
  void applyCharacterGravity(Perso& p, const ObjectRef& hitNode, const Vec3& normal, int hitType, float dy, const Vec3& hit);
  // `ResolveCharacterCollision` (0x469580): moves by `move` sliding along surfaces; `pushOut` gets the slide. True on collision.
  // `mode` (0 to 6) picks the forbidden components, `type` the sweep (0: contact spheres, 1: capsule). `only` (`param_10`, null
  // except in `MoveObjectOnPathWithCollision`): only this object is swept.
  bool resolveCharacterCollision(Perso& p, const Vec3& move, Vec3& pushOut, int mode, int type, const ObjectRef* only);
  // `MoveCharacterTowardTarget` (0x465d30): walks toward `target` (a scene object position) until within reach (23.6 for a low
  // object, 15.7 for a high one), turning first. `mode` 0: measured approach; 1: reached, the pickup gesture starts. Returns 0
  // (too far or outside the 50-degree cone), 1 (approach, or pickup of a high object) or 2 (pickup of a low object).
  int moveTowardTarget(Perso& p, const Vec3& target, int mode);
  // `CommitCharacterMovement` (0x4a9470).
  void commitCharacterMovement(Perso& p, int mode);
  // `UpdatePersoFallState` (0x4a8f30): states 11 to 14 (knocked out, climbing, falling, swimming).
  void updatePersoFallState(Perso& p);
  // `TryClimbLedge` (0x4a9580): a falling character grabs the ledge ahead (Climb state). True if it did.
  bool tryClimbLedge(Perso& p);

  CollisionWorld& world() { return world_; }
  const CollisionQueries& queries() const { return queries_; }

  // `ExecuteScenarCommand(SwitchSceneSlot, areaId)`: the ground belongs to another area's scene (in the chain), which the
  // character enters. Hook to `SceneSlots::switchActiveSlot`; without it the character is still attached to the new scene.
  std::function<void(int32_t)> switchSceneSlot;
  // Scene changes made and errors met ("cant find scene for perso !!").
  size_t sceneChanges = 0;
  const std::vector<std::string>& errors() const { return errors_; }
  // Body of a collision-table instance object (`AddDynamicCollision`: passers and traffic, `game/passers`); unset: skipped.
  std::function<bool(int id, CollisionEntries::Body& body)> instanceBody;
  // `SeparateOverlappingPersos` (0x49a610): called by `ApplyCharacterPhysics` for a DuelAI character.
  std::function<void(Perso&)> separateDuelists;
  // `ReassignPersoSceneFromPick` (0x459aa0): the character moves to the scene of the ground under it.
  void reassignSceneFromPick(Perso& p);

 private:
  // Ground from another scene (`MoveCharacterWithCollision`, `ReassignPersoSceneFromPick`): finds its scene entry, attaches the
  // character and switches the active slot. `cancelOutsideChain` (first caller only) cancels the move if the scene is outside
  // the chain; false if no entry is found.
  bool changeScene(Perso& p, const ObjectRef& hit, bool cancelOutsideChain);
  // Node tree of the character's scene (`Perso+0x19C`), else its model's.
  SceneNodeTree& sceneOf(const Perso& p) { return graph_.entryNodes(p.entry >= 0 ? p.entry : p.homeEntry); }
  const formats::TouchSphere* largestSphere(const Perso& p) const;
  void lowestSpheres(const Perso& p, const formats::TouchSphere*& lowest, const formats::TouchSphere*& second) const;
  void moveNodeBack(Perso& p, const Vec3& delta);

  CharacterUpdater& up_;
  SceneGraph& graph_;
  CollisionWorld& world_;
  CollisionQueries queries_;
  std::vector<std::string> errors_;
};

}  // namespace omikron::game
