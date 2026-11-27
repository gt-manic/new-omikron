#include "game/collision_entries.h"

#include <cmath>

#include "core/orig_addr.h"
#include "game/collision_internal.h"

namespace omikron::game {

using collision::f;

// First free slot. The original returns its index (lost by the decompiler; `AttachPersoToAreaScene` stores it in Perso+0x512).
int CollisionEntries::addStatic(int id, const Vec3& position) {
  ORIG_ADDR(0x0045dff0);  // AddStaticCollision
  for (size_t i = 0; i < entries_.size(); ++i) {
    if (entries_[i].id != 0) continue;
    ++count_;
    entries_[i] = Entry{id, 0, position};
    return static_cast<int>(i);
  }
  return -1;
}

// The position is not written: it keeps the slot's previous occupant's value.
int CollisionEntries::addDynamic(int id) {
  ORIG_ADDR(0x0045e040);  // AddDynamicCollision
  for (size_t i = 0; i < entries_.size(); ++i) {
    if (entries_[i].id != 0) continue;
    ++count_;
    entries_[i].id = id;
    entries_[i].flags = 1;
    return static_cast<int>(i);
  }
  return -1;
}

// `RemoveDynamicCollision` (0x45e0d0) is the same code.
// Deviation: for an id not in the table the original writes at index == capacity (memory corruption); here nothing happens.
void CollisionEntries::remove(int id) {
  ORIG_ADDR(0x0045e090);  // RemoveStaticCollision
  for (Entry& e : entries_) {
    if (e.id != id) continue;
    --count_;
    e.id = 0;
    return;
  }
}

void CollisionEntries::setPosition(int index, const Vec3& position) {
  ORIG_ADDR(0x0045e110);  // SetCollisionEntryPosition
  if (index < 0 || static_cast<size_t>(index) >= entries_.size()) return;
  entries_[static_cast<size_t>(index)].position = position;
}

bool CollisionEntries::pushed(int index) const {
  ORIG_ADDR(0x0045df30);  // CheckCollisionFlag
  return index >= 0 && static_cast<size_t>(index) < entries_.size() && (entries_[static_cast<size_t>(index)].flags & 2) != 0;
}

// The returned index is lost by the decompiler; `LoadAndActivateSceneByIndex` stores it in Perso+0x510.
int CollisionEntries::addObject(int id) {
  ORIG_ADDR(0x0045e140);  // AddCollisionObject
  for (size_t i = 0; i < objects_.size(); ++i) {
    if (objects_[i] != 0) continue;
    objects_[i] = id;
    return static_cast<int>(i);
  }
  return -1;
}

void CollisionEntries::removeObject(int index) {
  ORIG_ADDR(0x0045e170);  // RemoveCollisionObject
  if (index >= 0 && static_cast<size_t>(index) < objects_.size()) objects_[static_cast<size_t>(index)] = 0;
}

// Each mover sphere (rotated center + position + offset so far) against each sphere of the other object (rotated center +
// entry position): on overlap, push along the line of centers by the XZ penetration depth (height only enters the distance
// correction). `out`: accumulated X/Z offset.
bool CollisionEntries::resolveSphere(const Body& mover, const Body& other, const Entry& e, const Vec3& position, Vec3& out) {
  ORIG_ADDR(0x0045e390);  // ResolveSphereCollision
  float dx = 0.0f, dz = 0.0f;
  bool hit = false;
  for (const formats::TouchSphere& ms : mover.model->touchSpheres) {
    const Vec3 t = collision::transformVector({ms.x, ms.y, ms.z}, *mover.matrix);
    float a = f(static_cast<double>(position[0]) + dx + t[0]);
    const float b = f(static_cast<double>(position[1]) + 0.0 + t[1]);
    float c = f(static_cast<double>(dz) + position[2] + t[2]);
    const float r = ms.radius;
    for (const formats::TouchSphere& os : other.model->touchSpheres) {
      const Vec3 q = collision::transformVector({os.x, os.y, os.z}, *other.matrix);
      const Vec3 center = {f(static_cast<double>(e.position[0]) + q[0]), f(static_cast<double>(e.position[1]) + q[1]), f(static_cast<double>(e.position[2]) + q[2])};
      Vec3 d = {f(static_cast<double>(center[0]) - a), f(static_cast<double>(center[1]) - b), f(static_cast<double>(center[2]) - c)};
      float otherRadius = os.radius;
      float dist = f(std::sqrt(static_cast<double>(d[2]) * d[2] + static_cast<double>(d[1]) * d[1] + static_cast<double>(d[0]) * d[0]));
      if (!(dist <= static_cast<double>(otherRadius) + r)) continue;
      hit = true;
      if (dist <= 0.0001f) {
        d = {0, 0, 0};
      } else {
        d = {f(d[0] / dist), f(d[1] / dist), f(d[2] / dist)};
      }
      if (r < otherRadius) {
        const float k = f(static_cast<double>(dist) - r);
        otherRadius = f(static_cast<double>(otherRadius) - std::sqrt(static_cast<double>(k) * k - static_cast<double>(k) * d[1] * k * d[1]));
      } else {
        const float k = f(static_cast<double>(dist) - otherRadius);
        otherRadius = f(static_cast<double>(r) - std::sqrt(static_cast<double>(k) * k - static_cast<double>(k) * d[1] * k * d[1]));
      }
      dx = f(-(static_cast<double>(d[0]) * otherRadius) + dx);
      dz = f(-(static_cast<double>(d[2]) * otherRadius) + dz);
      a = f(-(static_cast<double>(d[0]) * otherRadius) + a);
      c = f(-(static_cast<double>(d[2]) * otherRadius) + c);
    }
  }
  out = {dx, 0.0f, dz};
  return hit;
}

// Instance objects: the other sphere becomes an XZ ellipse, half-axes `r` along the object's forward (-Z through its matrix)
// and `2r` across; the push is a quarter of the penetration (the two `-0.25` products).
bool CollisionEntries::resolveCapsule(const Body& mover, const Body& other, const Entry& e, const Vec3& position, Vec3& out) {
  ORIG_ADDR(0x0045e690);  // ResolveCapsuleCollision
  float dx = 0.0f, dz = 0.0f;
  bool hit = false;
  for (const formats::TouchSphere& ms : mover.model->touchSpheres) {
    const Vec3 t = collision::transformVector({ms.x, ms.y, ms.z}, *mover.matrix);
    float a = f(static_cast<double>(position[0]) + dx + t[0]);
    float c = f(static_cast<double>(dz) + position[2] + t[2]);
    const float r = ms.radius;
    for (const formats::TouchSphere& os : other.model->touchSpheres) {
      const Vec3 fwd = collision::transformVector({0.0f, 0.0f, -1.0f}, *other.matrix);
      const float width = f(static_cast<double>(os.radius) + os.radius);
      float fVar7 = f(static_cast<double>(f(width * 0.5)) * f(width * 0.5));
      float ex = f(static_cast<double>(e.position[0]) - a);
      float ez = f(static_cast<double>(e.position[2]) - c);
      const float len = f(std::sqrt(static_cast<double>(ez) * ez + static_cast<double>(ex) * ex));
      const float cosine = f((-static_cast<double>(ez) * fwd[2] + -static_cast<double>(ex) * fwd[0]) / len);
      fVar7 = f(static_cast<double>(cosine) * cosine * (static_cast<double>(width) * width - fVar7) + fVar7);
      if (!(static_cast<double>(len) * len <= static_cast<double>(r) * r + fVar7)) continue;
      hit = true;
      if (len <= 0.0001f) {
        ex = 0.0f;
        ez = 0.0f;
      } else {
        ex = f(ex / len);
        ez = f(ez / len);
      }
      float depth;
      if (static_cast<double>(r) * r < fVar7) {
        depth = f(std::sqrt(static_cast<double>(fVar7)) - std::sqrt((static_cast<double>(len) - r) * (static_cast<double>(len) - r) - 0.0));
      } else {
        const double edge = std::sqrt(static_cast<double>(fVar7));
        depth = f(static_cast<double>(r) - std::sqrt((len - edge) * (len - edge) - 0.0));
      }
      const float pushX = f(-(static_cast<double>(ex) * depth));
      dx = f(static_cast<double>(dx) - static_cast<double>(pushX) * -0.25);
      dz = f(static_cast<double>(dz) - -(static_cast<double>(depth) * ez) * -0.25);
      a = f(static_cast<double>(pushX) + a);
      c = f(-(static_cast<double>(depth) * ez) + c);
    }
  }
  out = {dx, 0.0f, dz};
  return hit;
}

// Entries whose max per-axis distance is within the sum of bounding radii are tested (spheres for characters, capsule for
// instance objects). A pushing entry gets flag 2, read by `CheckCollisionFlag`; offsets add up.
void CollisionEntries::resolve(int objectIndex, const Vec3& position, const BodyLookup& bodyOf, Vec3& out) {
  ORIG_ADDR(0x0045e190);  // ResolveCollisions
  if (objectIndex == -1) return;
  currentObject_ = 0;
  Vec3 total = {0, 0, 0};
  Body mover;
  const bool haveMover = bodyOf(objectId(objectIndex), false, mover);
  for (Entry& e : entries_) {
    if (e.id == 0) continue;
    const bool instance = (e.flags & 1) != 0;
    Body other;
    const bool haveOther = bodyOf(e.id, instance, other);
    e.flags &= ~2u;
    if (!haveMover || !haveOther) continue;
    const double dx = std::fabs(static_cast<double>(e.position[0]) - position[0]);
    const float dy = std::fabs(f(static_cast<double>(e.position[1]) - position[1]));
    const float dz = std::fabs(f(static_cast<double>(e.position[2]) - position[2]));
    const double far = std::fmax(std::fmax(dx, dy), dz);
    if (!(far <= static_cast<double>(other.radius) + mover.radius)) continue;
    Vec3 push;
    const bool hit = instance ? resolveCapsule(mover, other, e, position, push) : resolveSphere(mover, other, e, position, push);
    if (!hit) continue;
    e.flags |= 2;
    total = {f(static_cast<double>(push[0]) + total[0]), f(static_cast<double>(push[1]) + total[1]), f(static_cast<double>(push[2]) + total[2])};
    if (instance) currentObject_ = e.id;
  }
  out = total;
}

}  // namespace omikron::game
