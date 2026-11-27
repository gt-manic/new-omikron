#include <algorithm>
#include <cmath>
#include <limits>

#include "core/orig_addr.h"
#include "game/effect_system.h"
#include "render/projection.h"

namespace omikron::game {

namespace {

float f(double v) { return static_cast<float>(v); }

constexpr int kMaxDepth = 8;  // path parents chain (a path that is its own parent would never end)

// `RotateVectorByMatrix` (0x442df0): by matrix rows.
std::array<float, 3> rotate(const std::array<float, 3>& v, const Mat3& m) {
  const double x = v[0], y = v[1], z = v[2];
  return {f(m[1] * y + m[2] * z + m[0] * x), f(m[3] * x + m[4] * y + m[5] * z), f(m[7] * y + m[6] * x + m[8] * z)};
}

}  // namespace

int EffectSystem::bankOf(uint32_t areaId) const {
  for (int b = 1; b <= kBankCount; ++b)
    if (banks_[static_cast<size_t>(b)].used && banks_[static_cast<size_t>(b)].areaId == areaId) return b;
  return -1;
}

// Type 1: the path with this id in the bank; type 2: root of the character model whose name's first three letters (uppercase)
// match the id (looked up by the host); type 3: the fixed frame `0x008F5EA0` (all zero, never written) unless id is -1.
// Id -1 refers to nothing.
EffectSystem::Resource EffectSystem::findResource(const Bank& bank, int type, int id) const {
  ORIG_ADDR(0x00450fc0);  // FindSceneResource
  Resource r;
  if (id == -1) return r;
  if (type == 1) {
    for (size_t i = 0; i < bank.paths.size(); ++i) {
      if (bank.paths[i].def.id == id) {
        r.type = 1;
        r.path = static_cast<int>(i);
        r.valid = true;
        return r;
      }
    }
  } else if (type == 2) {
    ParentFrame frame;
    if (persoParent && persoParent(id, frame)) {
      r.type = 2;
      r.code = id;
      r.valid = true;
    }
  } else if (type == 3) {
    r.type = 3;
    r.valid = true;
  }
  return r;
}

// Resolves the path's node group (by id), the path's parent and each node's parent (type-1 parents recursively), then the
// current node: the first, or the second-to-last when flag 8 (reverse) is already set; its position follows.
void EffectSystem::resolvePath(Bank& bank, int pathIndex, int depth) {
  ORIG_ADDR(0x00451220);  // ResolvePathNodeResources
  if (pathIndex < 0 || depth > kMaxDepth) return;
  PathRuntime& path = bank.paths[static_cast<size_t>(pathIndex)];
  path.group = -1;
  if (path.def.groupId != -1) {
    for (size_t g = 0; g < bank.groups.size(); ++g) {
      if (bank.groups[g].def.id == path.def.groupId) {
        path.group = static_cast<int>(g);
        break;
      }
    }
  }
  if (path.group < 0) return;
  path.parent = findResource(bank, path.def.parentType, path.def.parentId);
  if (path.def.parentType == 1 && path.parent.valid) resolvePath(bank, path.parent.path, depth + 1);
  GroupRuntime& group = bank.groups[static_cast<size_t>(path.group)];
  for (size_t n = 0; n < group.def.nodes.size(); ++n) {
    const formats::SfxNode& node = group.def.nodes[n];
    group.nodes[n].parent = findResource(bank, node.parentType, node.parentId);
    if (node.parentType == 1 && group.nodes[n].parent.valid) resolvePath(bank, group.nodes[n].parent.path, depth + 1);
  }
  const int count = static_cast<int>(group.def.nodes.size());
  path.node = (path.def.flags & 8) == 0 ? 0 : (count - 2 < 0 ? -1 : count - 2);
  if (path.node >= 0 && path.node < count) path.position = pathNodePosition(bank, pathIndex, group, path.node, depth);
}

// Sum of all durations but the last (`GetPathTotalLength`, 0x450c40, and inline in `ActivatePathRuntimeState`); a single node
// gives its own duration.
float EffectSystem::groupLength(const GroupRuntime& group) const {
  const size_t count = group.def.nodes.size();
  if (count < 1) return 0;
  if (count == 1) return group.def.nodes[0].duration;
  double total = 0;  // the sum stays in an x87 register: rounded to `float` once, when stored
  for (size_t i = 0; i + 1 < count; ++i) total += group.def.nodes[i].duration;
  return f(total);
}

// Resolves the path, sets it active (flag 1), activates inactive type-1 parents recursively, restarts time at 0, sets reverse
// (flag 8) from bit 4, starts the first pass, sets flag 0x20 for a non-zero delay and recomputes the group length.
// A group without nodes activates nothing.
void EffectSystem::activatePath(Bank& bank, int pathIndex, int depth) {
  ORIG_ADDR(0x00451340);  // ActivatePathRuntimeState
  if (pathIndex < 0 || depth > kMaxDepth) return;
  resolvePath(bank, pathIndex);
  PathRuntime& path = bank.paths[static_cast<size_t>(pathIndex)];
  if (path.group < 0) return;
  GroupRuntime& group = bank.groups[static_cast<size_t>(path.group)];
  if (group.def.nodes.empty()) return;
  path.def.flags |= 1;
  if (path.def.parentType == 1 && path.parent.valid && (bank.paths[static_cast<size_t>(path.parent.path)].def.flags & 1) == 0) activatePath(bank, path.parent.path, depth + 1);
  for (size_t n = 0; n < group.def.nodes.size(); ++n) {
    const NodeRuntime& nr = group.nodes[n];
    if (group.def.nodes[n].parentType == 1 && nr.parent.valid && (bank.paths[static_cast<size_t>(nr.parent.path)].def.flags & 1) == 0) activatePath(bank, nr.parent.path, depth + 1);
  }
  PathRuntime& again = bank.paths[static_cast<size_t>(pathIndex)];  // (the vector keeps its size, the reference stays valid)
  again.def.time = 0;
  if ((again.def.flags & 4) == 0) again.def.flags &= ~8u;
  else again.def.flags |= 8u;
  again.def.pass = 1;
  if (again.def.delay != 0.0f) again.def.flags |= 0x20;
  group.def.totalLength = groupLength(group);
}

// A node uses its parent's frame, unless the path has a parent and the node is not absolute (type 0): then the path's.
// A type-0 frame leaves the position as is; otherwise it is rotated by the parent matrix
// (`ComputePathNodeOrientationMatrix`) and added to the parent point.
std::array<float, 3> EffectSystem::pathNodePosition(const Bank& bank, int pathIndex, const GroupRuntime& group, int nodeIndex, int depth) const {
  ORIG_ADDR(0x00450330);  // GetPathPosition
  const formats::SfxNode& node = group.def.nodes[static_cast<size_t>(nodeIndex)];
  Resource resource = group.nodes[static_cast<size_t>(nodeIndex)].parent;
  int type = node.parentType;
  if (pathIndex >= 0) {
    const PathRuntime& path = bank.paths[static_cast<size_t>(pathIndex)];
    if (path.def.parentType != 0 && node.parentType != 0) {
      type = path.def.parentType;
      resource = path.parent;
    }
  }
  if (type == 0) return node.position;
  std::array<float, 3> point = {};
  Mat3 matrix = kIdentity3;
  if (depth <= kMaxDepth) pointAndMatrix(bank, resource, point, matrix, depth + 1);
  const std::array<float, 3> rotated = rotate(node.position, matrix);
  return {f(static_cast<double>(rotated[0]) + point[0]), f(static_cast<double>(rotated[1]) + point[1]), f(static_cast<double>(rotated[2]) + point[2])};
}

// Parent point and matrix: a path (current position; its tangent's matrix), a character (position and world matrix), the
// fixed frame (origin; `BuildDirectionMatrix(0, 0, 0, 0)`, whose pitch is NaN: a type-3 node under a parentless path gets NaN
// positions, as in the original).
// Deviation: without a resource, origin and identity; the original leaves stack garbage.
void EffectSystem::pointAndMatrix(const Bank& bank, const Resource& resource, std::array<float, 3>& point, Mat3& matrix, int depth) const {
  ORIG_ADDR(0x00450200);  // GetPathPoint
  ORIG_ADDR(0x00450280);  // ComputePathNodeOrientationMatrix
  if (!resource.valid) return;
  if (resource.type == 1) {
    const PathRuntime& parent = bank.paths[static_cast<size_t>(resource.path)];
    point = parent.position;
    if (parent.group < 0 || parent.node < 0) return;
    const std::array<float, 3> tangent = pathTangent(bank, resource.path, depth);
    const float angle = (parent.def.flags & 0x80) ? interpolatedPathAngle(bank, resource.path, depth) : 0.0f;
    matrix = render::buildDirectionMatrix(tangent[0], tangent[1], tangent[2], angle);
  } else if (resource.type == 2) {
    ParentFrame frame;
    if (persoParent && persoParent(resource.code, frame)) {
      point = frame.position;
      matrix = frame.matrix;
    }
  } else if (resource.type == 3) {
    point = {0, 0, 0};
    matrix = render::buildDirectionMatrix(0, 0, 0, 0);
  }
}

EffectSystem::PathProbeResult EffectSystem::probePath(const std::vector<PathProbe>& probes, size_t index) const {
  Bank bank;
  bank.used = true;
  auto parentOf = [&](int type, int id) {
    Resource r;
    if (type != 1) return r;
    for (size_t j = 0; j < probes.size(); ++j)
      if (probes[j].def.id == id) {
        r.type = 1;
        r.path = static_cast<int>(j);
        r.valid = true;
      }
    return r;
  };
  for (size_t i = 0; i < probes.size(); ++i) {
    GroupRuntime group;
    group.def.id = static_cast<int32_t>(i);
    group.def.nodes = probes[i].nodes;
    for (const formats::SfxNode& n : probes[i].nodes) group.nodes.push_back({parentOf(n.parentType, n.parentId)});
    bank.groups.push_back(std::move(group));
    PathRuntime path;
    path.def = probes[i].def;
    path.group = static_cast<int>(i);
    path.node = probes[i].node;
    path.position = probes[i].position;
    path.parent = parentOf(path.def.parentType, path.def.parentId);
    bank.paths.push_back(std::move(path));
  }
  PathProbeResult out;
  const int i = static_cast<int>(index);
  out.tangent = pathTangent(bank, i, 0);
  out.angle = interpolatedPathAngle(bank, i, 0);
  Resource self;
  self.type = 1;
  self.path = i;
  self.valid = true;
  std::array<float, 3> point = {};
  pointAndMatrix(bank, self, point, out.matrix, 0);
  return out;
}

// Distance between the group's first and last nodes: positions without path (`GetPathPosition(0, ...)`), deltas rounded to
// `float`, sum of squares and root in x87, compared with 1.968504 (0x004bc52c). `GetPathTangent` inlines the same for node 0.
bool EffectSystem::pathClosed(const Bank& bank, const GroupRuntime& group, int depth) const {
  ORIG_ADDR(0x00450530);  // GetPathDistance
  const int count = static_cast<int>(group.def.nodes.size());
  if (count < 1) return false;
  const std::array<float, 3> a = pathNodePosition(bank, -1, group, 0, depth);
  const std::array<float, 3> b = pathNodePosition(bank, -1, group, count - 1, depth);
  double sum = 0;
  for (int k = 0; k < 3; ++k) {
    const double d = f(static_cast<double>(b[static_cast<size_t>(k)]) - a[static_cast<size_t>(k)]);
    sum += d * d;
  }
  return !(std::sqrt(sum) >= static_cast<double>(1.968504f));  // `FCOMP` + C0: a NaN (unordered) distance counts as closed
}

// Tangent from the current node's two neighbours (current and next, or previous and current in reverse), negated in reverse.
// Smoothed (flag 0x40): ratio `r` = distance from the path position to the first node's RAW position (without its frame) over
// the segment length; below half, weight `r + 0.5` on this segment's tangent and `0.5 - r` on the previous one; above,
// `1.5 - r` and the next one. At the ends (node `index` 0 or last), the neighbour segment wraps if the path is closed, else is
// null (repeated node). The X delta stays in an x87 register for the length. Comparisons follow x87: NaN sets C0 and C3.
// Machine-code goldens: `tools/gen_path_tangent_golden.py`.
// Deviation: fewer than two nodes gives zero; the original reads nodes outside the group.
std::array<float, 3> EffectSystem::pathTangent(const Bank& bank, int pathIndex, int depth) const {
  ORIG_ADDR(0x00450940);  // GetPathTangent
  const PathRuntime& path = bank.paths[static_cast<size_t>(pathIndex)];
  const GroupRuntime& group = bank.groups[static_cast<size_t>(path.group)];
  const int count = static_cast<int>(group.def.nodes.size());
  if (count < 2) return {0, 0, 0};
  const bool reverse = (path.def.flags & 8) != 0;
  const int first = reverse ? path.node - 1 : path.node;
  const int second = reverse ? path.node : path.node + 1;
  if (first < 0 || second >= count) return {0, 0, 0};
  const std::array<float, 3> a = pathNodePosition(bank, pathIndex, group, first, depth);
  const std::array<float, 3> b = pathNodePosition(bank, pathIndex, group, second, depth);
  const double dx = static_cast<double>(b[0]) - a[0];
  std::array<float, 3> d = {f(dx), f(static_cast<double>(b[1]) - a[1]), f(static_cast<double>(b[2]) - a[2])};
  if (path.def.flags & 0x40) {
    const float length = f(std::sqrt(dx * dx + static_cast<double>(d[1]) * d[1] + static_cast<double>(d[2]) * d[2]));
    const std::array<float, 3>& raw = group.def.nodes[static_cast<size_t>(first)].position;
    const double ex = static_cast<double>(path.position[0]) - raw[0], ey = static_cast<double>(path.position[1]) - raw[1], ez = static_cast<double>(path.position[2]) - raw[2];
    const float distance = f(std::sqrt(ex * ex + ey * ey + ez * ez));
    if (length > 0.0f) {
      const double r = static_cast<double>(distance) / length;
      float w;
      int from, to;  // the other tangent: position of `to` minus position of `from`
      if (!(r >= 0.5)) {  // C0: a NaN ratio takes this branch
        w = f(r - -0.5);
        to = first;
        if (group.def.nodes[static_cast<size_t>(first)].index != 0) from = first - 1;
        else from = pathClosed(bank, group, depth) ? count - 2 : first;
      } else {
        w = f(1.5 - r);
        from = second;
        if (group.def.nodes[static_cast<size_t>(second)].index != count - 1) to = second + 1;
        else to = pathClosed(bank, group, depth) ? 1 : second;
      }
      if (from >= 0 && from < count && to >= 0 && to < count) {
        const std::array<float, 3> p = pathNodePosition(bank, pathIndex, group, from, depth);
        const std::array<float, 3> q = pathNodePosition(bank, pathIndex, group, to, depth);
        const double k = 1.0 - static_cast<double>(w);
        for (size_t c = 0; c < 3; ++c) d[c] = f((static_cast<double>(q[c]) - p[c]) * k + static_cast<double>(w) * d[c]);
      }
    }
  }
  if (reverse) d = {-d[0], -d[1], -d[2]};
  return d;
}

// Bank angle at the node: nodes A, B, C (previous, current, next; at index 0 they wrap if the path is closed, else the first
// three from the current one; at the last node, wrap or the last three), c = (B - A) x (C - B), angle `acos(c.y / |c|)` in
// degrees, negated when (C - B).y is below (B - A).y, brought into [-90, 90] (below -89.5: negated). Fewer than three nodes or
// null c: 0. Rounding follows x87 (each segment's X and Z deltas and the product's Z kept in registers). Constants
// 0x004bc520-0x004bc548; machine-code goldens: `tools/gen_path_tangent_golden.py`.
float EffectSystem::pathAngle(const Bank& bank, int pathIndex, int node, int depth) const {
  ORIG_ADDR(0x00450630);  // CalculatePathAngle
  const PathRuntime& path = bank.paths[static_cast<size_t>(pathIndex)];
  const GroupRuntime& group = bank.groups[static_cast<size_t>(path.group)];
  const int count = static_cast<int>(group.def.nodes.size());
  if (count < 3 || node < 0 || node >= count) return 0.0f;
  int ia, ib, ic;
  const int32_t index = group.def.nodes[static_cast<size_t>(node)].index;
  if (index == 0) {
    if (pathClosed(bank, group, depth)) ia = count - 2, ib = node, ic = node + 1;
    else ia = node, ib = node + 1, ic = node + 2;
  } else if (index == count - 1) {
    if (pathClosed(bank, group, depth)) ia = node - 1, ib = node, ic = 1;
    else ia = node - 2, ib = node - 1, ic = node;
  } else {
    ia = node - 1, ib = node, ic = node + 1;
  }
  if (ia < 0 || ib < 0 || ic < 0 || ia >= count || ib >= count || ic >= count) return 0.0f;  // Deviation: original reads out of bounds
  const std::array<float, 3> A = pathNodePosition(bank, pathIndex, group, ia, depth);
  const std::array<float, 3> B = pathNodePosition(bank, pathIndex, group, ib, depth);
  const std::array<float, 3> C = pathNodePosition(bank, pathIndex, group, ic, depth);
  const double u0 = static_cast<double>(B[0]) - A[0], u2 = static_cast<double>(B[2]) - A[2];
  const double u1 = f(static_cast<double>(B[1]) - A[1]);
  const double v0 = f(static_cast<double>(C[0]) - B[0]), v1 = f(static_cast<double>(C[1]) - B[1]);
  const double v2 = static_cast<double>(C[2]) - B[2];
  const double cx = f(v2 * u1 - v1 * u2), cy = f(v0 * u2 - v2 * u0), cz = u0 * v1 - v0 * u1;
  const float length = f(std::sqrt(cx * cx + cy * cy + cz * cz));
  if (length == 0.0f || std::isnan(length)) return 0.0f;  // C3: a NaN (unordered) length also gives 0
  double angle = f(std::acos(cy / length) * 57.29577951308232);
  if (!(v1 - u1 >= 0.0)) angle = -angle;  // C0
  if (angle > 90.0) angle -= 180.0;
  else if (angle < -90.0) angle -= -180.0;
  if (angle < -89.5) angle = -angle;
  return f(angle);
}

// Current node's angle; with flag 0x100, blended with the next node's (previous in reverse) by the ratio of the distance from
// the path position to the current node's RAW position over the segment length (null length: current angle). Read by
// `ComputePathNodeOrientationMatrix` when the path has flag 0x80. Machine-code goldens: `tools/gen_path_tangent_golden.py`.
float EffectSystem::interpolatedPathAngle(const Bank& bank, int pathIndex, int depth) const {
  ORIG_ADDR(0x00450830);  // ComputeInterpolatedPathAngle
  const PathRuntime& path = bank.paths[static_cast<size_t>(pathIndex)];
  const GroupRuntime& group = bank.groups[static_cast<size_t>(path.group)];
  const int count = static_cast<int>(group.def.nodes.size());
  const int cur = path.node;
  const int other = (path.def.flags & 8) ? cur - 1 : cur + 1;
  if (cur < 0 || cur >= count || other < 0 || other >= count) return 0.0f;  // Deviation: the original reads outside the group
  const std::array<float, 3> p = pathNodePosition(bank, pathIndex, group, cur, depth);
  const std::array<float, 3> q = pathNodePosition(bank, pathIndex, group, other, depth);
  const double d0 = f(static_cast<double>(q[0]) - p[0]), d1 = f(static_cast<double>(q[1]) - p[1]), d2 = f(static_cast<double>(q[2]) - p[2]);
  const float a0 = pathAngle(bank, pathIndex, cur, depth);
  if ((path.def.flags & 0x100) == 0) return a0;
  const float a1 = pathAngle(bank, pathIndex, other, depth);
  const float length = f(std::sqrt(d0 * d0 + d1 * d1 + d2 * d2));
  const std::array<float, 3>& raw = group.def.nodes[static_cast<size_t>(cur)].position;
  const double ex = static_cast<double>(path.position[0]) - raw[0], ey = static_cast<double>(path.position[1]) - raw[1], ez = static_cast<double>(path.position[2]) - raw[2];
  const float distance = f(std::sqrt(ex * ex + ey * ey + ez * ez));
  if (!(length > 0.0f)) return a0;
  const double r = f(static_cast<double>(distance) / length);
  return f(r * a1 + (1.0 - r) * a0);
}

// Walks segment durations (in node order, or backwards from the last in reverse) to the one containing the path time;
// position interpolates its two ends (`GetPathPosition`), the current node is the one it starts from. One node: its position.
void EffectSystem::seekPath(Bank& bank, int pathIndex) {
  ORIG_ADDR(0x00450e50);  // SeekPathPositionByDistance
  PathRuntime& path = bank.paths[static_cast<size_t>(pathIndex)];
  if (path.group < 0) return;
  const GroupRuntime& group = bank.groups[static_cast<size_t>(path.group)];
  const int count = static_cast<int>(group.def.nodes.size());
  if (count < 1) return;
  const float time = path.def.time;
  std::array<float, 3> position;
  int node;
  if (count == 1) {
    node = 0;
    position = pathNodePosition(bank, pathIndex, group, 0);
  } else {
    float elapsed = 0;  // local_8
    float duration;     // fVar1
    int a, b;
    if ((path.def.flags & 8) == 0) {
      a = 0;
      duration = group.def.nodes[0].duration;
      double reach = duration;  // `duration + elapsed` is not rounded for the compare (x87), `elapsed` is on each store
      while (reach < time && a + 1 < count - 1) {  // Deviation: the original has no bound; a pass's time stays below the total duration
        elapsed = f(static_cast<double>(duration) + elapsed);
        ++a;
        duration = group.def.nodes[static_cast<size_t>(a)].duration;
        reach = static_cast<double>(duration) + elapsed;
      }
      b = a + 1;
    } else {
      a = count - 1;
      duration = count >= 2 ? group.def.nodes[static_cast<size_t>(count - 2)].duration : 0.0f;
      double reach = duration;
      while (reach < time && a - 1 > 0) {
        elapsed = f(static_cast<double>(duration) + elapsed);
        --a;
        duration = a >= 1 ? group.def.nodes[static_cast<size_t>(a - 1)].duration : 0.0f;
        reach = static_cast<double>(duration) + elapsed;
      }
      b = a - 1;
    }
    float t = 0;
    if (duration > 0.0f) t = f((static_cast<double>(time) - elapsed) / duration);
    const std::array<float, 3> pa = pathNodePosition(bank, pathIndex, group, a);
    const std::array<float, 3> pb = pathNodePosition(bank, pathIndex, group, b);
    for (size_t k = 0; k < 3; ++k) position[k] = f((static_cast<double>(pb[k]) - pa[k]) * t + pa[k]);
    node = a;
  }
  path.node = node;
  path.position = position;
}

// Advances time by `dt`. Waiting (flag 0x20): time restarts at 0 and the wait ends once the path delay is reached. Otherwise,
// at the end of the group: the path stops (false) when its passes are used up; a round trip (flag 0x10) flips direction; time
// restarts at 0 and the next pass begins (999 passes: endless).
bool EffectSystem::advancePath(Bank& bank, int pathIndex) {
  ORIG_ADDR(0x00450d60);  // AdvancePath
  PathRuntime& path = bank.paths[static_cast<size_t>(pathIndex)];
  if (path.group < 0) return true;
  GroupRuntime& group = bank.groups[static_cast<size_t>(path.group)];
  const float time = f(static_cast<double>(dt_) + path.def.time);
  path.def.time = time;
  uint32_t flags = path.def.flags;
  if ((flags & 0x20) == 0) {
    if (group.def.totalLength <= time) {
      const int pass = path.def.pass, maxPasses = path.def.maxPasses;
      if (maxPasses <= pass) return false;
      if (flags & 0x10) {
        flags = (~flags & 8) == 0 ? flags & ~8u : flags | 8u;
        path.def.flags = flags;
        group.def.totalLength = groupLength(group);
      }
      path.def.time = 0;
      if (maxPasses != 999) path.def.pass = pass + 1;
    }
  } else if (path.def.delay <= time) {
    path.def.time = 0;
    path.def.flags = flags & ~0x20u;
    return true;
  }
  return true;
}

void EffectSystem::activateObjectPaths(int objectId) {
  ORIG_ADDR(0x00451470);  // ActivateObjectPathsById
  if (activeBank_ < 1 || activeBank_ > kBankCount) return;
  Bank& bank = banks_[static_cast<size_t>(activeBank_)];
  if (!bank.used || !bank.hasPaths) return;
  for (size_t i = 0; i < bank.paths.size(); ++i) {
    if (bank.paths[i].def.objectSet == 0 && bank.paths[i].def.objectId == objectId) activatePath(bank, static_cast<int>(i));
  }
}

void EffectSystem::setPathActive(int pathId, bool active) {
  ORIG_ADDR(0x0041bd40);
  if (pathId == -1) return;  // Deviation: `FindScenePathById(-1)` finds nothing and the original then clears address 0
  if (activeBank_ < 1 || activeBank_ > kBankCount) return;
  Bank& bank = banks_[static_cast<size_t>(activeBank_)];
  if (!bank.used || !bank.hasPaths) return;
  for (size_t i = 0; i < bank.paths.size(); ++i) {
    if (bank.paths[i].def.id != pathId) continue;
    if (active) activatePath(bank, static_cast<int>(i));
    else bank.paths[i].def.flags &= ~1u;  // `SetScenePathFlag(path, 1, 0)`
    return;
  }
}

// For each bank (1 then 2, `g_dwActiveSceneBankIndex` set to it during the loop) and each active path: unless waiting, updates
// its position and spawns the path's effect there (or, without one, its node's: current, or previous in reverse); then the path
// advances and stops (flag 1 cleared) when its passes are used up.
void EffectSystem::updatePaths(float dt) {
  ORIG_ADDR(0x00451600);  // UpdateActiveScenePaths
  dt_ = dt;
  const int saved = activeBank_;
  for (int b = 1; b <= kBankCount; ++b) {
    activeBank_ = b;
    Bank& bank = banks_[static_cast<size_t>(b)];
    if (!bank.used || !bank.hasPaths) continue;
    for (size_t i = 0; i < bank.paths.size(); ++i) {
      PathRuntime* path = &bank.paths[i];
      if ((path->def.flags & 1) == 0) continue;
      if ((path->def.flags & 0x20) == 0) {
        seekPath(bank, static_cast<int>(i));
        int effect = path->def.effect;
        if (effect < 1 && path->group >= 0) {
          const GroupRuntime& group = bank.groups[static_cast<size_t>(path->group)];
          const int node = (path->def.flags & 8) == 0 ? path->node : path->node - 1;
          effect = node >= 0 && node < static_cast<int>(group.def.nodes.size()) ? group.def.nodes[static_cast<size_t>(node)].effect : 0;
        }
        if (effect > 0) {
          for (const formats::SfxSlot& slot : bank.data->slots) {
            if (slot.id == effect) {
              spawnEmitter(b, slot, path->position, 0);
              break;
            }
          }
        }
      }
      if (!advancePath(bank, static_cast<int>(i))) bank.paths[i].def.flags &= ~1u;
    }
  }
  activeBank_ = saved;
}

}  // namespace omikron::game
