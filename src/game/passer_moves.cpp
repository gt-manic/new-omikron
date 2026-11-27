#include <algorithm>
#include <cmath>

#include "core/orig_addr.h"
#include "game/animation_math.h"
#include "game/passers.h"

namespace omikron::game {

// Coverage probe: each ported function reports its original address on entry (tests compare it with the original's traces).
#define PROBE(addr) \
  do {            \
    if (probe) probe(addr); \
  } while (0)

namespace {

float f(double v) { return static_cast<float>(v); }

// `ComputeTurnRate` thresholds: passer (`DAT_004c8880`), vehicle (`DAT_004c8888`).
constexpr float kPasserThresholds[2] = {19.5f, 58.5f};
constexpr float kTrafficThresholds[2] = {195.0f, 390.0f};

}  // namespace

// Yaw matrix looking towards `(x, z)`; a non-zero `y` adds a pitch of `y / scale` (unused: every passer caller passes 0).
Mat3 buildOrientationMatrix(float x, float y, float z, float scale) {
  ORIG_ADDR(0x00453330);  // BuildOrientationMatrix
  float c = 0.0f, a = 1.0f, b = 1.0f, t = 0.0f, len = 0.0f;
  if (!(x == 0.0f && z == 0.0f)) {
    len = f(std::sqrt(static_cast<double>(z) * z + static_cast<double>(x) * x));
    c = f(x / len);
    a = f(-(z / len));
  }
  if (y != 0.0f) {
    t = f(y / scale);
    b = f(len / scale);
  }
  Mat3 m;
  m[0] = a;
  m[1] = 0.0f;
  m[2] = c;
  m[4] = b;
  m[3] = f(-(static_cast<double>(c) * t));
  m[5] = f(static_cast<double>(a) * t);
  m[6] = f(-(static_cast<double>(c) * b));
  m[7] = f(-t);
  m[8] = f(a / b);
  return m;
}

namespace {

float norm3(const PasserSystem::Vec3& v) { return f(std::sqrt(static_cast<double>(v[2]) * v[2] + static_cast<double>(v[1]) * v[1] + static_cast<double>(v[0]) * v[0])); }

}  // namespace

// --- Lists ---------------------------------------------------------------------------------------------------------------------------

int& PasserSystem::head(int kind, int index) {
  if (kind == 0) return nodeHeads_[static_cast<size_t>(index)];
  if (kind == 1) return pointHeads_[static_cast<size_t>(index)];
  return laneHeads_[static_cast<size_t>(index)];
}

// Pushes the link at the list head (end of `AdvanceMoveSegment` and `BuildPathObjects`).
void PasserSystem::pushFront(int& headRef, int node) {
  nodes_[static_cast<size_t>(node)].next = headRef;
  headRef = node;
}

// Unlinks a link (loop of `AdvanceMoveSegment` and `PlaceSliderOnPathNode`).
// Deviation: for a link missing from the list the original reads past the list; here the list is left as is.
void PasserSystem::removeFromList(int& headRef, int node) {
  if (headRef == node) {
    headRef = nodes_[static_cast<size_t>(node)].next;
    nodes_[static_cast<size_t>(node)].next = -1;
    return;
  }
  int previous = headRef;
  while (previous >= 0) {
    const int current = nodes_[static_cast<size_t>(previous)].next;
    if (current == node) {
      nodes_[static_cast<size_t>(previous)].next = nodes_[static_cast<size_t>(current)].next;
      nodes_[static_cast<size_t>(current)].next = -1;
      return;
    }
    previous = current;
  }
  ++listFaults;
}

// Misleading name: copies the instance's local position into its collision entry (`SetCollisionEntryPosition`, 0x45e110).
void PasserSystem::setEntryPosition(const Slot& s) {
  ORIG_ADDR(0x00454ef0);  // UpdateVoiceEmitter
  PROBE(0x00454ef0);
  collisions_.setPosition(s.collisionIndex, s.localPosition);
}

// Lanes and their waypoints carry T5 indices (sets of crossing lanes): `inc` increments the set's counters (returns true if already
// occupied: the lane is taken), `dec` decrements the other's. -1: nothing.
bool PasserSystem::updateBankRefCounts(int lane, int dec, int inc) {
  ORIG_ADDR(0x00453230);  // UpdatePersoBankRefCounts
  PROBE(0x00453230);
  const formats::OptFile& opt = *file_;
  const formats::OptLane& l = opt.lanes[static_cast<size_t>(lane)];
  const auto refOf = [&](int index) -> int {
    if (index == 0) return l.ref;
    const size_t delta = static_cast<size_t>(l.deltaBase + index - 1);
    return delta < opt.deltas.size() ? opt.deltas[delta].ref : -1;
  };
  const auto touch = [&](int ref, int amount) {
    const formats::OptRefCount& r = opt.refs[static_cast<size_t>(ref)];
    for (int i = 0; i < r.count; ++i) {
      const size_t at = static_cast<size_t>(r.first + i);
      if (at < opt.refList.size()) refCounts_[static_cast<size_t>(opt.refList[at])] += amount;
    }
  };
  if (inc != -1) {
    const int ref = refOf(inc);
    if (ref != -1) {
      if (refCounts_[static_cast<size_t>(ref)] != 0) return true;
      touch(ref, 1);
    }
  }
  if (dec != -1) {
    const int ref = refOf(dec);
    if (ref == -1) return false;
    touch(ref, -1);
  }
  return false;
}

// Adds the vector of point `firstPoint + k - 1`; returns false at the last point.
bool PasserSystem::accumulatePathNodePosition(Vec3& position, int node, int pointIndex) const {
  ORIG_ADDR(0x00455570);  // AccumulatePathNodePosition
  PROBE(0x00455570);
  const formats::OptNode& n = file_->nodes[static_cast<size_t>(node)];
  const size_t at = static_cast<size_t>(n.firstPoint + pointIndex - 1);
  const Vec3& v = file_->points[at].vector;
  position = {f(static_cast<double>(v[0]) + position[0]), f(static_cast<double>(v[1]) + position[1]), f(static_cast<double>(v[2]) + position[2])};
  return pointIndex != static_cast<int8_t>(n.pointCount);
}

// Direction and length (times 256) of segment `firstPoint + k - 1`. Returns the point's event if it has an unconsumed one AND the path
// counter (incremented only then) is odd, else -1.
int PasserSystem::computeNextPathNodeHeading(Segment& out, int node, int pointIndex) {
  ORIG_ADDR(0x004555c0);  // ComputeNextPathNodeHeading
  PROBE(0x004555c0);
  const formats::OptNode& n = file_->nodes[static_cast<size_t>(node)];
  const size_t at = static_cast<size_t>(n.firstPoint + pointIndex - 1);
  const formats::OptPoint& p = file_->points[at];
  const float len = norm3(p.vector);
  out.direction = {f(p.vector[0] / len), f(p.vector[1] / len), f(p.vector[2] / len)};
  out.remaining = f(static_cast<double>(len) * 256.0);
  if (p.event == -1 || eventIds_[static_cast<size_t>(p.event)] == 0) return -1;
  const uint32_t counter = pathCounter + 1;
  pathCounter = counter & 0x7FFFFFFFu;
  return (counter & 1u) == 0 ? -1 : p.event;
}

// Lane walked backwards: towards the lane's end node at the limit point, otherwise the point's T4 offset.
void PasserSystem::computePathDirection(Segment& out, int node, int pointIndex, int lane) const {
  ORIG_ADDR(0x004554b0);  // ComputePathDirection
  PROBE(0x004554b0);
  (void)node;
  const formats::OptLane& l = file_->lanes[static_cast<size_t>(lane)];
  Vec3 v;
  if (pointIndex == l.limit) {
    const Vec3& target = file_->nodes[static_cast<size_t>(l.node)].position;
    v = {f(static_cast<double>(target[0]) - out.position[0]), f(static_cast<double>(target[1]) - out.position[1]), f(static_cast<double>(target[2]) - out.position[2])};
  } else {
    v = file_->deltas[static_cast<size_t>(l.deltaBase + pointIndex)].offset;
  }
  const float len = norm3(v);
  out.direction = {f(v[0] / len), f(v[1] / len), f(v[2] / len)};
  out.remaining = f(static_cast<double>(len) * 256.0);
}

// The slot ahead becomes the target; contact if within the sum of radii.
bool PasserSystem::checkPositionProximity(Slot& s, const Vec3& position, int other) {
  ORIG_ADDR(0x00455230);  // CheckPositionProximity
  PROBE(0x00455230);
  const Slot& o = slots_[static_cast<size_t>(other)];
  const float r = f(static_cast<double>(o.radius) + s.radius);
  s.ahead = other;
  const float dx = f(static_cast<double>(position[0]) - o.position[0]), dy = f(static_cast<double>(position[1]) - o.position[1]), dz = f(static_cast<double>(position[2]) - o.position[2]);
  if (static_cast<double>(dz) * dz + static_cast<double>(dy) * dy + static_cast<double>(dx) * dx < static_cast<double>(r) * r) {
    s.flags |= Contact;
    return true;
  }
  return false;
}

// The lane's head link: ignored if stopped (0x80) or dead (0x200).
bool PasserSystem::checkObjectProximity(Slot& s, const Vec3& position, int headNode) {
  ORIG_ADDR(0x004552b0);  // CheckObjectProximity
  PROBE(0x004552b0);
  if (headNode < 0) return false;
  const int other = nodes_[static_cast<size_t>(headNode)].slot;
  const Slot& o = slots_[static_cast<size_t>(other)];
  if (o.flags & 0x280) return false;
  const float r = f(static_cast<double>(o.radius) + s.radius);
  s.ahead = other;
  const float dx = f(static_cast<double>(position[0]) - o.position[0]), dy = f(static_cast<double>(position[1]) - o.position[1]), dz = f(static_cast<double>(position[2]) - o.position[2]);
  if (static_cast<double>(dz) * dz + static_cast<double>(dy) * dy + static_cast<double>(dx) * dx < static_cast<double>(r) * r) s.flags |= Contact;
  return true;
}

// Finds the nearest occupant ahead: mode 1, the node's head (unless stopped), otherwise the first non-empty point list from `mode - 2`.
bool PasserSystem::checkPathNodeCollisionProximity(Slot& s, const Vec3& position, int node, int mode) {
  ORIG_ADDR(0x00455340);  // CheckPathNodeCollisionProximity
  PROBE(0x00455340);
  const formats::OptNode& n = file_->nodes[static_cast<size_t>(node)];
  int k = mode;
  if (mode == 1) {
    const int h = nodeHeads_[static_cast<size_t>(node)];
    if (h >= 0) {
      const Slot& o = slots_[static_cast<size_t>(nodes_[static_cast<size_t>(h)].slot)];
      if (!(o.flags & 0x280)) {
        const float r = f(static_cast<double>(o.radius) + s.radius);
        s.ahead = nodes_[static_cast<size_t>(h)].slot;
        const float dx = f(static_cast<double>(position[0]) - o.position[0]), dy = f(static_cast<double>(position[1]) - o.position[1]), dz = f(static_cast<double>(position[2]) - o.position[2]);
        if (static_cast<double>(r) * r <= static_cast<double>(dz) * dz + static_cast<double>(dy) * dy + static_cast<double>(dx) * dx) return true;
        s.flags |= Contact;
        return true;
      }
    }
  } else {
    k = mode - 2;
  }
  int h = -1;
  for (;; ++k) {
    if (static_cast<int8_t>(n.pointCount) <= k) return false;
    h = pointHeads_[static_cast<size_t>(n.firstPoint + k)];
    if (h >= 0 && !(slots_[static_cast<size_t>(nodes_[static_cast<size_t>(h)].slot)].flags & 0x280)) break;
  }
  const Slot& o = slots_[static_cast<size_t>(nodes_[static_cast<size_t>(h)].slot)];
  const float r = f(static_cast<double>(o.radius) + s.radius);
  s.ahead = nodes_[static_cast<size_t>(h)].slot;
  const float dx = f(static_cast<double>(position[0]) - o.position[0]), dy = f(static_cast<double>(position[1]) - o.position[1]), dz = f(static_cast<double>(position[2]) - o.position[2]);
  if (static_cast<double>(dz) * dz + static_cast<double>(dy) * dy + static_cast<double>(dx) * dx < static_cast<double>(r) * r) s.flags |= Contact;
  return true;
}

// Moves the slot to the next segment: its link leaves its segment's list (section, point or lane) for the head of the next one.
// Returns the new point index, or -1 (lane taken: contact).
int PasserSystem::advanceMoveSegment(Slot& s, int node, uint32_t flags, int k) {
  ORIG_ADDR(0x00455680);  // AdvanceMoveSegment
  PROBE(0x00455680);
  const formats::OptFile& opt = *file_;
  const formats::OptNode& n = opt.nodes[static_cast<size_t>(node)];
  int* src = nullptr;
  int* dst = nullptr;
  int result = 0;
  if (((flags ^ s.flags) & Backward) == 0) {
    if (flags & Backward) {
      if (!updateBankRefCounts(s.lane, k, k + 1)) return k + 1;
      s.flags |= Contact;
      return -1;
    }
    src = k == 1 ? &nodeHeads_[static_cast<size_t>(node)] : &pointHeads_[static_cast<size_t>(n.firstPoint + k - 2)];
    result = k + 1;
    dst = &pointHeads_[static_cast<size_t>(n.firstPoint + k - 1)];
  } else if (!(flags & Backward)) {
    updateBankRefCounts(s.lane, k, -1);
    src = &laneHeads_[static_cast<size_t>(s.lane)];
    const int next = opt.lanes[static_cast<size_t>(s.lane)].node;
    formats::OptNode& target = file_->nodes[static_cast<size_t>(next)];
    s.node = next;
    dst = &nodeHeads_[static_cast<size_t>(next)];
    if (target.laneCount == 0) target.laneCount = 1;
    pathCounter = (pathCounter + 1) & 0x7FFFFFFFu;
    result = 1;
    s.lane = target.laneBase + static_cast<int>(pathCounter % static_cast<uint32_t>(static_cast<int8_t>(target.laneCount)));
  } else {
    if (updateBankRefCounts(s.lane, -1, 0)) {
      s.flags |= Contact;
      return -1;
    }
    const int back = static_cast<int8_t>(n.pointCount) - 2;
    dst = &laneHeads_[static_cast<size_t>(s.lane)];
    src = back < 0 ? &nodeHeads_[static_cast<size_t>(node)] : &pointHeads_[static_cast<size_t>(n.firstPoint + back)];
    result = 0;
  }
  removeFromList(*src, s.listNode);
  pushFront(*dst, s.listNode);
  return result;
}

// Turns the slot towards `vector` when over 2 units from its visual position and sets its speed: stop beyond the second threshold,
// normal between, double below the first (unless contact). Returns 0 (still), 1 or 2 (contact).
int PasserSystem::computeTurnRate(Slot& s, const Vec3& vector, float distance, const float (&th)[2]) {
  ORIG_ADDR(0x00455d10);  // ComputeTurnRate
  PROBE(0x00455d10);
  const float scaled = f(static_cast<double>(distance) * 256.0);
  if (512.0f <= scaled) {
    PROBE(0x00453330);
    s.matrix = buildOrientationMatrix(vector[0], vector[1], vector[2], distance);
    if (f(static_cast<double>(th[0]) * 256.0) <= scaled) {
      s.speed = f(static_cast<double>(th[1]) * 256.0) < scaled ? 0.0f : s.width;
      return ((s.flags & Contact) != 0) + 1;
    }
    if (!(s.flags & Contact)) {
      s.speed = f(static_cast<double>(s.width) + s.width);
      return 1;
    }
  } else if (s.speed == 0.0f) {
    s.speed = 256.0f;
    return 0;
  }
  return 0;
}

// The slot moves `speed × dt` along its segment; at the end it takes the next one (direction, distance, event), then checks obstacles
// ahead; without contact the state is written and the next segment committed (`AdvanceMoveSegment`). As in the original, crossing a
// point resets the remaining distance to the whole segment, dropping the overshoot.
void PasserSystem::followPathStep(Slot& s) {
  ORIG_ADDR(0x00454f40);  // FollowPathStep
  PROBE(0x00454f40);
  const formats::OptFile& opt = *file_;
  const uint32_t oldFlags = s.flags;
  uint32_t flags = oldFlags & ~static_cast<uint32_t>(Contact);
  s.flags = flags;
  float step = f(static_cast<double>(s.speed) * dt_);
  Vec3 position = s.position, direction = s.direction, from = s.from;
  float remaining = f(static_cast<double>(s.remaining) - step);
  const int node = s.node;
  int k = s.pointIndex;
  const int oldK = k;
  int headingNode = node;
  bool crossed = false;
  if (!(0.0f <= remaining)) {
    if (oldFlags & Halted) return;
    Segment seg;
    seg.position = s.from;
    step = f(-static_cast<double>(remaining));
    const formats::OptLane& lane = opt.lanes[static_cast<size_t>(s.lane)];
    if (!(oldFlags & Backward)) {
      if (!accumulatePathNodePosition(seg.position, node, k)) {
        flags |= Backward;
        k = -1;
      }
    } else if (k == lane.limit) {
      flags &= ~(static_cast<uint32_t>(Backward) | Contact);
      seg.position = opt.nodes[static_cast<size_t>(lane.node)].position;
      headingNode = lane.node;
      k = 0;
    } else {
      const Vec3& d = opt.deltas[static_cast<size_t>(lane.deltaBase + k)].offset;
      seg.position = {f(static_cast<double>(d[0]) + seg.position[0]), f(static_cast<double>(d[1]) + seg.position[1]), f(static_cast<double>(d[2]) + seg.position[2])};
    }
    if (!(flags & Backward)) {
      const int event = computeNextPathNodeHeading(seg, headingNode, k + 1);
      if (event >= 0) {
        flags |= Halted;
        s.event = event;
      }
    } else {
      computePathDirection(seg, headingNode, k + 1, s.lane);
    }
    position = seg.position;
    direction = seg.direction;
    remaining = seg.remaining;
    from = seg.position;
    crossed = true;
  }
  position = {f(position[0] - static_cast<double>(step) * direction[0] * -0.00390625), f(position[1] - static_cast<double>(step) * direction[1] * -0.00390625),
              f(position[2] - static_cast<double>(step) * direction[2] * -0.00390625)};
  s.ahead = -1;
  const int next = nodes_[static_cast<size_t>(s.listNode)].next;
  if (next < 0 || (slots_[static_cast<size_t>(nodes_[static_cast<size_t>(next)].slot)].flags & 0x280) != 0) {
    if (!(s.flags & Backward)) {
      if (static_cast<int8_t>(opt.nodes[static_cast<size_t>(s.node)].pointCount) < s.pointIndex || !checkPathNodeCollisionProximity(s, position, s.node, s.pointIndex + 1))
        checkObjectProximity(s, position, laneHeads_[static_cast<size_t>(s.lane)]);
    } else {
      checkPathNodeCollisionProximity(s, position, opt.lanes[static_cast<size_t>(s.lane)].node, 1);
    }
  } else {
    checkPositionProximity(s, position, nodes_[static_cast<size_t>(next)].slot);
  }
  if (!(s.flags & Contact)) {
    int newK = oldK;
    if (crossed) {
      newK = advanceMoveSegment(s, node, flags, oldK);
      if (newK == -1) return;
    }
    s.position = position;
    s.direction = direction;
    s.remaining = remaining;
    s.from = from;
    s.flags = flags;
    s.pointIndex = newK;
  }
}

// Root motion of the current animation between two frames (`BindInstanceAnimationTrack`: first track with position keys),
// oriented by the slot matrix.
PasserSystem::Vec3 PasserSystem::animationMotion(const Slot& s, float lo, float hi) const {
  if (!s.animation) return {0, 0, 0};
  for (const formats::AnimTrack& t : s.animation->tracks) {
    if (!t.positionKeys.empty()) return interpolateTrackPosition(t, &s.matrix, lo, hi);
  }
  return {0, 0, 0};
}

void PasserSystem::playAnimation(Passer& p, const formats::AniAnimation* animation) {
  ORIG_ADDR(0x00455e20);  // PlayPersoAnimation
  Slot& s = slots_[static_cast<size_t>(p.slot)];
  p.animation = animation;
  p.time = 1.0f;
  if (animation && animation->hasBank) {
    p.frames = static_cast<float>(animation->bank.frameCount);
    s.animation = &animation->bank;
  }
  s.animationTime = 1.0f;
  p.travelled = 0.0f;
}

// Returns false when the animation just ended (it restarts, with the instance put back on the visual position).
bool PasserSystem::advanceAnimationFrame(Passer& p, Slot& s, Vec3& motion) {
  ORIG_ADDR(0x004561b0);  // AdvanceAnimationFrame
  PROBE(0x004561b0);
  float t = p.time;
  float next = f(static_cast<double>(p.animationSpeed) * dt_ + t);
  const bool running = next < p.frames;
  if (!running) {
    const float frames = p.frames;
    t = 0.0f;
    s.localPosition = {s.visual[0], f(static_cast<double>(s.visual[1]) - p.lift), s.visual[2]};
    p.travelled = 0.0f;
    next = f((static_cast<double>(next) - -1.0) - frames);
  }
  s.animationTime = next;
  motion = animationMotion(s, t, next);
  p.time = next;
  return running;
}

// Halt phases: 1 (arrival) -> 2 (halt animation, countdown, frozen while the passer is the interaction target) -> 3 (exit animation),
// then the end: a random walk animation, the event is available again, the record is free.
void PasserSystem::changeAnimation(Passer& p, Pending& pending) {
  ORIG_ADDR(0x00456250);  // ChangePersoAnimation
  PROBE(0x00456250);
  Slot& s = slots_[static_cast<size_t>(p.slot)];
  const formats::AniAnimation* play = nullptr;
  bool finish = false;
  if (pending.phase == 1) {
    pending.phase = 2;
    play = pending.first;
  } else if (pending.phase == 2) {
    if (interactionTarget_ == static_cast<int>(&p - passers_.data())) return;  // the talk target (`g_pInteractionTargetPerso`) stays
    --pending.counter;
    if (pending.counter >= 0) return;
    if (!pending.third) {
      finish = true;
    } else {
      pending.phase = 3;
      play = pending.third;
    }
  } else if (pending.phase == 3) {
    finish = true;
  } else {
    return;
  }
  if (finish) {
    const formats::AniAnimation* walk = randomEntry(bankClass(p.bankClass), 9);
    if (walk) playAnimation(p, walk);
    pending.first = nullptr;
    pending.used = false;
    s.flags &= ~static_cast<uint32_t>(Halted);
    if (pending.event >= 0) eventIds_[static_cast<size_t>(pending.event)] = pending.eventId;
    return;
  }
  if (play) playAnimation(p, play);
}

// Once the player is neither Dead nor DeathHandled (dialogue over or never started), the target is released: its halt countdown is set
// to 0 and the halt steps like `ChangePersoAnimation` (in phase 2: exit animation, or walk). The original reads an uninitialized animation
// for a phase-0 halt, which the target cannot have (taken in phase 2, stays there); nothing here.
void PasserSystem::updateTargetAnimation() {
  ORIG_ADDR(0x004563a0);  // UpdateTargetAnimation
  PROBE(0x004563a0);
  if (interactionTarget_ < 0) return;
  const Perso* player = host().player();
  if (player == nullptr || player->state == PersoState::Dead || player->state == PersoState::DeathHandled) return;
  Passer& p = passers_[static_cast<size_t>(interactionTarget_)];
  interactionTarget_ = -1;
  if (p.slot < 0) return;
  const Slot& s = slots_[static_cast<size_t>(p.slot)];
  if (s.pending < 0) return;
  Pending& pending = pool_[static_cast<size_t>(s.pending)];
  pending.counter = 0;
  changeAnimation(p, pending);
}

// For each stopped passer (flag 0x80) with a phase-2 halt: each component of the offset to the player, then the distance, must not exceed
// the best (117 initially). With the normalized direction, the passer is kept if its halt direction (`(-sin, cos)` of its angle) gives a
// dot product > 0.2 and the player's heading one < -0.2. The kept distance becomes the new bound (1 for a zero distance).
bool PasserSystem::findNearbyPersoForInteraction(const Perso& player) {
  ORIG_ADDR(0x00452280);  // FindNearbyPersoForInteraction
  PROBE(0x00452280);
  if (interactionTarget_ != -1 || passers_.empty()) return false;
  float best = 117.0f;
  const float px = player.position[0], py = player.position[1], pz = player.position[2];
  for (size_t i = 0; i < passers_.size(); ++i) {
    const Passer& p = passers_[i];
    if (p.slot < 0) continue;
    const Slot& s = slots_[static_cast<size_t>(p.slot)];
    if (!(s.flags & Halted) || s.pending < 0) continue;
    const Pending& pending = pool_[static_cast<size_t>(s.pending)];
    if (pending.phase != 2) continue;
    float dx = f(static_cast<double>(s.visual[0]) - px);
    const float dy = f(static_cast<double>(s.visual[1]) - py);
    float dz = f(static_cast<double>(s.visual[2]) - pz);
    if (!(std::fabs(dx) <= best) || !(std::fabs(dz) <= best) || !(std::fabs(dy) <= best)) continue;
    float d = f(std::sqrt(static_cast<double>(dx) * dx + static_cast<double>(dy) * dy + static_cast<double>(dz) * dz));
    if (!(d <= best)) continue;
    const double yaw = static_cast<double>(player.yaw) * 0.017453292519943295;
    const float playerX = f(-std::sin(yaw)), playerZ = f(std::cos(yaw));
    const double angle = static_cast<double>(pending.angle) * 0.017453292519943295;
    const float haltX = f(-std::sin(angle)), haltZ = f(std::cos(angle));
    if (d == 0.0f) d = 1.0f;
    dx = f(static_cast<double>(dx) / d);
    dz = f(static_cast<double>(dz) / d);
    const double facing = static_cast<double>(playerX) * dx + static_cast<double>(playerZ) * dz;
    const double faced = static_cast<double>(haltZ) * dz + static_cast<double>(haltX) * dx;
    if (faced > 0.2f && facing < -0.2f) {
      interactionTarget_ = static_cast<int>(i);
      best = d;
    }
  }
  if (interactionTarget_ == -1) return false;
  if (talkZone) talkZone(passers_[static_cast<size_t>(interactionTarget_)].bankClass != 1 ? 0xE : 0xD);
  return true;
}

// Misleading name: this is a passer's halt. Phase 0: the passer walks to the halt spot (until the horizontal distance is under its radius),
// then takes the halt pose (rotated by `angle`); phases 1 to 3: the halt animation plays.
void PasserSystem::updateJumpPhysics(Passer& p) {
  ORIG_ADDR(0x00455e90);  // UpdatePersoJumpPhysics
  PROBE(0x00455e90);
  Slot& s = slots_[static_cast<size_t>(p.slot)];
  if (s.pending < 0) return;
  Pending& pending = pool_[static_cast<size_t>(s.pending)];
  if (pending.phase == 0) {
    const Vec3 target = pending.position;
    float cx = s.visual[0], cy = s.visual[1], cz = s.visual[2];
    float t = p.time;
    float next = f(static_cast<double>(p.animationSpeed) * dt_ + t);
    if (p.frames <= next) {
      next = f((static_cast<double>(next) - -1.0) - p.frames);
      t = 0.0f;
      s.localPosition = {s.visual[0], f(static_cast<double>(s.visual[1]) - p.lift), s.visual[2]};
      p.travelled = 0.0f;
    }
    s.animationTime = next;
    const Vec3 motion = animationMotion(s, t, next);
    p.time = next;
    const float travelled = f(std::sqrt(static_cast<double>(motion[2]) * motion[2] + static_cast<double>(motion[0]) * motion[0]));
    s.visual[0] = f(static_cast<double>(motion[0]) + s.visual[0]);
    float x = f(static_cast<double>(cx) + motion[0]);
    cy = f(static_cast<double>(cy) + motion[1]);
    cz = f(static_cast<double>(cz) + motion[2]);
    const Vec3 to = {f(static_cast<double>(target[0]) - x), 0.0f, f(static_cast<double>(target[2]) - cz)};
    const float dy = f(static_cast<double>(target[1]) - cy);
    const float horizontal = f(std::sqrt(static_cast<double>(to[2]) * to[2] + static_cast<double>(to[0]) * to[0]));
    PROBE(0x00453330);
    s.matrix = buildOrientationMatrix(to[0], to[1], to[2], horizontal);
    p.travelled = f(static_cast<double>(motion[1]) + p.travelled);
    if (horizontal < s.radius) {
      s.localPosition = {target[0], f(static_cast<double>(target[1]) - p.lift), target[2]};
      s.visual = target;
      pending.phase = 1;
      const formats::AniAnimation* play = pending.second;  // entry animation (type 0xE)
      if (!play) {
        play = pending.first;
        pending.phase = 2;
      }
      const float angle = f(static_cast<double>(pending.angle) * 0.017453292);
      const float c = f(std::cos(static_cast<double>(angle))), sn = f(std::sin(static_cast<double>(angle)));
      s.matrix = {c, 0.0f, sn, 0.0f, 1.0f, 0.0f, f(-static_cast<double>(sn)), 0.0f, c};  // ComposeXRotationMatrix @ 0x00442120
      if (play) playAnimation(p, play);
      return;
    }
    cy = f(static_cast<double>(dy) * travelled / horizontal + cy);
    s.visual = {x, cy, cz};
    s.localPosition = {x, f(static_cast<double>(f(static_cast<double>(p.travelled) - p.lift)) + cy), cz};
  } else if (pending.phase > 0 && pending.phase < 4) {
    Vec3 motion;
    if (advanceAnimationFrame(p, s, motion)) {
      s.localPosition = {f(static_cast<double>(motion[0]) + s.localPosition[0]), f(static_cast<double>(motion[1]) + s.localPosition[1]), f(static_cast<double>(motion[2]) + s.localPosition[2])};
      s.visual = {f(static_cast<double>(motion[0]) + s.visual[0]), f(static_cast<double>(motion[1]) + s.visual[1]), f(static_cast<double>(motion[2]) + s.visual[2])};
      return;
    }
    changeAnimation(p, pending);
    advanceAnimationFrame(p, s, motion);
    s.localPosition = {f(static_cast<double>(motion[0]) + s.localPosition[0]), f(static_cast<double>(motion[1]) + s.localPosition[1]), f(static_cast<double>(motion[2]) + s.localPosition[2])};
  }
}

// The passer follows its slot: moves by its animation, turns, switches animation (walk type 9, stop type 0xB) when stopping or starting,
// overtakes a slower passer ahead (links swapped) and stops at halts (events).
void PasserSystem::updateCharacterMove(Passer& p) {
  ORIG_ADDR(0x00455830);  // UpdateCharacterMove
  PROBE(0x00455830);
  Slot& s = slots_[static_cast<size_t>(p.slot)];
  const uint32_t entryFlags = s.flags;
  s.ahead = -1;
  followPathStep(s);
  uint32_t flags = s.flags;
  if (s.ahead >= 0) {
    Slot& a = slots_[static_cast<size_t>(s.ahead)];
    if (a.width < s.width && !(a.flags & Contact) && ((a.flags ^ flags) & Backward) == 0 && ((flags & Backward) != 0 || s.pointIndex == a.pointIndex)) {
      const float dx = f(static_cast<double>(a.visual[0]) - s.visual[0]);
      const float dz = f(static_cast<double>(a.visual[2]) - s.visual[2]);
      const float reach = f(static_cast<double>(a.radius) + s.radius);
      const float len = f(std::sqrt(static_cast<double>(dz) * dz + static_cast<double>(dx) * dx));
      flags &= ~static_cast<uint32_t>(Contact);
      if (len <= 39.0f) {
        const float nx = f(dx / len);
        const int mine = s.listNode, theirs = a.listNode;
        std::swap(nodes_[static_cast<size_t>(mine)].slot, nodes_[static_cast<size_t>(theirs)].slot);
        s.listNode = theirs;
        a.listNode = mine;
        const float sx = f((static_cast<double>(nx) - static_cast<double>(f(dz / len))) * reach + dx);
        const float sz = f((static_cast<double>(f(dz / len)) + nx) * reach + dz);
        p.swap = {sx, sz, f(std::sqrt(static_cast<double>(sz) * sz + static_cast<double>(sx) * sx))};
        flags |= Swapping;
      }
    }
  }
  s.flags = flags;
  if (flags & Halted) {
    // A free pool record (field [4] null), the halt animation and its variants, the spot: segment start plus the event offset.
    const formats::OptEvent& ev = file_->events[static_cast<size_t>(s.event)];
    int slotIndex = -1;
    for (size_t i = 0; i < pool_.size(); ++i) {
      if (!pool_[i].first) {
        slotIndex = static_cast<int>(i);
        break;
      }
    }
    const formats::AniClass* bank = bankClass(p.bankClass);
    const formats::AniAnimation* first = bank && ev.id != 0 ? bank->findById(static_cast<uint32_t>(ev.id)) : nullptr;
    Pending* pending = slotIndex >= 0 ? &pool_[static_cast<size_t>(slotIndex)] : nullptr;
    if (pending) pending->first = first;
    if (!first || slotIndex < 0) {
      slotIndex = -1;
    } else {
      const std::string& name = first->name;
      pending->second = nullptr;
      pending->third = nullptr;
      for (const formats::AniAnimation& a : bank->animations) {
        if (a.name == name && a.kind == 0xE && !pending->second) pending->second = &a;
        if (a.name == name && a.kind == 0x10 && !pending->third) pending->third = &a;
      }
      pending->used = true;
      pending->event = s.event;
      pending->position = {f(static_cast<double>(s.from[0]) + ev.offset[0]), f(static_cast<double>(s.from[1]) + ev.offset[1]), f(static_cast<double>(s.from[2]) + ev.offset[2])};
      pending->angle = ev.duration;
      pending->eventId = ev.id;
      pending->counter = ev.kind;
      pending->phase = 0;
      eventIds_[static_cast<size_t>(s.event)] = 0;
    }
    if (slotIndex < 0 && pending) pending->first = nullptr;
    s.pending = slotIndex;
    if (slotIndex < 0) s.flags &= ~static_cast<uint32_t>(Halted);
  }
  // Advance the animation and follow the visual position.
  float lx = s.visual[0], ly = s.visual[1], lz = s.visual[2];
  const float time = p.time;
  const float dx0 = f(static_cast<double>(s.position[0]) - lx);
  const float dz0 = f(static_cast<double>(s.position[2]) - lz);
  float lo = time;
  float hi = f(static_cast<double>(p.animationSpeed) * dt_ + time);
  if (p.frames <= hi) {
    hi = f((static_cast<double>(hi) - -1.0) - p.frames);
    lo = 0.0f;
    s.localPosition = {lx, f(static_cast<double>(s.visual[1]) - p.lift), lz};
    p.travelled = 0.0f;
  }
  s.animationTime = hi;
  const Vec3 motion = animationMotion(s, lo, hi);
  float cx = f(static_cast<double>(lx) + motion[0]);
  p.time = hi;
  p.travelled = f(static_cast<double>(motion[1]) + p.travelled);
  float cz = f(static_cast<double>(lz) + motion[2]);
  const float ex = f(static_cast<double>(s.position[0]) - cx);
  const float ey = f(static_cast<double>(s.position[1]) - ly);
  const float ez = f(static_cast<double>(s.position[2]) - cz);
  float distance = f(std::sqrt(static_cast<double>(ez) * ez + static_cast<double>(ey) * ey + static_cast<double>(ex) * ex));
  const float progress = f(std::sqrt((static_cast<double>(ez) - dz0) * (static_cast<double>(ez) - dz0) + (static_cast<double>(ex) - dx0) * (static_cast<double>(ex) - dx0)));
  uint32_t standing = 0;
  if (!(s.flags & Swapping)) {
    const int rate = computeTurnRate(s, {ex, 0.0f, ez}, distance, kPasserThresholds);
    standing = rate == 0 ? (entryFlags | Standing) : 0;
  } else {
    p.swap[2] = f(static_cast<double>(p.swap[2]) - progress);
    if (p.swap[2] <= 0.0f) s.flags &= ~static_cast<uint32_t>(Swapping);
    PROBE(0x00453330);
    s.matrix = buildOrientationMatrix(p.swap[0], 0.0f, p.swap[1], distance);
    standing = 0;
  }
  if (((standing ^ s.flags) & Standing) != 0) {
    const formats::AniAnimation* next = randomEntry(bankClass(p.bankClass), (standing & Standing) == 0 ? 9 : 0xB);
    PROBE(0x00455e20);
    if (next) playAnimation(p, next);
    s.flags = (standing & Standing) == 0 ? (s.flags & ~static_cast<uint32_t>(Standing)) : (s.flags | Standing);
  }
  if (distance == 0.0f) distance = 1.0f;
  ly = f(static_cast<double>(progress) * ey / distance + ly);
  s.visual = {cx, ly, cz};
  s.localPosition = {cx, f(static_cast<double>(f(static_cast<double>(p.travelled) - p.lift)) + ly), cz};
}

// A vehicle follows its path like a passer; its visual speed rises by 256 per second up to its maximum (`travelled`), drops by 768 when
// blocked, and it fires event 0x11 when pushing the player above 1706.67 (unless the slider is travelling, states 3 to 6). When the player
// stands on a special road object (`onSpecialObject`) and the vehicle gets within 195, it slows by 768 per second down to 256. In state 6
// the vehicle carries the player: position, last safe position and model node get the frame's displacement.
void PasserSystem::updateTrafficMovement(int index) {
  ORIG_ADDR(0x00456c70);  // UpdateTrafficMovement
  PROBE(0x00456c70);
  TrafficObject& t = traffic_[static_cast<size_t>(index)];
  Slot& s = slots_[static_cast<size_t>(t.slot)];
  followPathStep(s);
  const Vec3 v = {f(static_cast<double>(s.position[0]) - s.visual[0]), f(static_cast<double>(s.position[1]) - s.visual[1]), f(static_cast<double>(s.position[2]) - s.visual[2])};
  const float distance = norm3(v);
  const int rate = computeTurnRate(s, v, distance, kTrafficThresholds);
  if (rate == 0) {
    s.flags |= Standing;
    return;
  }
  if (s.flags & Standing) {
    s.width = 256.0f;
    s.flags &= ~static_cast<uint32_t>(Standing);
  }
  Perso* player = host().player();
  Vec3 playerPosition = {};
  float playerDistance = 0.0f;
  if (onSpecialObject && player) {
    playerPosition = player->position;
    playerDistance = norm3({f(static_cast<double>(playerPosition[0]) - s.visual[0]), f(static_cast<double>(playerPosition[1]) - s.visual[1]), f(static_cast<double>(playerPosition[2]) - s.visual[2])});
  }
  if (cameraFollow_ < 0) {
    bool free = true;
    if (const TrafficObject* camera = cameraObject(); camera && 2 < camera->state && camera->state < 7) free = false;
    if (1706.6666f < s.width && collisions_.pushed(s.collisionIndex) && free) {
      cameraFollow_ = index;
      cameraFollowTimer_ = 90.0f;
      if (player && player->state == PersoState::ScriptPause) host().dispatchObjectTick();
      if (addZone) addZone(0x11);
    }
  }
  float speed;
  if (rate == 2) {
    speed = f(static_cast<double>(s.width) - static_cast<double>(dt_) * 768.0);
    if (speed < 0.0f) speed = 0.0f;
  } else {
    speed = f(static_cast<double>(dt_) * 256.0 + s.width);
    if (t.travelled < speed) speed = t.travelled;
  }
  s.width = speed;
  const double scaled = static_cast<double>(speed) * dt_;
  const float step = f(scaled);
  const Vec3 move = {f(static_cast<double>(f(static_cast<double>(v[0]) * step * 0.00390625)) / distance), f(static_cast<double>(f(static_cast<double>(v[1]) * step * 0.00390625)) / distance),
                     f(static_cast<double>(f(static_cast<double>(v[2]) * step * 0.00390625)) / distance)};
  const Vec3 moved = {f(static_cast<double>(move[0]) + s.visual[0]), f(static_cast<double>(move[1]) + s.visual[1]), f(static_cast<double>(move[2]) + s.visual[2])};
  if (onSpecialObject && player && playerDistance < 195.0f && 256.0f < s.width) {
    const float after = norm3({f(static_cast<double>(moved[0]) - playerPosition[0]), f(static_cast<double>(moved[1]) - playerPosition[1]), f(static_cast<double>(moved[2]) - playerPosition[2])});
    if (after < playerDistance) {
      s.width = f(static_cast<double>(s.width) - static_cast<double>(dt_) * 768.0);
      if (s.width < 256.0f) s.width = 256.0f;
    }
  }
  s.visual = moved;
  s.localPosition = {moved[0], f(static_cast<double>(moved[1]) - 30.75), moved[2]};
  if (t.state == Driving && player) {
    for (int a = 0; a < 3; ++a) {
      player->position[static_cast<size_t>(a)] = f(static_cast<double>(move[static_cast<size_t>(a)]) + player->position[static_cast<size_t>(a)]);
      player->saved[static_cast<size_t>(a)] = f(static_cast<double>(move[static_cast<size_t>(a)]) + player->saved[static_cast<size_t>(a)]);
    }
    player->clamp = 3.4028235e+38f;
    host().offsetPlayerNode(move);
  }
}

// After the passers, if there is a player, the passer it talked to is released (`UpdateTargetAnimation`). The object under the player
// (`PickObjectInBox`, `g_dwPlayerOnSpecialObject`) comes from the camera host (`TrafficCameraHost::playerOnSpecialObject`).
void PasserSystem::update(float dt) {
  ORIG_ADDR(0x00454bb0);  // UpdatePersoList (UpdateCrowd)
  PROBE(0x00454bb0);
  if (!file_) return;
  dt_ = dt;
  if (!passers_.empty()) {
    for (size_t i = 0; i < passers_.size(); ++i) {
      Passer& p = passers_[i];
      if (p.slot < 0) continue;
      Slot& s = slots_[static_cast<size_t>(p.slot)];
      if (!(s.flags & Active)) continue;
      const uint32_t flags = s.flags;
      const float before = p.time;  // `local_20`: animation time before the update
      if (collisionRecord_ < 0 && collisions_.pushed(s.collisionIndex)) {
        collisionTimer_ = 90.0f;
        collisionRecord_ = static_cast<int>(i);
        if (addZone) addZone(p.bankClass != 1 ? 0x10 : 0xF);
      }
      if (!(flags & Halted)) {
        updateCharacterMove(p);
      } else {
        followPathStep(s);
        updateJumpPhysics(p);
      }
      setEntryPosition(s);
      updateShadow(p, s);
      if (footsteps) footsteps(p.animation, p.time < before ? 1.0f : before, p.time, s.visual);
    }
    collisionTimer_ = f(static_cast<double>(collisionTimer_) - dt);
    if (collisionTimer_ < 0.0f) {
      collisionRecord_ = -1;
      collisionTimer_ = 0.0f;
    }
    if (host().player() != nullptr) updateTargetAnimation();
  }
  if (trafficBuilt_) {
    onSpecialObject = false;
    bool pickable = true;
    if (const TrafficObject* camera = cameraObject(); camera && camera->state == Driving) pickable = false;
    if (Perso* player = host().player(); player && pickable) onSpecialObject = host().playerOnSpecialObject(player->position);
    cameraFollowTimer_ = f(static_cast<double>(cameraFollowTimer_) - dt);
    if (cameraFollowTimer_ < 0.0f) {
      cameraFollowTimer_ = 0.0f;
      cameraFollow_ = -1;
    }
    for (int i = 0; i < kTrafficCount; ++i) updateTrafficObject(i);
  }
}

}  // namespace omikron::game
