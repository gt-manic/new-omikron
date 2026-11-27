#include "game/fight_grid.h"

#include "core/orig_addr.h"
#include "game/collision_math.h"

namespace omikron::game {

namespace {
float f(double v) { return static_cast<float>(v); }
}  // namespace

int FightGrid::allocate(const ObjectRef& object) {
  ORIG_ADDR(0x0045b760);  // AllocateGridCell
  for (int i = 0; i < kCellCount; ++i) {
    Cell& c = cells_[static_cast<size_t>(i)];
    if (c.used) continue;
    c.used = true;
    c.object = object;
    c.objects.fill({});
    c.boxes.fill({});
    c.key = kNoKey;
    c.sync = nullptr;
    return i;
  }
  return -1;
}

// First free slot.
// Deviation: when full, the original writes past the list; the last slot is replaced here.
void FightGrid::addObject(int cell, const ObjectRef& node) {
  ORIG_ADDR(0x0045b8a0);  // AddGridCellObject
  auto& list = cells_[static_cast<size_t>(cell)].objects;
  size_t i = 0;
  while (i + 1 < list.size() && list[i].valid()) ++i;
  list[i] = node;
}

void FightGrid::addBox(int cell, const ObjectRef& box) {
  ORIG_ADDR(0x0045b8e0);  // AddGridCellBox
  auto& list = cells_[static_cast<size_t>(cell)].boxes;
  size_t i = 0;
  while (i + 1 < list.size() && list[i].valid()) ++i;
  list[i] = box;
}

void FightGrid::clearEntries() {
  ORIG_ADDR(0x0045b690);  // ClearGridEntries
  for (int i = 0; i < kCellCount; ++i) {
    if (!cells_[static_cast<size_t>(i)].used) continue;
    cells_[static_cast<size_t>(i)].used = false;
    for (Cell& other : cells_) {
      if (other.used && other.key == i) other.key = kNoKey;
    }
  }
}

void FightGrid::resetFlags() {
  ORIG_ADDR(0x0045b6f0);  // ResetGridCellFlags
  collisionCount = 0;
  for (Cell& c : cells_) {
    if (c.used) c.visited = 0;
  }
}

// `ApplyToObjectChildren` on the partner's root node.
void FightGrid::applyChildren(int cell) {
  ORIG_ADDR(0x0045b920);  // ApplyGridCellChildren
  const Cell& c = cells_[static_cast<size_t>(cell)];
  if (!c.used || c.key == kNoKey) return;
  const Cell& partner = cells_[c.key];
  if (partner.used && partner.visited == 0 && partner.object.valid()) {
    if (partner.sync) partner.sync();
    partner.object.tree->applyTransforms(partner.object.node);
  }
}

// With both cells used: updates this cell's nodes, sets its visited flag, then tests each attack node's sphere (bounds center
// rotated by its world matrix, plus its position) against every partner box, recording up to 16 touching pairs.
// The original computes in x87 precision.
void FightGrid::collide(int cellIndex) {
  ORIG_ADDR(0x0045b960);  // CollideObjectWithGrid
  Cell& c = cells_[static_cast<size_t>(cellIndex)];
  if (!c.used || c.key == kNoKey) return;
  const Cell& partner = cells_[c.key];
  if (!partner.used) return;
  if (c.object.valid()) {
    if (c.sync) c.sync();
    c.object.tree->applyTransforms(c.object.node);
  }
  c.visited = 1;
  for (const ObjectRef& node : c.objects) {
    if (!node.valid()) continue;
    const SceneNode& sn = node.tree->node(node.node);
    const SceneNodeTree::Geometry g = node.tree->geometry(node.node);
    if (!g.source) continue;
    const Vec3 rotated = collision::transformVector({g.source->boundsCenter[0], g.source->boundsCenter[1], g.source->boundsCenter[2]}, sn.worldRotation);
    const Vec3 center = {f(static_cast<double>(sn.renderPosition[0]) + rotated[0]), f(static_cast<double>(sn.renderPosition[1]) + rotated[1]), f(static_cast<double>(sn.renderPosition[2]) + rotated[2])};
    for (const ObjectRef& box : partner.boxes) {
      if (!box.valid()) continue;
      if (sphereInBox(center, g.source->boundsRadius, box) && collisionCount < kMaxPairs) {
        ++collisionCount;
        pairs.push_back({cellIndex, node, box});
      }
    }
  }
}

// `CheckSphereInBox` moves the center into the node's frame (position +0x2C, matrix +0x5C via `RotateVectorByMatrix`) and
// compares the squared distance to the node's `[boxMin, boxMax]` with the squared radius.
double FightGrid::boxDistance2(const Vec3& center, const ObjectRef& box) {
  const SceneNode& sn = box.tree->node(box.node);
  const SceneNodeTree::Geometry g = box.tree->geometry(box.node);
  if (!g.source) return 1e30;
  const Vec3 rel = {f(static_cast<double>(center[0]) - sn.renderPosition[0]), f(static_cast<double>(center[1]) - sn.renderPosition[1]), f(static_cast<double>(center[2]) - sn.renderPosition[2])};
  const Vec3 l = collision::rotateVector(rel, sn.worldRotation);
  double d = 0;
  const auto axis = [&](float v, float lo, float hi) {
    if (v < lo) {
      d += (static_cast<double>(v) - lo) * (static_cast<double>(v) - lo);
    } else if (hi <= v) {
      d += (static_cast<double>(v) - hi) * (static_cast<double>(v) - hi);
    }
  };
  axis(l[0], g.source->boxMin[0], g.source->boxMax[0]);
  axis(l[1], g.source->boxMin[1], g.source->boxMax[1]);
  axis(l[2], g.source->boxMin[2], g.source->boxMax[2]);
  return d;
}

bool FightGrid::sphereInBox(const Vec3& center, float radius, const ObjectRef& box) {
  ORIG_ADDR(0x0045bb20);  // CheckSphereInBox
  if (!box.tree->geometry(box.node).source) return false;
  return !(static_cast<double>(radius) * radius < boxDistance2(center, box));
}

}  // namespace omikron::game
