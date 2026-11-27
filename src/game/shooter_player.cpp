#include <cmath>

#include "core/orig_addr.h"
#include "game/animation_math.h"
#include "game/shooter.h"

namespace omikron::game {

namespace {

constexpr uint32_t kRandCloseChance = 0x0042491f;  // `ChooseCloseAttackAnimation`
constexpr uint32_t kRandCloseKind = 0x00424a2c;
constexpr uint32_t kRandCloseSide = 0x00424a4c;

float f(double v) { return static_cast<float>(v); }

}  // namespace

// 0: the slot's health (negative clamped to 0); 1: bit 2 of its flags; otherwise -1. Without a combat array: -1 (the
// original also logs an error).
int Shooter::shootParam(int slot, int which) {
  ORIG_ADDR(0x004230e0);  // GetPersoShootParam
  if (!allocated_) return -1;
  CombatSlot& c = combat_[static_cast<size_t>(slot)];
  if (which == 0) {
    if (c.health < 0) c.health = 0;
    return c.health;
  }
  if (which != 1) return -1;
  return static_cast<int>(c.flags & 2);
}

// The ray starts at the chest (node +0x14) along the heading ((sin yaw, 0, -cos yaw) through the Euler matrix), range
// 100000. Angle thresholds `1 - sin(a)` (vertical) and `1 - sin(a) / 2` (horizontal) come from stat 0x1D (fire cone, degrees).
void Shooter::calculateAttackRay(int slot, const Perso& p, AttackRay& ray) {
  ORIG_ADDR(0x0047ca50);  // CalculateAttackRay
  const formats::Vec3 chest = persos_.partPosition(slot, PartBuste);
  ray.dx = ray.dy = ray.dz = 0.0f;
  ray.origin[0] = chest[0];
  ray.origin[1] = chest[1];
  ray.origin[2] = chest[2];
  ray.range = 100000.0f;
  ray.distance = 100000.0f;
  const Mat3 m = composeEulerMatrix(0.0f, f(static_cast<double>(p.yaw) * 0.017453292519943295), 0.0f);
  const formats::Vec3 forward = transformVectorByMatrix(0.0f, 0.0f, -1.0f, m);
  ray.forward[0] = forward[0];
  ray.forward[1] = forward[1];
  ray.forward[2] = forward[2];
  const double sine = std::sin(static_cast<double>(stat(slot, 0x1d)) * 0.017453292519943295);
  ray.thresholdV = f(static_cast<double>(1.0f) - sine);
  ray.thresholdH = f(static_cast<double>(1.0f) - sine * 0.5);
}

// The target counts if loaded, not the shooter, alive and not frozen (bit 2). It is hit when within the angle thresholds
// and no farther horizontally than the current range, which the ray then keeps: the closest in a loop wins. Intermediates
// are stored as floats, as in the original.
bool Shooter::raycastToTarget(const Perso& shooter, int target, AttackRay& ray) {
  ORIG_ADDR(0x0047cb30);  // RaycastToTarget
  const Perso& t = persos_.at(target);
  if (t.active == 0 || &t == &shooter) return false;
  if (!(0 < shootParam(target, 0))) return false;
  if (shootParam(target, 1) != 0) return false;
  const formats::Vec3 tpos = persos_.nodePosition(target);
  const float dx = f(static_cast<double>(tpos[0]) - ray.origin[0]);
  const float dy = f(static_cast<double>(tpos[1]) - ray.origin[1]);
  const float dz = f(static_cast<double>(tpos[2]) - ray.origin[2]);
  const float sx = f(static_cast<double>(dx) * dx);
  const float sz = f(static_cast<double>(dz) * dz);
  const float horizontal = f(std::sqrt(static_cast<double>(sz) + sx));
  const float ahead = f(static_cast<double>(ray.forward[2]) * dz + static_cast<double>(ray.forward[0]) * dx);
  const float distance = f(std::sqrt(static_cast<double>(dy) * dy + sz + sx));
  const float aheadVertical = f(static_cast<double>(ray.forward[1]) * dy + ahead);
  if (!(static_cast<double>(ray.thresholdH) * horizontal <= ahead)) return false;
  if (aheadVertical < static_cast<double>(ray.thresholdV) * distance) return false;
  if (!(horizontal <= ray.range)) return false;
  ray.dx = dx;
  ray.dy = dy;
  ray.dz = dz;
  ray.range = horizontal;
  ray.distance = distance;
  ray.cosH = f(static_cast<double>(ahead) / horizontal);
  ray.cosV = f(static_cast<double>(aheadVertical) / distance);
  return true;
}

// Half a cell ahead of the position (behind for B) along (cos yaw, sin yaw), one more step if that is the agent's own cell;
// true if that cell is blocked, else if the next one (half a cell further) is.
bool Shooter::probeSideStepCell(bool behind, int slot, const Vec4& pos, int layer) {
  ORIG_ADDR(0x00424b20);  // ProbeSideStepCellA
  ORIG_ADDR(0x00424c80);  // ProbeSideStepCellB
  if (layer < 0) return true;
  const formats::MptLayer& l = nav_.layer(layer);
  const double angle = static_cast<double>(pos[3]) * 0.017453292519943295;
  const float half = f(static_cast<double>(nav_.cellSize()) * 0.5);
  const double sign = behind ? -1.0 : 1.0;
  const float cosStep = f(std::cos(angle) * half);
  const float sinStep = f(std::sin(angle) * half);
  const float cell = nav_.cellSize();
  const auto toCell = [&](double world, float origin) { return static_cast<int>((world - origin) / static_cast<double>(cell)); };
  float x = f(pos[0] + sign * cosStep);
  const double x1 = pos[0] + sign * cosStep;
  float z = f(pos[2] + sign * sinStep);
  int col = toCell(x1, l.origin[0]);
  int row = toCell(z, l.origin[4]);
  if (col == combat_[static_cast<size_t>(slot)].tile[0] && row == combat_[static_cast<size_t>(slot)].tile[1]) {
    const double x2 = x + sign * cosStep;
    z = f(z + sign * sinStep);
    x = f(x2);
    col = toCell(x2, l.origin[0]);
    row = toCell(z, l.origin[4]);
  }
  if (nav_.isTileBlocked(layer, col, row) != 0) return true;
  const int col3 = toCell(x + sign * cosStep, l.origin[0]);
  const int row3 = toCell(z + sign * sinStep, l.origin[4]);
  return nav_.isTileBlocked(layer, col3, row3) != 0;
}

// When the player shoots `attacker`, it may strike back: not frozen or busy (flags 0x3002808), not crossing (state 2), a
// rand % 100 under its stat 0x20, same layer as the target (unless bit 0x4000), target in its view cone and closer than stat
// 0x21 x 39. A rand % 3 picks among animation types 0x16, 0x15, 0x14; without the first, 0 becomes 1 or 2 by a second rand;
// blocked side cells (A then B) may switch to the other side or the first type. Starts with bit 8 (0x2000 with bit 0x4000).
void Shooter::chooseCloseAttackAnimation(int attacker, int victim) {
  ORIG_ADDR(0x004248c0);  // ChooseCloseAttackAnimation
  if (attacker == -1) return;
  CombatSlot& c = combat_[static_cast<size_t>(attacker)];
  if ((c.flags & 0x3002808) != 0) return;
  if (c.state == 2) return;
  const int chance = stat(attacker, 0x20);
  if (chance < random.rand(kRandCloseChance) % 100) return;
  const Vec4 position = this->position(attacker);
  const Vec4 target = this->position(victim);
  if (c.layer != combat_[static_cast<size_t>(victim)].layer && (c.flags & 0x4000) == 0) return;
  if (!checkTargetInRange(c, position, target)) return;
  const int reach = stat(attacker, 0x21);
  if (static_cast<float>(reach * 0x27) < distance_) return;
  const formats::AniAnimation* choices[3];
  choices[0] = randomEntry(c.bank, 0x16);
  choices[1] = randomEntry(c.bank, 0x15);
  choices[2] = randomEntry(c.bank, 0x14);
  if (choices[0] == nullptr && choices[1] == nullptr && choices[2] == nullptr) return;
  int kind = random.rand(kRandCloseKind) % 3;
  const int layer = c.layer;
  if (choices[0] == nullptr && kind == 0) kind = (random.rand(kRandCloseSide) & 1) + 1;
  if (kind == 1) {
    if (probeSideStepCell(true, attacker, position, layer) && probeSideStepCell(false, attacker, position, layer)) kind = 0;
  } else if (kind == 2) {
    if (probeSideStepCell(false, attacker, position, layer)) kind = probeSideStepCell(true, attacker, position, layer) ? 0 : 1;
  }
  const formats::AniAnimation* animation = choices[kind];
  if (animation == nullptr) return;
  c.flags |= (c.flags & 0x4000) == 0 ? 0x8u : 0x2000u;
  setMoveAnimation(persos_.at(attacker), c, animation, 2);
}

// `UpdateObjectAnimation` (0x45c680) at LAB_0045cd1f, finished clip: the held weapon resets an expired shot countdown to
// its delay, the attack animation update receives the fire request (`MDSHOOT0`) if a weapon is held, then the request clears.
void Shooter::attackAnimationTick(Perso& p, bool& shootRequested) {
  if (!allocated_) return;
  CombatSlot& c = combat_[static_cast<size_t>(persos_.indexOf(p))];
  if (c.weapon != nullptr && c.shotTimer <= 0.0f) c.shotTimer = c.weapon->delay;
  updatePersoAttackAnimation(p, -1, (shootRequested && c.weapon != nullptr) ? 1 : 0, c);
  shootRequested = false;
}

}  // namespace omikron::game
