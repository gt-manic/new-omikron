#include <algorithm>
#include <cmath>
#include <cstdio>

#include "core/orig_addr.h"
#include "game/animation_math.h"
#include "game/collision_math.h"
#include "game/effect_system.h"
#include "game/perso_moves.h"
#include "game/shooter.h"

namespace omikron::game {

namespace {

using formats::Vec3;

float f(double v) { return static_cast<float>(v); }

}  // namespace

const formats::EffectDescriptor* Shooter::findEffectDescriptor(const std::string& weaponName) const {
  ORIG_ADDR(0x0044eeb0);
  uint32_t key = 0;
  for (size_t i = 0; i < 4 && i < weaponName.size(); ++i) key |= static_cast<uint32_t>(static_cast<uint8_t>(weaponName[i])) << (8 * i);
  for (const formats::EffectDescriptor& e : effects_) {
    if (e.name == key) return &e;
  }
  return nullptr;
}

// Dot product of the victim's facing (`(sin yaw, 0, -cos yaw)`) and the hit direction normalized in XZ: above 0.5 in magnitude the
// hit is axial (3: from behind, 2: from the front), else lateral (1: rather behind, 0: rather front).
int Shooter::calculateHitDirection(const Vec4& victim, const float direction[3]) const {
  ORIG_ADDR(0x00423e20);  // CalculateHitDirection
  const Mat3 m = composeEulerMatrix(0.0f, f(static_cast<double>(victim[3]) * 0.017453292), 0.0f);
  const formats::Vec3 forward = transformVectorByMatrix(0.0f, 0.0f, -1.0f, m);
  const float norm = f(std::sqrt(static_cast<double>(direction[0]) * direction[0] + static_cast<double>(direction[2]) * direction[2]));
  const float dot = f(static_cast<double>(f(static_cast<double>(direction[2]) / norm)) * forward[2] + static_cast<double>(f(static_cast<double>(direction[0]) / norm)) * forward[0]);
  if (std::fabs(dot) <= 0.5f) return 0.0f < dot ? 1 : 0;
  return 0.0f < dot ? 3 : 2;
}

// The player controller starts the view shake (4 s, bit 0x400) in one of four directions, with its sound.
void Shooter::startPlayerHitRecoil(int direction) {
  ORIG_ADDR(0x0047d1f0);  // StartPlayerHitRecoil
  PlayerController& c = updater_.controller;
  if (c.controlled == nullptr) return;
  if (c.playSound) c.playSound(c.hitSound);  // `PlaySound3D(FindRecordByShortId(SCPTDATA, g_wPlayerHitRecoilSoundId), 0, NULL, &g_dwPlayerControlFlags)`
  c.recoilPitch = 0.0f;
  c.recoilYaw = 0.0f;
  switch (direction) {
    case 0: c.recoilPitch = 1.0f; break;
    case 1: c.recoilPitch = -1.0f; break;
    case 2: c.recoilYaw = 1.0f; break;
    case 3: c.recoilYaw = -1.0f; break;
    default: break;
  }
  c.recoilTimer = 4.0f;
  c.controlled->rotX = 0.0f;
  c.controlled->rotZ = 0.0f;
  c.flags |= PlayerController::kRecoil;
}

// A hit enemy (not state 8, frozen, type 0x4000 or class 0xC) resumes its last action while health is above stat 0x18, else takes
// action 4; zone type 2 is added to the scene.
void Shooter::updateCombatActionState(int slot) {
  ORIG_ADDR(0x00423ef0);  // UpdateCombatActionState
  CombatSlot& c = combat_[static_cast<size_t>(slot)];
  if (c.nState != 8 && (c.flags & 2) == 0 && (c.flags & 0x4000) == 0 && c.mode != 0xc) {
    const int limit = stat(slot, 0x18);
    int action;
    bool run = true;
    if (limit < c.health) {
      action = c.lastAction;
      if (action == -1) {
        run = false;
      } else {
        c.nState = action;
      }
    } else {
      c.nState = 4;
      action = 4;
    }
    if (run) combatAction(slot, action, 0);
  }
  addZoneToScene(2, slot);
  if (combatActionState_ == 0) combatActionState_ = 4;
}

// Each active slot (bit 0x40, no 0x20, AI state not 0xE) other than `attacker` and the player, within stat 0x1C x cell size of the
// impact, reacts: on the impact's map layer it takes bit 0x20 (unless at action 8) and replays its last action (2 if none); on
// another layer it replays its last action as is.
void Shooter::checkCombatHitDamages(int attacker, const formats::Vec3& impact) {
  ORIG_ADDR(0x004246e0);  // CheckCombatHitDamages
  const int layer = nav_.findLayerAtPoint(impact[0], impact[1], impact[2], -1);
  if (combatDirty_ && allocated_) {
    for (CombatSlot& c : combat_) c.flags &= 0xffff7fff;
    combatDirty_ = false;
  }
  if (layer == -1) return;
  for (int index = 0; index < PersoSystem::kCount; ++index) {
    CombatSlot& c = combat_[static_cast<size_t>(index)];
    if (attacker == index || (c.flags & 0x40) == 0 || (c.flags & 0x20) != 0 || c.state == 0xe) continue;
    const Perso& p = persos_.at(index);
    if (isPlayer(p)) continue;
    const float dx = f(static_cast<double>(p.position[0]) - impact[0]);
    const float dy = f(static_cast<double>(p.position[1]) - impact[1]);
    const float dz = f(static_cast<double>(p.position[2]) - impact[2]);
    const float reach = f(static_cast<double>(stat(index, 0x1c)) * nav_.cellSize());
    if (!(static_cast<double>(dz) * dz + static_cast<double>(dy) * dy + static_cast<double>(dx) * dx < static_cast<double>(reach) * reach)) continue;
    int action;
    if (c.layer == layer) {
      c.flags |= 0x20;
      if (c.nState == 8) continue;
      action = c.lastAction;
      if (action == -1) action = 2;
    } else {
      action = c.lastAction;
    }
    combatAction(index, action, 0);
  }
}

// The hit counts if the victim or shooter is the player and the victim is Shooting without bit 0x800. The `INT_0090e0fc` test is
// omitted (never written, always 0). A type-0x4000 victim (Astaroth, class 0xD; the demon, class 10) is only hurt by a damage-6
// projectile whose segment hits its target node (`CheckCombatRaycastHit`, `RaycastAndTriggerEffect`). Player damage is reduced by
// stat 0x11 percent (capped at 100, minimum 1). Then `applyStrike`: bits 0x1020, health loss, recoil and gauge for the player;
// an enemy that survives reacts (`UpdateCombatActionState`), else falls by hit side (animations 6, 7, 5, 8).
int Shooter::persoAttackSecondStrike(int victim, int damage, const Projectile& projectile, const float segment[6]) {
  ORIG_ADDR(0x004240e0);  // PersoAttackSecondStrike
  if (combatDirty_ && allocated_) {
    for (CombatSlot& c : combat_) c.flags &= 0xffff7fff;
    combatDirty_ = false;
  }
  Perso& target = persos_.at(victim);
  CombatSlot& c = combat_[static_cast<size_t>(victim)];
  const bool victimIsPlayer = isPlayer(target);
  const bool ownerIsPlayer = projectile.owner >= 0 && isPlayer(persos_.at(projectile.owner));
  if (!(victimIsPlayer || ownerIsPlayer) || !allocated_ || target.state != PersoState::Shooting || (c.flags & 0x800) != 0) return -1;
  if ((c.flags & 0x4000) == 0) {
    if (projectile.damage == 6 && ownerIsPlayer && c.mode != 0xb) return -1;
  } else {
    if (projectile.damage != 6) return -1;
    if (c.mode == 0xd && (damage = checkCombatRaycastHit(victim, target, damage, segment)) == 0) return -1;
    if (c.mode == 10 && (damage = raycastAndTriggerEffect(damage, segment)) == 0) return -1;
  }
  const uint32_t result = c.flags & 0x100000;
  const Vec4 position = this->position(victim);
  if (c.health > 0) {
    if (0 < damage && victimIsPlayer) damage = reduceDamage(damage, std::min(stat(victim, 0x11), 100));
    const float direction[3] = {projectile.velocity[0], projectile.velocity[1], projectile.velocity[2]};
    return applyStrike(victim, target, c, victimIsPlayer, damage, position, direction, result);
  }
  return static_cast<int>(result);
}

// Outside states 0x11-0x13 and once more than five souls are destroyed: if the segment goes along Astaroth's back
// (`(z1 - z0) x -cos(yaw) + (x1 - x0) x sin(yaw) > 0`, x87) and hits node `AstDos` (`RaycastObjects` without the player, restricted to
// it), his pending projectiles vanish, effect 0x14 spawns at the node, he takes bit 8, plays a type-4 animation (state 0x10, bit
// 0x800, cursor 0, +0x58 = 10) and the hit lands. Otherwise, without bit 8, +0x58 decreases; below 1 (outside state 0x15) the
// projectiles vanish, he takes bit 8 and plays animation id 0xE (state 0x10, cursor 10, +0x58 = 10). No hit: 0.
int Shooter::checkCombatRaycastHit(int slot, Perso& p, int damage, const float segment[6]) {
  ORIG_ADDR(0x0047fd90);  // CheckCombatRaycastHit
  CombatSlot& c = combat_[static_cast<size_t>(slot)];
  if ((0x10 < c.state && c.state < 0x14) || shootActionCount_ < 6) return 0;
  const double yaw = static_cast<double>(p.yaw) * 0.017453292519943295;
  const double side = (static_cast<double>(segment[5]) - segment[2]) * -std::cos(yaw) + (static_cast<double>(segment[3]) - segment[0]) * std::sin(yaw);
  RayHit hit;
  if (0.0 < side && raycastObjects(segment, persos_.activeSceneIndex, hit, &shootTarget_)) {
    clearObjectProjectiles(slot);
    const formats::Vec3 at = persos_.entryNodes(hit.entry).position(hit.node);
    if (fx != nullptr) fx->spawnById(0x14, {at[0], at[1], at[2]}, nullptr, 1);
    c.turnRate = 0.0f;
    c.flags |= 8;
    setMoveAnimation(p, c, randomEntry(c.bank, 4), 0);
    c.state = 0x10;
    c.flags |= 0x800;
    c.cursor = 0;
    c.counter = 10;
    return damage;
  }
  if ((c.flags & 8) == 0) --c.counter;
  if (c.state != 0x15 && c.counter < 1) {
    clearObjectProjectiles(slot);
    c.turnRate = 0.0f;
    c.flags |= 8;
    setMoveAnimation(p, c, entryById(c.bank, 0xe), 0);
    c.state = 0x10;
    c.cursor = 10;
    c.counter = 10;
  }
  return 0;
}

// If the segment hits node `D3Tete` (`RaycastObjects` without the player, restricted to it), effect 0x13 spawns there and the hit
// lands; otherwise 0.
int Shooter::raycastAndTriggerEffect(int damage, const float segment[6]) {
  ORIG_ADDR(0x0047df60);  // RaycastAndTriggerEffect
  RayHit hit;
  if (!raycastObjects(segment, persos_.activeSceneIndex, hit, &demonHead_)) return 0;
  const formats::Vec3 at = persos_.entryNodes(hit.entry).position(hit.node);
  if (fx != nullptr) fx->spawnById(0x13, {at[0], at[1], at[2]}, nullptr, 1);
  return damage;
}

// Destroys the shooter's projectiles whose arming delay is still positive.
void Shooter::clearObjectProjectiles(int owner) {
  ORIG_ADDR(0x0044deb0);  // ClearObjectProjectiles
  for (Projectile& pr : projectiles_) {
    if (pr.used && pr.owner == owner && 0.0f < pr.armingDelay) pr.used = false;
  }
}

// The player is down: each live active enemy (not frozen, not type 0x4000) resumes action 0 (or, at action 8, loses bit 0x20); the
// player goes CombatComplete, its model is shown, `ClearCombatTarget`, scene zone 9 starts and, if its bank has animation 0xC9, it
// plays it: its length is the countdown `UpdatePersoObject` waits before getting him up.
void Shooter::resetAllPersoCombat(int victim) {
  ORIG_ADDR(0x00423fc0);  // ResetAllPersoCombat
  deathTimer_ = 0.0f;
  for (int i = 0; i < PersoSystem::kCount; ++i) {
    CombatSlot& c = combat_[static_cast<size_t>(i)];
    if ((c.flags & 0x40) != 0 && (c.flags & 0x4002) == 0 && c.health > 0) {
      if (c.nState == 8)
        c.flags &= 0xffffffdf;
      else if ((c.flags & 0x4000) == 0)
        combatAction(i, 0, 0);
    }
  }
  Perso* player = persos_.player();
  if (player == nullptr) return;
  const bool hasDeathMove = player->ctl && player->ctl->findTable(0xc9) != nullptr;
  player->state = PersoState::CombatComplete;
  persos_.setModelHiddenUnlessPinned(persos_.activeSceneIndex, false);
  clearCombatTarget();
  addZoneToScene(9, victim);
  if (hasDeathMove && configureBankMove(*player, 0xc9)) deathTimer_ = tableStartLength(*player, 0xc9);
}

// Shooting part. Frees shoot effects (`ReleaseEffectFile`) and projectiles (`FreeSceneObjectNodes(0)`). The player goes Active; a
// Shooting enemy gives back its grid cell (`LeaveDoorCell`, `SetTileType`, unless crossing a passage alive), goes to state 0
// without bit 0x40 and frees its route (`ClearMapPointBusyFlag`). Then the combat array is freed, the player model shown and its
// controller released. The player graph, weapon and keys (`Duel::endFightScene`) are the caller's.
void Shooter::endFightScene() {
  ORIG_ADDR(0x00422730);  // EndFightScene
  if (fx != nullptr) fx->unloadGlobal();
  effects_.clear();
  for (Projectile& pr : projectiles_) pr.used = false;
  if (allocated_) {
    for (int i = 0; i < PersoSystem::kCount; ++i) {
      Perso& q = persos_.at(i);
      if (q.active == 0) continue;
      if (&q == persos_.player()) {
        q.state = PersoState::Active;
        continue;
      }
      if (q.state != PersoState::Shooting) continue;
      CombatSlot& c = combat_[static_cast<size_t>(i)];
      if ((c.state != 2 || c.health < 0) && c.layer != -1) {
        nav_.leaveDoorCell(c.layer, c.tileType);
        nav_.setTileType(c.layer, c.tile[0], c.tile[1], c.tileType);
      }
      q.state = PersoState::Idle;
      c.flags &= 0xffffffbf;
      NavMap::clearPointBusy(c.point);
    }
  }
  allocated_ = false;
  if (persos_.player() != nullptr) persos_.setModelHiddenUnlessPinned(persos_.activeSceneIndex, false);
  clearCombatTarget();
}

// The player controller releases its character: X and Z recoil angles zeroed, mouse look off, no controller update until
// `InitializePlayerController`.
void Shooter::clearCombatTarget() {
  ORIG_ADDR(0x0047ce70);  // ClearCombatTarget
  PlayerController& c = updater_.controller;
  if (c.controlled == nullptr) return;
  c.controlled->rotX = 0.0f;
  c.controlled->rotZ = 0.0f;
  if (c.controlled->control) c.controlled->control->setMouseLook(false);
  c.controlled = nullptr;
}

// Melee twin of `PersoAttackSecondStrike`: `victim` takes `damage`; `direction` is attacker to victim. Damage -1 resets combat
// (`ResetAllPersoCombat`). For the player, damage is first adjusted by shoot difficulty (`g_nDifficultyLevel`, 0x90e1a8, low word:
// 0 removes a quarter, 2 adds one, 1 default), then reduced by stat 0x11 percent (capped at 100, minimum 1). The rest is `applyStrike`.
int Shooter::persoMeleeAttack(int victim, int damage, const float direction[3]) {
  ORIG_ADDR(0x00423b10);  // PersoMeleeAttack
  if (damage == -1) {
    resetAllPersoCombat(victim);
    return -1;
  }
  if (combatDirty_ && allocated_) {
    for (CombatSlot& c : combat_) c.flags &= 0xffff7fff;
    combatDirty_ = false;
  }
  Perso& target = persos_.at(victim);
  if (!allocated_ || target.state != PersoState::Shooting) return -1;
  CombatSlot& c = combat_[static_cast<size_t>(victim)];
  if ((c.flags & 0x800) != 0) return -1;
  const uint32_t result = c.flags & 0x100000;
  const Vec4 position = this->position(victim);
  if (c.health < 1) return static_cast<int>(result);
  const bool victimIsPlayer = isPlayer(target);
  if (damage >= 1 && victimIsPlayer) {
    int defence = stat(victim, 0x11);
    if (defence > 100) defence = 100;
    if (shootDifficulty == 0)
      damage += -((damage + ((damage >> 31) & 3)) >> 2);
    else if (shootDifficulty == 2)
      damage += (damage + ((damage >> 31) & 3)) >> 2;
    damage = reduceDamage(damage, defence);
  }
  return applyStrike(victim, target, c, victimIsPlayer, damage, position, direction, result);
}

// Shared body of both strikes, after their checks: the victim loses health and reacts.
int Shooter::applyStrike(int victim, Perso& target, CombatSlot& c, bool victimIsPlayer, int damage, const Vec4& position, const float direction[3], uint32_t result) {
  c.flags |= 0x1020;
  c.turnRate = 0.0f;
  const int side = calculateHitDirection(position, direction);
  c.health -= damage;
  if (!victimIsPlayer) {
    if (c.health > 0) {
      updateCombatActionState(victim);
      return static_cast<int>(result);
    }
    if ((c.flags & 2) == 0) --enemiesLeft_;
    const formats::AniAnimation* animation = nullptr;
    const uint32_t kind[4] = {6, 7, 5, 8};
    if (side >= 0 && side < 4) animation = randomEntry(c.bank, kind[side]);
    if (animation != nullptr || (animation = randomEntry(c.bank, 5)) != nullptr) setMoveAnimation(target, c, animation, 0);
    combatActionState_ = 2;
    c.flags |= 8;
    return static_cast<int>(result);
  }
  if (c.health < 1) {
    resetAllPersoCombat(victim);
    return static_cast<int>(result);
  }
  startPlayerHitRecoil(side);
  characters_.setCharacterStat(victim, 1, c.health);
  if (combatActionState_ == 0) combatActionState_ = 3;
  addZoneToScene(0, victim);
  return static_cast<int>(result);
}

// `damage - defence x damage / 100`: 32-bit signed product, division by the compiler's magic constant 0xae147ae1; 0 becomes 1.
int Shooter::reduceDamage(int damage, int defence) {
  const int32_t product = static_cast<int32_t>(static_cast<int64_t>(defence) * damage);
  const int32_t high = static_cast<int32_t>((static_cast<int64_t>(product) * static_cast<int32_t>(0xae147ae1)) >> 32);
  const int32_t quotient = high >> 5;
  damage += quotient + static_cast<int32_t>(static_cast<uint32_t>(quotient) >> 31);
  return damage == 0 ? 1 : damage;
}

// Area damage of a strong hit (> 10): each live Shooting character without bits 0x4800, other than `excluded` (direct victim) and
// `attacker`, takes `(power - 10) - distance / 39` (integer distance to impact) when positive: bit 0x20, health loss, turn rate 0.
// A hit player gets the view recoil (direction 2) and gauge update (or falls: `ResetAllPersoCombat`); an enemy that survives resumes
// its last action, else falls (type-5 animation).
void Shooter::applyPersoAreaDamage(const formats::Vec3& impact, int power, int excluded, int attacker) {
  ORIG_ADDR(0x00424470);  // ApplyPersoAreaDamage
  if (!allocated_) return;
  if (combatDirty_) {
    for (CombatSlot& c : combat_) c.flags &= 0xffff7fff;
    combatDirty_ = false;
  }
  power -= 10;
  for (int i = 0; i < PersoSystem::kCount; ++i) {
    CombatSlot& c = combat_[static_cast<size_t>(i)];
    Perso& target = persos_.at(i);
    if (attacker == i || excluded == i || (c.flags & 0x4800) != 0 || target.state != PersoState::Shooting || c.health <= 0) continue;
    const float dx = f(static_cast<double>(target.position[0]) - impact[0]);
    const float dy = f(static_cast<double>(target.position[1]) - impact[1]);
    const float dz = f(static_cast<double>(target.position[2]) - impact[2]);
    const int distance = static_cast<int>(std::sqrt(static_cast<double>(dx) * dx + static_cast<double>(dy) * dy + static_cast<double>(dz) * dz));
    const int damage = power - distance / 0x27;
    if (damage <= 0) continue;
    c.health -= damage;
    c.flags |= 0x20;
    c.turnRate = 0.0f;
    if (fx != nullptr) fx->spawnById(0x5d, {target.position[0], target.position[1], target.position[2]}, nullptr, 1);
    if (isPlayer(target)) {
      if (c.health < 1) {
        resetAllPersoCombat(i);
      } else {
        startPlayerHitRecoil(2);
        characters_.setCharacterStat(i, 1, c.health);
        if (combatActionState_ == 0) combatActionState_ = 3;
        addZoneToScene(0, i);
      }
    } else if (c.health < 1) {
      if ((c.flags & 2) == 0) --enemiesLeft_;
      const formats::AniAnimation* animation = randomEntry(c.bank, 5);
      if (animation == nullptr) animation = randomEntry(c.bank, 5);
      if (animation != nullptr) setMoveAnimation(target, c, animation, 0);
      combatActionState_ = 2;
      c.flags |= 8;
    } else {
      updateCombatActionState(i);
    }
  }
}

// `RaycastObjects` (0x45e9c0) and `RaycastObjectBoundingBox` (0x45eca0). The segment is normalized (4-byte floats); each character of
// the collision tables (entries, then objects) except `exclude` whose bounding sphere is crossed has its subtree walked; each node
// whose sphere is crossed is tested against its bounding box in its own frame. The strictly closest wins.
// Deviation: instance objects (passers, traffic) are skipped, having no node tree here. In the original a closer one on a projectile
// segment wins instead, so `UpdateProjectiles` finds no character and the character is not hit that frame. The impact list it
// fills (`DAT_009032e0`) is never read.
void Shooter::raycastNode(SceneNodeTree& nodes, int entry, int node, const Vec3& origin, const Vec3& direction, float length, RayHit& best, const ObjectRef* only) {
  if (only != nullptr && only->valid() && !(only->tree == &nodes && only->node == node)) return;  // `INT_0053aa9c` (fifth argument of `RaycastObjects`)
  const SceneNodeTree::Geometry g = nodes.geometry(node);
  if (g.source == nullptr) return;
  const SceneNode& n = nodes.node(node);
  const Vec3 rotated = collision::transformVector({g.source->boundsCenter[0], g.source->boundsCenter[1], g.source->boundsCenter[2]}, n.worldRotation);
  const Vec3 center = {f(static_cast<double>(rotated[0]) + n.renderPosition[0]), f(static_cast<double>(rotated[1]) + n.renderPosition[1]), f(static_cast<double>(rotated[2]) + n.renderPosition[2])};
  float nearDistance = 0, farDistance = 0;
  const bool sph = collision::intersectRaySphere(origin, direction, center, g.source->boundsRadius, nearDistance, farDistance);
  if (traceRays) traceNodeDistance(nodes, node, origin, direction, length, sph && nearDistance <= length && 0.0f <= farDistance);
  if (!sph) return;
  if (!(nearDistance <= length && 0.0f <= farDistance)) return;
  Vec3 mn, mx;
  for (size_t i = 0; i < 3; ++i) {
    mn[i] = f(static_cast<double>(g.source->boxMin[i]) + n.renderPosition[i]);
    mx[i] = f(static_cast<double>(g.source->boxMax[i]) + n.renderPosition[i]);
  }
  const Vec3 rel = {f(static_cast<double>(origin[0]) - n.renderPosition[0]), f(static_cast<double>(origin[1]) - n.renderPosition[1]), f(static_cast<double>(origin[2]) - n.renderPosition[2])};
  Vec3 localOrigin = collision::rotateVector(rel, n.worldRotation);
  for (size_t i = 0; i < 3; ++i) localOrigin[i] = f(static_cast<double>(localOrigin[i]) + n.renderPosition[i]);
  const Vec3 localDirection = collision::rotateVector(direction, n.worldRotation);
  Vec3 out;
  const bool clipped = collision::clipLineToBounds(mn, mx, localOrigin, localDirection, out);
  if (!clipped) return;
  const float ex = f(static_cast<double>(out[0]) - localOrigin[0]);
  const float ey = f(static_cast<double>(out[1]) - localOrigin[1]);
  const float ez = f(static_cast<double>(out[2]) - localOrigin[2]);
  const float distance = f(std::sqrt(static_cast<double>(ez) * ez + static_cast<double>(ey) * ey + static_cast<double>(ex) * ex));
  if (distance <= length && (best.node < 0 || distance < best.distance)) {
    best.entry = entry;
    best.node = node;
    best.distance = distance;
  }
}

// Diagnostics (`traceRays`): smallest distance from the segment to a node's bounding box, in the node frame, and the closest point.
void Shooter::traceNodeDistance(SceneNodeTree& nodes, int node, const Vec3& origin, const Vec3& direction, float length, bool sphereHit) const {
  const SceneNodeTree::Geometry g = nodes.geometry(node);
  const SceneNode& n = nodes.node(node);
  Vec3 mn, mx;
  for (size_t i = 0; i < 3; ++i) {
    mn[i] = f(static_cast<double>(g.source->boxMin[i]) + n.renderPosition[i]);
    mx[i] = f(static_cast<double>(g.source->boxMax[i]) + n.renderPosition[i]);
  }
  const Vec3 rel = {origin[0] - n.renderPosition[0], origin[1] - n.renderPosition[1], origin[2] - n.renderPosition[2]};
  Vec3 lo = collision::rotateVector(rel, n.worldRotation);
  for (size_t i = 0; i < 3; ++i) lo[i] += n.renderPosition[i];
  const Vec3 ld = collision::rotateVector(direction, n.worldRotation);
  float best = 1e30f, at = 0;
  for (float t = 0; t <= length; t += 0.25f) {
    float d2 = 0;
    for (size_t i = 0; i < 3; ++i) {
      const float v = lo[i] + ld[i] * t;
      const float e = v < mn[i] ? mn[i] - v : (v > mx[i] ? v - mx[i] : 0.0f);
      d2 += e * e;
    }
    if (d2 < best) {
      best = d2;
      at = t;
    }
  }
  std::fprintf(stderr, "Shooter: frame %u: NODE %s sphere %d distance %.2f at t=%.2f point (%.2f %.2f %.2f) box [%.2f..%.2f, %.2f..%.2f, %.2f..%.2f]\n", frameTag, n.name.c_str(), sphereHit ? 1 : 0, std::sqrt(best), at, lo[0] + ld[0] * at,
               lo[1] + ld[1] * at, lo[2] + ld[2] * at, mn[0], mx[0], mn[1], mx[1], mn[2], mx[2]);
}

bool Shooter::raycastObjects(const float segment[6], int exclude, RayHit& hit, const ObjectRef* only) {
  ORIG_ADDR(0x0045e9c0);  // RaycastObjects
  const float dx = f(static_cast<double>(segment[3]) - segment[0]);
  const float dy = f(static_cast<double>(segment[4]) - segment[1]);
  const float dz = f(static_cast<double>(segment[5]) - segment[2]);
  const float length = f(std::sqrt(static_cast<double>(dz) * dz + static_cast<double>(dy) * dy + static_cast<double>(dx) * dx));
  if (!(0.0001f < length)) return false;
  const Vec3 direction = {f(static_cast<double>(dx) / length), f(static_cast<double>(dy) / length), f(static_cast<double>(dz) / length)};
  const Vec3 origin = {segment[0], segment[1], segment[2]};
  RayHit best;
  const auto test = [&](int id) {
    if (id < 1 || id > PersoSystem::kCount || id - 1 == exclude) return;
    const Perso& q = persos_.at(id - 1);
    if (q.root < 0 || !q.model) return;
    SceneNodeTree& nodes = persos_.entryNodes(q.homeEntry);
    const SceneNodeTree::Geometry g = nodes.geometry(q.root);
    if (g.source == nullptr) return;
    float nearDistance = 0, farDistance = 0;
    if (!collision::intersectRaySphere(origin, direction, nodes.position(q.root), g.source->boundsRadius, nearDistance, farDistance)) return;
    if (!(nearDistance <= length && 0.0f <= farDistance)) return;
    if (traceRays) {
      const formats::Vec3 np = nodes.position(q.root);
      std::fprintf(stderr, "Shooter: frame %u: PERSO %d position (%.2f %.2f %.2f) root node (%.2f %.2f %.2f) yaw %.2f radius %.2f\n", frameTag, id - 1, q.position[0], q.position[1], q.position[2], np[0], np[1], np[2], q.yaw, g.source->boundsRadius);
    }
    persos_.syncPose(q);
    nodes.applyTransforms(q.root);
    nodes.walkSubtree(q.root, [&](int node) { raycastNode(nodes, q.homeEntry, node, origin, direction, length, best, only); });
  };
  const CollisionEntries& table = persos_.collisions;
  for (size_t i = 0; i < table.capacity(); ++i) {
    const CollisionEntries::Entry& e = table.entry(i);
    if (e.id == 0) continue;
    if ((e.flags & 1) != 0) {
      note("RaycastObjects(instance object)");
      continue;
    }
    test(e.id);
  }
  for (int i = 0; i < 8; ++i) test(table.objectId(i));
  if (best.node < 0) return false;
  hit = best;
  return true;
}

// A projectile with a positive arming delay only counts it down. Otherwise it moves by velocity x dt; the segment (previous position
// minus half an axis to the new one plus half an axis) is cast against characters other than the shooter. A hit character takes
// the strike (`PersoAttackSecondStrike`), nearby enemies react (`CheckCombatHitDamages`) and the projectile is removed; it is also
// removed after 1968.5 units.
void Shooter::updateProjectiles() {
  ORIG_ADDR(0x0044d930);  // UpdateProjectiles
  const float step = dt();
  // Assisted replay (`projectileHitOverride`): the player's most recent projectile and the enemies' one closest to the player.
  const Projectile* closestPlayerProjectile = nullptr;
  const Projectile* closestEnemyProjectile = nullptr;
  if (projectileHitOverride) {
    float nearest = 1e30f;
    const Perso* player = persos_.player();
    for (const Projectile& pr : projectiles_) {
      if (!pr.used || pr.owner < 0 || !(pr.armingDelay <= 0.0f)) continue;
      if (isPlayer(persos_.at(pr.owner))) {
        if (closestPlayerProjectile == nullptr || pr.distance < closestPlayerProjectile->distance) closestPlayerProjectile = &pr;
      } else if (player != nullptr) {
        const float dx = pr.position[0] - player->position[0], dy = pr.position[1] - player->position[1], dz = pr.position[2] - player->position[2];
        const float d = dx * dx + dy * dy + dz * dz;
        if (d < nearest) {
          nearest = d;
          closestEnemyProjectile = &pr;
        }
      }
    }
  }
  for (Projectile& pr : projectiles_) {
    if (!pr.used) continue;
    if (!(pr.armingDelay <= 0.0f)) {
      pr.armingDelay = f(static_cast<double>(pr.armingDelay) - step);
      if (pr.armingDelay < 0.0f) pr.nodeFlags &= ~2u;  // `ClearObjectSubtreeInvisible(clone)`: armed, it appears
      if (fx != nullptr) fx->spawnByDescriptor(pr.effect, {pr.position[0], pr.position[1], pr.position[2]}, &pr.rotation, 1);  // spawn effect, silent, every waiting frame
      continue;
    }
    const formats::Vec3 axis = transformVectorByMatrix(-1.0f, 0.0f, 0.0f, pr.rotation);
    const formats::Vec3 previous = pr.position;
    const formats::Vec3 next = {f(static_cast<double>(pr.velocity[0]) * step + previous[0]), f(static_cast<double>(pr.velocity[1]) * step + previous[1]), f(static_cast<double>(pr.velocity[2]) * step + previous[2])};
    float segment[6] = {f(static_cast<double>(previous[0]) - static_cast<double>(axis[0]) * 0.5), f(static_cast<double>(previous[1]) - static_cast<double>(axis[1]) * 0.5), f(static_cast<double>(previous[2]) - static_cast<double>(axis[2]) * 0.5),
                        f(static_cast<double>(next[0]) - static_cast<double>(axis[0]) * -0.5), f(static_cast<double>(next[1]) - static_cast<double>(axis[1]) * -0.5), f(static_cast<double>(next[2]) - static_cast<double>(axis[2]) * -0.5)};
    if (traceRays)
      std::fprintf(stderr, "Shooter: frame %u: PROJ owner %d segment (%.2f %.2f %.2f)->(%.2f %.2f %.2f) damage %d\n", frameTag, pr.owner, segment[0], segment[1], segment[2], segment[3], segment[4], segment[5], pr.damage);
    pr.position = next;
    if (pr.effect != nullptr) {
      // Node scale growth, then the trail: `ceil(2 dt)` emissions, each half a velocity vector further from the start position.
      const std::array<float, 3> half = {f(static_cast<double>(pr.velocity[0]) * 0.5), f(static_cast<double>(pr.velocity[1]) * 0.5), f(static_cast<double>(pr.velocity[2]) * 0.5)};
      if (0.0f < pr.growthTimer) {
        pr.growthTimer = f(static_cast<double>(pr.growthTimer) - step);
        for (size_t k = 0; k < 3; ++k) pr.scale[k] = f(static_cast<double>(pr.effect->scaleRate[k]) * step + pr.scale[k]);
        pr.nodeScale = pr.scale;  // `SetObjectScaleX/Y/Z(clone, …, 4)`
      }
      std::array<float, 3> trail = {previous[0], previous[1], previous[2]};
      float count = 0.0f;
      if (0.0 < static_cast<double>(step) + step) {
        do {
          for (size_t k = 0; k < 3; ++k) trail[k] = f(static_cast<double>(half[k]) + trail[k]);
          if (fx != nullptr) fx->emitTrail(pr.effect, trail, &pr.rotation);
          count = count + 1.0f;
        } while (static_cast<double>(count) < static_cast<double>(step) + step);
      }
    }
    pr.distance = f(static_cast<double>(pr.speed) * step + pr.distance);
    bool destroy = false;
    int victim = -1;
    RayHit hit;
    if (raycastObjects(segment, pr.owner, hit)) {
      int root = hit.node;
      SceneNodeTree& nodes = persos_.entryNodes(hit.entry);
      while (nodes.node(root).parent >= 0) root = nodes.node(root).parent;
      victim = persos_.findByHandle(hit.entry, root);
      if (victim == pr.owner) victim = -1;
    }
    if (projectileHitOverride && pr.owner >= 0) {
      const bool ownerIsPlayer = isPlayer(persos_.at(pr.owner));
      victim = projectileHitOverride(victim, ownerIsPlayer, &pr == (ownerIsPlayer ? closestPlayerProjectile : closestEnemyProjectile));
    }
    if (victim >= 0) {
      // Deviation: the original passes a never-written local (`local_38`, stack garbage) as impact point; the projectile position is used.
      const std::array<float, 3> where = {next[0], next[1], next[2]};
      if (persoAttackSecondStrike(victim, pr.damage, pr, segment) != -1 && fx != nullptr) fx->spawnById(0x5d, where, &pr.rotation, 1);
      checkCombatHitDamages(victim, next);
      if (10 < pr.damage) {
        applyPersoAreaDamage(next, pr.damage, victim, pr.owner);
        checkCombatHitDamages(victim, next);
      }
      if (fx != nullptr) fx->triggerImpact(pr.effect, where, &pr.rotation);
      destroy = true;
    }
    if (!destroy) {
      float from[3] = {segment[0], segment[1], segment[2]};
      float to[3] = {segment[3], segment[4], segment[5]};
      std::array<float, 3> hit = {to[0], to[1], to[2]};
      ObjectRef touched;
      const bool blocked = segmentHit ? segmentHit({from[0], from[1], from[2]}, {to[0], to[1], to[2]}, hit, &touched) : (segmentBlocked && segmentBlocked({from[0], from[1], from[2]}, {to[0], to[1], to[2]}));
      if (blocked) {
        if (astarothImpact_) handleProjectileImpact(touched);  // `(*PTR_DefaultProjectileImpactCallback_004c8444)(hit object)`: `HandleProjectileImpact` during the Astaroth fight
        if (fx != nullptr) fx->triggerImpact(pr.effect, hit, &pr.rotation);
        checkCombatHitDamages(pr.owner, next);
        if (10 < pr.damage) applyPersoAreaDamage(next, pr.damage, -1, pr.owner);
        destroy = true;
      }
    }
    if (Projectile::kMaxDistance < pr.distance || destroy) pr.used = false;
  }
}

}  // namespace omikron::game
