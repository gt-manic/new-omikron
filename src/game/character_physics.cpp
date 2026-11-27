#include "game/character_physics.h"

#include <cfloat>
#include <cmath>

#include "core/orig_addr.h"
#include "game/perso_moves.h"

namespace omikron::game {

namespace {
float f(double v) { return static_cast<float>(v); }
constexpr double kDegToRad = 0.017453292519943295;
constexpr double kRadToDeg = 57.29577951308232;
}  // namespace

CharacterPhysics::CharacterPhysics(CharacterUpdater& updater, SceneGraph& graph, CollisionWorld& world) : up_(updater), graph_(graph), world_(world), queries_(world) {}

// Misleading name: the contact sphere with the largest radius, the first on ties.
const formats::TouchSphere* CharacterPhysics::largestSphere(const Perso& p) const {
  ORIG_ADDR(0x00444360);  // FindHighestSurface
  const auto& spheres = p.model->touchSpheres;
  if (spheres.empty()) return nullptr;
  const formats::TouchSphere* best = &spheres[0];
  for (size_t i = 1; i < spheres.size(); ++i) {
    if (best->radius < spheres[i].radius) best = &spheres[i];
  }
  return best;
}

// Misleading name: the two contact spheres reaching lowest (largest y + radius, +Y is down). `second`: the lowest strictly
// above the first (the first if none).
void CharacterPhysics::lowestSpheres(const Perso& p, const formats::TouchSphere*& lowest, const formats::TouchSphere*& second) const {
  ORIG_ADDR(0x004443b0);  // FindTwoHighestSurfaces
  const auto& spheres = p.model->touchSpheres;
  lowest = second = nullptr;
  float bestBottom = -FLT_MAX;
  for (const formats::TouchSphere& s : spheres) {
    const float bottom = s.radius + s.y;
    if (bestBottom < bottom) {
      lowest = &s;
      bestBottom = bottom;
    }
  }
  float secondBottom = -FLT_MAX;
  for (const formats::TouchSphere& s : spheres) {
    const float bottom = s.radius + s.y;
    if (secondBottom < bottom && bottom < bestBottom) {
      second = &s;
      secondBottom = bottom;
    }
  }
  if (second == nullptr) second = lowest;
}

void CharacterPhysics::moveNodeBack(Perso& p, const Vec3& delta) { up_.persos().offsetNode(up_.persos().indexOf(p), delta); }

// End of `MoveCharacterWithCollision` and `ReassignPersoSceneFromPick` (0x459aa0). Both scan the two scene entries (non-zero
// state and owning the hit node's tree). An entry in the chain (state 2) receives the character (root node detached from its
// scene and linked to the entry's, `Perso+0x19C` points to it), then `SwitchSceneSlot(area id)`. An entry loaded outside the
// chain cancels `MoveCharacterWithCollision`'s move (back to the last safe position; `ReassignPersoSceneFromPick` does nothing).
// No entry: `ShowErrorMessage("cant find scene for perso !!")` and `MoveCharacterWithCollision` returns 0. Not ported: object
// `Perso+0x50` (detached and linked with the root node). The model changes node pool with the scene; the port does not move
// nodes between trees but installs a fresh copy in the destination entry (`PersoSystem::moveModel`).
bool CharacterPhysics::changeScene(Perso& p, const ObjectRef& hit, bool cancelOutsideChain) {
  ORIG_ADDR(0x00467030);  // MoveCharacterWithCollision
  int found = -1;
  for (int i = 0; i < 2; ++i) {
    if (graph_.entry(i).state != 0 && &graph_.entryNodes(i) == hit.tree) {
      found = i;
      break;
    }
  }
  if (found < 0) {
    errors_.push_back("cant find scene for perso !!");
    return false;
  }
  if (graph_.entry(found).state == 2) {
    // `DetachObjectFromParent` / `LinkObjectToParent` + `Perso+0x19C`: the model follows its scene. Its nodes change pool
    // (`PersoSystem::moveModel`), else they stay in the left area's tree, no longer drawn once out of the chain.
    if (found != p.homeEntry && p.active == 2) up_.persos().moveModel(up_.persos().indexOf(p), found, false, true);
    p.entry = found;
    ++sceneChanges;
    if (switchSceneSlot) switchSceneSlot(static_cast<int32_t>(graph_.entry(found).areaId));
  } else if (cancelOutsideChain) {
    const Vec3 d = {f(static_cast<double>(p.saved[0]) - p.position[0]), f(static_cast<double>(p.saved[1]) - p.position[1]), f(static_cast<double>(p.saved[2]) - p.position[2])};
    p.position = p.saved;
    up_.persos().offsetNode(up_.persos().indexOf(p), d);
  }
  return true;
}

// Ground computation; a ground from another scene goes to `changeScene`. The ray starts at the character's foot (probe of the
// second-lowest contact sphere, rotated by the character matrix) at the height of the PREVIOUS position; the sphere radius is
// that of the largest contact sphere.
int CharacterPhysics::moveCharacterWithCollision(Perso& p, ObjectRef& hitNode, Vec3& normal, Vec3& hit) {
  ORIG_ADDR(0x00467030);  // MoveCharacterWithCollision
  const formats::TouchSphere* lowest = nullptr;
  const formats::TouchSphere* second = nullptr;
  lowestSpheres(p, lowest, second);
  const formats::TouchSphere* biggest = largestSphere(p);
  if (second == nullptr || biggest == nullptr) return 0;
  p.clamp = p.capsuleTop;
  const Vec3 off = collision::transformVector({0.0f, second->y, 0.0f}, p.worldMatrix);
  const CollisionQueries::Pick pick = queries_.pickNearestObject(f(static_cast<double>(off[0]) + p.position[0]), f(static_cast<double>(off[1]) + p.saved[1]),
                                                                  f(static_cast<double>(off[2]) + p.position[2]), biggest->radius, 7.874016f);
  if (pick.type == 0) return 0;
  const float top = f((static_cast<double>(p.saved[1]) - p.position[1]) + pick.distance + off[1] + biggest->radius);
  p.groundLevel = f((static_cast<double>(pick.distance) + off[1]) - p.clamp);
  p.capsuleTop = top;
  p.capsuleMid = f((static_cast<double>(pick.ext) + top) - pick.distance);
  hitNode = pick.node;
  normal = pick.normal;
  hit = pick.hit;
  // Ground from another scene (a neighbouring area): the character changes scene.
  SceneNodeTree& mine = sceneOf(p);
  const SceneNode& rootNode = graph_.entryNodes(p.homeEntry).node(p.root);
  if (rootNode.home != rootNode.owner && pick.node.tree != &mine && pick.isSingle && !changeScene(p, pick.node, true)) return 0;
  return pick.type;
}

// x87 compares put an undefined result on the "less or equal" side. The approach animation pose (`SetPersoApproachBlend`,
// `SetPersoReachBlend`, `InterpolateHierarchyAnimationFrames`: four poses blended by angle) lives in `AnimationState` (buffer
// `+0x4F8`, first frame set at launch).
// The target is seen from the player's shoulder (node `Epauleg`, world position recomputed by `ApplyToObjectChildren`). The
// angle between the character's forward and the direction must stay under 50 degrees, or the character must be farther than
// the stop distance (except in mode 1); the cosine gives the stop distance: 23.622 below a 27.47 height difference, 15.748
// above with 10 degrees less. The stop distance must not exceed 47.244. Mode 0: the animation move scale (`moveScale`) is
// the gap to the stop distance × 0.0508; the wanted step is tried then undone (position and node restored); under 9.84 of
// travel the mode becomes 1 (the step is then made for good).
int CharacterPhysics::moveTowardTarget(Perso& p, const Vec3& target, int mode) {
  ORIG_ADDR(0x00465d30);  // MoveCharacterTowardTarget
  MdState& md = up_.md;
  constexpr float kLowReach = 27.472440719604492f;
  md.moveScale = 1.0f;
  const int slot = up_.persos().indexOf(p);
  SceneNodeTree& nodes = graph_.entryNodes(p.homeEntry);
  // In the original the node matrices ARE the pose (last `GetAnimationDelta`); here the pose is separate and must be copied
  // before reading the shoulder, or the shoulder comes from the last rendered pose.
  up_.persos().syncPose(p);
  nodes.applyTransforms(p.root);  // `ApplyToObjectChildren`
  const Vec3 shoulder = nodes.position(p.parts[PartEpauleg]);
  const Vec3 fwd = collision::transformVector({0.0f, 0.0f, -1.0f}, p.worldMatrix);
  const float dx = f(static_cast<double>(target[0]) - shoulder[0]);
  const float dy = f(static_cast<double>(target[1]) - shoulder[1]);
  const float dz = f(static_cast<double>(target[2]) - shoulder[2]);
  const float dx2 = f(static_cast<double>(dx) * dx);
  const float dy2 = f(static_cast<double>(dy) * dy);
  const float dist = f(std::sqrt(static_cast<double>(dz) * dz + dx2));
  const auto fail = [&]() {
    md.scaleMovement = 0;
    md.moveScale = 1.0f;
    return 0;
  };
  if (f(std::sqrt(static_cast<double>(dz) * dz + dy2 + dx2)) == 0.0f || dist == 0.0f) return fail();
  const float cosv = f((static_cast<double>(fwd[2]) * dz + static_cast<double>(fwd[0]) * dx) / dist);
  float angle = f(std::acos(static_cast<double>(cosv)) * 180.0 * 0.3183098861837907);
  if (0.0 < static_cast<double>(fwd[0]) * dz - static_cast<double>(fwd[2]) * dx) angle = -angle;
  float standoff;
  float pitchHigh = 0.0f;
  if (dy <= kLowReach) {
    standoff = f(23.622047424316406 / cosv);
  } else {
    angle = f(static_cast<double>(angle) - 10.0f);
    standoff = f(15.748031616210938 / cosv);
    pitchHigh = f((static_cast<double>(dy) - 57.0f) - -29.527559280395508f);
  }
  // `FCOMP` then `TEST AH, 0x41`: "less, equal or undefined" is "not greater".
  if (std::fabs(angle) > 50.0) {
    if (mode == 1) return fail();
    if (dist < standoff) return fail();
  }
  if (std::fabs(static_cast<double>(dist) - standoff) > 47.244096365500624) return fail();
  if (mode == 0) {
    const double ratio = std::fabs(static_cast<double>(dist) / standoff);
    if (!(ratio > 0.9) || ratio >= 1.1) {
      md.moveScale = f(std::fabs(static_cast<double>(dist) - standoff) * 0.0508);
    } else {
      mode = 1;
      md.scaleMovement = 0;
      md.moveScale = 1.0f;
    }
  }
  const float offX = f(static_cast<double>(standoff) * dx / dist);
  const float offZ = f(static_cast<double>(standoff) * dz / dist);
  const float beforeX = p.position[0];
  const float beforeZ = p.position[2];
  const float moveX = f((static_cast<double>(target[0]) - offX) - p.position[0]);
  const float moveZ = f((static_cast<double>(target[2]) - offZ) - p.position[2]);
  Vec3 push;
  if (mode == 0) {
    resolveCharacterCollision(p, {moveX, 0.0f, moveZ}, push, 1, 1, nullptr);
    const float mx = f(static_cast<double>(p.position[0]) - beforeX);
    const float mz = f(static_cast<double>(p.position[2]) - beforeZ);
    const float moved = f(std::sqrt(static_cast<double>(mx) * mx + static_cast<double>(mz) * mz));
    p.position[0] = f(static_cast<double>(p.position[0]) - mx);
    p.position[2] = f(static_cast<double>(p.position[2]) - mz);
    up_.persos().setNodePosition(slot, p.position);
    if (moved < 9.842519760131836f) {
      mode = 1;
      md.scaleMovement = 0;
      md.moveScale = 1.0f;
      resolveCharacterCollision(p, {moveX, 0.0f, moveZ}, push, 1, 1, nullptr);
      if (std::fabs(static_cast<double>(dist) - moved) > 49.21259842519685) return 0;
    }
  } else {
    md.scaleMovement = 0;
    resolveCharacterCollision(p, {moveX, 0.0f, moveZ}, push, 1, 1, nullptr);
  }
  const float length = f(std::sqrt(static_cast<double>(offX) * offX + static_cast<double>(offZ) * offZ + dy2));
  float pitch;
  if (dy > kLowReach) {
    pitch = pitchHigh;
  } else {
    pitch = f(std::asin(-static_cast<double>(dy) / length) * 180.0 * 0.3183098861837907);
  }
  float yaw = angle;
  if (dist < standoff && mode == 0) yaw = f(angle < 0.0f ? 180.0 - angle : static_cast<double>(angle) - 180.0);
  p.approachYaw = yaw;
  p.approachPitch = pitch;
  if (mode == 0) {  // `SetPersoApproachBlend`: move 600 (turn to the object), its aim buffer and move scaling
    if (p.anim) p.anim->primeApproachBlend();  // offsets at 1 before `ConfigurePersoBankMove`'s immediate step
    configureBankMove(p, 600);
    if (p.anim) p.anim->setApproachBlend(p.approachYaw);
    md.scaleMovement = 1;
    return 1;
  }
  configureBankMove(p, dy > kLowReach ? 0x29 : 0x8f);
  if (p.anim) p.anim->setReachBlend(p.approachYaw, p.approachPitch);  // `SetPersoReachBlend`
  return dy > kLowReach ? 1 : 2;
}

// Except for a climbing character, the move since the last safe position is undone then replayed with collisions (`mode`,
// sphere sweep); the safe position becomes the current one.
void CharacterPhysics::commitCharacterMovement(Perso& p, int mode) {
  ORIG_ADDR(0x004a9470);  // CommitCharacterMovement
  if (p.state != PersoState::Climbing) {
    const Vec3 d = {f(static_cast<double>(p.position[0]) - p.saved[0]), f(static_cast<double>(p.position[1]) - p.saved[1]), f(static_cast<double>(p.position[2]) - p.saved[2])};
    p.position = {f(static_cast<double>(p.position[0]) - d[0]), f(static_cast<double>(p.position[1]) - d[1]), f(static_cast<double>(p.position[2]) - d[2])};
    moveNodeBack(p, {-d[0], -d[1], -d[2]});
    Vec3 push;
    resolveCharacterCollision(p, d, push, mode, 0, nullptr);
  }
  p.saved = p.position;
  p.clamp = FLT_MAX;
  reassignSceneFromPick(p);
}

// See `changeScene`. Called by `MoveCharacterWithCollision` and `UpdateCameraSystem` (manual slider driving).
void CharacterPhysics::reassignSceneFromPick(Perso& p) {
  ORIG_ADDR(0x00459aa0);  // ReassignPersoSceneFromPick
  CollisionQueries::InBox box;
  if (queries_.pickObjectInBox(p.position[0], p.position[1], p.position[2], box)) {
    p.capsuleTop = box.distance;  // the original stores the distance in Perso+0x108
    SceneNodeTree& mine = sceneOf(p);
    const SceneNode& rootNode = graph_.entryNodes(p.homeEntry).node(p.root);
    if (rootNode.home != rootNode.owner && box.node.tree != &mine) changeScene(p, box.node, false);
  }
}

// Knocked out and climbing: `CommitCharacterMovement(0)`. Falling: the head node (`Perso+0x10`, "Tete") locates the character;
// the ground under the bottom of its box (middle flag 0x20000000: liquid) brings it back to 11.8 from the surface;
// `CommitCharacterMovement(3)`. Swimming: a "current" object (0x08000000) drifts it up (0.15 per time unit) and tilts (+0.2);
// out of the water (surface under the head, or no more liquid below) it falls again (move 0x12D, zone 0x15); in the water the
// tilt is clamped to [200, 340] and the 40 s timer (`FallState`) starts zone 0xC. The `nRenderMeshId` first argument of
// `PickObjectInBox` / `PickNearestObject` is read by neither.
void CharacterPhysics::updatePersoFallState(Perso& p) {
  ORIG_ADDR(0x004a8f30);  // UpdatePersoFallState
  constexpr uint32_t kLiquid = 0x20000000, kCurrent = 0x08000000;
  CharacterGlobals& g = up_.globals;
  const int slot = up_.persos().indexOf(p);
  SceneNodeTree& tree = graph_.entryNodes(p.homeEntry);
  switch (p.state) {
    case PersoState::KnockedDown:
    case PersoState::Climbing:
      commitCharacterMovement(p, 0);
      return;
    case PersoState::Falling:
    case PersoState::Swimming:
      break;
    default:
      return;
  }
  const int head = p.parts[1];
  if (p.root < 0 || head < 0) {
    errors_.push_back("UpdatePersoFallState: character has no head node");
    return;
  }
  up_.persos().syncPose(p);
  tree.applyTransforms(p.root);  // `ApplyToObjectChildren`
  const Vec3 headPos = tree.node(head).renderPosition;
  const auto flagsOf = [&](const ObjectRef& r) { return world_.view(r).flags(); };
  if (p.state == PersoState::Falling) {
    const SceneNodeTree::Geometry box3 = tree.geometry(head);
    const float y = f(static_cast<double>(box3.source ? box3.source->boxMin[1] : 0.0f) + headPos[1]);  // bottom of the head box
    CollisionQueries::InBox box;
    if (queries_.pickObjectInBox(headPos[0], y, headPos[2], box)) {
      float dy = 0.0f;
      bool move = false;
      if ((flagsOf(box.node) & kLiquid) == 0) {
        if ((p.flags & 2) == 0) {
          CollisionQueries::Segment seg;
          if (queries_.intersectSegmentObjects(p.position, {p.position[0], -FLT_MAX, p.position[2]}, seg) && (flagsOf(seg.node) & kLiquid) != 0) {
            dy = f((static_cast<double>(p.position[1]) - seg.distance) - (static_cast<double>(y) - -11.811024f));
            move = true;
          }
        }
      } else if (box.distance > 11.811024f) {
        dy = f(static_cast<double>(box.distance) - 11.811024f);
        move = true;
      }
      if (move) {
        p.position[1] = f(static_cast<double>(dy) + p.position[1]);
        p.saved[1] = f(static_cast<double>(dy) + p.saved[1]);
        up_.persos().offsetNode(slot, {0.0f, dy, 0.0f});
      }
    }
    commitCharacterMovement(p, 3);
    return;
  }

  // Swimming.
  bool swimming = true;
  CollisionQueries::InBox box;
  if (queries_.pickObjectInBox(headPos[0], headPos[1], headPos[2], box)) {
    const uint32_t flags = flagsOf(box.node);
    if ((flags & kLiquid) == 0) {
      if ((flags & kCurrent) != 0) {
        const float dy = f(static_cast<double>(g.dt) * -0.15);
        p.position[1] = f(static_cast<double>(dy) + p.position[1]);
        p.rotX = f(static_cast<double>(f(static_cast<double>(g.dt) * 0.2)) + p.rotX);
        up_.persos().offsetNode(slot, {0.0f, dy, 0.0f});
      } else {
        swimming = false;
      }
    } else {
      if (box.distance <= 0.0f) {
        commitCharacterMovement(p, 0);
        return;
      }
      const formats::TouchSphere* biggest = largestSphere(p);
      const CollisionQueries::Pick below = queries_.pickNearestObject(headPos[0], f(static_cast<double>(headPos[1]) - 78.74016), headPos[2], biggest ? biggest->radius : 0.0f, 7.874016f);
      if (below.type == 0 || (flagsOf(below.node) & kLiquid) == 0) {  // no water under the head: lifted by the surface
        p.position[1] = f(static_cast<double>(box.distance) + p.position[1]);
        up_.persos().offsetNode(slot, {0.0f, box.distance, 0.0f});
        commitCharacterMovement(p, 0);
        return;
      }
      swimming = false;
    }
  }
  if (!swimming) {  // out of the water: it falls
    configureBankMove(p, 0x12d);
    p.state = PersoState::Falling;
    p.rotX = 0.0f;
    p.flags &= 0xfffffffd;
    g.fallTriggered = 0;
    g.fallStartTime = 0;
    up_.host().addZoneToScene(0x15);
    commitCharacterMovement(p, 0);
    return;
  }
  if (p.rotX < 180.0f) {
    p.rotX = 270.0f;
  } else {
    if (p.rotX < 200.0f) p.rotX = 200.0f;
    if (340.0f < p.rotX) p.rotX = 340.0f;
  }
  commitCharacterMovement(p, 0);
  if (g.fallStartTime == 0) {
    g.fallStartTime = g.gameTimeMs;
    up_.host().initializeHudGauges();
  }
  if (static_cast<int32_t>(g.fallStartTime + 40000) < static_cast<int32_t>(g.gameTimeMs)) {
    if (g.fallTriggered == 0) {
      up_.host().addZoneToSceneForPerso(0xC, slot);
      g.fallTriggered = 1;
    }
  } else {
    up_.host().drawHudBar(static_cast<int>(static_cast<int32_t>((g.fallStartTime + 40000) - g.gameTimeMs) * 1000) / 40000, 1000);
  }
}

// From the bottom of the head box the ground must be water (0x20000000); then, 2 m lower, up to five points ahead (steps of 6.3
// along the heading) are probed for an object that is neither water nor current (0x28000000), with an upward normal (within
// 30° of vertical) and a ledge in reach (`climbReach`). A second sweep, from that point toward the character, looks for water;
// the character lands 27.6 above the ledge, in the Climb state (move 0x12F, default inputs).
bool CharacterPhysics::tryClimbLedge(Perso& p) {
  ORIG_ADDR(0x004a9580);  // TryClimbLedge
  constexpr uint32_t kLiquid = 0x20000000, kBlocking = 0x28000000;
  SceneNodeTree& tree = graph_.entryNodes(p.homeEntry);
  const int head = p.parts[1];
  if (p.root < 0 || head < 0) return false;
  up_.persos().syncPose(p);
  tree.applyTransforms(p.root);
  const Vec3 headPos = tree.node(head).renderPosition;
  const SceneNodeTree::Geometry geometry = tree.geometry(head);
  const float y = f(static_cast<double>(geometry.source ? geometry.source->boxMin[1] : 0.0f) + headPos[1]);
  const auto flagsOf = [&](const ObjectRef& r) { return world_.view(r).flags(); };
  CollisionQueries::InBox first;
  if (!queries_.pickObjectInBox(headPos[0], y, headPos[2], first) || (flagsOf(first.node) & kLiquid) == 0) return false;
  const double angle = static_cast<double>(p.yaw) * kDegToRad;
  const float probeY = f((static_cast<double>(first.distance) + y) - 78.74016);
  const float stepX = f(std::sin(angle) * 31.496063 * 0.2), stepZ = f(std::cos(angle) * 31.496063 * 0.2);
  float x = headPos[0], z = headPos[2];
  CollisionQueries::InBox ledge;
  int i = 0;
  for (; i < 5; ++i) {
    x = f(static_cast<double>(stepX) + x);
    z = f(static_cast<double>(z) - stepZ);
    if (queries_.pickObjectInBox(x, probeY, z, ledge) && (flagsOf(ledge.node) & kBlocking) == 0) break;
  }
  if (i == 5 || !(static_cast<double>(ledge.normal[1]) <= -std::cos(0.5235987901687622))) return false;
  const double height = 78.74016 - static_cast<double>(ledge.distance);
  if (static_cast<double>(constants.climbReach) < height) return false;
  if (!(0.0 <= height)) return false;
  const float backX = f((static_cast<double>(x) - p.position[0]) * 0.2), backZ = f((static_cast<double>(z) - p.position[2]) * 0.2);
  CollisionQueries::InBox water;
  int j = 0;
  for (; j < 5; ++j) {
    x = f(static_cast<double>(x) - backX);
    z = f(static_cast<double>(z) - backZ);
    if (queries_.pickObjectInBox(x, probeY, z, water) && (flagsOf(water.node) & kLiquid) != 0) break;
  }
  if (j == 5) return false;
  const Vec3 move = {f((static_cast<double>(x) - static_cast<double>(backX) * 2.5) - p.position[0]), f(((static_cast<double>(ledge.distance) + probeY) - -27.559055) - p.position[1]),
                     f((static_cast<double>(z) - static_cast<double>(backZ) * 2.5) - p.position[2])};
  p.position = {f(static_cast<double>(move[0]) + p.position[0]), f(static_cast<double>(move[1]) + p.position[1]), f(static_cast<double>(move[2]) + p.position[2])};
  up_.persos().offsetNode(up_.persos().indexOf(p), move);
  p.state = PersoState::Climbing;
  p.rotX = 0.0f;
  configureBankMove(p, 0x12f);
  up_.host().applyDefaultInputBindings();  // `ApplyInputBindings(0)` also resets the player's control slot
  if (Perso* player = up_.persos().player(); player != nullptr && player->control) player->control->resetControlSlot();
  return true;
}

// States 11 to 14 (knocked out, climbing, falling, swimming) have their own update (`UpdatePersoFallState`). Otherwise vertical
// speed grows with gravity (capped); the frame move (speed × dt) is applied then undone, replayed horizontally with collisions
// (the heading partly aligns with the wall followed, an eighth of the gap per frame), then the ground is searched and gravity
// applied with the vertical move.
void CharacterPhysics::applyCharacterPhysics(Perso& p) {
  ORIG_ADDR(0x004672d0);  // ApplyCharacterPhysics
  CharacterGlobals& g = up_.globals;
  const int slot = up_.persos().indexOf(p);
  if (static_cast<int>(p.state) > 10 && static_cast<int>(p.state) < 0xf) {
    updatePersoFallState(p);
    return;
  }
  const float vy = f(static_cast<double>(p.gravity) * g.dt + p.velocity[1]);
  p.velocity[1] = vy;
  if (constants.maxFallSpeed < vy) p.velocity[1] = constants.maxFallSpeed;
  Vec3 step = {f(static_cast<double>(p.velocity[0]) * g.dt), f(static_cast<double>(p.velocity[1]) * static_cast<double>(0.033333335f) * g.dt), f(static_cast<double>(p.velocity[2]) * g.dt)};
  p.position = {f(static_cast<double>(step[0]) + p.position[0]), f(static_cast<double>(step[1]) + p.position[1]), f(static_cast<double>(step[2]) + p.position[2])};
  up_.persos().offsetNode(slot, step);
  const Vec3 d = {f(static_cast<double>(p.position[0]) - p.saved[0]), f(static_cast<double>(p.position[1]) - p.saved[1]), f(static_cast<double>(p.position[2]) - p.saved[2])};
  p.position = {f(static_cast<double>(p.position[0]) - d[0]), f(static_cast<double>(p.position[1]) - d[1]), f(static_cast<double>(p.position[2]) - d[2])};
  up_.persos().offsetNode(slot, {-d[0], -d[1], -d[2]});
  Vec3 push;
  if (resolveCharacterCollision(p, {d[0], 0.0f, d[2]}, push, 1, 1, nullptr)) {
    if (p.state != PersoState::Shooting && p.quadActivated == 0 && up_.md.positionInterpolating == 0 && p.moveState == 0 && up_.md.scaleMovement == 0 && (p.flags & 1) == 0) {
      const float ax = f(static_cast<double>(p.position[0]) - p.saved[0]);
      const float az = f(static_cast<double>(p.position[2]) - p.saved[2]);
      if (0.0001f < std::fabs(d[0]) && 0.0001f < std::fabs(ax)) {
        double diff = std::atan2(static_cast<double>(az), static_cast<double>(ax)) * kRadToDeg - std::atan2(static_cast<double>(d[2]), static_cast<double>(d[0])) * kRadToDeg;
        if (diff < -180.0) diff = diff - -360.0;
        if (180.0 < diff) diff = diff - 360.0;
        const double yaw = static_cast<double>(p.yaw) - diff * -0.125;
        p.yaw = f(yaw);
        if (360.0 < yaw) p.yaw = f(yaw - 360.0);
        if (p.yaw < 0.0f) p.yaw = f(static_cast<double>(p.yaw) - -360.0);
      }
    }
    p.velocity[0] = 0.0f;
    p.velocity[2] = 0.0f;
  }
  if (p.state == PersoState::DuelAI && separateDuelists) separateDuelists(p);  // SeparateOverlappingPersos
  settleAfterMove(p, &d[1]);
}

// End of `ApplyCharacterPhysics` (0x4672d0) and of `ExitSliderInterfaceMode` (0x46b890). Without ground the character goes back
// to its last safe position; otherwise it is knocked out (`ApplyPersoKnockdown` (0x465390): state Active and ground object
// marked 0x8000000) or gravity applies with the vertical move, and the position becomes the safe one. `verticalStep`: the
// frame's vertical move (nullptr: position minus safe position, read after the ground search, as `ExitSliderInterfaceMode` does).
void CharacterPhysics::settleAfterMove(Perso& p, const float* verticalStep) {
  CharacterGlobals& g = up_.globals;
  const int slot = up_.persos().indexOf(p);
  ObjectRef hitNode;
  Vec3 normal, hit;
  const int type = moveCharacterWithCollision(p, hitNode, normal, hit);
  const float dy = verticalStep ? *verticalStep : f(static_cast<double>(p.position[1]) - p.saved[1]);
  if (type == 0) {
    const float px = p.position[0];
    p.position[0] = p.saved[0];
    const float dy = f(static_cast<double>(p.saved[1]) - p.position[1]);
    p.position[1] = p.saved[1];
    const float dz = f(static_cast<double>(p.saved[2]) - p.position[2]);
    p.position[2] = p.saved[2];
    up_.persos().offsetNode(slot, {f(static_cast<double>(p.saved[0]) - px), dy, dz});
  } else {
    const ObjectView hv = world_.view(hitNode);
    if (p.state == PersoState::Active && (hv.flags() & 0x8000000) != 0) {
      configureBankMove(p, 300);
      up_.host().applyInputBindings(1);
      p.state = PersoState::KnockedDown;
      p.moveState = 0;
      p.fallAccum = 0.0f;
      p.fallPeak = 0.0f;
      CameraModeRequest& cam = g.cameraDescriptor;
      cam.persoIndex = slot;
      cam.persoIndex2 = slot;
      cam.transitionDuration = 50.0f;
      cam.easing = 1;
      cam.field10 = -1;
      cam.mode = 0x15;
      up_.host().setCameraMode(cam);
    } else {
      applyCharacterGravity(p, hitNode, normal, type, dy, hit);
    }
    p.saved = p.position;
  }
}

// `dy` is the frame's vertical move (+Y is down: positive = descending). In the air (height above ground > 0) nothing happens
// while a scripted jump interpolates the position; otherwise, by fall height, the character is snapped to the ground (small
// fall) or lands with a reaction (animations 2, 4, 5 and 100, zones 10 and 11, cameras 0x10 / 0x12 / 0x13). On the ground the
// step is cancelled (back to the safe position and a new sweep) if the step is too high or the slope too steep; speed is reset
// or pushed by the ground flags (object 0x10 to 0x80).
void CharacterPhysics::applyCharacterGravity(Perso& p, const ObjectRef& hitRef, const Vec3& normal, int hitType, float dy, const Vec3& hitPoint) {
  ORIG_ADDR(0x00465460);  // ApplyCharacterGravity
  CharacterGlobals& g = up_.globals;
  MdState& md = up_.md;
  const int slot = up_.persos().indexOf(p);
  const ObjectView hit = world_.view(hitRef);
  const bool noGravityObject = (hit.flags() & 0x20000000) != 0;
  float h = f(static_cast<double>(p.capsuleTop) - p.boundMax);
  float mid = f(static_cast<double>(p.capsuleMid) - p.boundMax);
  if (p.fallPeak < h) p.fallPeak = h;
  if (!noGravityObject) {
    if (0.0f < h || dy < 0.0f) {
      if (h - dy <= 0.0f) dy = f((static_cast<double>(h) - dy) + dy);
    } else {
      dy = 0.0f;
    }
  }
  if (0.0f < dy && p.moveState != 0) p.fallAccum = f(static_cast<double>(dy) + p.fallAccum);
  if (dy < 0.0f) {
    const formats::TouchSphere* biggest = largestSphere(p);
    CollisionQueries::Sweep sw;
    if (biggest && queries_.sweepSegmentObjects(p.position, {p.position[0], -FLT_MAX, p.position[2]}, biggest->radius, sw)) {
      const float limit = f(-((static_cast<double>(p.boundMin) + sw.distance + biggest->radius) - 19.68504));
      if (dy < limit) dy = limit;
    }
  }
  p.position[1] = f(static_cast<double>(dy) + p.position[1]);
  up_.persos().offsetNode(slot, {0.0f, dy, 0.0f});
  h = f(static_cast<double>(h) - dy);
  mid = f(static_cast<double>(mid) - dy);
  const auto landingAllowed = [&]() {
    const int s = static_cast<int>(p.state);
    return s < 2 || (3 < s && s != 0xf);
  };
  if (0.0f < h || noGravityObject) {
    if (md.positionInterpolating == 0 && (p.moveState == 0 || p.moveState == 2)) {
      if (!g.fallReaction && (7.874016f <= h || up_.controller.jumpActive())) {
        if (h < 196.85039f) {
          if (h < 118.11024f) {
            if (h < md.softLandingHeight) {
              p.moveState = 2;
              return;
            }
            p.moveState = 1;
            if (landingAllowed()) configureBankMove(p, 2);
          } else {
            p.moveState = 3;
            if (landingAllowed()) configureBankMove(p, 2);
          }
        } else {
          p.moveState = 4;
          if (landingAllowed()) configureBankMove(p, 2);
        }
        startCameraMode(up_.persos(), up_.host(), g, p, 0x12, 0);
        return;
      }
      p.position[1] = f(static_cast<double>(h) + p.position[1]);
      up_.persos().offsetNode(slot, {0.0f, h, 0.0f});
    }
    return;
  }
  bool settle = true;
  if ((p.moveState == 0 || p.moveState == 2) && p.groundLevel + h < 0.0f) {
    if (!g.fallReaction && constants.stepHeight < -mid) settle = false;
    const double slopeCos = std::cos(static_cast<double>(constants.slopeAngle) * kDegToRad);
    if (-static_cast<double>(normal[1]) < slopeCos) settle = false;
  }
  if (settle) {
    p.position[1] = f(static_cast<double>(h) + p.position[1]);
    up_.persos().offsetNode(slot, {0.0f, h, 0.0f});
  } else {
    const float dx0 = f(static_cast<double>(p.saved[0]) - p.position[0]);
    p.position[0] = p.saved[0];
    const float dy0 = f(static_cast<double>(p.saved[1]) - p.position[1]);
    p.position[1] = p.saved[1];
    const float dz0 = f(static_cast<double>(p.saved[2]) - p.position[2]);
    p.position[2] = p.saved[2];
    up_.persos().offsetNode(slot, {dx0, dy0, dz0});
    Vec3 push;
    resolveCharacterCollision(p, {-dx0, -dy0, -dz0}, push, 4, 1, nullptr);
  }
  if (0.0f <= p.velocity[1]) {
    const double slopeCos = std::cos(static_cast<double>(constants.slopeAngle) * kDegToRad);
    if (slopeCos <= -static_cast<double>(normal[1])) {
      p.velocity = {0, 0, 0};
      const uint32_t fl = hit.flags2();
      const bool px = (fl & 0x10) != 0, mx = (fl & 0x20) != 0, pz = (fl & 0x40) != 0, mz = (fl & 0x80) != 0;
      if (px) p.velocity[0] = 2.0f;
      if (mx) p.velocity[0] = -2.0f;
      if (pz) p.velocity[2] = 2.0f;
      if (mz) p.velocity[2] = -2.0f;
      if (!mz && !pz && !mx && !px && hitType == 2) {
        CollisionQueries::InBox box;
        if (queries_.pickObjectInBox(p.position[0], p.position[1], p.position[2], box)) {
          const float d = f(static_cast<double>(box.distance) - p.boundMax);
          const ObjectView bv = world_.view(box.node);
          if (constants.stepHeight < d || -static_cast<double>(box.normal[1]) < slopeCos || (bv.flags() & 0x20000000) != 0) {
            p.velocity[0] = f((static_cast<double>(p.position[0]) - hitPoint[0]) * 0.125);
            p.velocity[2] = f((static_cast<double>(p.position[2]) - hitPoint[2]) * 0.125);
          }
        }
      }
    } else {
      p.velocity[0] = f(static_cast<double>(normal[0]) + p.velocity[0]);
      p.velocity[1] = constants.stepHeight;
      p.velocity[2] = f(static_cast<double>(normal[2]) + p.velocity[2]);
    }
  }
  // Fall outcome (on the ground).
  int camera = -1;  // camera mode to start (-1: none)
  if (p.fallAccum < 196.85039f) {
    if (p.fallAccum < 118.11024f) {
      if (p.fallAccum < md.softLandingHeight || p.fallPeak < md.softLandingHeight) {
        const formats::CtlTable* falling = p.ctl ? p.ctl->findTable(2) : nullptr;
        if (falling && p.control && p.control->clip().valid() && p.control->clip().table == static_cast<int>(falling - p.ctl->tables.data()) && landingAllowed()) configureBankMove(p, 100);
      } else if (landingAllowed()) {
        configureBankMove(p, 4);
      }
      if (up_.host().cameraMode() == 0x12) camera = 0x10;
    } else {
      if (landingAllowed()) configureBankMove(p, 4);
      if (slot == up_.persos().activeSceneIndex) {
        up_.host().addZoneToScene(10);
        if (up_.host().cameraMode() == 0x12) camera = 0x10;
      }
    }
  } else {
    if (landingAllowed()) configureBankMove(p, 5);
    if (slot == up_.persos().activeSceneIndex) {
      up_.host().addZoneToScene(0xb);
      camera = 0x13;
    }
  }
  if (camera >= 0) startCameraMode(up_.persos(), up_.host(), g, p, camera, 0);
  p.moveState = 0;
  p.fallAccum = 0.0f;
  p.fallPeak = 0.0f;
}

// `ResolveCollisions` (0x45e190), see `CollisionEntries::resolve`: characters attached to the scene (except the player) and
// instance objects (passers and traffic, `instanceBody`) push the player.
Vec3 CharacterPhysics::resolveCollisions(Perso& p) {
  Vec3 out = {0, 0, 0};
  PersoSystem& persos = up_.persos();
  const auto bodyOf = [&](int id, bool instance, CollisionEntries::Body& body) {
    if (instance) return instanceBody && instanceBody(id, body);
    if (id < 1 || id > PersoSystem::kCount) return false;
    const Perso& q = persos.at(id - 1);
    if (!q.model || q.root < 0) return false;
    const SceneNodeTree::Geometry g = graph_.entryNodes(q.homeEntry).geometry(q.root);
    body.radius = g.source ? g.source->boundsRadius : 0.0f;
    body.matrix = &q.worldMatrix;
    body.model = q.model.get();
    return true;
  };
  persos.collisions.resolve(p.collisionId, p.position, bodyOf, out);
  return out;
}

// `ResolveCharacterCollision` (0x469580), see `CollisionQueries::resolveCharacterCollision`. The character is the actor (root
// node, model for the contact spheres, matrix and position); each move is applied to the node.
bool CharacterPhysics::resolveCharacterCollision(Perso& p, const Vec3& move, Vec3& pushOut, int mode, int type, const ObjectRef* only) {
  SceneNodeTree& tree = graph_.entryNodes(p.homeEntry);
  CollisionQueries::Actor actor;
  actor.node = ObjectRef{&tree, p.root, 0};
  actor.model = p.model.get();
  const SceneNodeTree::Geometry g = tree.geometry(p.root);
  actor.radius = g.source ? g.source->boundsRadius : 0.0f;
  actor.matrix = p.worldMatrix;
  actor.position = p.position;
  const int slot = up_.persos().indexOf(p);
  CollisionQueries::Params params;
  params.stepHeight = constants.stepHeight;
  params.slopeAngle = constants.slopeAngle;
  params.probeScale = constants.probeScale;
  params.only = only;
  const bool hit = queries_.resolveCharacterCollision(actor, move, pushOut, mode, type, params, [&](const Vec3& d) { up_.persos().offsetNode(slot, d); });
  p.position = actor.position;
  return hit;
}

}  // namespace omikron::game
