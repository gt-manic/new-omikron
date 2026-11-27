#include <cmath>
#include <cstdio>

#include "core/orig_addr.h"
#include "game/animation_math.h"
#include "game/effect_system.h"
#include "game/shooter.h"
#include "render/projection.h"

namespace omikron::game {

namespace {

constexpr uint32_t kRandSpreadX = 0x0047c83f;
constexpr uint32_t kRandSpreadY = 0x0047c85f;
constexpr uint32_t kRandSpreadZ = 0x0047c87f;
constexpr uint32_t kRandAimX = 0x0044d49e;  // `AddFireProjectile`
constexpr uint32_t kRandAimY = 0x0044d4c9;
constexpr uint32_t kRandAimZ = 0x0044d4f4;

float f(double v) { return static_cast<float>(v); }

}  // namespace

// An enemy (target != -1) draws two banks per call (types 0x11: rest, 0x12: aim); the player (target -1) uses tables 200
// and 0xCA of its `.CTL` graph, and aims via `RaycastToTarget` or, in aim mode, the view pitch. Aimed nodes take the aim
// bank. Not aiming (mode 0 and no bit 0x40000): aim weight rises 0.1 x dt per frame (up to 1) and the pose uses zero
// angles (the player: its current angles). Otherwise the weight drops 0.2 x dt and `shotTimer` runs; when it equals the
// weapon delay, this is the firing frame: the aim point is the target's torso (with one draw per axis), the aim angles
// (horizontal: heading offset, vertical: elevation) drive the torso, and `AddFireProjectile` fires (the player: pending
// shot, and the aimed enemy may retaliate, `ChooseCloseAttackAnimation`). Returns 1 (aiming), 2 (fires this frame) or 0.
int Shooter::updatePersoAttackAnimation(Perso& p, int targetSlot, int mode, CombatSlot& c) {
  ORIG_ADDR(0x0047c2a0);  // UpdatePersoAttackAnimation
  if (c.weapon == nullptr) return 0;
  const bool player = targetSlot == -1;
  if (!p.anim) return 0;
  AnimationState& a = *p.anim;
  const int slot = persos_.indexOf(p);
  const formats::AnimBank* restBank = nullptr;
  const formats::AnimBank* aimBank = nullptr;
  if (!player) {
    restBank = randomBank(c.bank, 0x11);
    aimBank = randomBank(c.bank, 0x12);
  } else if (p.ctl) {
    // `FindFlaggedTrackValue(FindAnimationById(graph, id))`: bank of the table's start move.
    const auto bankOf = [&](uint32_t id) -> const formats::AnimBank* {
      const formats::CtlTable* table = p.ctl->findTable(id);
      if (table == nullptr) return nullptr;
      const formats::CtlRef start = p.ctl->startMove(static_cast<int>(table - p.ctl->tables.data()));
      if (!start.valid()) return nullptr;
      const int bank = p.ctl->move(start).bank;
      return bank >= 0 ? &p.ctl->banks[static_cast<size_t>(bank)] : nullptr;
    };
    restBank = bankOf(200);
    aimBank = bankOf(0xca);
  }
  if (aimBank != nullptr) a.pose().bindMasked(*aimBank, kAimMaskFor(c), 1);
  const uint32_t before = c.flags;
  c.flags |= 0x80000000;
  AnimationState::AimInput aim;
  aim.rest = restBank;
  formats::Vec3 out = {0, 0, 0};
  // The frame's root displacement: applied to the player (root node, X and Z of its position).
  const auto commit = [&] {
    commitFrame(p, c, a.prevTime(), a.time(), out, &aim);
    if (player) {
      persos_.offsetNode(slot, out);
      p.position[0] = f(static_cast<double>(out[0]) + p.position[0]);
      p.position[2] = f(static_cast<double>(out[2]) + p.position[2]);
    }
  };
  if (mode == 0 && (before & 0x40000) == 0) {
    aim.angleA = player ? attackValue_ : 0.0f;
    aim.angleB = player ? viewCurrent_ : 0.0f;
    c.shotTimer = f(static_cast<double>(c.shotTimer) - dt());
    if (c.shotTimer < 1.0f) c.shotTimer = 1.0f;
    aim.weight = c.aimBlend;
    commit();
    c.aimBlend = f(static_cast<double>(dt()) * f(0.1) + c.aimBlend);
    if (1.0f < c.aimBlend) {
      c.aimBlend = 1.0f;
      c.flags &= 0xfffeffff;
    }
    c.flags &= 0xfff3ffff;
    return 0;
  }
  int state = 1;
  if ((c.flags & 0x80000) == 0) c.flags |= 0xc0000;
  const double step = static_cast<double>(dt()) * f(0.2);
  if ((c.flags & 0x10000) == 0) {
    c.aimBlend = f(static_cast<double>(c.aimBlend) - step);
    if (c.aimBlend < 0.0f) c.aimBlend = 0.0f;
  } else {
    c.aimBlend = f(step + c.aimBlend);
    if (0.0f < c.aimBlend) {
      c.aimBlend = 0.0f;
      c.flags &= 0xfffeffff;
    }
  }
  aim.weight = c.aimBlend;
  if (c.aimBlend == 0.0f) {
    if (c.weapon->delay == c.shotTimer) {
      state = 2;
      c.flags |= 0x10000;
    }
    c.shotTimer = f(static_cast<double>(c.shotTimer) - dt());
    if (c.shotTimer < 0.0f) c.shotTimer = 0.0f;
  }
  int aimed = -1;  // target the player aims at (index), for retaliation
  if (!player) {
    // Target: its model's root node; shooter: its torso.
    const formats::Vec3 tpos = persos_.nodePosition(targetSlot);
    const formats::Vec3 bpos = persos_.partPosition(slot, PartBuste);
    float x, y, z;
    if ((state & 2) != 0) {
      const float quarter = f(static_cast<double>(f(static_cast<double>(persos_.polygonRadius(targetSlot)) * 0.5)) * 0.5);
      const int amplitude = static_cast<int>(static_cast<double>(persos_.polygonRadius(targetSlot)) * 0.5);
      const auto spread = [&](uint32_t caller) { return amplitude != 0 ? random.rand(caller) % amplitude : random.rand(caller); };
      x = f(static_cast<double>(f(static_cast<double>(tpos[0]) - bpos[0])) + quarter);
      x = f(static_cast<double>(x) - spread(kRandSpreadX));
      y = f(static_cast<double>(f(static_cast<double>(tpos[1]) - bpos[1])) + quarter);
      y = f(static_cast<double>(y) - spread(kRandSpreadY));
      z = f(static_cast<double>(f(static_cast<double>(tpos[2]) - bpos[2])) + quarter);
      z = f(static_cast<double>(z) - spread(kRandSpreadZ));
    } else {
      x = f(static_cast<double>(tpos[0]) - bpos[0]);
      y = f(static_cast<double>(tpos[1]) - bpos[1]);
      z = f(static_cast<double>(tpos[2]) - bpos[2]);
    }
    const Mat3 m = composeEulerMatrix(0.0f, f(static_cast<double>(p.yaw) * 0.017453292519943295), 0.0f);
    const formats::Vec3 forward = transformVectorByMatrix(0.0f, 0.0f, -1.0f, m);
    const float sqx = f(static_cast<double>(x) * x);
    const float sqz = f(static_cast<double>(z) * z);
    const float distance = f(std::sqrt(static_cast<double>(y) * y + sqz + sqx));
    const float cosine = f((static_cast<double>(forward[2]) * z + static_cast<double>(forward[0]) * x) / std::sqrt(static_cast<double>(sqz) + sqx));
    const double side = static_cast<double>(forward[0]) * z - static_cast<double>(forward[2]) * x;
    aim.angleA = f(side <= 0.0 ? std::acos(static_cast<double>(cosine)) : -std::acos(static_cast<double>(cosine)));
    aim.angleB = f(-std::atan2(static_cast<double>(y), static_cast<double>(distance) + distance));
  } else {
    // Player: left shoulder and head nodes lose their external matrix. Outside aim mode the target is the best placed
    // character in the firing cone (previous frame's first), else the last aim stays (no target: angles back to zero);
    // in aim mode only the target index is updated and the view keeps the controller pitch.
    persos_.clearPartMatrix(slot, PartEpauleg);
    persos_.clearPartMatrix(slot, PartTete);
    AttackRay ray;
    calculateAttackRay(slot, p, ray);
    const bool targetMode = targetModeOverride_ != 0 || (updater_.controller.flags & PlayerController::kAim) != 0;
    int best = -1;
    bool seen = false;
    if (!targetMode) {
      if (aimedTarget_ != -1 && raycastToTarget(p, aimedTarget_, ray)) best = aimedTarget_;
      if (best == -1) {
        for (int i = 0; i < PersoSystem::kCount; ++i) {
          if (raycastToTarget(p, i, ray)) {
            best = i;
            aimedTarget_ = i;
          }
        }
        if (best == -1) {
          updater_.controller.viewAngleTarget = 0.0f;
          aimTarget_ = 0.0f;
          seen = true;
        }
      }
      if (!seen) {
        aimTarget_ = 0.0f;
        updater_.controller.viewAngleTarget = f(-std::atan2(static_cast<double>(ray.dy), static_cast<double>(ray.distance)));
      }
    } else {
      for (int i = 0; i < PersoSystem::kCount; ++i) {
        if (raycastToTarget(p, i, ray)) {
          best = i;
          aimedTarget_ = i;
        }
      }
    }
    aimed = best;
    lastAimed_ = best;
    // Current angles approach the aimed ones by 0.5236 rad per frame.
    const double rate = static_cast<double>(dt()) * f(0.5235988);
    const auto approach = [&](float& value, float target) {
      if (value < target) {
        value = f(rate + value);
        if (target < value) value = target;
      } else if (value > target) {
        value = f(static_cast<double>(value) - rate);
        if (value < target) value = target;
      }
    };
    approach(attackValue_, aimTarget_);
    approach(viewCurrent_, updater_.controller.viewAngleTarget);
    aim.angleA = attackValue_;
    aim.angleB = viewCurrent_;
  }
  commit();
  if (state == 2) {
    c.flags &= 0xfffbffff;
    if (player)
      updater_.globals.pendingFireProjectile = true;
    else
      addFireProjectile(p);
    if (player) chooseCloseAttackAnimation(aimed, slot);
  }
  return state;
}

// The weapon's "tir" node is linked to the hand; its world position is the muzzle. The profile's ammo (word 4: stat 0x23
// index plus one) drops by one; the projectile spawns at the muzzle, aimed at the player with one draw per axis (a third
// of the player's bounding sphere spread, `(A - r x A x 0.02) x -0.3333`), then `LaunchProjectile`; enemies near the
// muzzle react (`CheckCombatHitDamages`) and the "tir" node is detached. Model "Tire" nodes: `addFireNodeProjectiles`.
bool Shooter::addFireProjectile(Perso& p) {
  ORIG_ADDR(0x0044d110);  // AddFireProjectile
  const int shooter = persos_.indexOf(p);
  if (!objects_.hasMuzzle(p)) return addFireNodeProjectiles(p);  // no held object, or one without a "tir" node (`pObjectRecord+0xC` null)
  int index = -1;
  for (int i = 0; i < Projectile::kCount; ++i) {
    if (!projectiles_[static_cast<size_t>(i)].used) {
      index = i;
      break;
    }
  }
  if (index < 0) return false;
  const bool player = isPlayer(p);
  float speed = 0.0f;
  int32_t damage = 0;
  if (allocated_ && combat_[static_cast<size_t>(shooter)].weapon != nullptr) {
    const WeaponProfile* w = combat_[static_cast<size_t>(shooter)].weapon;
    speed = w->speed;
    damage = w->damage;
    if (w->ammoStat != 0) {
      int32_t ammo = stat(shooter, 0x23, w->ammoStat - 1);
      if (ammo < 1 && player) {
        // Out of ammo: the player takes the next inventory weapon (`SpawnScenarioObject`), whose profile gives the next ammo.
        const int record = spawnScenarioObject(p);
        if (record != -1) {
          objects_.attach(p, record);
          resolveAnimBank(p, combat_[static_cast<size_t>(shooter)], shooter);
          w = combat_[static_cast<size_t>(shooter)].weapon;
          if (w != nullptr && w->ammoStat != 0) ammo = stat(shooter, 0x23, w->ammoStat - 1);
        }
      }
      if (w != nullptr && w->ammoStat != 0) {
        if (player && hudAmmo) hudAmmo(ammo - 1);  // `g_nHudAmmoCount`, before the `SetCharacterStat` mirror rewrites it (weapon 6)
        const uint32_t packed = (static_cast<uint32_t>(static_cast<uint16_t>(static_cast<uint16_t>(w->ammoStat) - 1)) << 16 | (static_cast<uint32_t>(ammo) & 0xffff)) - 1;
        characters_.setCharacterStat(shooter, 0x23, static_cast<int32_t>(packed));
      } else if (player && hudAmmo) {
        hudAmmo(-1);
      }
      if (player && weaponChanged) weaponChanged();  // `DAT_0090e104 = 1`: on-screen weapon model reloads every shot
    }
  }
  persos_.syncPose(p);
  formats::Vec3 muzzle = {0, 0, 0};
  if (!objects_.linkMuzzle(p, muzzle)) return false;
  Projectile& pr = projectiles_[static_cast<size_t>(index)];
  pr.speed = speed;
  pr.damage = damage;
  if (player && segmentBlocked) {
    // Obstacle between shoulder and muzzle: the shot is absorbed (no projectile); the original still applies the hit to the
    // player (`PersoAttackSecondStrike` on its own slot).
    const formats::Vec3 shoulder = persos_.partPosition(shooter, PartEpauleg);
    std::array<float, 3> hit = {muzzle[0], muzzle[1], muzzle[2]};
    const bool blocked = segmentHit ? segmentHit({shoulder[0], shoulder[1], shoulder[2]}, {muzzle[0], muzzle[1], muzzle[2]}, hit, nullptr) : segmentBlocked({shoulder[0], shoulder[1], shoulder[2]}, {muzzle[0], muzzle[1], muzzle[2]});
    if (blocked) {
      if (fx != nullptr) fx->triggerImpact(findEffectDescriptor(objects_.heldName(p)), hit, nullptr);  // `TriggerProjectileImpactEffect`
      const float origin[3] = {shoulder[0], shoulder[1], shoulder[2]};
      persoAttackSecondStrike(shooter, damage, pr, origin);
      objects_.unlinkMuzzle(p);
      return true;
    }
  }
  pr.used = true;
  pr.owner = shooter;
  pr.effect = findEffectDescriptor(objects_.heldName(p));
  pr.position = muzzle;
  if (const auto [tree, node] = objects_.muzzleNode(p); tree != nullptr) cloneNode(pr, *tree, node, p.homeEntry, false);  // clone of the weapon's "tir" node
  float yaw, pitch;
  if (player) {
    // Camera direction: player heading (plus 90 degrees) and view pitch.
    pitch = f(-static_cast<double>(updater_.controller.pitchDegrees) * 0.017453292519943295);
    yaw = f((static_cast<double>(p.yaw) - -90.0) * 0.017453292519943295);
  } else {
    const Perso& target = persos_.at(persos_.activeSceneIndex);
    float dx = f(static_cast<double>(target.position[0]) - muzzle[0]);
    float dy = f(static_cast<double>(target.position[1]) - muzzle[1]);
    float dz = f(static_cast<double>(target.position[2]) - muzzle[2]);
    const float radius = persos_.polygonRadius(persos_.activeSceneIndex);
    const auto spread = [&](uint32_t caller, float v) {
      const int r = random.rand(caller) % 100;
      return f(static_cast<double>(v) - (static_cast<double>(radius) - static_cast<double>(r) * radius * f(0.02)) * f(-0.33333334));
    };
    dx = spread(kRandAimX, dx);
    dy = spread(kRandAimY, dy);
    dz = spread(kRandAimZ, dz);
    const double length = std::sqrt(static_cast<double>(dz) * dz + static_cast<double>(dy) * dy + static_cast<double>(dx) * dx);
    pitch = f(std::asin(static_cast<double>(dy) / length));
    yaw = f((std::atan2(static_cast<double>(dz), static_cast<double>(dx)) * 57.29577951308232 + 90.0 + 90.0) * 0.017453292519943295);
  }
  const Mat3 matrix = composeEulerMatrix(0.0f, yaw, pitch);
  launchProjectile(pr, matrix, {-1.0f, 0.0f, 0.0f});
  if (traceRays && player) {
    const int target = lastAimed_;
    double bearing = 0.0, distance = 0.0;
    if (target >= 0) {
      const formats::Vec3 tp = persos_.nodePosition(target);
      bearing = std::atan2(static_cast<double>(tp[2]) - muzzle[2], static_cast<double>(tp[0]) - muzzle[0]) * 57.29577951308232;
      distance = std::hypot(static_cast<double>(tp[2]) - muzzle[2], static_cast<double>(tp[0]) - muzzle[0]);
    }
    const double heading = std::atan2(static_cast<double>(pr.velocity[2]), static_cast<double>(pr.velocity[0])) * 57.29577951308232;
    std::fprintf(stderr, "Shooter: frame %u: player fires, aimed target %d, projectile heading %.2f, target bearing %.2f (distance %.1f), muzzle (%.2f %.2f %.2f)\n", frameTag, target, heading, bearing, distance, muzzle[0], muzzle[1], muzzle[2]);
  }
  checkCombatHitDamages(shooter, muzzle);
  objects_.unlinkMuzzle(p);
  return true;
}

// The cloned node is detached, linked to the control scene and marked (`ApplyObjectRenderFlags(1, 4)`), distance reset,
// matrix copied into the node (`SetObjectRotationMatrix`); velocity is `direction` rotated by that matrix
// (`TransformVectorByMatrix`) times the slot speed. With a descriptor: growth duration, scale 1, arming delay and the
// effect spawned at the node. The clone is drawn by `ProjectileNodes`.
void Shooter::launchProjectile(Projectile& pr, const Mat3& rotation, const formats::Vec3& direction) {
  ORIG_ADDR(0x0044d7f0);  // LaunchProjectile
  pr.nodeFlags |= 0x80;  // `ApplyObjectRenderFlags(clone, 1, 4)`
  pr.distance = 0.0f;
  pr.rotation = rotation;
  const formats::Vec3 v = transformVectorByMatrix(direction[0], direction[1], direction[2], rotation);
  pr.velocity = {f(static_cast<double>(pr.speed) * v[0]), f(static_cast<double>(v[1]) * pr.speed), f(static_cast<double>(v[2]) * pr.speed)};
  if (pr.effect != nullptr) {
    pr.growthTimer = pr.effect->growthDuration;
    pr.scale = {1.0f, 1.0f, 1.0f};
    pr.armingDelay = pr.effect->armingDelay;
    if (fx != nullptr) fx->spawnByDescriptor(pr.effect, {pr.position[0], pr.position[1], pr.position[2]}, &pr.rotation, 0);  // `SpawnEffectByDescriptorPointer(descriptor, node+0x2C, node+0x38, 0)`
  }
  // The player's projectile stays invisible while arming (`SetObjectSubtreeInvisible`; the following `FUN_0047cf60` is
  // empty). The delay read is the slot's, refreshed only with a descriptor.
  if (pr.owner >= 0 && isPlayer(persos_.at(pr.owner)) && 0.0f < pr.armingDelay) pr.nodeFlags |= 2u;
}

// Flags 0x14: the node alone, its arrays copied (`DuplicateObjectNode`). The clone keeps its source's flags and scale; a
// "Tire" node is made visible (`ClearObjectSubtreeInvisible`) and loses bit 0x8. `ApplyObjectRenderFlags` (0x437220)
// flag 1 is node bit 0x80.
void Shooter::cloneNode(Projectile& pr, const SceneNodeTree& nodes, int node, int entry, bool revealed) {
  ORIG_ADDR(0x00437850);  // CloneObjectNode
  pr.model.reset();
  pr.modelNode = -1;
  pr.entry = entry;
  if (node < 0 || static_cast<size_t>(node) >= nodes.size()) return;
  const SceneNode& n = nodes.node(node);
  if (n.home < 0 || static_cast<size_t>(n.home) >= nodes.sceneCount() || nodes.sceneModel(n.home) == nullptr) return;
  pr.model = nodes.sceneModelShared(n.home);
  pr.modelNode = node - nodes.sceneBase(n.home);
  pr.nodeFlags = revealed ? (n.flags & ~(2u | 8u)) : n.flags;
  pr.nodeScale = {n.scale[0], n.scale[1], n.scale[2]};
}

// Model-node branch of `AddFireProjectile` (0x44d5f5 to 0x44d7d5; Mecaflics, class 5). For each "Tire" node
// (`Perso+0x54[i]`, up to the first null) whose cooldown (`Perso+0x94[i]`) has elapsed and whose ammo (stat 0x23, index
// i) is positive: ammo drops by one, but `SetCharacterStat(0x23)` takes the index from the value's high word, zero here,
// so slot 0's reserve gets `ammo[i] - 1`. The profile (stat 0x22) is ALWAYS slot 0's (speed x 3.9, damage, delay).
// Without a free projectile slot the function stops (returns false, ammo spent). The node cooldown gets the delay; the
// model kinematics are redone only for node 0; the projectile spawns at the node's world position, the effect is the
// PARENT node's name, `LaunchProjectile` gets the node's world matrix (+0x5C) and the firing direction stored at load
// (`Perso+0x64 + 12 x i`); enemies near the muzzle react (`CheckCombatHitDamages`).
bool Shooter::addFireNodeProjectiles(Perso& p) {
  ORIG_ADDR(0x0044d110);  // AddFireProjectile
  const int shooter = persos_.indexOf(p);
  for (int i = 0; i < 4; ++i) {
    if (p.fireNodes[static_cast<size_t>(i)] < 0) break;
    if (p.fireCooldowns[static_cast<size_t>(i)] > 0.0f) continue;
    const int ammo = stat(shooter, 0x23, i);
    if (ammo <= 0) continue;
    if (const Status st = characters_.setCharacterStat(shooter, 0x23, ammo - 1)) fail("Shooter: AddFireProjectile: " + st->message);
    const auto profile = characters_.fireProfile(shooter, 0);
    if (!profile.ok()) {
      fail("Shooter: AddFireProjectile: " + profile.error());
      return false;
    }
    int index = -1;
    for (int k = 0; k < Projectile::kCount; ++k) {
      if (!projectiles_[static_cast<size_t>(k)].used) {
        index = k;
        break;
      }
    }
    if (index < 0) return false;
    p.fireCooldowns[static_cast<size_t>(i)] = static_cast<float>(profile.value().delay);
    Projectile& pr = projectiles_[static_cast<size_t>(index)];
    pr.speed = f(static_cast<double>(profile.value().speed) * static_cast<double>(3.9f));  // FILD, FMUL float [0x004bc4f8]
    pr.damage = profile.value().damage;
    PersoSystem::FirePose pose;
    if (!persos_.firePose(shooter, i, i == 0, pose)) return false;
    pr.used = true;
    pr.owner = shooter;
    pr.effect = findEffectDescriptor(pose.parentName);
    pr.position = pose.position;
    cloneNode(pr, persos_.entryNodes(p.homeEntry), p.fireNodes[static_cast<size_t>(i)], p.homeEntry, true);
    launchProjectile(pr, pose.rotation, p.fireDirections[static_cast<size_t>(i)]);
    checkCombatHitDamages(shooter, pose.position);
  }
  return true;
}

// Used by class 0xC `SPV_FNM`, class 10, Astaroth. "Tire" node `node` must exist with its cooldown elapsed; ammo (stat
// 0x23, index `node`) must be POSITIVE OR ZERO (`JGE`: at 0 a last shot goes). It drops by one, written as in
// `AddFireProjectile` without index in the high word (slot 0's reserve).
// Deviation: at 0 the value -1 gives index 0xFFFF and the original writes outside the record; the engine logs it.
// The profile is the node's (stat 0x22, index `node`): the cooldown gets the delay BEFORE a free slot is searched, speed
// is `speed x 39 / 10` in integer division; the model kinematics are redone; the projectile spawns at the node's world
// position, the effect is the parent node's name, the direction is the normalized vector to `target`, the matrix
// `TransposeMatrix3x3(BuildFacingMatrix(direction))`, the velocity `speed x direction` (no `LaunchProjectile` nor
// `CheckCombatHitDamages`).
bool Shooter::spawnProjectile(Perso& p, int node, const formats::Vec3& target) {
  ORIG_ADDR(0x0044cdf0);  // SpawnProjectile
  if (node < 0 || node >= 4 || p.fireNodes[static_cast<size_t>(node)] < 0) return false;
  if (p.fireCooldowns[static_cast<size_t>(node)] > 0.0f) return false;
  const int shooter = persos_.indexOf(p);
  const int ammo = stat(shooter, 0x23, node);
  if (ammo < 0) return false;
  if (const Status st = characters_.setCharacterStat(shooter, 0x23, ammo - 1)) fail("Shooter: SpawnProjectile: " + st->message);
  const auto profile = characters_.fireProfile(shooter, node);
  if (!profile.ok()) {
    fail("Shooter: SpawnProjectile: " + profile.error());
    return false;
  }
  p.fireCooldowns[static_cast<size_t>(node)] = static_cast<float>(profile.value().delay);
  PersoSystem::FirePose pose;
  if (!persos_.firePose(shooter, node, true, pose)) return false;
  int index = -1;
  for (int k = 0; k < Projectile::kCount; ++k) {
    if (!projectiles_[static_cast<size_t>(k)].used) {
      index = k;
      break;
    }
  }
  if (index < 0) return false;
  Projectile& pr = projectiles_[static_cast<size_t>(index)];
  pr.used = true;
  pr.owner = shooter;
  pr.effect = findEffectDescriptor(pose.parentName);
  cloneNode(pr, persos_.entryNodes(p.homeEntry), p.fireNodes[static_cast<size_t>(node)], p.homeEntry, true);
  pr.nodeFlags |= 0x80;  // `ApplyObjectRenderFlags(clone, 1, 4)` (no `LaunchProjectile`)
  pr.speed = static_cast<float>(static_cast<int32_t>(profile.value().speed) * 39 / 10);
  pr.damage = profile.value().damage;
  pr.position = pose.position;
  pr.distance = 0.0f;
  float dx = f(static_cast<double>(target[0]) - pose.position[0]);
  float dy = f(static_cast<double>(target[1]) - pose.position[1]);
  float dz = f(static_cast<double>(target[2]) - pose.position[2]);
  const float length = f(std::sqrt(static_cast<double>(dx) * dx + static_cast<double>(dy) * dy + static_cast<double>(dz) * dz));
  dx = f(static_cast<double>(dx) / length);
  dy = f(static_cast<double>(dy) / length);
  dz = f(static_cast<double>(dz) / length);
  const Mat3 facing = render::buildDirectionMatrix(-dx, -dy, -dz, 0.0f);  // `BuildFacingMatrix` (0x442690)
  pr.rotation = {facing[0], facing[3], facing[6], facing[1], facing[4], facing[7], facing[2], facing[5], facing[8]};  // `TransposeMatrix3x3` (0x4423c0)
  pr.velocity = {f(static_cast<double>(pr.speed) * dx), f(static_cast<double>(pr.speed) * dy), f(static_cast<double>(pr.speed) * dz)};
  if (pr.effect != nullptr) {
    pr.growthTimer = pr.effect->growthDuration;
    pr.scale = {1.0f, 1.0f, 1.0f};
    pr.armingDelay = pr.effect->armingDelay;
    if (fx != nullptr) fx->spawnByDescriptor(pr.effect, {pr.position[0], pr.position[1], pr.position[2]}, &pr.rotation, 0);
  }
  return true;
}

}  // namespace omikron::game
