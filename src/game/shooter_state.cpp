#include <cmath>

#include "core/orig_addr.h"
#include "game/shooter.h"

namespace omikron::game {

namespace {

constexpr uint32_t kRandTurnState1 = 0x00425321;
constexpr uint32_t kRandTurnState4 = 0x00425623;
constexpr uint32_t kRandTurnState6A = 0x004257eb;
constexpr uint32_t kRandTurnState6B = 0x004258a4;
constexpr uint32_t kRandTurnState6C = 0x00425959;
// State blocks from the jump table at 0x425133 (bytes 0x426b50, addresses 0x426b0c): 8 at 0x425bee, 9 and 0x1C at
// 0x425e01, 0xC at 0x425ab7, 0xD at 0x425cec.
constexpr uint32_t kRandTurnState8 = 0x00425c5e;
constexpr uint32_t kRandTurnState9 = 0x00425e71;
constexpr uint32_t kRandTurnState12 = 0x00425b7f;
constexpr uint32_t kRandTurnState13 = 0x00425d7b;
constexpr uint32_t kRandTurnState14 = 0x00426073;
constexpr uint32_t kRandTurnState15 = 0x004261f9;

float f(double v) { return static_cast<float>(v); }

}  // namespace

// Ordinary-class enemy routine, called every frame by `DispatchPersoUpdate`. The occupied tile is released first; a
// character walking a path (bit 8) advances on it (`UpdatePersoPathMove`) and does nothing else; a dead one frees its path
// and goes Idle; otherwise the AI state (+0x9C) picks: approach and fire (6), patrol (4 and 5), wait (3), ranged fire
// (8, 0xD), close attack (10, 0xB), layer crossing (1, 2)... The resulting animation (`anim` code) then plays (walk, fire,
// hit), the character moves (`UpdateCharacterMovement`), its heading is normalized and a pending turn animation starts.
// States 1, 2, 4, 5, 7, 9, 0xB, 0xC, 0xD, 0xE, 0xF and 0x1C are ported from the code only, never seen running.
void Shooter::updatePersoCombatState(Perso& p, int slot) {
  ORIG_ADDR(0x00424de0);  // UpdatePersoCombatState
  CombatSlot& c = combat_[static_cast<size_t>(slot)];
  int anim = 0;  // `local_14`
  Vec4 pos = position(slot);
  if ((c.state != 2 || c.health < 0) && c.layer != -1) leaveTile(c);
  if (c.flags & 8) {
    if (updatePersoPathMove(p, c, pos, dt()) != 0) return;
    // The original releases the tile again when the state is not 2 or health is negative.
    if (c.state != 2 || c.health < 0) {
      if (c.layer != -1) {
        nav_.leaveDoorCell(c.layer, c.tileType);
        nav_.setTileType(c.layer, c.tile[0], c.tile[1], c.tileType);
      }
    }
    if (c.health <= 0) {
      addZoneToScene(3, slot);
      return;
    }
    if ((c.flags & 0x8000000) == 0) {
      setMoveAnimation(p, c, c.lastAnimation, 0);
    } else {
      combatAction(slot, c.pendingAction, c.pendingParam);
      c.flags &= 0xf7ffffff;
    }
    if (p.state == PersoState::Shooting) c.target = persos_.activeSceneIndex;
    c.flags &= 0xffffffef;
  }
  if (c.health < 1) {
    if (p.state != PersoState::Shooting) return;
    if (c.state != 2 || c.health < 0) leaveTile(c);
    p.state = PersoState::Idle;
    c.flags &= 0xffffffbf;
    NavMap::clearPointBusy(c.point);
    return;
  }
  const int targetSlot = c.target;
  CombatSlot& target = combat_[static_cast<size_t>(targetSlot)];
  const Vec4 targetPos = position(targetSlot);
  const uint32_t flags0 = c.flags;
  const int state0 = c.state;
  c.flags = flags0 & 0xfffffdff;
  c.turnAnimation = nullptr;
  // Shared state endings.
  const auto animateIfChanged = [&](int param) {
    if (state0 != c.state) anim = updatePersoAnimationState(p, c, param);
  };
  switch (state0) {
    case 1: {
      c.flags = flags0 & 0xfffffdef;
      if (c.layer == target.layer) c.state = 6;
      int code = computePersoApproachAngle(p, c, pos);
      if (code == 1) {
        if (const formats::MptLink* link = c.link) {
          const uint32_t index = static_cast<uint32_t>(nav_.worldPointToTileIndex(link->target, link->to[0], link->to[2]));
          const int oldCol = c.tile[0], oldRow = c.tile[1];
          const int col = static_cast<int>(index & 0xFFFF);
          const int row = static_cast<int>(static_cast<int32_t>(index) >> 16);
          const int type = nav_.tileType(link->target, col, row);
          if (!(type == -128 || type == 0 || type == 2 || type == 3)) {
            p.position[0] = link->from[0];
            p.position[2] = link->from[2];
            persos_.setNodePosition(slot, {link->from[0], pos[1], link->from[2]});
            const float dx = f(static_cast<double>(link->to[0]) - link->from[0]);
            const float dz = f(static_cast<double>(link->to[2]) - link->from[2]);
            const int previousLayer = c.layer;
            c.state = 2;
            p.yaw = f(std::atan2(static_cast<double>(dz), static_cast<double>(dx)) * 57.29577951308232 - -90.0);
            c.remaining = f(std::sqrt(static_cast<double>(dz) * dz + static_cast<double>(dx) * dx));
            nav_.setTileType(previousLayer, oldCol, oldRow, c.tileType);
            c.tileType = static_cast<int8_t>(nav_.tileType(link->target, col, row));
            nav_.setTileType(link->target, col, row, 0x80);
            if (c.tile[0] == col && c.tile[1] == row) {
              c.flags &= 0xfffdffff;
            } else {
              c.tile[1] = row;
              c.flags |= 0x20000;
              c.tile[0] = col;
            }
          }
        }
        code = 0;
      }
      if (code != 0) {
        const bool rotating = code == -0x5a || code == 0x5a || code == 0xb4;
        if (rotating) {
          const size_t before = unsupported_.size();
          (void)before;
          // No turn animation: the heading turns; otherwise the animation starts.
          startTurn(p, c, code, kRandTurnState1);
          if (c.turnAnimation != nullptr && state0 != c.state) anim = updatePersoAnimationState(p, c, 0);
        }
        break;
      }
      if (state0 != c.state) anim = updatePersoAnimationState(p, c, 0);
      break;
    }
    case 2: {
      c.flags = flags0 & 0xfffffdef;
      // Both deltas stay on the x87 stack (0x4253b0: `FLD [ESI+0x38]` / `FSUB [EBP-0x28]`): the position is not rewritten,
      // despite the decompilation (`local_34.flZ = ...`); otherwise `UpdateCharacterMovement` stores the delta in `previous`.
      const double dx = static_cast<double>(c.previous[0]) - pos[0];
      const double dz = static_cast<double>(c.previous[1]) - pos[2];
      const float moved = f(std::sqrt(dz * dz + dx * dx));
      const formats::MptLink* link = c.link;
      if (link == nullptr) break;
      const float lx = f(static_cast<double>(link->to[0]) - link->from[0]);
      const float ly = f(static_cast<double>(link->to[1]) - link->from[1]);
      const float rise = f(static_cast<double>(ly / f(std::sqrt(static_cast<double>(f(static_cast<double>(link->to[2]) - link->from[2])) * f(static_cast<double>(link->to[2]) - link->from[2]) + static_cast<double>(lx) * lx))) * moved);
      persos_.offsetNode(slot, {0, rise, 0});
      pos[1] = f(static_cast<double>(rise) + p.position[1]);
      p.position[1] = pos[1];
      c.floorY = f(static_cast<double>(rise) + c.floorY);
      c.remaining = f(static_cast<double>(c.remaining) - moved);
      if (c.remaining <= 0.0f) {
        const float y = f(static_cast<double>(link->to[1]) - c.height);
        c.state = 6;
        persos_.setNodePosition(slot, {link->to[0], y, link->to[2]});
        p.position[0] = link->to[0];
        p.position[2] = link->to[2];
        pos[1] = y;
        p.position[1] = y;
        c.layer = static_cast<int8_t>(link->target);
        c.floorY = y;
        if ((c.state != 2 || c.health < 0) && c.layer != -1) {
          nav_.leaveDoorCell(c.layer, c.tileType);
          nav_.setTileType(c.layer, c.tile[0], c.tile[1], c.tileType);
        }
      }
      animateIfChanged(0);
      break;
    }
    case 3: {
      const int result = updateCombatAIBehaviour(c, pos, target, targetPos);
      c.flags |= 0x200;
      if (result != 0) {
        if (result & 1) anim = 1;
        steerTowardTarget(p, false);
      }
      animateIfChanged(anim);
      break;
    }
    case 4: {
      if (c.point != nullptr) {
        c.flags = (flags0 & 0xfffffdff) | 0x200;
        int code = computePersoApproachAngle(p, c, pos);
        if (code == 1) {
          code = 0;
          c.cursor = nav_.advancePointCursor(c.point, c.cursor);
          float out[2] = {0, 0};
          const int value = nav_.pointNodeWorldPosition(c.point, c.layer, c.cursor, out);
          c.destination[0] = out[0];
          c.destination[1] = out[1];
          if (value != 0) c.state = 5;
        }
        if (code != 0) startTurn(p, c, code, kRandTurnState4);
      }
      updateCombatAIBehaviour(c, pos, target, targetPos);
      if (state0 == c.state)
        anim = 4;
      else
        anim = updatePersoAnimationState(p, c, 0);
      if (c.state != 4 && c.state != 5) NavMap::clearPointBusy(c.point);
      break;
    }
    case 5: {
      c.flags = (flags0 & 0xfffffdff) | 0x200;
      const float frames = static_cast<float>(c.animation != nullptr ? frameCount(c.animation) : 0);
      if (frames <= f(static_cast<double>(p.anim->time()) + dt())) c.state = 4;
      updateCombatAIBehaviour(c, pos, target, targetPos);
      if (state0 == c.state)
        anim = 4;
      else
        anim = updatePersoAnimationState(p, c, 0);
      if (c.state != 4 && c.state != 5) NavMap::clearPointBusy(c.point);
      break;
    }
    case 6: {
      if ((flags0 & 0x8000) == 0) {
        const int result = updateCombatAIBehaviour(c, pos, target, targetPos);
        const bool unarmed = p.objectRecord < 0 && !hasFireNode(p);
        if (result == 0 || unarmed) {
          if ((c.flags & 0x100) == 0) {
            if (turnPersoTowardTarget(p, c, 1) == 0) {
              const int code = steerTowardTarget(p, true);
              if (code != 0) startTurn(p, c, code, kRandTurnState6A);
            }
          } else {
            c.flags |= 0x200;
            const int code = steerTowardTarget(p, true);
            if (code != 0) startTurn(p, c, code, kRandTurnState6B);
          }
        } else {
          anim = 1;
          const int code = steerTowardTarget(p, true);
          if (code != 0) startTurn(p, c, code, kRandTurnState6C);
        }
        c.timer1 = f(static_cast<double>(c.timer1) - dt());
        if (c.timer1 <= 0.0f) combatAction(slot, 0, 0);
        if (state0 != c.state) anim = updatePersoAnimationState(p, c, anim);
        break;
      }
      if (c.nState == 8) {
        c.flags = flags0 & 0xfffffddf;
      } else if ((flags0 & 0x4000) == 0) {
        combatAction(slot, 0, 0);
      }
      break;
    }
    case 7: {
      const float timer = f(static_cast<double>(c.timer1) - dt());
      c.flags = flags0 & 0xfffffdef;
      c.timer1 = timer;
      if ((timer <= 0.0f || c.layer != target.layer)) {
        combatAction(slot, 0, 0);
        if ((c.flags & 0x4000000) != 0) addZoneToScene(0x13, slot);
      }
      if (turnPersoTowardTarget(p, c, 0) == 0) {
        combatAction(slot, 0, 0);
        if ((c.flags & 0x4000000) != 0) addZoneToScene(0x13, slot);
      }
      break;
    }
    case 8: {
      c.flags = (flags0 & 0xfffffdff) | 0x200;
      if (updateCombatAIBehaviour(c, pos, target, targetPos) != 0) anim = 1;
      const int code = steerTowardTarget(p, true);
      if (code != 0) startTurn(p, c, code, kRandTurnState8);
      if (state0 != c.state) anim = updatePersoAnimationState(p, c, anim);
      break;
    }
    case 9:
    case 0x1c: {
      c.flags = (flags0 & 0xfffffdff) | 0x200;
      if (updateCombatAIBehaviour(c, pos, target, targetPos) != 0) anim = 1;
      const int code = steerTowardTarget(p, true);
      if (code != 0) startTurn(p, c, code, kRandTurnState9);
      animateIfChanged(anim);
      break;
    }
    case 10: {
      c.flags = (flags0 & 0xfffffdff) | 0x200;
      const float frames = static_cast<float>(c.animation != nullptr ? frameCount(c.animation) : 0);
      checkTargetInRange(c, pos, targetPos);
      steerTowardTarget(p, false);
      if (static_cast<double>(dt()) + p.anim->time() < frames) {
        if (p.anim->time() < static_cast<double>(frames) * 0.5 || (c.flags & 4) != 0)
          anim = 2;
        else
          anim = 3;
      } else {
        c.state = 0xb;
      }
      animateIfChanged(anim);
      break;
    }
    case 0xb: {
      c.flags = (flags0 & 0xfffffdff) | 0x200;
      if (updateCombatAIBehaviour(c, pos, target, targetPos) != 0 && 5.0f < p.anim->time()) {
        c.state = 10;
        target.flags &= 0xffffefff;
      }
      steerTowardTarget(p, false);
      if (state0 == c.state)
        anim = 2;
      else
        anim = updatePersoAnimationState(p, c, 0);
      break;
    }
    case 0xc: {
      // Block 0x425ab7, read from the disassembly (the decompilation loses both `__ftol` operands). The tile is computed on
      // the character's layer; target reached (code 1, brought to 0) or tile blocked restart the current action
      // (`PersoCombatAction(slot, +0x90, 0)`); a turn code starts the turn (the U-turn `rand()` value is discarded).
      // Deviation: without a layer the original reads the layer table at index -1; the engine skips the tile test.
      c.flags = flags0 & 0xfffffdef;
      int col = 0, row = 0;
      if (c.layer >= 0) nav_.worldPointToTile(c.layer, pos[0], pos[2], col, row);
      int code = computePersoApproachAngle(p, c, pos);
      if (code == 1) {
        code = 0;
        combatAction(slot, c.nState, 0);
      } else if (c.layer >= 0 && nav_.isTileBlocked(c.layer, col, row) != 0) {
        combatAction(slot, c.nState, 0);
      }
      if (code != 0) startTurn(p, c, code, kRandTurnState12);
      break;
    }
    case 0xd: {
      c.flags = (flags0 & 0xfffffdff) | 0x200;
      if (updateCombatAIBehaviour(c, pos, target, targetPos) != 0) anim = 1;
      const float frames = static_cast<float>(c.animation != nullptr ? frameCount(c.animation) : 0);
      const int code = steerTowardTarget(p, true);
      if (code != 0) startTurn(p, c, code, kRandTurnState13);
      if (static_cast<double>(p.anim->time()) + dt() < frames)
        animateIfChanged(anim);
      else
        anim = updatePersoAnimationState(p, c, anim);
      break;
    }
    case 0xe: {
      int code = computePersoApproachAngle(p, c, pos);
      if (code == 1) {
        code = 0;
        c.state = 4;
        c.point = nullptr;
      }
      if (code != 0) startTurn(p, c, code, kRandTurnState14);
      updateCombatAIBehaviour(c, pos, target, targetPos);
      if (state0 != c.state) anim = updatePersoAnimationState(p, c, 0);
      break;
    }
    case 0xf: {
      anim = 0;
      if ((flags0 & 0x8000) == 0) {
        const bool inRange = checkTargetInRange(c, pos, targetPos);
        uint32_t trace = 0;
        if (c.layer != -1) {
          const int from[2] = {target.tile[0], target.tile[1]};
          const int to[2] = {c.tile[0], c.tile[1]};
          trace = static_cast<uint32_t>(nav_.traceTileLine(c.layer, from, to, true));
        }
        const uint32_t both = trace & (inRange ? 1u : 0u);
        if (((c.flags & 0x20) | both) != 0 && 0 < target.health) {
          c.flags |= 0x20;
          const int code = steerTowardTarget(p, true);
          if (code != 0) startTurn(p, c, code, kRandTurnState15);
          if ((both & (distance_ < c.closeRange ? 1u : 0u)) != 0) anim = 1;
        }
      }
      break;
    }
    default: break;
  }
  // After the `switch`: path walk or movement, heading normalized, animation.
  if (c.flags & 8) {
    updatePersoPathMove(p, c, pos, dt());
  } else {
    updateCharacterMovement(p, c, pos, dt());
    const float yaw = p.yaw;
    const uint32_t flags = c.flags;
    c.flags = flags & 0xffffff7f;
    if (yaw <= 360.0f) {
      if (p.yaw < 0.0f) p.yaw = f(static_cast<double>(p.yaw) - -360.0);
    } else {
      p.yaw = f(static_cast<double>(p.yaw) - 360.0);
    }
    const auto bankFlag = [&] { return c.bank != nullptr && (c.bank->flags & 1) != 0; };
    const auto commitBody = [&] {
      formats::Vec3 out = {0, 0, 0};
      if (c.animation != nullptr && c.animation->hasBank) commitFrame(p, c, p.anim->prevTime(), p.anim->time(), out, nullptr);
    };
    // Shared blocks of cases 1 to 3 when the fire animation is already armed (0x8000) or blending.
    const auto armedBlock = [&](bool shootNow) {
      if (c.nState == 8)
        c.flags = c.flags & 0xffffff5f;
      else if ((c.flags & 0x4000) == 0)
        combatAction(slot, 0, 0);
      (void)shootNow;
    };
    bool end = false;
    bool afterAttack = false;
    switch (anim) {
      case 0:
        if (flags & 2) {
          end = true;
          break;
        }
        if (!bankFlag()) {
          commitBody();
          end = true;
          break;
        }
        if (c.weapon != nullptr && c.shotTimer <= 0.0f) c.shotTimer = c.weapon->delay;
        afterAttack = true;
        break;
      case 1:
        if ((flags & 0x8000) != 0) {
          armedBlock(false);
          if (c.flags & 2) {
            end = true;
            break;
          }
          if (!bankFlag()) {
            commitBody();
            end = true;
            break;
          }
          if (c.weapon != nullptr && c.shotTimer <= 0.0f) c.shotTimer = c.weapon->delay;
          updatePersoAttackAnimation(p, targetSlot, 0, c);
          end = true;
          break;
        }
        if (c.flags & 2) {
          end = true;
          break;
        }
        c.timer = f(static_cast<double>(c.timer) - dt());
        if (!bankFlag()) {
          if (c.timer <= 0.0f) {
            if (c.mode == 0xc) {
              // Class 0xC (`SPV_FNM`, two `Tire` nodes): both fire at the target position (Perso+0xF4), leaving the slot's
              // flags and timer untouched.
              if (targetSlot >= 0 && targetSlot < PersoSystem::kCount) {
                const formats::Vec3 tp = persos_.at(targetSlot).position;
                spawnProjectile(p, 0, tp);
                spawnProjectile(p, 1, tp);
              }
            } else if (addFireProjectile(p)) {
              c.flags |= 0x80;
              c.timer = f(static_cast<double>(c.bank != nullptr ? c.bank->actionDuration : 0));
              ++c.shots;
              if (combatActionState_ == 0) combatActionState_ = 1;
            }
          }
          commitBody();
          end = true;
          break;
        }
        if (c.weapon == nullptr) resolveAnimBank(p, c, slot);
        if (c.weapon != nullptr) {
          if (c.shotTimer <= 0.0f) c.shotTimer = c.weapon->delay;
          const int attack = updatePersoAttackAnimation(p, targetSlot, 1, c);
          if (attack == 2) {
            c.flags |= 0x80;
            ++c.shots;
          }
          end = true;
          break;
        }
        afterAttack = true;
        break;
      case 2:
        if (p.anim->blend().from != nullptr && (flags & 0x80000000) != 0) {
          armedBlock(false);
          if (c.flags & 2) {
            end = true;
            break;
          }
          if (!bankFlag()) {
            commitBody();
            end = true;
            break;
          }
          if (c.weapon != nullptr && c.shotTimer <= 0.0f) c.shotTimer = c.weapon->delay;
          updatePersoAttackAnimation(p, targetSlot, 0, c);
          end = true;
          break;
        }
        if ((flags & 0x8000) != 0) {
          armedBlock(false);
          if (c.flags & 2) {
            end = true;
            break;
          }
          if (!bankFlag()) {
            commitBody();
            end = true;
            break;
          }
          if (c.weapon != nullptr && c.shotTimer <= 0.0f) {
            c.shotTimer = c.weapon->delay;
            updatePersoAttackAnimation(p, targetSlot, 0, c);
            end = true;
            break;
          }
          updatePersoAttackAnimation(p, targetSlot, 0, c);
          end = true;
          break;
        }
        c.timer = f(static_cast<double>(c.timer) - dt());
        if (c.timer <= 0.0f) {
          c.timer = f(static_cast<double>(c.bank != nullptr ? c.bank->actionDuration : 0));
          c.state = 10;
        }
        commitBody();
        end = true;
        break;
      case 3:
        if (p.anim->blend().from != nullptr && (flags & 0x80000000) != 0) {
          armedBlock(false);
          if (c.flags & 2) {
            end = true;
            break;
          }
          if (!bankFlag()) {
            commitBody();
            end = true;
            break;
          }
          if (c.weapon != nullptr && c.shotTimer <= 0.0f) c.shotTimer = c.weapon->delay;
          updatePersoAttackAnimation(p, targetSlot, 0, c);
          end = true;
          break;
        }
        if ((flags & 0x8000) == 0) {
          commitBody();
          if ((c.flags & 4) == 0) {
            const Vec4 mine = position(slot);
            const Vec4 other = position(targetSlot);
            const float ddx = f(static_cast<double>(mine[0]) - other[0]);
            const float ddy = f(static_cast<double>(mine[1]) - other[1]);
            const float ddz = f(static_cast<double>(mine[2]) - other[2]);
            const int range = stat(slot, 0x15, c.action);
            const float reach = static_cast<float>(range * 0x27);
            if (std::sqrt(static_cast<double>(ddz) * ddz + static_cast<double>(ddy) * ddy + static_cast<double>(ddx) * ddx) < reach) {
              c.flags |= 4;
              const int damage = stat(slot, 0x16, c.action);
              ++c.shots;
              const float direction[3] = {f(static_cast<double>(other[0]) - mine[0]), 0.0f, f(static_cast<double>(other[2]) - mine[2])};
              persoMeleeAttack(c.target, damage, direction);
            }
          }
          end = true;
          break;
        }
        armedBlock(false);
        if (c.flags & 2) {
          end = true;
          break;
        }
        if (!bankFlag()) {
          commitBody();
          end = true;
          break;
        }
        if (c.weapon != nullptr && c.shotTimer <= 0.0f) c.shotTimer = c.weapon->delay;
        afterAttack = true;
        break;
      case 4: {
        formats::Vec3 out = {0, 0, 0};
        if (c.animation != nullptr && c.animation->hasBank) commitFrame(p, c, p.anim->prevTime(), p.anim->time(), out, nullptr);
        end = true;
        break;
      }
      default: end = true; break;
    }
    if (!end && afterAttack) updatePersoAttackAnimation(p, targetSlot, 0, c);
  }
  // Counter animation (type 0x23) when stat 0x12 is reached, then the pending turn.
  if ((c.flags & 0x2000000) != 0) {
    const int limit = stat(slot, 0x12);
    if (limit <= static_cast<int>(c.shots) && 0 < limit) {
      c.turnRate = 0;
      c.turnAnimation = randomEntry(c.bank, 0x23);
      c.shots = 0;
    }
  }
  if (c.turnAnimation != nullptr) {
    const float rate = c.turnRate;
    setMoveAnimation(p, c, c.turnAnimation, 2);
    c.flags |= 8;
    c.turnRate = rate;
  }
}

}  // namespace omikron::game
