#include <bit>
#include <cmath>
#include <string>

#include "core/orig_addr.h"
#include "game/shooter.h"

// Combat routine of class 0xD, Astaroth (`DispatchPersoAction`): shooting while walking, aimed by 3 x 3 blocks, until the
// player destroys the six souls (`PAame01` to `PAame06`); then idle and, at close range, a melee chain (windup, leap, strike,
// recover). The animation step (`g_flPersoMoveStep`) grows as health drops and with difficulty.

namespace omikron::game {

namespace {

constexpr uint32_t kRandTurn = 0x00421c48;  // `StartPersoTurnAnimation` (half turn)

float f(double v) { return static_cast<float>(v); }

}  // namespace

// Shared by the melee and ranged routines: animation time advances by the step (+0xC0 keeps the old one).
void Shooter::advanceAstarothTime(Perso& p) {
  if (!p.anim) return;
  AnimationState& a = *p.anim;
  const float time = f(static_cast<double>(persoMoveStep_) + a.time());
  a.setPrevTime(a.time());
  a.setTime(time);
}

// `CommitAnimationFrame` then `InterpolateAnimationTrack(Perso+0x1CC, ...)`: the interval pose and root displacement (blended if a
// blend is running). We take the displacement `commitFrame` computes for the pose (same track and interval); +0x34 / +0x38 keep the
// start position.
void Shooter::astarothStep(Perso& p, CombatSlot& c, float prev, float cur, Vec4& pos, formats::Vec3& out) {
  out = {0, 0, 0};
  commitFrame(p, c, prev, cur, out, nullptr);
  c.previous[0] = pos[0];
  c.previous[1] = pos[2];
}

// Applies the root displacement to the character (+0xF4 to +0xFC) and its node, then rereads the position (`GetPersoPosition`).
void Shooter::astarothMove(Perso& p, int slot, const formats::Vec3& d, Vec4& pos) {
  for (int k = 0; k < 3; ++k) p.position[static_cast<size_t>(k)] = f(static_cast<double>(d[static_cast<size_t>(k)]) + p.position[static_cast<size_t>(k)]);
  persos_.offsetNode(slot, d);
  pos = position(slot);
}

// Vector from the left shoulder (`Perso+0x18`) to the player's root node, forward = (0, 0, -1) through the character matrix.
// Horizontal: `acos((fwd.z dz + fwd.x dx) / |d|xz)` in degrees, signed by `fwd.x dz - fwd.z dx`, clamped to +-45; vertical:
// `asin(-dy / |d|)`. Stored in +0x1C4 / +0x1C8 with +0x4F4 = 9. False (nothing written) if either distance is zero.
bool Shooter::updatePersoAimAngle(Perso& p) {
  ORIG_ADDR(0x004b30a0);  // UpdatePersoAimAngle
  Perso* player = persos_.player();
  if (player == nullptr || p.root < 0 || player->root < 0 || p.parts[PartEpauleg] < 0) return false;
  SceneNodeTree& nodes = persos_.entryNodes(p.homeEntry);
  persos_.syncPose(p);
  nodes.applyTransforms(p.root);
  const formats::Vec3 a = nodes.position(p.parts[PartEpauleg]);
  const formats::Vec3 b = persos_.entryNodes(player->homeEntry).position(player->root);
  const formats::Vec3 fwd = transformVectorByMatrix(0.0f, 0.0f, -1.0f, p.rootMatrix());
  const float dx = f(static_cast<double>(b[0]) - a[0]), dy = f(static_cast<double>(b[1]) - a[1]), dz = f(static_cast<double>(b[2]) - a[2]);
  const float sx = f(static_cast<double>(dx) * dx), sz = f(static_cast<double>(dz) * dz);
  const float dist = f(std::sqrt(static_cast<double>(dy) * dy + sz + sx));
  const float horiz = f(std::sqrt(static_cast<double>(sz) + sx));
  if (dist == 0.0f || horiz == 0.0f) return false;
  const float cosine = f((static_cast<double>(fwd[2]) * dz + static_cast<double>(fwd[0]) * dx) / horiz);
  float h = f(std::acos(static_cast<double>(cosine)) * 180.0 * 0.3183098861837907);
  if (static_cast<double>(fwd[0]) * dz - static_cast<double>(fwd[2]) * dx < 0.0) h = -h;
  if (45.0 < std::fabs(static_cast<double>(h))) h = h < 0.0f ? -45.0f : 45.0f;
  p.approachYaw = h;
  if (p.anim) p.anim->setSpeedDivisor(9);
  p.approachPitch = f(std::asin(-static_cast<double>(dy) / dist) * 180.0 * 0.3183098861837907);
  computePersoAimFrame(p);
  return true;
}

// Vertical (+0x1C8) clamped to +-33: row 0 at or above 0, 6 below; horizontal (+0x1C4): column 2 from 0, 0 below. Block step =
// (frames of the current bank + 1) / +0x4F4; offsets: center 4 x step, vertical (row + 1), corner (row + column), horizontal
// (column + 3); weights `ftol(v x 256 x +-1/33)` and `ftol(|h x 256 / 45|)`, clamped to [0, 256].
void Shooter::computePersoAimFrame(Perso& p) {
  ORIG_ADDR(0x004b3260);  // ComputePersoAimFrame
  if (!p.anim || p.anim->bank() == nullptr || p.anim->speedDivisor() == 0) return;
  AnimationState& a = *p.anim;
  float h = p.approachYaw, v = p.approachPitch;
  int row, col;
  if (v < 0.0f) {
    if (v < -33.0f) v = -33.0f;
    row = 6;
  } else {
    if (33.0f < v) v = 33.0f;
    row = 0;
  }
  if (h < 0.0f) {
    if (h < -45.0f) h = -45.0f;
    col = 0;
  } else {
    if (45.0f < h) h = 45.0f;
    col = 2;
  }
  const uint32_t step = (a.bank()->frameCount + 1u) / a.speedDivisor();
  AnimationState::AimBlend& buf = a.aimBlendMutable();
  buf.offset[0] = static_cast<uint16_t>(step * 4);
  buf.offset[3] = static_cast<uint16_t>(static_cast<uint32_t>(col + 3) * step);
  buf.offset[1] = static_cast<uint16_t>(static_cast<uint32_t>(row + 1) * step);
  buf.offset[2] = static_cast<uint16_t>(static_cast<uint32_t>(row + col) * step);
  const double scaled = static_cast<double>(v) * 256.0;
  buf.alpha0 = static_cast<int32_t>(0.0f < v ? scaled * 0.03030303120613098 : scaled * -0.03030303120613098);
  buf.alpha1 = static_cast<int32_t>(std::fabs(static_cast<double>(h) * 256.0 * 0.02222222276031971));
  if (0x100 < buf.alpha1) buf.alpha1 = 0x100;
  if (0x100 < buf.alpha0) buf.alpha0 = 0x100;
  if (buf.alpha1 < 0) buf.alpha1 = 0;
  if (buf.alpha0 < 0) buf.alpha0 = 0;
}

// Previous animation kept (+0x0C), bits 0x20000000 / 0x10000000 as in `SetPersoMoveAnimation`; tracks bound (mode 0), time 1,
// block buffer cleared. The first frame's displacement moves the character in x and z, the node is set at floor height (+0x3C)
// plus the vertical displacement; then the aim angle and first-frame pose are redone with the new buffer.
void Shooter::setupPersoAnimation(Perso& p, int slot, CombatSlot& c, const formats::AniAnimation* animation, Vec4& pos) {
  ORIG_ADDR(0x004b2f30);  // SetupPersoAnimation
  c.turnRate = 0;
  c.lastAnimation = c.animation;
  if (c.flags & 0x20000000)
    c.flags |= 0x10000000;
  else
    c.flags &= 0xefffffff;
  c.animation = animation;
  if (animation == nullptr || !animation->hasBank || !p.anim) {
    fail("SetupPersoAnimation: missing animation (the original reads a null pointer)");
    return;
  }
  AnimationState& a = *p.anim;
  const formats::AnimBank& bank = animation->bank;
  a.setBankField(nullptr);
  a.bindAnimation(bank, dt());
  a.setPrevTime(0.0f);
  c.flags &= 0x7fffffff;
  a.aimBlendMutable() = {};
  a.setTime(1.0f);
  formats::Vec3 out = {0, 0, 0};
  a.interpolateBlocks(bank, 0.0f, 1.0f, out);
  p.position[0] = f(static_cast<double>(out[0]) + p.position[0]);
  p.position[2] = f(static_cast<double>(out[2]) + p.position[2]);
  persos_.setNodePosition(slot, {p.position[0], f(static_cast<double>(c.floorY) + out[1]), p.position[2]});
  pos = position(slot);
  updatePersoAimAngle(p);
  formats::Vec3 unused = {0, 0, 0};
  a.interpolateBlocks(bank, a.prevTime(), a.time(), unused);
  c.flags &= 0xdfffffff;
}

// Class 0xD animation starts: `StartPersoShootAnimation` (0x4b2e90, id 0xD, `SetupPersoAnimation`), `StartPersoIdleAnimation`
// (0x4b2ee0, 1, same), `StartPersoMeleeCombo` (0x4b39a0, 4, `SetPersoMoveAnimation`), `StartPersoMeleeRecover` (0x4b37c0, 0xB,
// same), `SetRandomPersoAnimation` (0x4b2db0, random type 9, same). Missing animation: the original shows a message and goes on
// with a null pointer.
void Shooter::startAstarothAnimation(Perso& p, int slot, CombatSlot& c, int which, Vec4& pos) {
  ORIG_ADDR(0x004b2e90);  // StartPersoShootAnimation
  switch (which) {
    case 0xd: setupPersoAnimation(p, slot, c, entryById(c.bank, 0xd), pos); break;
    case 1: setupPersoAnimation(p, slot, c, entryById(c.bank, 1), pos); break;
    case 4: setMoveAnimation(p, c, entryById(c.bank, 4), 0); break;
    case 0xb: setMoveAnimation(p, c, entryById(c.bank, 0xb), 0); break;
    case 9: setMoveAnimation(p, c, randomEntry(c.bank, 9), 0); break;
    default: break;
  }
}

// The 9-block animation (`(frames + 1) / 9` frames each) loops on the first block: past `blocks - 1` the node is put back on the
// floor, time restarts at `time + 1 - (blocks - 1)` and this returns true. Fire node 0 shoots when the integer frame crosses half
// a block. Then aim angle, turn toward the target (except in state 0x1D) and the four-block blended pose, whose root
// displacement moves the character; its tile is reread.
bool Shooter::updatePersoShootAction(Perso& p, int slot, CombatSlot& c, Vec4& pos) {
  ORIG_ADDR(0x004b33c0);  // UpdatePersoShootAction
  if (c.weapon != nullptr && c.shotTimer <= 0.0f) c.shotTimer = c.weapon->delay;
  if (!p.anim) return false;
  AnimationState& a = *p.anim;
  advanceAstarothTime(p);
  const Vec4 target = position(c.target);
  const int blocks = (static_cast<int>(frameCount(c.animation)) + 1) / 9;
  const float last = static_cast<float>(blocks - 1);
  bool wrapped = false;
  if (!(a.time() < last)) {
    persos_.setNodePosition(slot, {p.position[0], c.floorY, p.position[2]});
    a.setTime(f(static_cast<double>(a.time()) - -1.0 - last));
    a.setPrevTime(0.0f);
    wrapped = true;
  }
  const int cur = static_cast<int>(a.time());
  const int prev = static_cast<int>(a.prevTime());
  const int half = blocks / 2;
  if (prev < half && half <= cur) spawnProjectile(p, 0, {target[0], target[1], target[2]});
  const formats::AnimBank* bank = a.bank();
  c.previous[0] = pos[0];
  c.previous[1] = pos[2];
  c.timer = f(static_cast<double>(c.timer) - persoMoveStep_);
  updatePersoAimAngle(p);
  if (c.state != 0x1d) turnPersoTowardTarget(p, c, 1);
  formats::Vec3 out = {0, 0, 0};
  if (bank != nullptr) a.interpolateBlocks(*bank, a.prevTime(), a.time(), out);
  astarothMove(p, slot, out, pos);
  const int tile = nav_.worldPointToTileIndex(c.layer, pos[0], pos[2]);
  c.tile[1] = static_cast<int8_t>(static_cast<uint32_t>(tile) >> 16);
  c.tile[0] = tile & 0xffff;
  return wrapped;
}

// True at the end of the animation; fire node 1 shoots when the integer frame crosses 2; the character turns toward the target
// when it is out of range or off axis by more than 0.8 x the horizontal distance.
bool Shooter::updatePersoRangedAttack(Perso& p, int slot, CombatSlot& c, Vec4& pos) {
  ORIG_ADDR(0x004b3800);  // UpdatePersoRangedAttack
  if (!p.anim) return true;
  AnimationState& a = *p.anim;
  advanceAstarothTime(p);
  Vec4 target = position(c.target);
  if (static_cast<float>(frameCount(c.animation)) <= a.time()) return true;
  const int cur = static_cast<int>(a.time());
  const int prev = static_cast<int>(a.prevTime());
  if (prev < 2 && 1 < cur) spawnProjectile(p, 1, {target[0], target[1], target[2]});
  pos = position(slot);
  target = position(c.target);
  const bool inRange = checkTargetInRange(c, pos, target);
  const float limit = f(std::sqrt(static_cast<double>(horizontalSq_)) * 0.800000011920929);
  if (!inRange || projected_ < limit) steerTowardTarget(p, false);
  formats::Vec3 out;
  astarothStep(p, c, a.prevTime(), a.time(), pos, out);
  astarothMove(p, slot, out, pos);
  return false;
}

// The animation loops (time `step + 1`, node back on the floor); true when the target is in range and on axis (0.8 x the
// horizontal distance), otherwise the character turns toward it.
bool Shooter::updatePersoApproachMelee(Perso& p, int slot, CombatSlot& c, Vec4& pos) {
  ORIG_ADDR(0x004b3630);  // UpdatePersoApproachMelee
  if (!p.anim) return false;
  AnimationState& a = *p.anim;
  advanceAstarothTime(p);
  if (static_cast<float>(frameCount(c.animation)) <= a.time()) {
    a.setTime(f(static_cast<double>(persoMoveStep_) - -1.0));
    a.setPrevTime(0.0f);
    persos_.setNodePosition(slot, {pos[0], c.floorY, pos[2]});
  }
  formats::Vec3 out;
  astarothStep(p, c, a.prevTime(), a.time(), pos, out);
  astarothMove(p, slot, out, pos);
  const Vec4 target = position(c.target);
  if (checkTargetInRange(c, pos, target) && f(std::sqrt(static_cast<double>(horizontalSq_)) * 0.800000011920929) <= projected_) return true;
  startTurn(p, c, steerTowardTarget(p, false), kRandTurn);
  return false;
}

// At the end of the windup: animation 0xC (the leap), +0xA8 = 30, returns true.
bool Shooter::updatePersoMeleeWindup(Perso& p, int slot, CombatSlot& c, Vec4& pos) {
  ORIG_ADDR(0x004b39f0);  // UpdatePersoMeleeWindup
  if (!p.anim) return false;
  AnimationState& a = *p.anim;
  const float frames = static_cast<float>(frameCount(c.animation));
  advanceAstarothTime(p);
  if (frames <= a.time()) {
    setMoveAnimation(p, c, entryById(c.bank, 0xc), 0);
    c.timer1 = 30.0f;
    return true;
  }
  formats::Vec3 out;
  astarothStep(p, c, a.prevTime(), a.time(), pos, out);
  astarothMove(p, slot, out, pos);
  return false;
}

// The leap loops while the tile line to the target is cut (`TraceTileLine`), or the target tile is blocked and +0xA8 has not run
// out (each loop puts the node back on the floor, +0xF8 follows); then animation 5 (the strike), with velocity = offset to the
// player / its duration, zero if the target tile is blocked.
// Deviation: with no layer at the target the original passes a pointer as the tile (`IsTileBlocked` reads garbage); we treat it
// as blocked.
bool Shooter::updatePersoMeleeLeap(Perso& p, int slot, CombatSlot& c, Vec4& pos) {
  ORIG_ADDR(0x004b3b40);  // UpdatePersoMeleeLeap
  if (!p.anim) return false;
  AnimationState& a = *p.anim;
  const Vec4 target = position(c.target);
  const int layer = nav_.findLayerAtPoint(target[0], target[1], target[2], -1);
  int blocked = 1;
  if (layer != -1) {
    const uint32_t tile = static_cast<uint32_t>(nav_.worldPointToTileIndex(layer, target[0], target[2]));
    blocked = nav_.isTileBlocked(layer, static_cast<int>(tile & 0xff), static_cast<int>(static_cast<int32_t>(tile) >> 16));
  }
  const int from[2] = {c.tile[0], c.tile[1]};
  const CombatSlot& t = combat_[static_cast<size_t>(c.target)];
  const int to[2] = {t.tile[0], t.tile[1]};
  const int line = nav_.traceTileLine(c.layer, from, to, true);
  if (line == 0 || (blocked != 0 && 0.0f <= c.timer1)) {
    advanceAstarothTime(p);
    if (static_cast<float>(frameCount(c.animation)) <= a.time()) {
      a.setTime(f(static_cast<double>(persoMoveStep_) - -1.0));
      a.setPrevTime(0.0f);
      const float nodeY = persos_.nodePosition(slot)[1];
      p.position[1] = f(static_cast<double>(c.floorY) - nodeY + p.position[1]);
      persos_.setNodePosition(slot, {pos[0], c.floorY, pos[2]});
    }
    formats::Vec3 out;
    astarothStep(p, c, a.prevTime(), a.time(), pos, out);
    astarothMove(p, slot, out, pos);
    return false;
  }
  setMoveAnimation(p, c, entryById(c.bank, 5), 0);
  const auto frames = static_cast<float>(frameCount(c.animation));
  Perso* player = persos_.player();
  if (blocked == 0 && player != nullptr) {
    strikeVelocity_[0] = f((static_cast<double>(player->position[0]) - p.position[0]) / frames);
    strikeVelocity_[1] = f((static_cast<double>(player->position[2]) - p.position[2]) / frames);
  } else {
    strikeVelocity_[0] = 0.0f;
    strikeVelocity_[1] = 0.0f;
  }
  return true;
}

// At the end: animation 6 waits in +0x10 (the recover), returns true; otherwise the character moves by strike velocity x step
// (the node by velocity x `dt`, not the step, as in the original) plus the animation's vertical displacement; its tile is reread.
bool Shooter::updatePersoMeleeStrike(Perso& p, int slot, CombatSlot& c, Vec4& pos) {
  ORIG_ADDR(0x004b3e10);  // UpdatePersoMeleeStrike
  if (!p.anim) return false;
  AnimationState& a = *p.anim;
  advanceAstarothTime(p);
  if (static_cast<float>(frameCount(c.animation)) <= a.time()) {
    c.turnAnimation = entryById(c.bank, 6);
    c.turnRate = 0.0f;
    return true;
  }
  formats::Vec3 out;
  astarothStep(p, c, a.prevTime(), a.time(), pos, out);
  p.position[0] = f(static_cast<double>(strikeVelocity_[0]) * persoMoveStep_ + p.position[0]);
  p.position[1] = f(static_cast<double>(out[1]) + p.position[1]);
  p.position[2] = f(static_cast<double>(strikeVelocity_[1]) * persoMoveStep_ + p.position[2]);
  persos_.offsetNode(slot, {f(static_cast<double>(strikeVelocity_[0]) * dt()), out[1], f(static_cast<double>(strikeVelocity_[1]) * dt())});
  pos = position(slot);
  const int tile = nav_.worldPointToTileIndex(c.layer, pos[0], pos[2]);
  c.tile[1] = static_cast<int8_t>(static_cast<uint32_t>(tile) >> 16);
  c.tile[0] = tile & 0xffff;
  return false;
}

// Destroyed-soul count to 0, state 0x1D (+0x58 = 10, bits 0x4020), shoot animation started; the projectile impact callback
// becomes `HandleProjectileImpact`; the six souls (active scene nodes) are shown with 3 hits each. The effect descriptor of fire
// node 1 (its parent's name) gets the health-driven arming delay; step 1, difficulty factor 1, 1.2 or 1.4. The model's `AstDos`
// node becomes `g_pShootTargetSubObject`, the only one `CheckCombatRaycastHit` lets be hit. Not ported: clearing `DAT_00657a30`
// (0xC0 bytes nothing ported reads).
void Shooter::initializeShootAction(int slot, Perso& p) {
  ORIG_ADDR(0x0047ff70);  // InitializeShootAction
  shootActionCount_ = 0;
  CombatSlot& c = combat_[static_cast<size_t>(slot)];
  c.state = 0x1d;
  c.counter = 10;
  c.flags |= 0x4020;
  Vec4 pos = position(slot);
  startAstarothAnimation(p, slot, c, 0xd, pos);
  astarothImpact_ = true;
  shootTarget_ = ObjectRef{};
  if (p.root >= 0 && p.homeEntry >= 0) {
    SceneNodeTree& nodes = persos_.entryNodes(p.homeEntry);
    shootTarget_ = ObjectRef{&nodes, nodes.findSubstring(p.root, "AstDos"), 0};
  }
  for (size_t i = 0; i < souls_.size(); ++i) {
    souls_[i] = findActiveSceneNode ? findActiveSceneNode("PAame0" + std::to_string(i + 1)) : ObjectRef{};
    if (souls_[i].valid()) souls_[i].tree->walkSubtree(souls_[i].node, [&](int n) { souls_[i].tree->node(n).flags &= ~2u; });
    soulHits_[i] = 3;
  }
  shootEffect_ = nullptr;
  PersoSystem::FirePose pose;
  if (persos_.firePose(slot, 1, false, pose)) shootEffect_ = const_cast<formats::EffectDescriptor*>(findEffectDescriptor(pose.parentName));
  persoMoveStep_ = 1.0f;
  if (shootDifficulty == 0)
    difficultyScale_ = 1.0f;
  else if (shootDifficulty == 1)
    difficultyScale_ = std::bit_cast<float>(uint32_t{0x3f99999a});
  else if (shootDifficulty == 2)
    difficultyScale_ = std::bit_cast<float>(uint32_t{0x3fb33333});
}

// A projectile hitting a soul (the exact node) removes one hit; on the last, the soul is hidden, the destroyed count grows and
// zone 27 + i is added (second operand i). Once all six are destroyed the callback reverts to the default (none).
void Shooter::handleProjectileImpact(const ObjectRef& node) {
  ORIG_ADDR(0x0047fcf0);  // HandleProjectileImpact
  for (int i = static_cast<int>(souls_.size()) - 1; i >= 0; --i) {
    ObjectRef& soul = souls_[static_cast<size_t>(i)];
    if (!soul.valid() || !(soul == node)) continue;
    if (--soulHits_[static_cast<size_t>(i)] == 0) {
      soul.tree->walkSubtree(soul.node, [&](int n) { soul.tree->node(n).flags |= 2u; });
      ++shootActionCount_;
      soul = ObjectRef{};
      addZoneToScene(27 + i, i);
    }
    break;
  }
  if (shootActionCount_ == 6) astarothImpact_ = false;
}

// Turns toward the target, moves at step x 1.5 and poses the interval; the original's return value is never read.
void Shooter::updatePersoWalkAction(Perso& p, CombatSlot& c, Vec4& pos) {
  ORIG_ADDR(0x004b2df0);  // UpdatePersoWalkAction
  turnPersoTowardTarget(p, c, 1);
  updateCharacterMovement(p, c, pos, f(static_cast<double>(persoMoveStep_) * 1.5));
  if (!p.anim) return;
  formats::Vec3 out = {0, 0, 0};
  commitFrame(p, c, p.anim->prevTime(), p.anim->time(), out, nullptr);
}

// Leaves the tile, counts down +0xA8, draws the right health bar, wraps the yaw into [0, 360), +0xF8 follows the node. Animation
// step = difficulty x (1; 1.5 under 100; 2 under 50) x dt, shot arming delay (60; 40; 30) / difficulty. A running move animation
// (bit 8) plays to the end, repeated +0x64 times; then zone 3 without health, else the state's animation resumes and the target
// is the player again. States: 0x1D shoot while walking (after the sixth soul, idle), 0x10 idle (same shot, camera shakes each
// cycle; under 195: windup 0x11, leap 0x12, strike 0x13 (3700, 2300 or 1200 damage by distance, under 273), recover 0x15 (ranged
// shot)), 0x14 approach; any other state reinitializes the shot and walks. A pending recover animation (+0x10) plays as a move.
void Shooter::dispatchPersoAction(Perso& p, int slot) {
  ORIG_ADDR(0x004800c0);  // DispatchPersoAction
  CombatSlot& c = combat_[static_cast<size_t>(slot)];
  Vec4 pos = position(slot);
  leaveTile(c);
  c.timer1 = f(static_cast<double>(c.timer1) - dt());
  updater_.host().drawHudBarAt(c.health, 200, 1, 0);
  if (p.yaw < 0.0f) p.yaw = f(static_cast<double>(p.yaw) - -360.0);
  if (359.0f < p.yaw) p.yaw = f(static_cast<double>(p.yaw) - 360.0);
  p.position[1] = persos_.nodePosition(slot)[1];
  float speed = 1.0f, arming = 60.0f;
  if (c.health < 100) {
    speed = 1.5f;
    arming = 40.0f;
  }
  if (c.health < 0x32) {
    speed = 2.0f;
    arming = 30.0f;
  }
  persoMoveStep_ = f(static_cast<double>(difficultyScale_) * speed * dt());
  arming = f(static_cast<double>(arming) / difficultyScale_);
  if (c.flags & 8) {
    if (updatePersoPathMove(p, c, pos, persoMoveStep_) != 0) return;
    if (0 < --c.cursor) {
      if (p.anim) {
        p.anim->setTime(1.0f);
        p.anim->setPrevTime(0.0f);
      }
      c.flags |= 8;
      return;
    }
    leaveTile(c);
    if (c.health < 1) {
      addZoneToScene(3, slot);
      return;
    }
    switch (c.state) {
      case 0x10: startAstarothAnimation(p, slot, c, 1, pos); break;
      case 0x11: startAstarothAnimation(p, slot, c, 4, pos); break;
      case 0x15: startAstarothAnimation(p, slot, c, 0xb, pos); break;
      case 0x1d: startAstarothAnimation(p, slot, c, 0xd, pos); break;
      default:
        c.flags &= 0xfffffff7;
        setMoveAnimation(p, c, c.lastAnimation, 0);
        break;
    }
    // `SetPersoShootParam(slot, player)`: only in the Shooting state (otherwise the original shows a message).
    if (p.state == PersoState::Shooting && persos_.activeSceneIndex >= 0) c.target = persos_.activeSceneIndex;
  }
  if (shootEffect_ != nullptr) shootEffect_->armingDelay = arming;  // `SetEffectArmingDelay` (0x44f020)
  c.cursor = 0;
  c.turnAnimation = nullptr;
  c.flags &= 0xfffff7ff;
  switch (c.state) {
    case 0x10: {
      if (updatePersoShootAction(p, slot, c, pos)) {
        startAstarothAnimation(p, slot, c, 1, pos);
        if (cameraShake) cameraShake(30.0f, 10);  // `StartCameraShakeEffect(g_pCurrentCamera, 30.0, 10)`
      }
      const Vec4 target = position(c.target);
      const double dz = static_cast<double>(pos[2]) - target[2], dx = static_cast<double>(pos[0]) - target[0];
      if (std::sqrt(dz * dz + dx * dx) < 195.0) {
        startAstarothAnimation(p, slot, c, 4, pos);
        c.state = 0x11;
      }
      break;
    }
    case 0x11:
      if (updatePersoMeleeWindup(p, slot, c, pos)) c.state = 0x12;
      updateCharacterFrame(p, c);
      break;
    case 0x12:
      if (updatePersoMeleeLeap(p, slot, c, pos)) c.state = 0x13;
      updateCharacterFrame(p, c);
      break;
    case 0x13:
      if (updatePersoMeleeStrike(p, slot, c, pos)) {
        const Vec4 target = position(c.target);
        const float dist = f(std::sqrt((static_cast<double>(pos[2]) - target[2]) * (static_cast<double>(pos[2]) - target[2]) + (static_cast<double>(pos[0]) - target[0]) * (static_cast<double>(pos[0]) - target[0])));
        if (dist < 273.0f) {
          const float direction[3] = {f(static_cast<double>(target[0]) - pos[0]), 0.0f, f(static_cast<double>(target[2]) - pos[2])};
          const int damage = dist < 78.0f ? 0xe74 : dist < 156.0f ? 0x8fc : 0x4b0;
          persoMeleeAttack(c.target, damage, direction);
        }
        c.timer1 = 150.0f;
        c.state = 0x15;
        startAstarothAnimation(p, slot, c, 0xb, pos);
      }
      updateCharacterFrame(p, c);
      break;
    case 0x14:
      if (!updatePersoApproachMelee(p, slot, c, pos)) {
        if (c.timer1 <= 0.0f) {
          startAstarothAnimation(p, slot, c, 9, pos);
          c.state = 0x10;
        }
      } else {
        startAstarothAnimation(p, slot, c, 0xb, pos);
        c.state = 0x15;
      }
      break;
    case 0x15:
      if (updatePersoRangedAttack(p, slot, c, pos)) {
        c.timer1 = 60.0f;
        c.state = 0x10;
        startAstarothAnimation(p, slot, c, 1, pos);
      }
      break;
    case 0x1b: break;
    case 0x1d:
      if (updatePersoShootAction(p, slot, c, pos)) {
        if (shootActionCount_ < 6) {
          startAstarothAnimation(p, slot, c, 0xd, pos);
        } else {
          startAstarothAnimation(p, slot, c, 1, pos);
          c.state = 0x10;
        }
      }
      break;
    default:
      initializeShootAction(slot, p);
      updatePersoWalkAction(p, c, pos);
      break;
  }
  if (c.turnAnimation != nullptr) {
    const float rate = c.turnRate;
    setMoveAnimation(p, c, c.turnAnimation, 0);
    c.cursor = 0;
    c.flags |= 8;
    c.turnRate = rate;
  }
}

}  // namespace omikron::game
