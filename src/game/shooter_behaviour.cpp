#include <climits>
#include <cmath>

#include "core/orig_addr.h"
#include "game/fight_grid.h"
#include "game/shooter.h"

// Combat routine of class 10 (`UpdatePersoCombatBehavior` and its two tables of twelve routines): a creature (`DE3_FN`,
// `SLIO_FN`) chaining scripted states (hover, rise, dive, approach, aimed or free fire, dodge, melee hit) in a sequence
// that depends on its health.

namespace omikron::game {

namespace {

constexpr uint32_t kRandHover = 0x0047e4f6;        // `SetPersoActionState10`
constexpr uint32_t kRandSelection = 0x0047eb15;    // `UpdateCombatActionSelection`
constexpr uint32_t kRandShootFire = 0x0047edaa;    // `UpdateShootAttackBehaviour`: firing (one in two)
constexpr uint32_t kRandShootChoice = 0x0047ee3d;  // `UpdateShootAttackBehaviour`: riposte
constexpr uint32_t kRandAimedChoice = 0x0047f021;  // `UpdateAimedShootBehaviour`
constexpr uint32_t kRandApproach = 0x0047f1e7;     // `UpdateApproachAttackBehaviour`

float f(double v) { return static_cast<float>(v); }

// State sequences (`g_dwBehaviourSequenceHigh` 0x4cfa70, `g_dwBehaviourSequenceMid` 0x4cfae0, `g_dwBehaviourSequenceLow`
// 0x4cfb30): (state code, repeat count) pairs ending with a zero code. High above 100 health, mid 51 to 100, low 50 and below.
struct Step {
  int32_t code, count;
};
constexpr Step kSequenceHigh[] = {{0x17, 1}, {0x17, 1}, {0x18, 2}, {0x14, 2}, {0x18, 2}, {0x17, 1}, {0x14, 1}, {0x17, 1}, {0x16, 1}, {0x12, 1}, {0x10, 2}, {0x11, 1}, {0x13, 1}, {0, 1}};
constexpr Step kSequenceMid[] = {{0x18, 5}, {0x17, 2}, {0x14, 5}, {0x17, 2}, {0x16, 1}, {0x12, 1}, {0x10, 2}, {0x11, 1}, {0x13, 1}, {0, 1}};
constexpr Step kSequenceLow[] = {{0x18, 5}, {0x17, 3}, {0x18, 5}, {0x17, 3}, {0x14, 5}, {0x18, 5}, {0x17, 3}, {0x16, 1}, {0x12, 1}, {0x10, 2}, {0x11, 1}, {0x13, 1}, {0, 1}};

// `switch` shared by both tables: state code 0x10 to 0x1B gives the routine rank; any other code rank 0.
int behaviourIndex(int32_t code) {
  switch (code) {
    case 0x10: return 11;
    case 0x11: return 0;
    case 0x12: return 1;
    case 0x13: return 2;
    case 0x14: return 5;
    case 0x15: return 6;
    case 0x16: return 9;
    case 0x17: return 3;
    case 0x18: return 4;
    case 0x19: return 7;
    case 0x1a: return 8;
    case 0x1b: return 10;
    default: return 0;
  }
}

}  // namespace

// Mode 10: health phase (+0xBE) and sequence cursor (+0x90, +0x64) cleared, bits 0x4020 set; a character off free cells is
// brought back to the nearest walkable point (`FindWalkableNearPoint(1, ...)`: layer 1, hard-coded); root node at height -147
// (`+0x3C` too); speed (+0x44) = `stat 3 x 39 / 30` (integer division); a type 0x13 animation plays, state 0x17 (aimed
// fire), +0xA4 gets the class action duration. The model's `D3Tete` node becomes `g_pDemonHeadNode` (0x657a24), read only by
// `RaycastAndTriggerEffect` (0x4000 weapons).
void Shooter::initializeBehaviourSlot(int slot, Perso& p) {
  ORIG_ADDR(0x0047dfd0);  // InitializeCombatSlot
  CombatSlot& c = combat_[static_cast<size_t>(slot)];
  c.shots = 0;
  c.nState = 0;
  c.cursor = 0;
  c.flags |= 0x4020;
  const float here[4] = {p.position[0], p.position[2], 0.0f, 0.0f};
  if (moveCharacterAlongPath(c, here, 1) != 0) {
    const Vec4 pos = position(slot);
    float q[4] = {pos[0], pos[1], pos[2], pos[3]};
    nav_.findWalkableNearPoint(1, q);
    const float dx = f(static_cast<double>(q[0]) - p.position[0]);
    const float dz = f(static_cast<double>(q[2]) - p.position[2]);
    persos_.offsetNode(slot, {dx, 0.0f, dz});
    p.position[0] = f(static_cast<double>(dx) + p.position[0]);
    p.position[2] = f(static_cast<double>(dz) + p.position[2]);
  }
  persos_.offsetNode(slot, {0.0f, f(-147.0 - persos_.nodePosition(slot)[1]), 0.0f});
  c.floorY = -147.0f;
  c.remaining = static_cast<float>(stat(slot, 3) * 39 / 30);
  c.flags |= 0x800;
  setMoveAnimation(p, c, randomEntry(c.bank, 0x13), 0);
  c.state = 0x17;
  c.timer = c.bank != nullptr ? static_cast<float>(c.bank->actionDuration) : 0.0f;
  demonHead_ = ObjectRef{};
  if (p.root >= 0 && p.homeEntry >= 0) {
    SceneNodeTree& nodes = persos_.entryNodes(p.homeEntry);
    demonHead_ = ObjectRef{&nodes, nodes.findSubstring(p.root, "D3Tete"), 0};
  }
  behaviourForced_ = false;
}

// Animation time advances by `dt`; returns 2 from half the animation, 1 before; at the end time restarts at 1 + dt (previous
// frame 1) and returns 0, with `zeroAtEnd` a null displacement. Otherwise the root displacement of the interval
// (`ComputeAnimationFrameDisplacement`) moves the node. Without animation: null displacement, returns 1.
int Shooter::blendObjectPosition(Perso& p, const formats::AniAnimation* animation, formats::Vec3& out, bool zeroAtEnd) {
  ORIG_ADDR(0x0047ebf0);  // BlendObjectPosition
  const int slot = persos_.indexOf(p);
  int result = 1;
  out = {0, 0, 0};
  if (animation != nullptr && animation->hasBank && p.anim) {
    AnimationState& a = *p.anim;
    const formats::AnimBank& bank = animation->bank;
    const auto frames = static_cast<double>(bank.frameCount);
    float time = f(static_cast<double>(dt()) + a.time());
    a.setPrevTime(a.time());
    a.setTime(time);
    if (frames * 0.5 <= time) result = 2;
    if (frames <= time) {
      time = f(static_cast<double>(dt()) - -1.0);
      result = 0;
      a.setPrevTime(1.0f);
      a.setTime(time);
      if (zeroAtEnd) return 0;
    }
    a.bodyFrame(bank, a.prevTime(), a.time(), out);
  }
  persos_.offsetNode(slot, out);
  return result;
}

// Step is `-(speed x forward x dt)` on x and z (forward from `CheckTargetInRange`); a character on a non-free cell is first
// brought toward the nearest walkable point (layer 1). Checked against the map: free, it applies; a type 2 cell (result 3)
// tries the axis of the largest move, then a `+speed` (unsigned) step on x and on z; another obstacle tries x alone then z
// alone. The character position advances (+0xF4 / +0xFC), `step` gets the move kept (the caller moves the node). Not ported:
// position copies in `_DAT_00657a20` / `_DAT_00657a1c`, which nothing reads.
void Shooter::stepPathMovement(CombatSlot& c, Perso& p, float step[2], float speed) {
  ORIG_ADDR(0x0047e5f0);  // StepPathMovement
  const float here[4] = {p.position[0], p.position[2], 0.0f, 0.0f};
  if (moveCharacterAlongPath(c, here, 1) == 0) {
    step[1] = f(-(static_cast<double>(speed) * forwardZ_ * dt()));
    step[0] = f(-(static_cast<double>(speed) * forwardX_ * dt()));
  } else {
    const Vec4 pos = position(persos_.indexOf(p));
    float q[4] = {pos[0], pos[1], pos[2], pos[3]};
    nav_.findWalkableNearPoint(1, q);
    step[0] = f(static_cast<double>(q[0]) - p.position[0]);
    step[1] = f(static_cast<double>(q[2]) - p.position[2]);
  }
  const auto tryMove = [&](float dx, float dz) {
    const float path[4] = {p.position[0], p.position[2], dx, dz};
    return moveCharacterAlongPath(c, path, 1);
  };
  const auto addX = [&](float v) { p.position[0] = f(static_cast<double>(v) + p.position[0]); };
  const auto addZ = [&](float v) { p.position[2] = f(static_cast<double>(v) + p.position[2]); };
  const int result = tryMove(step[0], step[1]);
  if (result == 0) {
    const float z = f(static_cast<double>(step[1]) + p.position[2]);
    addX(step[0]);
    p.position[2] = z;
    return;
  }
  float xStep = step[0];
  if (result == 3) {
    if (std::fabs(step[0]) < std::fabs(step[1])) {
      if (tryMove(0.0f, step[1]) == 0) {
        addZ(step[1]);
        step[0] = 0.0f;
        return;
      }
      if (tryMove(speed, 0.0f) == 0) {
        step[1] = 0.0f;
        step[0] = speed;
        addX(speed);
        return;
      }
      step[0] = 0.0f;
      step[1] = 0.0f;
      xStep = speed;
    }
    if (tryMove(xStep, 0.0f) == 0) {
      step[1] = 0.0f;
      addX(step[0]);
      return;
    }
    if (tryMove(0.0f, speed) != 0) {
      step[0] = 0.0f;
      step[1] = 0.0f;
      return;
    }
    addZ(speed);
    step[0] = 0.0f;
    step[1] = speed;
    return;
  }
  if (tryMove(step[0], 0.0f) == 0) {
    step[1] = 0.0f;
    addX(step[0]);
    return;
  }
  if (tryMove(0.0f, step[1]) != 0) {
    step[0] = 0.0f;
    step[1] = 0.0f;
    return;
  }
  addZ(step[1]);
  step[0] = 0.0f;
}

// Code of the current entry (+0x90) until its repeat count (+0x64) is reached; then the next entry, or the first if the
// next has code 0. `UpdatePersoCombatBehavior` does the same inline for the first sequence.
int32_t Shooter::advanceBehaviourSequence(CombatSlot& c, const void* table) {
  ORIG_ADDR(0x0047fb40);  // AdvanceKeyframeCursor
  const Step* steps = static_cast<const Step*>(table);
  const Step& cur = steps[c.nState];
  if (c.cursor < cur.count) {
    ++c.cursor;
    return cur.code;
  }
  if (steps[c.nState + 1].code == 0) {
    c.nState = 0;
    c.cursor = 1;
    return steps[0].code;
  }
  c.cursor = 1;
  ++c.nState;
  return steps[c.nState].code;
}

// Next state of the sequence (block repeated twice in `UpdatePersoCombatBehavior`): below 101 health the phase (+0xBE: 1 from
// 51 to 100, 2 below) switches sequence and restarts it when it changes.
int32_t Shooter::nextBehaviourCode(CombatSlot& c) {
  if (c.health < 0x65) {
    const void* table;
    if (c.health < 0x33) {
      if (c.shots != 2) {
        c.cursor = 0;
        c.nState = 0;
        c.shots = 2;
      }
      table = kSequenceLow;
    } else {
      if (c.shots != 1) {
        c.cursor = 0;
        c.nState = 0;
        c.shots = 1;
      }
      table = kSequenceMid;
    }
    return advanceBehaviourSequence(c, table);
  }
  return advanceBehaviourSequence(c, kSequenceHigh);
}

// State entries (table `g_apfnBehaviourEnter` 0x4cfb98, ranks 0 to 11): SetPersoActionState11, SetPersoActionState12
// (0x47e250), PlayRandomPersoAction (0x47e270), SetPersoActionState17 (0x47e310), SetPersoActionState18 (0x47e2b0),
// SetPersoActionState14 (0x47e370), SetPersoActionState15 (0x47e3b0), SetPersoActionState19 (0x47e3f0),
// SetPersoActionState1A (0x47e430), SetPersoActionState16 (0x47e4b0), SetPersoActionState1B (0x47e470),
// SetPersoActionState10 (0x47e4f0). Each sets the state, bit 0x800 (states 0x14 and 0x18 clear it) and an animation, random
// by type (0x11, 0x13, 0xB, 0x12) or by id (1 dodge, 9 hit, 6 dodge end); 0x17 and 0x18 store the action duration in
// +0xA4, 0x10 a hover duration of 30 + (rand & 31) frames in +0xA8.
void Shooter::enterBehaviour(Perso& p, CombatSlot& c, int index) {
  ORIG_ADDR(0x0047e230);  // SetPersoActionState11
  const auto play = [&](const formats::AniAnimation* a) { setMoveAnimation(p, c, a, 0); };
  const float duration = c.bank != nullptr ? static_cast<float>(c.bank->actionDuration) : 0.0f;
  switch (index) {
    case 0: c.state = 0x11; c.flags |= 0x800; break;
    case 1: c.state = 0x12; c.flags |= 0x800; break;
    case 2: c.flags |= 0x800; play(randomEntry(c.bank, 0x11)); c.state = 0x13; break;
    case 3: c.flags |= 0x800; play(randomEntry(c.bank, 0x13)); c.state = 0x17; c.timer = duration; break;
    case 4: c.flags &= 0xfffff7ff; play(randomEntry(c.bank, 0xb)); c.state = 0x18; c.timer = duration; break;
    case 5: c.flags &= 0xfffff7ff; play(randomEntry(c.bank, 0xb)); c.state = 0x14; break;
    case 6: c.flags |= 0x800; play(randomEntry(c.bank, 0x12)); c.state = 0x15; break;
    case 7: c.flags |= 0x800; play(entryById(c.bank, 1)); c.state = 0x19; break;
    case 8: c.flags |= 0x800; play(entryById(c.bank, 9)); c.state = 0x1a; break;
    case 9: c.flags |= 0x800; play(randomEntry(c.bank, 0x12)); c.state = 0x16; break;
    case 10: c.flags |= 0x800; play(entryById(c.bank, 6)); c.state = 0x1b; break;
    case 11: {
      const uint32_t r = static_cast<uint32_t>(random.rand(kRandHover));
      c.state = 0x10;
      c.timer1 = static_cast<float>((r & 0x1f) + 0x1e);
      break;
    }
    default: break;
  }
}

// Riposte shared by selection, fire and approach: an action in range (`PickRandomAction`, stored in +0x6C) switches to dodge
// (rank 7) or hit (rank 8); the hit has 100, 70 or 40 chances in 100 by phase (+0xBE; above 2 the original compares with the
// character pointer, always larger: the hit). Then bits 0x2080 are cleared. True if an action was found.
bool Shooter::behaviourRiposte(Perso& p, CombatSlot& c, uint32_t randCaller) {
  const int action = pickRandomAction(c);
  c.action = action;
  if (action == 0) return false;
  const int threshold = c.shots == 0 ? 100 : c.shots == 1 ? 0x46 : c.shots == 2 ? 0x28 : INT_MAX;
  const int r = random.rand(randCaller) % 100;
  enterBehaviour(p, c, r <= threshold ? 8 : 7);
  c.flags &= 0xffffdf7f;
  return true;
}

// `CheckObjectCollision(character root, player root)` after `ApplyToObjectChildren(player)`: the root bounding sphere (+0x4C,
// radius +0x58) is moved to world space by its matrix and position, then tested against the boxes of the player's nodes
// that have a parent, in walk order (`CheckSphereInBox`). Rounding is not certain.
// Deviation: the original rebuilds the parent chain; the engine uses the model kinematics.
bool Shooter::touchesPlayer(Perso& p) {
  ORIG_ADDR(0x0045bc50);  // CheckObjectCollision
  Perso* player = persos_.player();
  if (player == nullptr || player->root < 0 || p.root < 0) return false;
  SceneNodeTree& mine = persos_.entryNodes(p.homeEntry);
  persos_.syncPose(p);
  mine.applyTransforms(p.root);
  const SceneNodeTree::Geometry g = mine.geometry(p.root);
  if (!g.source) return false;
  const SceneNode& root = mine.node(p.root);
  const formats::Vec3 r = transformVectorByMatrix(g.source->boundsCenter[0], g.source->boundsCenter[1], g.source->boundsCenter[2], root.worldRotation);
  const Vec3 center = {f(static_cast<double>(root.renderPosition[0]) + r[0]), f(static_cast<double>(root.renderPosition[1]) + r[1]), f(static_cast<double>(root.renderPosition[2]) + r[2])};
  SceneNodeTree& theirs = persos_.entryNodes(player->homeEntry);
  persos_.syncPose(*player);
  theirs.applyTransforms(player->root);
  bool hit = false;
  theirs.walkSubtree(player->root, [&](int n) {
    if (hit || theirs.node(n).parent < 0) return;
    hit = FightGrid::sphereInBox(center, g.source->boundsRadius, ObjectRef{&theirs, n, 0});
  });
  return hit;
}

// State updates (table `g_apfnBehaviourUpdate` 0x4cfbc8, ranks 0 to 11). Each reads the root node position, the character
// heading and the target position (+0x60), and calls `CheckTargetInRange` (aim globals); most turn the character
// (`SteerTowardTarget`, no turn in place) and advance the animation (`BlendObjectPosition`). True when the state is done:
// `UpdatePersoCombatBehavior` then moves to the next one in the sequence.
bool Shooter::updateBehaviour(Perso& p, CombatSlot& c, int slot) {
  const formats::Vec3 node = persos_.nodePosition(slot);
  const Vec4 here = {node[0], node[1], node[2], p.yaw};
  const Vec4 targetPos = position(c.target);
  const formats::Vec3 target = {targetPos[0], targetPos[1], targetPos[2]};
  Vec3 out = {0, 0, 0};
  float step[2] = {0, 0};
  switch (behaviourIndex(c.state)) {
    case 0: {  // state 0x11: node goes down (y decreases) by speed x dt to 150 above its height (+0x40)
      ORIG_ADDR(0x0047e870);  // UpdateDiveBehaviour
      const float rel = f(static_cast<double>(node[1]) - c.height);
      checkTargetInRange(c, here, targetPos);
      steerTowardTarget(p, false);
      c.floorY = node[1];
      stepPathMovement(c, p, step, c.remaining);
      if (-150.0f < rel) {
        persos_.offsetNode(slot, {step[0], f(-(static_cast<double>(c.remaining) * dt())), step[1]});
        return false;
      }
      persos_.offsetNode(slot, {step[0], 0.0f, step[1]});
      return true;
    }
    case 1: {  // state 0x12: node rises to 250; while rising the original does NOT move the node in z (the character yes)
      ORIG_ADDR(0x0047e960);  // UpdateRiseBehaviour
      const float rel = f(static_cast<double>(node[1]) - c.height);
      checkTargetInRange(c, here, targetPos);
      steerTowardTarget(p, false);
      c.floorY = node[1];
      stepPathMovement(c, p, step, c.remaining);
      if (rel < 250.0f) {
        persos_.offsetNode(slot, {step[0], f(static_cast<double>(c.remaining) * dt()), 0.0f});
        return false;
      }
      persos_.offsetNode(slot, {step[0], 0.0f, step[1]});
      return true;
    }
    case 2: {  // state 0x13: at animation end, the riposte or, with no action in range, the next state
      ORIG_ADDR(0x0047ea50);  // UpdateCombatActionSelection
      checkTargetInRange(c, here, targetPos);
      steerTowardTarget(p, false);
      if (blendObjectPosition(p, c.animation, out, true) != 0) return false;
      return !behaviourRiposte(p, c, kRandSelection);
    }
    case 3: {  // state 0x17: still, fires from node 1 at mid-animation if the target is aimed; an action in range interrupts
      ORIG_ADDR(0x0047ef10);  // UpdateAimedShootBehaviour
      const bool inRange = checkTargetInRange(c, here, targetPos);
      if ((c.flags & 0x80) == 0) steerTowardTarget(p, false);
      const int blend = blendObjectPosition(p, c.animation, out, true);
      if (inRange && blend == 2 && (c.flags & 0x80) == 0 && spawnProjectile(p, 1, target)) c.flags |= 0x80;
      if (blend != 0) {
        behaviourRiposte(p, c, kRandAimedChoice);
        return false;
      }
      return true;
    }
    case 4: {  // state 0x18: moves and fires from node 0 one frame in two (random) while the target is aimed
      ORIG_ADDR(0x0047ed10);  // UpdateShootAttackBehaviour
      const bool inRange = checkTargetInRange(c, here, targetPos);
      steerTowardTarget(p, false);
      stepPathMovement(c, p, step, c.remaining);
      const int blend = blendObjectPosition(p, c.animation, out, true);
      if (inRange && (random.rand(kRandShootFire) & 1) != 0 && spawnProjectile(p, 0, target)) c.flags |= 0x80;
      persos_.offsetNode(slot, {step[0], 0.0f, step[1]});
      if (blend != 0) {
        behaviourRiposte(p, c, kRandShootChoice);
        return false;
      }
      return true;
    }
    case 5: {  // state 0x14: moves (the step applies to the node only during the animation)
      ORIG_ADDR(0x0047f0f0);  // UpdateApproachAttackBehaviour
      checkTargetInRange(c, here, targetPos);
      steerTowardTarget(p, false);
      stepPathMovement(c, p, step, c.remaining);
      if (blendObjectPosition(p, c.animation, out, true) != 0) {
        persos_.offsetNode(slot, {step[0], 0.0f, step[1]});
        behaviourRiposte(p, c, kRandApproach);
        return false;
      }
      return true;
    }
    case 6: {  // state 0x15
      ORIG_ADDR(0x0047f2b0);  // UpdateBlendTowardTarget
      checkTargetInRange(c, here, targetPos);
      steerTowardTarget(p, false);
      return blendObjectPosition(p, c.animation, out, true) == 0;
    }
    case 7: {  // state 0x19: at dodge end, away from the player, dodge end (rank 10); in contact, the zone of the nearest layer edge
      ORIG_ADDR(0x0047f340);  // UpdateDodgeBehaviour
      checkTargetInRange(c, here, targetPos);
      if (blendObjectPosition(p, c.animation, out, true) != 0) return false;
      if (!touchesPlayer(p)) {
        enterBehaviour(p, c, 10);
        c.flags &= 0xffffdf7f;
        return true;
      }
      // Layer bounds (`g_pMapLayers[layer]`, floats 0, 1, 4, 5: x min, x max, z min, z max): the edge nearest the node picks
      // the zone (x min 7, x max 6, z min 8, z max 5); z distances go through an integer (`ftol`).
      int zone = 7;
      if (c.layer >= 0 && c.layer < nav_.layerCount()) {
        const float* b = nav_.layer(c.layer).origin;
        const float toMinX = f(static_cast<double>(node[0]) - b[0]);
        float best = f(static_cast<double>(b[1]) - node[0]);
        int side = best <= toMinX ? 1 : 0;
        if (side == 0) best = toMinX;
        int zDistance = static_cast<int>(f(static_cast<double>(b[5]) - node[2]));
        int zSide;
        if (static_cast<float>(zDistance) <= f(static_cast<double>(node[2]) - b[4])) {
          zSide = 3;
        } else {
          zSide = 2;
          zDistance = static_cast<int>(f(static_cast<double>(node[2]) - b[4]));
        }
        if (static_cast<float>(zDistance) < best) side = zSide;
        static constexpr int kZones[4] = {7, 6, 8, 5};
        zone = kZones[side];
      }
      addZoneToScene(zone, c.target);
      behaviourForced_ = true;  // `g_nBehaviourStepForced`
      return true;
    }
    case 8: {  // state 0x1A: at mid-animation, touching the player, the hit (stat 0x16 key 11: always 1, no record has that key)
      ORIG_ADDR(0x0047f510);  // UpdateMeleeAttackBehaviour
      checkTargetInRange(c, here, targetPos);
      const int blend = blendObjectPosition(p, c.animation, out, true);
      if (blend == 2 && (c.flags & 0x80) == 0 && touchesPlayer(p)) {
        const int damage = stat(slot, 0x16, 11);
        const float direction[3] = {f(static_cast<double>(targetPos[0]) - node[0]), 0.0f, f(static_cast<double>(targetPos[2]) - node[2])};
        persoMeleeAttack(c.target, damage, direction);
        c.flags |= 0x80;
      }
      return blend == 0;
    }
    case 9: {  // state 0x16
      // Deviation: the original passes `CheckTargetInRange` a never-written target position (stack); we pass the target's.
      ORIG_ADDR(0x0047f640);  // UpdateRangedTargetPursuit
      checkTargetInRange(c, here, targetPos);
      steerTowardTarget(p, false);
      return blendObjectPosition(p, c.animation, out, true) == 0;
    }
    case 10:  // state 0x1B
      ORIG_ADDR(0x0047f6c0);  // IsPositionBlendDone
      return blendObjectPosition(p, c.animation, out, true) == 0;
    case 11: {  // state 0x10: moves for the duration drawn on entry
      ORIG_ADDR(0x0047e520);  // UpdateHoverBehaviour
      checkTargetInRange(c, here, targetPos);
      steerTowardTarget(p, false);
      stepPathMovement(c, p, step, c.remaining);
      persos_.offsetNode(slot, {step[0], 0.0f, step[1]});
      c.timer1 = f(static_cast<double>(c.timer1) - dt());
      return c.timer1 <= 0.0f;
    }
    default: return false;
  }
}

// Health bar (`DrawHudBar(health, 200, 1, 0)`: right gauge), the cell is released (`RestorePersoMapCell`); without health,
// zone 3 every frame. A character playing a hit animation (bit 8: set only at death by `PersoMeleeAttack` /
// `PersoAttackSecondStrike`) finishes it then resumes the previous animation on the floor (+0x3C). A dodge in contact
// (`g_nBehaviourStepForced` 0x657a28) forces the next state; then the current state updates and, once done, yields to the
// next (node put back at height +0x3C). Finally the character takes its cell back (`UpdateCharacterFrame`).
void Shooter::updatePersoCombatBehavior(Perso& p, int slot) {
  ORIG_ADDR(0x0047f6f0);  // UpdatePersoCombatBehavior
  CombatSlot& c = combat_[static_cast<size_t>(slot)];
  updater_.host().drawHudBarAt(c.health, 200, 1, 0);
  leaveTile(c);
  if (c.health < 1) {
    addZoneToScene(3, slot);
    return;
  }
  if (c.flags & 8) {
    c.flags |= 0x800;
    Vec3 out = {0, 0, 0};
    if (blendObjectPosition(p, c.animation, out, true) != 0) return;
    setMoveAnimation(p, c, c.lastAnimation, 0);
    persos_.setNodePosition(slot, {p.position[0], c.floorY, p.position[2]});
  }
  if (behaviourForced_) {
    behaviourForced_ = false;
    enterBehaviour(p, c, behaviourIndex(nextBehaviourCode(c)));
    c.flags &= 0xffffdf7f;
  }
  if (updateBehaviour(p, c, slot)) {
    persos_.setNodePosition(slot, {p.position[0], c.floorY, p.position[2]});
    enterBehaviour(p, c, behaviourIndex(nextBehaviourCode(c)));
    c.flags &= 0xffffdf7f;
  }
  updateCharacterFrame(p, c);
}

}  // namespace omikron::game
