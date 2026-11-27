#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "core/orig_addr.h"
#include "game/shooter.h"

namespace omikron::game {

namespace {

using formats::Vec3;

constexpr uint32_t kRandBankValue = 0x004345bf;  // `PickRandomEntryValueByType`

float f(double v) { return static_cast<float>(v); }

}  // namespace

// Id 0 means no animation.
const formats::AniAnimation* Shooter::entryById(const formats::AniClass* bank, uint32_t id) const {
  ORIG_ADDR(0x00434630);  // GetPersoEntryById
  if (bank == nullptr || id == 0) return nullptr;
  return bank->findById(id);
}

// `rand() % count` is drawn only if an entry of the kind exists; the result is the animation's bank (entry word +8).
const formats::AnimBank* Shooter::randomBank(const formats::AniClass* bank, uint32_t kind) {
  ORIG_ADDR(0x00434590);  // PickRandomEntryValueByType
  if (bank == nullptr) return nullptr;
  const std::vector<const formats::AniAnimation*> entries = bank->findByKind(kind);
  if (entries.empty()) return nullptr;
  const formats::AniAnimation* chosen = entries[static_cast<size_t>(random.rand(kRandBankValue)) % entries.size()];
  return chosen->hasBank ? &chosen->bank : nullptr;
}

// Without flag 1: the animation bank applies to all nodes (no blend, the current bank is cleared first), time 1.0. With flag 1
// (aiming): body nodes take the bank, aimed nodes a random aim bank (kind 0x12); the pose is committed with zero aim angles and
// the rest bank drawn a second time. The root node is put back at the layer floor height plus the first frame's vertical
// displacement, except during a blend.
void Shooter::setMoveAnimation(Perso& p, CombatSlot& c, const formats::AniAnimation* animation, int flags) {
  ORIG_ADDR(0x00421a20);  // SetPersoMoveAnimation
  if (flags & 2) c.lastAnimation = c.animation;
  if (c.flags & 0x20000000)
    c.flags |= 0x10000000;
  else
    c.flags &= 0xefffffff;
  c.turnRate = 0;
  c.animation = animation;
  if (!p.anim) return;
  AnimationState& a = *p.anim;
  Vec3 out = {0, 0, 0};
  if ((flags & 1) == 0) {
    if (animation == nullptr || !animation->hasBank) return;
    a.setBankField(nullptr);
    c.flags &= 0x7fffffff;
    out = a.play(animation->bank);
    c.flags &= 0xdfffffff;
  } else {
    if (animation == nullptr || !animation->hasBank) return;
    a.bindMasked(animation->bank, 0, dt());
    c.flags |= 0x80000000;
    a.setPrevTime(0.0f);
    a.setTime(1.0f);
    const formats::AnimBank* aimBank = randomBank(c.bank, 0x12);
    if (aimBank != nullptr) {
      a.bindMasked(*aimBank, 1, dt());
      c.flags |= 0x80000000;
    }
    const formats::AnimBank* rest = randomBank(c.bank, 0x12);
    if (rest != nullptr) {
      AnimationState::AimInput aim;
      aim.rest = rest;
      a.commitAimed(a.prevTime(), a.time(), aim, out);
      c.flags |= 0x20000000;
    }
  }
  if (!a.blend().from) persos_.setNodePosition(persos_.indexOf(p), {p.position[0], f(static_cast<double>(c.floorY) + out[1]), p.position[2]});
}

void Shooter::commitFrame(Perso& p, CombatSlot&, float prev, float cur, Vec3& out, const AnimationState::AimInput* aim) {
  if (!p.anim) return;
  if (aim != nullptr)
    p.anim->commitAimed(prev, cur, *aim, out);
  else
    p.anim->commit(prev, cur, out);
}

void Shooter::enterTile(Perso& p, CombatSlot& c) {
  if (c.state == 2 || c.layer == -1) return;
  const int type = nav_.tileType(c.layer, c.tile[0], c.tile[1]);
  c.flags = nav_.enterDoorCell(c.layer, type, c.flags);
  if (type == 1) {
    c.tilePosition[0] = p.position[0];
    c.tilePosition[1] = p.position[2];
  }
  c.tileType = static_cast<int8_t>(type);
  nav_.setTileType(c.layer, c.tile[0], c.tile[1], 0x80);
}

void Shooter::leaveTile(CombatSlot& c) {
  if ((c.state == 2 && c.health >= 0) || c.layer == -1) return;
  nav_.leaveDoorCell(c.layer, c.tileType);
  nav_.setTileType(c.layer, c.tile[0], c.tile[1], c.tileType);
}

// The character occupies its tile (type 0x80) after noting its type.
void Shooter::updateCharacterFrame(Perso& p, CombatSlot& c) {
  ORIG_ADDR(0x00420b80);  // UpdateCharacterFrame
  enterTile(p, c);
}

// `path` = (x, z, dx, dz); each step adds (dx, dz) and tests the tile reached: off the map -1; a tile of type 0x80 (occupied),
// 0, 2 or 3 stops (the center of the character's CURRENT tile goes to `lastPathTile`, the result is type + 1). Otherwise the
// character takes the last step's tile (bit 0x20000: it changed) and its center is stored.
int Shooter::moveCharacterAlongPath(CombatSlot& c, const float path[4], int count) {
  ORIG_ADDR(0x00421140);  // MoveCharacterAlongPath
  if (c.state == 2) return 0;
  float x = path[0], z = path[1];
  int lastCol = 0, lastRow = 0;
  for (int i = 0; i < count; ++i) {
    x = f(static_cast<double>(x) + path[2]);
    z = f(static_cast<double>(z) + path[3]);
    const int tile = nav_.mapPointToTile(c.layer, x, z);
    lastCol = tile & 0xFFFF;
    lastRow = tile >> 16;
    if (tile == -1) return -1;
    const int type = nav_.tileType(c.layer, lastCol, lastRow);
    if (type == -128 || type == 0 || type == 2 || type == 3) {
      float center[2];
      nav_.tileCenter(c.layer, c.tile[0], c.tile[1], center);
      nav_.lastPathTile[0] = center[0];
      nav_.lastPathTile[1] = center[1];
      return type + 1;
    }
  }
  if (c.tile[0] == lastCol && c.tile[1] == lastRow) {
    c.flags &= 0xfffdffff;
  } else {
    c.tile[0] = lastCol;
    c.tile[1] = lastRow;
    c.flags |= 0x20000;
  }
  float center[2];
  nav_.tileCenter(c.layer, lastCol, lastRow, center);
  nav_.lastPathTile[0] = center[0];
  nav_.lastPathTile[1] = center[1];
  return 0;
}

// Advances the animation by `step`, turns the yaw by `turnRate x step` (wrapped to [0, 360]). Without a blend, a finished
// animation clears bit 8 and returns 0; otherwise the interval's root displacement is checked against the map
// (`MoveCharacterAlongPath`): free, it moves the character; blocked, only the vertical part applies. With a blend: tracks reset,
// blend ended, time 1.0.
int Shooter::updatePersoPathMove(Perso& p, CombatSlot& c, Vec4& pos, float step) {
  ORIG_ADDR(0x00421770);  // UpdatePersoPathMove
  if (!p.anim || c.animation == nullptr || !c.animation->hasBank) return 0;
  AnimationState& a = *p.anim;
  const int slot = persos_.indexOf(p);
  const formats::AnimBank& bank = c.animation->bank;
  a.setPrevTime(a.time());
  a.setTime(f(static_cast<double>(step) + a.time()));
  const uint32_t frames = bank.frameCount;
  float yaw = f(static_cast<double>(c.turnRate) * step + p.yaw);
  p.yaw = yaw;
  if (yaw < 0.0f) p.yaw = f(static_cast<double>(yaw) - -360.0);
  if (360.0f < p.yaw) p.yaw = f(static_cast<double>(p.yaw) - 360.0);
  if (a.blend().from == nullptr) {
    if (static_cast<float>(frames) <= a.time()) {
      c.flags &= 0xfffffff7;
      return 0;
    }
    Vec3 out = {0, 0, 0};
    commitFrame(p, c, a.prevTime(), a.time(), out, nullptr);
    const float path[4] = {pos[0], pos[2], out[0], out[2]};
    if (moveCharacterAlongPath(c, path, 1) == 0) {
      persos_.offsetNode(slot, {out[0], out[1], out[2]});
      p.position[0] = f(static_cast<double>(out[0]) + p.position[0]);
      p.position[2] = f(static_cast<double>(out[2]) + p.position[2]);
    } else {
      persos_.offsetNode(slot, {0, out[1], 0});
    }
    enterTile(p, c);
    return 1;
  }
  a.bindAnimation(bank, dt());
  c.flags &= 0x7fffffff;
  a.endBlend();
  a.setPrevTime(0.0f);
  a.setTime(1.0f);
  Vec3 out = {0, 0, 0};
  commitFrame(p, c, 0.0f, 1.0f, out, nullptr);
  persos_.setNodePosition(slot, {p.position[0], f(static_cast<double>(c.floorY) + out[1]), p.position[2]});
  return 1;
}

// A frozen character (bit 2) does not move; in an unopened door tile (bit 0x400) it only keeps its tile. Otherwise animation time
// advances by `step` (a finished animation restarts from 1.0 at the position), `previous` keeps the position and the root
// displacement is checked against the map: free, it applies; blocked, the character slides along z (yaw 0 or 180), then along x
// (yaw 270 or 90), and finally turns around if everything is blocked.
void Shooter::updateCharacterMovement(Perso& p, CombatSlot& c, Vec4& pos, float step) {
  ORIG_ADDR(0x00421370);  // UpdateCharacterMovement
  if (c.flags & 2) return;
  if (!p.anim || c.animation == nullptr || !c.animation->hasBank) return;
  AnimationState& a = *p.anim;
  const int slot = persos_.indexOf(p);
  const float frames = static_cast<float>(c.animation->bank.frameCount);
  float dz = 0.0f;
  a.setPrevTime(a.time());
  if (c.flags & 0x400) {
    if (c.state == 2) return;
    if (c.layer == -1) return;
    enterTile(p, c);
    return;
  }
  const float time = f(static_cast<double>(step) + a.time());
  a.setTime(time);
  if (frames <= time && a.blend().from == nullptr) {
    a.setPrevTime(0.0f);
    a.setTime(f(static_cast<double>(step) - -1.0));
    persos_.setNodePosition(slot, {pos[0], c.floorY, pos[2]});
  }
  if (c.state != 0xd) c.flags &= 0xfffffeff;
  c.previous[0] = pos[0];
  c.previous[1] = pos[2];
  Vec3 out = {0, 0, 0};
  a.trackDisplacement(out);
  float dx = out[0], dy = out[1];
  dz = out[2];
  float moveX, moveZ;
  if (dx == 0.0f && dz == 0.0f) {
    if (a.blend().from == nullptr) {
      updateCharacterFrame(p, c);
      return;
    }
    moveX = 0.0f;
    moveZ = 0.0f;
  } else {
    float path[4] = {pos[0], pos[2], dx, dz};
    if (moveCharacterAlongPath(c, path, 2) == 0) {
      p.position[0] = f(static_cast<double>(dx) + p.position[0]);
      p.position[2] = f(static_cast<double>(dz) + p.position[2]);
      moveX = dx;
      moveZ = dz;
    } else {
      float length = f(std::sqrt(static_cast<double>(dz) * dz + static_cast<double>(dy) * dy + static_cast<double>(dx) * dx));
      if (dz <= 0.0f) {
        length = -length;
        if ((c.flags & 0x200) == 0) p.yaw = 0.0f;
      } else if ((c.flags & 0x200) == 0) {
        p.yaw = 180.0f;
      }
      path[0] = pos[0];
      path[1] = pos[2];
      path[2] = 0.0f;
      path[3] = length;
      if (moveCharacterAlongPath(c, path, 2) == 0) {
        float slide = 0.0f;
        if ((c.flags & 0x200) == 0) {
          slide = f(static_cast<double>(nav_.lastPathTile[0]) - p.position[0]);
          p.position[0] = nav_.lastPathTile[0];
        }
        p.position[2] = f(static_cast<double>(dz) + p.position[2]);
        moveX = slide;
        moveZ = dz;
      } else {
        length = f(std::sqrt(static_cast<double>(dz) * dz + static_cast<double>(dy) * dy + static_cast<double>(dx) * dx));
        if (dx <= 0.0f) {
          length = -length;
          if ((c.flags & 0x200) == 0) p.yaw = 270.0f;
        } else if ((c.flags & 0x200) == 0) {
          p.yaw = 90.0f;
        }
        c.flags |= 0x100;
        path[0] = pos[0];
        path[1] = pos[2];
        path[2] = length;
        path[3] = 0.0f;
        if (moveCharacterAlongPath(c, path, 2) == 0) {
          float slide = 0.0f;
          if ((c.flags & 0x200) == 0) {
            slide = f(static_cast<double>(nav_.lastPathTile[1]) - p.position[2]);
            p.position[2] = nav_.lastPathTile[1];
          }
          p.position[0] = f(static_cast<double>(dx) + p.position[0]);
          moveX = dx;
          moveZ = slide;
        } else {
          if ((c.flags & 0x200) == 0) p.yaw = f(static_cast<double>(p.yaw) - -180.0);
          moveX = 0.0f;
          moveZ = 0.0f;
        }
      }
    }
  }
  persos_.offsetNode(slot, {moveX, dy, moveZ});
  updateCharacterFrame(p, c);
}

}  // namespace omikron::game
