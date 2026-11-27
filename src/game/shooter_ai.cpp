#include <algorithm>
#include <cmath>

#include "core/orig_addr.h"
#include "game/animation_math.h"
#include "game/shooter.h"

namespace omikron::game {

namespace {

constexpr double kDegToRad = 0.017453292519943295;
constexpr double kRadToDeg = 57.29577951308232;
// Return addresses of the original's `rand()` calls (draw identifiers in traces).
constexpr uint32_t kRandPick = 0x004210bc;       // `PickRandomAction`
constexpr uint32_t kRandAiPatrol = 0x0042722a;   // `UpdateCombatAIBehaviour`
constexpr uint32_t kRandTurnNegative = 0x00421e28;  // `TurnPersoTowardTarget`, delta <= -160
constexpr uint32_t kRandTurnPositive = 0x00421f37;  // delta >= 160
constexpr uint32_t kRandIdleAnim = 0x004277ad;   // `UpdatePersoAnimationState`, states 3 and 9
constexpr uint32_t kRandSideStep = 0x00427544;
constexpr uint32_t kRandSideIdleA = 0x004275b2;
constexpr uint32_t kRandSideIdleB = 0x004276b7;

float f(double v) { return static_cast<float>(v); }

}  // namespace

// Position deltas are stored as floats; the squared horizontal distance and the distance go to globals `_DAT_0090e118` /
// `_DAT_0090e108`, read later by `SteerTowardTarget` and `PickRandomAction`. The agent's forward is (0, 0, 1) through the
// Euler matrix of its heading. Target seen if the unrounded dot product exceeds cos(cone) x distance and the distance is
// below the sight range.
bool Shooter::checkTargetInRange(const CombatSlot& c, const Vec4& pos, const Vec4& targetPos) {
  ORIG_ADDR(0x00420c70);  // CheckTargetInRange
  const float dx = f(static_cast<double>(pos[0]) - targetPos[0]);
  const float dy = f(static_cast<double>(pos[1]) - targetPos[1]);
  const float dz = f(static_cast<double>(pos[2]) - targetPos[2]);
  horizontalSq_ = f(static_cast<double>(dx) * dx + static_cast<double>(dz) * dz);
  distance_ = f(std::sqrt(static_cast<double>(dy) * dy + horizontalSq_));
  const Mat3 m = composeEulerMatrix(0.0f, f(static_cast<double>(pos[3]) * kDegToRad), 0.0f);
  const formats::Vec3 forward = transformVectorByMatrix(0.0f, 0.0f, 1.0f, m);
  forwardX_ = forward[0];
  forwardZ_ = forward[2];
  projected_ = f(static_cast<double>(dz) * forwardZ_ + static_cast<double>(dx) * forwardX_);
  const double ahead = static_cast<double>(forward[1]) * dy + projected_;
  aheadDot_ = f(ahead);
  sideDot_ = f(static_cast<double>(dx) * forwardZ_ - static_cast<double>(dz) * forwardX_);
  return static_cast<double>(c.coneCosine) * distance_ < ahead && distance_ < c.sightRange;
}

// `CheckTargetInRange` with twice the range.
bool Shooter::checkTargetBeyondRange(const CombatSlot& c, const Vec4& pos, const Vec4& targetPos) {
  ORIG_ADDR(0x00420d90);  // CheckTargetBeyondRange
  const float dx = f(static_cast<double>(pos[0]) - targetPos[0]);
  const float dy = f(static_cast<double>(pos[1]) - targetPos[1]);
  const float dz = f(static_cast<double>(pos[2]) - targetPos[2]);
  horizontalSq_ = f(static_cast<double>(dx) * dx + static_cast<double>(dz) * dz);
  distance_ = f(std::sqrt(static_cast<double>(dy) * dy + horizontalSq_));
  const Mat3 m = composeEulerMatrix(0.0f, f(static_cast<double>(pos[3]) * kDegToRad), 0.0f);
  const formats::Vec3 forward = transformVectorByMatrix(0.0f, 0.0f, 1.0f, m);
  forwardX_ = forward[0];
  forwardZ_ = forward[2];
  projected_ = f(static_cast<double>(dz) * forwardZ_ + static_cast<double>(dx) * forwardX_);
  const double ahead = static_cast<double>(forward[1]) * dy + projected_;
  aheadDot_ = f(ahead);
  sideDot_ = f(static_cast<double>(dx) * forwardZ_ - static_cast<double>(dz) * forwardX_);
  return static_cast<double>(c.coneCosine) * distance_ < ahead && distance_ < static_cast<double>(c.sightRange) + c.sightRange;
}

// Uses `CheckTargetInRange`'s globals. The signed squared forward dot (`_DAT_0090e114`) against 0.99 and 0.8 x the squared
// horizontal distance: aligned, slow correction (+-dt per frame) or faster (5 or 10 x dt). With `allowFastTurn`, a target
// far off-axis returns an in-place turn order (0xB4: half turn, +-0x5A: quarter turn).
int Shooter::steerTowardTarget(Perso& p, bool allowFastTurn) {
  ORIG_ADDR(0x00420eb0);  // SteerTowardTarget
  float signedSq = f(static_cast<double>(projected_) * projected_);
  if (projected_ < 0.0f) signedSq = -signedSq;
  if (static_cast<double>(horizontalSq_) * 0.9900000095367432 < signedSq) return 0;
  const float limit = f(static_cast<double>(horizontalSq_) * 0.800000011920929);
  if (limit < signedSq) {
    if (sideDot_ < 0.0f)
      p.yaw = f(static_cast<double>(dt()) + p.yaw);
    else
      p.yaw = f(static_cast<double>(p.yaw) - dt());
    return 0;
  }
  float rate;
  if (static_cast<double>(distance_) * 0.20000000298023224 < signedSq) {
    rate = 5.0f;
  } else {
    if (allowFastTurn) {
      if (signedSq < -limit) return 0xb4;
      return sideDot_ < 0.0f ? 0x5a : -0x5a;
    }
    rate = 10.0f;
  }
  const double step = static_cast<double>(rate) * dt();
  if (sideDot_ < 0.0f)
    p.yaw = f(step + p.yaw);
  else
    p.yaw = f(static_cast<double>(p.yaw) - step);
  return 0;
}

// Target point (+0x2C / +0x30) within one tile of the agent: 1. Otherwise, in the agent's frame (forward `sin x + cos z`
// and lateral): far behind returns 0xB4, far to the side 0x5A / -0x5A; else the heading turns 10 x dt toward the target
// without overshooting.
int Shooter::computePersoApproachAngle(Perso& p, CombatSlot& c, const Vec4& pos) {
  ORIG_ADDR(0x00426c20);  // ComputePersoApproachAngle
  if (nav_.isPointWithinTileBounds(pos.data(), c.destination[0], c.destination[1])) return 1;
  const float dx = f(static_cast<double>(c.destination[0]) - pos[0]);
  const float dz = f(static_cast<double>(c.destination[1]) - pos[2]);
  const float yaw = pos[3];
  const double angle = static_cast<double>(yaw) * kDegToRad;
  const float negSin = f(-std::sin(angle));
  const float cosine = f(std::cos(angle));
  const float length = f(std::sqrt(static_cast<double>(dx) * dx + static_cast<double>(dz) * dz));
  const double side = static_cast<double>(cosine) * dx - static_cast<double>(negSin) * dz;
  const float sideFloat = f(side);
  const double forward = static_cast<double>(negSin) * dx + static_cast<double>(cosine) * dz;
  if (0.0 < forward) {
    if (forward > static_cast<double>(length) * 0.800000011920929) return 0xb4;
    return side > 0.0 ? 0x5a : -0x5a;
  }
  const float step = f(static_cast<double>(dt()) * 10.0);
  double v;
  if (side <= 0.0) {
    v = yaw;
  } else {
    v = static_cast<double>(step) + yaw;
    if (!(v < 360.0)) v -= 360.0;
    const double a = v * kDegToRad;
    const double test = std::cos(a) * dx - -std::sin(a) * dz;
    v = test < 0.0 ? std::atan2(static_cast<double>(dz), static_cast<double>(dx)) * kRadToDeg - -90.0 : v;
  }
  if (sideFloat < 0.0f) {
    v -= step;
    if (v < 0.0) v -= -360.0;
    const double a = v * kDegToRad;
    const double test = std::cos(a) * dx - -std::sin(a) * dz;
    if (0.0 < test) v = std::atan2(static_cast<double>(dz), static_cast<double>(dx)) * kRadToDeg - -90.0;
  }
  p.yaw = f(v);
  return 0;
}

// Among the slot's four fire tracks, the shortest whose range (track stat 0x15, in tiles x 39) covers the horizontal
// distance to the target (`_DAT_0090e118`); on equal range a draw (bit 2) decides once a track is held. Returns the track
// id, 0 if none.
int Shooter::pickRandomAction(CombatSlot& c) {
  ORIG_ADDR(0x00421020);  // PickRandomAction
  int chosen = 0;
  float best = 1e6f;
  for (size_t i = 0; i < 4; ++i) {
    const int id = c.fire[i];
    if (id == 0) return chosen;
    const int range = stat(currentSlot_, 0x15, id);
    const float reach = static_cast<float>(range * 0x27);
    if (horizontalSq_ <= static_cast<double>(reach) * reach && reach <= best && (reach != best || chosen == 0 || (random.rand(kRandPick) & 2) == 0)) {
      chosen = id;
      best = reach;
    }
  }
  return chosen;
}

// Direction from the path field (`PickWalkDirection`, mode 1) or the downhill slope (`PickDownhillDirection` with the cost
// kept at +0x68, mode 0). Heading delta in ]-180, 180[: under 5 degrees the heading is set; up to 90 it turns 1/6 of the
// delta per frame; beyond, a turn animation is queued (types 0x1F: +90, 0x1E: -90, 0x20: half turn), else the heading
// turns +-5 or 10 x dt. Returns 1 if a direction exists.
int Shooter::turnPersoTowardTarget(Perso& p, CombatSlot& c, int mode) {
  ORIG_ADDR(0x00421cd0);  // TurnPersoTowardTarget
  int dir;
  if (mode == 0) {
    uint32_t best = static_cast<uint32_t>(c.field68);
    dir = nav_.pickDownhillDirection(c.layer, c.tile[0], c.tile[1], best);
    c.field68 = static_cast<int32_t>(best);
  } else {
    dir = nav_.pickWalkDirection(c.layer, c.tile[0], c.tile[1]);
  }
  if (dir == -1) return 0;
  float diff = f(static_cast<double>(dir) - p.yaw);
  c.flags |= 0x200;
  if (diff < 180.0f) {
    if (diff <= -180.0f) diff = f(static_cast<double>(diff) - -360.0);
  } else {
    diff = f(static_cast<double>(diff) - 360.0);
  }
  const auto turn = [&](uint32_t kind, float angle, uint32_t randCaller, float fallbackRate) {
    if (randCaller != 0) random.rand(randCaller);
    const formats::AniAnimation* entry = randomEntry(c.bank, kind);
    if (entry == nullptr) {
      p.yaw = f(static_cast<double>(dt()) * fallbackRate + p.yaw);
      return;
    }
    c.turnAnimation = entry;
    c.turnRate = f(static_cast<double>(angle) / static_cast<float>(frameCount(entry)));
  };
  if (0.0f <= diff) {
    if (diff <= 0.0f) return 1;
    if (diff < 5.0f) {
      p.yaw = static_cast<float>(dir);
      return 1;
    }
    if (diff < 90.0f) {
      p.yaw = f(static_cast<double>(f(diff * 0.16666667f)) * dt() + p.yaw);
      return 1;
    }
    if (diff < 160.0f) {
      turn(0x1f, 90.0f, 0, 5.0f);
      return 1;
    }
    turn(0x20, -180.0f, kRandTurnPositive, 10.0f);
    return 1;
  }
  if (-5.0f < diff) {
    p.yaw = static_cast<float>(dir);
    return 1;
  }
  if (-90.0f < diff) {
    p.yaw = f(static_cast<double>(f(diff * 0.16666667f)) * dt() + p.yaw);
    return 1;
  }
  if (-160.0f < diff) {
    turn(0x1e, -90.0f, 0, -5.0f);
    return 1;
  }
  turn(0x20, -180.0f, kRandTurnNegative, 10.0f);
  return 1;
}

// Recurring pattern in `UpdatePersoCombatState`: a turn order (+-0x5A, 0xB4) starts the matching turn animation (0x1F
// +90, 0x1E -90, 0x20 half turn with a wasted draw); without animation, the heading turns at speed x dt.
void Shooter::startTurn(Perso& p, CombatSlot& c, int code, uint32_t randCaller) {
  float angle = 0, rate = 0;
  uint32_t kind = 0;
  if (code == -0x5a) {
    angle = -90.0f;
    rate = -5.0f;
    kind = 0x1e;
  } else if (code == 0x5a) {
    angle = 90.0f;
    rate = 5.0f;
    kind = 0x1f;
  } else if (code == 0xb4) {
    rate = 10.0f;
    random.rand(randCaller);
    angle = -180.0f;
    kind = 0x20;
  } else {
    return;
  }
  const formats::AniAnimation* entry = randomEntry(c.bank, kind);
  if (entry == nullptr) {
    p.yaw = f(static_cast<double>(rate) * dt() + p.yaw);
    return;
  }
  c.turnAnimation = entry;
  c.turnRate = f(static_cast<double>(angle) / static_cast<float>(frameCount(entry)));
}

void Shooter::addZoneToScene(int zone, int slot) { updater_.host().addZoneToSceneForPerso(zone, slot); }

// State from target visibility. Same layer: the two tiles are joined by `TraceTileLine` (1 free, 2 occupied, 0 blocked),
// and contact (+0x1C) and sight (+0x20) ranges pick approach (state 6), ranged fire (states 8 and 0xD) or patrol (state 4,
// or 3 beyond +0x24 by a draw). Other layer: look for a passage (`FindNearestTypedObject`) or an action (`PickRandomAction`).
int Shooter::updateCombatAIBehaviour(CombatSlot& c, const Vec4& pos, CombatSlot& target, const Vec4& targetPos) {
  ORIG_ADDR(0x00426e00);  // UpdateCombatAIBehaviour
  if (c.layer == -1) return 0;
  if (target.health < 1) return 0;
  if (c.flags & 0x8000) return 0;
  bool same = target.layer == c.layer;
  bool inRange = same ? checkTargetInRange(c, pos, targetPos) : false;
  const auto blocked = [&]() {
    if (!segmentBlocked) return false;
    return segmentBlocked({targetPos[0], targetPos[1], targetPos[2]}, {pos[0], pos[1], pos[2]});
  };
  if (c.mode == 0xc) {
    const bool near = checkTargetInRange(c, pos, targetPos);
    const bool hit = blocked();
    if (hit || !near) {
      c.state = 4;
      return 0;
    }
    c.state = 3;
    c.flags |= 0x20;
    return 1;
  }
  if (!same && (c.flags & 0x800000)) {
    const bool beyond = checkTargetBeyondRange(c, pos, targetPos);
    const bool hit = blocked();
    if (hit || !beyond) {
      if ((c.flags & 0x20) == 0) return 0;
      c.state = 3;
      return 2;
    }
    c.state = 3;
    c.flags |= 0x20;
    return 1;
  }
  uint32_t uVar7 = c.flags & 0x20;
  if (uVar7 == 0) {
    if (!same) {
      const int action = pickRandomAction(c);
      if (action == 0) return 0;
      c.action = action;
      c.flags |= 0x20;
      c.state = (c.state == 0xb ? 1 : 0) + 10;
      return 0;
    }
  } else if (!same) {
    const float position[3] = {pos[0], pos[1], pos[2]};
    c.link = nav_.findNearestLink(c.layer, target.layer, position);
    if (c.link != nullptr) {
      c.destination[0] = c.link->from[0];
      c.destination[1] = c.link->from[2];
      c.state = 1;
      return 0;
    }
    const int action = pickRandomAction(c);
    if (action != 0) {
      c.action = action;
      c.flags |= 0x20;
      c.state = (c.state == 0xb ? 1 : 0) + 10;
      return 0;
    }
    c.state = 4;
    return 0;
  }
  if (!inRange && uVar7 == 0) {
    const int action = pickRandomAction(c);
    if (action == 0) return 0;
    c.action = action;
    c.flags |= 0x20;
    c.state = (c.state == 0xb ? 1 : 0) + 10;
    return 0;
  }
  uint32_t trace;
  if (c.layer == -1) {
    trace = 0;
  } else {
    const int from[2] = {target.tile[0], target.tile[1]};
    const int to[2] = {c.tile[0], c.tile[1]};
    trace = static_cast<uint32_t>(nav_.traceTileLine(c.layer, from, to, true));
  }
  const bool close = distance_ < f(static_cast<double>(c.closeRange) * 0.5);
  if (distance_ < c.sightRange && uVar7 == 0 && trace != 0) {
    c.state = 6;
    c.flags |= 0x20;
    uVar7 = 0x20;
  }
  if (trace == 2) trace = 0;
  bool toActionDone = false;
  if ((close && trace != 0) == false) {
    if (uVar7 == 0) toActionDone = true;
  } else {
    c.flags |= 0x10;
    const int action = pickRandomAction(c);
    if (action != 0) {
      c.action = action;
      c.state = (c.state == 0xb ? 1 : 0) + 10;
      toActionDone = true;
    } else if ((c.flags & 0x1000000) == 0 && !blocked()) {
      if (static_cast<double>(c.closeRange) * 0.25 <= distance_ || (c.flags & 0x100) != 0 || 312.0 <= distance_)
        c.state = 0xd;
      else
        c.state = 8;
      toActionDone = true;
    }
  }
  if (!toActionDone) c.state = 6;
  if (c.farRange <= distance_ && c.state == 6) {
    const int r = random.rand(kRandAiPatrol);
    if ((r & 1) == 0) {
      c.point = nullptr;
      c.state = 4;
      c.flags &= 0xffffffdf;
      return 0;
    }
    c.state = 3;
    c.flags &= 0xffffffdf;
    return 0;
  }
  if (inRange && distance_ < c.closeRange) return static_cast<int>(trace);
  return 0;
}

// Picks and plays the animation for the AI state (walk / run, armed or unarmed idle, fire, path). Idle alternates between
// types 0x19 and 0xB every 10 calls. Returns the code `UpdatePersoCombatState` expects (0: normal, 1: fire, 2: fire end,
// 4: path) or -1 if the animation is missing.
int Shooter::updatePersoAnimationState(Perso& p, CombatSlot& c, int param) {
  ORIG_ADDR(0x004272b0);  // UpdatePersoAnimationState
  const bool aim = c.bank != nullptr && (c.bank->flags & 1) != 0;
  const uint32_t before = c.flags;
  c.flags &= 0xfffffffb;
  const int flagsArg = aim ? 1 : 0;
  const auto idleChoice = [&](uint32_t randCaller, const formats::AniAnimation*& entry) {
    if (--c.counter < 1) {
      const int r = random.rand(randCaller);
      if ((r & 1) == 0) {
        entry = randomEntry(c.bank, 0x19);
        c.flags |= 0x600000;
      } else {
        entry = randomEntry(c.bank, 0xB);
        c.flags &= 0xff9fffff;
      }
      c.counter = 10;
    } else if ((c.flags & 0x19) == 0) {
      entry = randomEntry(c.bank, 0xB);
      c.flags &= 0xff9fffff;
    } else {
      entry = randomEntry(c.bank, 0x19);
      c.flags |= 0x600000;
    }
    if (entry == nullptr) {
      entry = randomEntry(c.bank, 0xB);
      c.flags &= 0xff9fffff;
    }
  };
  const formats::AniAnimation* entry = nullptr;
  const auto runOrWalk = [&]() {
    entry = randomEntry(c.bank, 10);
    if (entry == nullptr) entry = randomEntry(c.bank, 9);
    return entry != nullptr;
  };
  switch (c.state) {
    case 1:
    case 2:
      if (!runOrWalk()) {
        fail("Shooter AI: run animation not found");
        return -1;
      }
      setMoveAnimation(p, c, entry, flagsArg);
      return 0;
    case 3:
    case 9:
      idleChoice(kRandIdleAnim, entry);
      if (entry == nullptr) {
        fail("Shooter AI: idle animation not found");
        return -1;
      }
      setMoveAnimation(p, c, entry, flagsArg);
      return param;
    case 4:
      c.flags = before & 0xffffffdb;
      if (c.point == nullptr) {
        combatAction(currentSlot_, 1, 0);
        return 4;
      }
      entry = randomEntry(c.bank, 9);
      if (entry == nullptr) {
        fail("Shooter AI: walk animation not found");
        return -1;
      }
      setMoveAnimation(p, c, entry, 0);
      return 4;
    case 5: {
      const int id = c.point != nullptr && static_cast<size_t>(c.cursor) < c.point->cells.size() ? c.point->cells[static_cast<size_t>(c.cursor)].value : 0;
      entry = entryById(c.bank, static_cast<uint32_t>(id));
      if (entry == nullptr) return -1;
      setMoveAnimation(p, c, entry, 0);
      return 4;
    }
    case 6:
      if (c.lastAction != -1) {
        combatAction(currentSlot_, c.lastAction, 0);
        return 1;
      }
      combatAction(currentSlot_, 2, 0);
      return 1;
    case 7: return param;
    case 8:
      entry = randomEntry(c.bank, 0xd);
      if (entry == nullptr) entry = randomEntry(c.bank, 0xb);
      if (entry == nullptr) {
        fail("Shooter AI: idle and back-off animation not found");
        return -1;
      }
      setMoveAnimation(p, c, entry, flagsArg);
      return param;
    case 10:
      entry = entryById(c.bank, static_cast<uint32_t>(c.action));
      if (entry == nullptr) {
        fail("Shooter AI: close attack animation not found");
        return -1;
      }
      setMoveAnimation(p, c, entry, 0);
      return 2;
    case 0xb:
      entry = randomEntry(c.bank, 0x17);
      if (entry == nullptr) entry = randomEntry(c.bank, 0xb);
      if (entry == nullptr) {
        fail("Shooter AI: animation 0xB not found");
        return -1;
      }
      setMoveAnimation(p, c, entry, 0);
      return 2;
    case 0xc:
      if (!runOrWalk()) {
        fail("Shooter AI: animation 0xC not found");
        return -1;
      }
      setMoveAnimation(p, c, entry, flagsArg);
      return param;
    case 0xd: {
      // Side steps: tiles ahead (A) and behind (B) are probed first, then a `% 3` draw picks idle (0), side step 0x21 (1, if
      // A is free) or else step 0x22 (if B is free), else idle.
      const int slot = persos_.indexOf(p);
      const Vec4 pos = position(slot);
      const bool blockedA = probeSideStepCell(false, slot, pos, c.layer);
      const bool blockedB = probeSideStepCell(true, slot, pos, c.layer);
      const int pick = random.rand(kRandSideStep) % 3;
      entry = nullptr;
      if (pick == 0) idleChoice(kRandSideIdleA, entry);
      if (pick == 1 && !blockedA) entry = randomEntry(c.bank, 0x21);
      if (entry == nullptr) {
        if (!blockedB) entry = randomEntry(c.bank, 0x22);
        if (entry == nullptr) {
          idleChoice(kRandSideIdleB, entry);
          if (entry == nullptr) {
            fail("Shooter AI: animation 0xD not found");
            return -1;
          }
        }
      }
      setMoveAnimation(p, c, entry, flagsArg);
      return param;
    }
    case 0x1c:
      entry = randomEntry(c.bank, 0xb);
      if (entry == nullptr) {
        fail("Shooter AI: animation 0x1C not found");
        return -1;
      }
      setMoveAnimation(p, c, entry, flagsArg);
      return param;
    default: return -1;
  }
}

// Bit 1 is set on the PREVIOUS updated character's slot, the current slot becomes this one; its routine runs, then its
// bit 1 is cleared, with footsteps (`PlayFootstepSounds`) in between.
void Shooter::dispatchPersoUpdate(Perso& p) {
  ORIG_ADDR(0x004279c0);  // DispatchPersoUpdate
  if (!allocated_) return;
  combat_[static_cast<size_t>(currentSlot_)].flags |= 1;
  currentSlot_ = persos_.indexOf(p);
  CombatSlot& c = combat_[static_cast<size_t>(currentSlot_)];
  if (p.anim) p.anim->setOrientation(p.rootMatrix());
  if (c.animation != nullptr && !aiPaused_) {  // `INT_004e9778`: frozen between `ResetCombatSceneState` and `RestoreTagSpawnCamera`
    if (c.behaviour == 0x424de0)
      updatePersoCombatState(p, currentSlot_);
    else if (c.behaviour == 0x47f6f0)
      updatePersoCombatBehavior(p, currentSlot_);
    else if (c.behaviour == 0x4800c0)
      dispatchPersoAction(p, currentSlot_);
    // class 7: `UpdatePersoCombatNone` (0x47fba0), an empty routine
    if (footsteps && p.anim) {
      std::array<float, 3> position = {p.position[0], p.position[1], p.position[2]};
      if (p.root >= 0 && p.homeEntry >= 0) {  // `pObject->worldPosition`: the model's root node
        const formats::Vec3& w = persos_.entryNodes(p.homeEntry).position(p.root);
        position = {w[0], w[1], w[2]};
      }
      footsteps(c.animation, p.anim->prevTime(), p.anim->time(), position);
    }
    combat_[static_cast<size_t>(currentSlot_)].flags &= 0xfffffffe;
  }
}

}  // namespace omikron::game
