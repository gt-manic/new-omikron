#include "game/collision_query.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "core/orig_addr.h"
#include "game/collision_internal.h"

namespace omikron::game {

using collision::VertexView;

using collision::clampByMask;
using collision::dominantAxis;
using collision::dot3;
using collision::f;
using collision::insidePolygon;
using collision::sub;

// The original's mesh argument is ignored. The query box is the column [x ± radius] × [y, +inf) × [z ± radius] (the ray goes
// from (x, y, z) toward +Y, which is down). `threshold`: gap under which two scenes count as equally close.
CollisionQueries::Pick CollisionQueries::pickNearestObject(float x, float y, float z, float radius, float threshold) const {
  ORIG_ADDR(0x00443560);  // PickNearestObject
  ObjectQuery q;
  const float box[6] = {f(static_cast<double>(x) - radius), f(static_cast<double>(radius) + x), y, FLT_MAX, f(static_cast<double>(z) - radius), f(static_cast<double>(radius) + z)};
  q.point = {x, y, z};
  q.radius = radius;
  q.best = FLT_MAX;
  Pick out;
  out.isSingle = true;
  world_.queryObjectsInBox(box, [&](const ObjectView& v) { recordNearestObjectHit(q, v); });
  if (q.distB != FLT_MAX) {
    if (std::fabs(q.distB - q.distA) < threshold) out.isSingle = false;
    if (q.distB < q.distA) {
      q.distA = q.distB;
      q.extA = q.extB;
      q.normalA = q.normalB;
      q.hitA = q.hitB;
      q.nodeA = q.nodeB;
      q.typeA = q.typeB;
    }
  }
  if (q.distA == FLT_MAX) return out;
  const ObjectView a = world_.view(q.nodeA);
  const Vec3 pos = a.position();
  const Vec3 h = collision::transformVector(q.hitA, a.matrix());
  out.node = q.nodeA;
  out.distance = q.distA;
  out.ext = q.extA;
  out.normal = q.normalA;
  out.hit = {f(static_cast<double>(h[0]) + pos[0]), f(static_cast<double>(h[1]) + pos[1]), f(static_cast<double>(h[2]) + pos[2])};
  out.type = q.typeA + 1;
  return out;
}

// Keeps the best hit (and the best from another scene). Nodes with a script-set matrix (bit 0x80000) go through
// `IntersectObjectSimple` (segment sweep), the others through culling of the polygons under the point.
void CollisionQueries::recordNearestObjectHit(ObjectQuery& q, const ObjectView& node) const {
  ORIG_ADDR(0x00443810);  // RecordNearestObjectHit
  if (node.flags() & 0x41) return;
  const float before = q.best;
  if (!(node.flags() & kNodeRotationSetFlag)) {
    const Vec3& p = node.position();
    q.local = {f(static_cast<double>(q.point[0]) - p[0]), f(static_cast<double>(q.point[1]) - p[1]), f(static_cast<double>(q.point[2]) - p[2])};
    cullPolygonsToBounds(q, node);
  } else {
    q.start = q.point;
    q.end = {q.point[0], FLT_MAX, q.point[2]};
    q.dir = {0.0f, 1.0f, 0.0f};
    intersectObjectSimple(q, node);
  }
  if (before == q.best) return;
  const auto record = [&](Vec3& normal, Vec3& hitPos, int& type) {
    normal = collision::transformVector(q.hitNormal, node.matrix());
    type = q.hitKind;
    hitPos = q.hit;
  };
  if (q.sceneA == 0) {
    q.sceneA = node.ref.scene;
    q.nodeA = node.ref;
    q.distA = q.best;
    q.extA = q.best2;
  } else {
    if (q.sceneA != node.ref.scene) {
      q.sceneB = node.ref.scene;
      if (q.distB <= q.best) return;
      q.distB = q.best;
      q.extB = q.best2;
      q.nodeB = node.ref;
      record(q.normalB, q.hitB, q.typeB);
      return;
    }
    if (q.distA <= q.best) return;
    q.distA = q.best;
    q.extA = q.best2;
    q.nodeA = node.ref;
  }
  record(q.normalA, q.hitA, q.typeA);
}

// Outcode of each vertex against the column (x ± radius, y, z ± radius), then `RaycastPolygon` for polygons no side rejects.
void CollisionQueries::cullPolygonsToBounds(ObjectQuery& q, const ObjectView& node) const {
  ORIG_ADDR(0x00498b10);  // CullPolygonsToBounds
  const VertexView verts = node.vertices();
  if (verts.base == nullptr) return;
  const float r = q.radius;
  const float minX = f(static_cast<double>(q.local[0]) - r), maxX = f(static_cast<double>(r) + q.local[0]);
  const float y = q.local[1];
  const float minZ = f(static_cast<double>(q.local[2]) - r), maxZ = f(static_cast<double>(r) + q.local[2]);
  std::vector<uint8_t> code(node.vertexCount(), 0);
  for (uint32_t i = 0; i < node.vertexCount(); ++i) {
    const float* v = verts.at(i);
    uint8_t c = maxX < v[0] ? 1 : 0;
    if (v[0] < minX) c |= 2;
    if (v[1] < y) c |= 8;
    if (maxZ < v[2]) c |= 0x10;
    if (v[2] < minZ) c |= 0x20;
    code[i] = c;
  }
  for (uint32_t t = 0; t < node.triangleCount(); ++t) {
    const formats::Triangle& tri = node.triangle(t);
    if ((code[tri.v[1]] & code[tri.v[0]] & code[tri.v[2]]) == 0) raycastPolygon(q, {tri.normal[0], tri.normal[1], tri.normal[2]}, tri.v, 3, verts);
  }
  for (uint32_t t = 0; t < node.quadCount(); ++t) {
    const formats::Quad& quad = node.quad(t);
    if ((code[quad.v[3]] & code[quad.v[0]] & code[quad.v[1]] & code[quad.v[2]]) == 0) raycastPolygon(q, {quad.normal[0], quad.normal[1], quad.normal[2]}, quad.v, 4, verts);
  }
}

// The ray goes from the point (node space) toward +Y (down); only upward-facing polygons (normal y < 0) count. Inside the
// polygon the hit is the plane distance minus the sphere radius. Outside, the nearest edge is tested against the sphere (a ray
// up from its closest point), hit type 1.
void CollisionQueries::raycastPolygon(ObjectQuery& q, const Vec3& n, const uint16_t* idx, int count, const VertexView& verts) const {
  ORIG_ADDR(0x00498e00);  // RaycastPolygon
  if (!(n[1] < -0.0001f)) return;
  const float lx = q.local[0], lz = q.local[2];
  const float* v0 = verts.at(idx[0]);
  const float dist = f(static_cast<double>(lx) * n[0] + static_cast<double>(n[1]) * q.local[1] + static_cast<double>(n[2]) * lz + -(static_cast<double>(v0[2]) * n[2] + static_cast<double>(v0[1]) * n[1] + static_cast<double>(v0[0]) * n[0]));
  if (!(0.0f <= dist)) return;
  float t = f(-static_cast<double>(dist) / n[1]);
  const float py = f(static_cast<double>(q.local[1]) + t);
  const int axis = dominantAxis(n);
  if (!insidePolygon(verts, idx, count, axis, {lx, py, lz})) {
    float bestD = FLT_MAX, bestParam = 0;
    Vec3 segEnd = {0, 0, 0}, segStart = {0, 0, 0};
    for (int i = 0; i < count; ++i) {
      const int next = (i + 1) == count ? 0 : i + 1;
      const float* a = verts.at(idx[i]);
      const float* b = verts.at(idx[next]);
      const Vec3 e = {f(static_cast<double>(b[0]) - a[0]), f(static_cast<double>(b[1]) - a[1]), f(static_cast<double>(b[2]) - a[2])};
      float len2 = f(static_cast<double>(e[2]) * e[2] + static_cast<double>(e[1]) * e[1] + static_cast<double>(e[0]) * e[0]);
      float s = 0.0f;
      if (!(len2 <= 0.0001f)) s = f(-(((static_cast<double>(a[2]) - lz) * e[2] + (static_cast<double>(a[1]) - py) * e[1] + (static_cast<double>(a[0]) - lx) * e[0]) / len2));
      float px = a[0], pyy = a[1], pz = a[2];
      if (0.0f < s) {
        px = b[0], pyy = b[1], pz = b[2];
        if (s < 1.0f) {
          px = f(static_cast<double>(s) * e[0] + a[0]);
          pyy = f(static_cast<double>(s) * e[1] + a[1]);
          pz = f(static_cast<double>(s) * e[2] + a[2]);
        }
      }
      const float d2 = f((static_cast<double>(pz) - lz) * (static_cast<double>(pz) - lz) + (static_cast<double>(pyy) - py) * (static_cast<double>(pyy) - py) + (static_cast<double>(px) - lx) * (static_cast<double>(px) - lx));
      if (d2 < bestD) {
        segEnd = {b[0], b[1], b[2]};
        segStart = {a[0], a[1], a[2]};
        bestD = d2;
        bestParam = s;
      }
    }
    Vec3 p;
    if (bestParam < 0.0f || 1.0f < bestParam) {
      p = 0.0f < bestParam ? segEnd : segStart;
    } else {
      p = {f((static_cast<double>(segEnd[0]) - segStart[0]) * bestParam + segStart[0]), f((static_cast<double>(segEnd[1]) - segStart[1]) * bestParam + segStart[1]),
           f((static_cast<double>(segEnd[2]) - segStart[2]) * bestParam + segStart[2])};
    }
    float t0 = 0, t1 = 0;
    if (collision::intersectRaySphere(p, {0.0f, -1.0f, 0.0f}, q.local, q.radius, t0, t1) && 0.0f <= t0 && t0 < q.best) {
      q.best = t0;
      q.hitNormal = n;
      q.hit = p;
      q.best2 = f(-(static_cast<double>(p[1]) * -1.0) + (static_cast<double>(q.radius) + q.local[1]) * -1.0);
      q.hitKind = 1;
    }
  } else {
    t = f(static_cast<double>(t) - q.radius);
    if (t < q.best) {
      q.hitNormal = n;
      q.hit = {lx, py, lz};
      q.best = t;
      q.best2 = t;
      q.hitKind = 0;
    }
  }
}

// The first argument, `nUnusedMeshId`, is never read (as in `PickNearestObject`). The output Ghidra called "position" is the
// hit polygon's normal.
bool CollisionQueries::pickObjectInBox(float x, float y, float z, InBox& out) const {
  ORIG_ADDR(0x004433b0);  // PickObjectInBox
  ObjectQuery q;
  const float box[6] = {x, x, y, FLT_MAX, z, z};
  q.point = {x, y, z};
  q.best = FLT_MAX;
  world_.queryObjectsInBox(box, [&](const ObjectView& v) { recordObjectInBoxHit(q, v); });
  if (q.best == FLT_MAX) return false;
  out.node = q.hitNode;
  out.normal = q.hitNormal;
  out.distance = q.best;
  return true;
}

void CollisionQueries::recordObjectInBoxHit(ObjectQuery& q, const ObjectView& node) const {
  ORIG_ADDR(0x004434b0);  // RecordObjectInBoxHit
  if (node.flags() & 0x41) return;
  if (node.flags() & kNodeRotationSetFlag) {
    q.dir = {0.0f, 1.0f, 0.0f};
    q.start = q.point;
    q.end = {q.point[0], FLT_MAX, q.point[2]};
    intersectObjectRay(q, node);
    return;
  }
  const Vec3& p = node.position();
  q.local = {f(static_cast<double>(q.point[0]) - p[0]), f(static_cast<double>(q.point[1]) - p[1]), f(static_cast<double>(q.point[2]) - p[2])};
  cullPolygonsToBox(q, node);
}

// Like `CullPolygonsToBounds` for a thin point: only vertices on either side of the point in x and z, and above (smaller y), count.
void CollisionQueries::cullPolygonsToBox(ObjectQuery& q, const ObjectView& node) const {
  ORIG_ADDR(0x00498930);  // CullPolygonsToBox
  const VertexView verts = node.vertices();
  q.vertices = verts;
  q.current = node.ref;
  if (verts.base == nullptr) return;
  const float lx = q.local[0], ly = q.local[1], lz = q.local[2];
  std::vector<uint8_t> code(node.vertexCount(), 0);
  for (uint32_t i = 0; i < node.vertexCount(); ++i) {
    const float* v = verts.at(i);
    uint8_t c = 0;
    if (v[0] <= lx) {
      if (v[0] < lx) c = 2;
    } else {
      c = 1;
    }
    if (v[1] < ly) c |= 8;
    if (v[2] <= lz) {
      if (v[2] < lz) c |= 0x20;
    } else {
      c |= 0x10;
    }
    code[i] = c;
  }
  for (uint32_t t = 0; t < node.triangleCount(); ++t) {
    const formats::Triangle& tri = node.triangle(t);
    if ((code[tri.v[1]] & code[tri.v[0]] & code[tri.v[2]]) == 0) intersectRayPolygons(q, {tri.normal[0], tri.normal[1], tri.normal[2]}, tri.v, 3, verts);
  }
  for (uint32_t t = 0; t < node.quadCount(); ++t) {
    const formats::Quad& quad = node.quad(t);
    if ((code[quad.v[1]] & code[quad.v[0]] & code[quad.v[3]] & code[quad.v[2]]) == 0) intersectRayPolygons(q, {quad.normal[0], quad.normal[1], quad.normal[2]}, quad.v, 4, verts);
  }
}

void CollisionQueries::intersectRayPolygons(ObjectQuery& q, const Vec3& n, const uint16_t* idx, int count, const VertexView& verts) const {
  ORIG_ADDR(0x00498d00);  // IntersectRayPolygons
  if (!(n[1] < -0.0001f)) return;
  const float* v0 = verts.at(idx[0]);
  const float d = f(static_cast<double>(q.local[0]) * n[0] + static_cast<double>(n[2]) * q.local[2] + static_cast<double>(n[1]) * q.local[1] + -(static_cast<double>(v0[2]) * n[2] + static_cast<double>(v0[1]) * n[1] + static_cast<double>(v0[0]) * n[0]));
  if (!(0.0f <= d)) return;
  const float t = f(-(static_cast<double>(d) / n[1]));
  if (collision::pointInPolygon(verts, idx, count, 0, 2, q.local[0], q.local[2]) && t < q.best) {
    q.best = t;
    q.hitNode = q.current;
    q.hitNormal = n;
  }
}


// The world segment is brought into node space (inverse rotation); it must enter the node box (`ClipLineToBounds`), then each
// polygon the segment box does not reject goes to `IntersectRayTriangle`. Nodes with flag 0x800000 are skipped (and 0x800
// when `q.extra` is non-zero).
void CollisionQueries::intersectObjectRay(ObjectQuery& q, const ObjectView& node) const {
  ORIG_ADDR(0x00444460);  // IntersectObjectRay
  if ((node.flags() & 0x800000) != 0) return;
  if ((node.flags() & 0x800) != 0 && q.extra != 0) return;
  q.dirLocal = collision::rotateVector(q.dir, node.matrix());
  const Vec3 boxMin = {node.src->boxMin[0], node.src->boxMin[1], node.src->boxMin[2]};
  const Vec3 boxMax = {node.src->boxMax[0], node.src->boxMax[1], node.src->boxMax[2]};
  const Vec3& pos = node.position();
  q.local = collision::rotateVector(sub(q.start, pos), node.matrix());
  Vec3 entry;
  if (!collision::clipLineToBounds(boxMin, boxMax, q.local, q.dirLocal, entry)) return;
  q.localEnd = collision::rotateVector(sub(q.end, pos), node.matrix());
  if (node.flags() & 0x41) return;
  const float maxX = std::max(q.local[0], q.localEnd[0]), minX = std::min(q.local[0], q.localEnd[0]);
  const float maxY = std::max(q.local[1], q.localEnd[1]), minY = std::min(q.local[1], q.localEnd[1]);
  const float maxZ = std::max(q.local[2], q.localEnd[2]), minZ = std::min(q.local[2], q.localEnd[2]);
  const VertexView verts = node.vertices();
  q.current = node.ref;
  q.vertices = verts;
  if (verts.base == nullptr) return;
  std::vector<uint8_t> code(node.vertexCount(), 0);
  for (uint32_t i = 0; i < node.vertexCount(); ++i) {
    const float* v = verts.at(i);
    uint8_t c = maxX < v[0] ? 1 : 0;
    if (v[0] < minX) c |= 2;
    if (maxY < v[1]) c |= 4;
    if (v[1] < minY) c |= 8;
    if (maxZ < v[2]) c |= 0x10;
    if (v[2] < minZ) c |= 0x20;
    code[i] = c;
  }
  for (uint32_t t = 0; t < node.triangleCount(); ++t) {
    const formats::Triangle& tri = node.triangle(t);
    if ((code[tri.v[2]] & code[tri.v[0]] & code[tri.v[1]]) == 0) {
      q.polyIndex = t;
      intersectRayTriangle(q, {tri.normal[0], tri.normal[1], tri.normal[2]}, tri.v, 3, verts);
    }
  }
  for (uint32_t t = 0; t < node.quadCount(); ++t) {
    const formats::Quad& quad = node.quad(t);
    if ((code[quad.v[3]] & code[quad.v[0]] & code[quad.v[1]] & code[quad.v[2]]) == 0) {
      q.polyIndex = t | 0x80000000u;
      intersectRayTriangle(q, {quad.normal[0], quad.normal[1], quad.normal[2]}, quad.v, 4, verts);
    }
  }
}

// The segment must cross the polygon plane (one end on each side, whatever the facing: the face is "back" when the move goes
// along the normal) and the hit point must lie in the polygon. The point is stored in world space.
bool CollisionQueries::intersectRayTriangle(ObjectQuery& q, const Vec3& n, const uint16_t* idx, int count, const VertexView& verts) const {
  ORIG_ADDR(0x00444bb0);  // IntersectRayTriangle
  bool backFace = false;
  float den = f(static_cast<double>(n[2]) * q.dirLocal[2] + static_cast<double>(n[1]) * q.dirLocal[1] + static_cast<double>(q.dirLocal[0]) * n[0]);
  if (-0.0001f <= den) {
    if (den <= 0.0001f) return false;
    backFace = true;
  }
  const float* v0 = verts.at(idx[0]);
  const float c = f(-(static_cast<double>(v0[1]) * n[1] + static_cast<double>(v0[2]) * n[2] + static_cast<double>(v0[0]) * n[0]));
  const float d0 = f(static_cast<double>(q.local[2]) * n[2] + static_cast<double>(q.local[1]) * n[1] + static_cast<double>(q.local[0]) * n[0] + c);
  if (0.0f <= d0) {
    if (backFace) return false;
  } else if (!backFace) {
    return false;
  }
  const float d1 = f(static_cast<double>(q.localEnd[0]) * n[0] + static_cast<double>(q.localEnd[1]) * n[1] + static_cast<double>(q.localEnd[2]) * n[2] + c);
  if (d1 <= 0.0f) {
    if (backFace) return false;
  } else if (!backFace) {
    return false;
  }
  const float t = f(-static_cast<double>(d0) / den);
  const Vec3 p = {f(static_cast<double>(q.dirLocal[0]) * t + q.local[0]), f(static_cast<double>(q.dirLocal[1]) * t + q.local[1]), f(static_cast<double>(q.dirLocal[2]) * t + q.local[2])};
  const bool inside = insidePolygon(verts, idx, count, dominantAxis(n), p);
  if (inside && t < q.best) {
    const ObjectView cur = world_.view(q.current);
    const Vec3& pos = cur.position();
    q.best = t;
    const Vec3 w = collision::transformVector(p, cur.matrix());
    q.hit = {f(static_cast<double>(w[0]) + pos[0]), f(static_cast<double>(w[1]) + pos[1]), f(static_cast<double>(w[2]) + pos[2])};
    q.hitNormal = n;
    q.hitNode = q.current;
    q.hitPolyIndex = q.polyIndex;
    return true;
  }
  return false;
}

}  // namespace omikron::game

namespace omikron::game {

// Brings the segment into node space (inverse of its local matrix), then sweeps the polygons (`IntersectObjectBounds`).
void CollisionQueries::intersectObjectSimple(ObjectQuery& q, const ObjectView& node) const {
  ORIG_ADDR(0x00444e60);  // IntersectObjectSimple
  if (node.flags() & 0x41) return;
  q.dirLocal = collision::rotateVector(q.dir, node.matrix());
  const Vec3& pos = node.position();
  q.local = collision::rotateVector(sub(q.start, pos), node.matrix());
  q.localEnd = collision::rotateVector(sub(q.end, pos), node.matrix());
  intersectObjectBounds(q, node);
}

// The segment box grown by the radius must touch the node's bounding sphere (center rotated by a script-set matrix, without the
// position, since the segment is already in node space). Each polygon whose vertices are not all on one side of a box plane
// goes to `IntersectSphereTriangle`.
void CollisionQueries::intersectObjectBounds(ObjectQuery& q, const ObjectView& node) const {
  ORIG_ADDR(0x004992d0);  // IntersectObjectBounds
  const float r = q.radius;
  const float minX = f(static_cast<double>(std::min(q.local[0], q.localEnd[0])) - r), maxX = f(static_cast<double>(r) + std::max(q.local[0], q.localEnd[0]));
  const float minY = f(static_cast<double>(std::min(q.local[1], q.localEnd[1])) - r), maxY = f(static_cast<double>(r) + std::max(q.local[1], q.localEnd[1]));
  const float minZ = f(static_cast<double>(std::min(q.local[2], q.localEnd[2])) - r), maxZ = f(static_cast<double>(r) + std::max(q.local[2], q.localEnd[2]));
  Vec3 c = {node.src->boundsCenter[0], node.src->boundsCenter[1], node.src->boundsCenter[2]};
  const float R = node.src->boundsRadius;
  if (node.flags() & kNodeRotationSetFlag) c = collision::transformVector(c, node.matrix());
  const VertexView verts = node.vertices();
  if (!(c[0] - R <= maxX && minX <= c[0] + R && c[1] - R <= maxY && minY <= c[1] + R && c[2] - R <= maxZ && minZ <= c[2] + R && verts.base != nullptr)) return;
  q.vertices = verts;
  q.current = node.ref;
  std::vector<uint8_t> code(node.vertexCount(), 0);
  for (uint32_t i = 0; i < node.vertexCount(); ++i) {
    const float* v = verts.at(i);
    uint8_t b = maxX < v[0] ? 1 : 0;
    if (v[0] < minX) b |= 2;
    if (maxY < v[1]) b |= 4;
    if (v[1] < minY) b |= 8;
    if (maxZ < v[2]) b |= 0x10;
    if (v[2] < minZ) b |= 0x20;
    code[i] = b;
  }
  for (uint32_t t = 0; t < node.triangleCount(); ++t) {
    const formats::Triangle& tri = node.triangle(t);
    if ((code[tri.v[0]] & code[tri.v[1]] & code[tri.v[2]]) == 0) {
      q.polyIndex = t;
      intersectSphereTriangle(q, {tri.normal[0], tri.normal[1], tri.normal[2]}, tri.v, 3);
    }
  }
  for (uint32_t t = 0; t < node.quadCount(); ++t) {
    const formats::Quad& quad = node.quad(t);
    if ((code[quad.v[1]] & code[quad.v[0]] & code[quad.v[2]] & code[quad.v[3]]) == 0) {
      q.polyIndex = t | 0x80000000u;
      intersectSphereTriangle(q, {quad.normal[0], quad.normal[1], quad.normal[2]}, quad.v, 4);
    }
  }
}

// A sphere of `radius` leaves `q.local` along `q.dirLocal` (node space). A polygon counts only if front-facing
// (`dirLocal · n < 0`) and the segment start is in front of its plane. The sphere point closest to the plane is brought onto it
// (pushed back along the normal if already past, else advanced along the direction). Inside the polygon it is a face hit
// (type 0, distance = move length or negative depth); otherwise edges are tested one by one (type 1): the sphere must touch the
// edge at a point clamped to it.
bool CollisionQueries::intersectSphereTriangle(ObjectQuery& q, const Vec3& n, const uint16_t* idx, int count) const {
  ORIG_ADDR(0x00499650);  // IntersectSphereTriangle
  const ObjectView cur = world_.view(q.current);
  Vec3 local = collision::transformVector(n, cur.matrix());
  clampByMask(local, q.mask1);
  const float llen = f(std::sqrt(dot3(local, local)));
  if (!(0.01f < llen)) return false;
  local = {f(local[0] / llen), f(local[1] / llen), f(local[2] / llen)};
  const float dn = f(static_cast<double>(q.dirLocal[1]) * n[1] + static_cast<double>(q.dirLocal[2]) * n[2] + static_cast<double>(q.dirLocal[0]) * n[0]);
  if (!(dn < -0.0001f)) return false;
  const VertexView& verts = q.vertices;
  const float* v0 = verts.at(idx[0]);
  const float d = f(-(static_cast<double>(v0[2]) * n[2] + static_cast<double>(v0[1]) * n[1] + static_cast<double>(v0[0]) * n[0]));
  if (!(0.0f <= static_cast<double>(q.local[1]) * n[1] + static_cast<double>(q.local[2]) * n[2] + static_cast<double>(q.local[0]) * n[0] + d)) return false;
  const float r = q.radius;
  const Vec3 near = {f(-static_cast<double>(n[0]) * r + q.local[0]), f(-static_cast<double>(n[1]) * r + q.local[1]), f(-static_cast<double>(n[2]) * r + q.local[2])};
  const float sd = f(static_cast<double>(n[0]) * near[0] + static_cast<double>(n[1]) * near[1] + static_cast<double>(n[2]) * near[2] + d);
  Vec3 disp;
  float tFace;
  if (sd < 0.0f) {
    const float push = f(-static_cast<double>(sd));
    disp = {f(static_cast<double>(n[0]) * push), f(static_cast<double>(n[1]) * push), f(static_cast<double>(n[2]) * push)};
    tFace = sd;
  } else {
    const float tt = f(-static_cast<double>(sd) / dn);
    disp = {f(static_cast<double>(q.dirLocal[0]) * tt), f(static_cast<double>(q.dirLocal[1]) * tt), f(static_cast<double>(q.dirLocal[2]) * tt)};
    tFace = tt;
  }
  const Vec3 p = {f(static_cast<double>(disp[0]) + near[0]), f(static_cast<double>(disp[1]) + near[1]), f(static_cast<double>(disp[2]) + near[2])};
  const int axis = dominantAxis(n);
  if (!insidePolygon(verts, idx, count, axis, p)) {
    q.scratch = {-local[0], -local[1], -local[2]};
    const Vec3 negDir = {-q.dirLocal[0], -q.dirLocal[1], -q.dirLocal[2]};
    float bestT = FLT_MAX;
    Vec3 bestP = {0, 0, 0};
    for (int i = 0; i < count; ++i) {
      const int next = (i + 1) == count ? 0 : i + 1;
      const float* a = verts.at(idx[i]);
      const float* b = verts.at(idx[next]);
      Vec3 e = {f(static_cast<double>(b[0]) - a[0]), f(static_cast<double>(b[1]) - a[1]), f(static_cast<double>(b[2]) - a[2])};
      float t = FLT_MAX;
      Vec3 point = {a[0], a[1], a[2]};
      const float cx = f(static_cast<double>(negDir[2]) * e[1] - static_cast<double>(negDir[1]) * e[2]);
      const float cy = f(static_cast<double>(negDir[0]) * e[2] - static_cast<double>(negDir[2]) * e[0]);
      const float cz = f(static_cast<double>(negDir[1]) * e[0] - static_cast<double>(negDir[0]) * e[1]);
      const float cl = f(std::sqrt(static_cast<double>(cz) * cz + static_cast<double>(cy) * cy + static_cast<double>(cx) * cx));
      if (!(cl <= 0.0001f)) {
        const Vec3 m = {f(-(static_cast<double>(cx) / cl)), f(-(static_cast<double>(cy) / cl)), f(-(static_cast<double>(cz) / cl))};
        const float dd = f(-(static_cast<double>(m[2]) * a[2] + static_cast<double>(m[1]) * a[1] + static_cast<double>(m[0]) * a[0]) + static_cast<double>(q.local[2]) * m[2] + static_cast<double>(q.local[1]) * m[1] + static_cast<double>(q.local[0]) * m[0]);
        if (!(r < dd || dd < -r)) {
          const float s = f(std::sqrt(static_cast<double>(r) * r - static_cast<double>(dd) * dd));
          Vec3 c = {f(-static_cast<double>(n[0]) * s + (q.local[0] - static_cast<double>(dd) * m[0])), f(-static_cast<double>(n[1]) * s + (q.local[1] - static_cast<double>(dd) * m[1])),
                    f(-static_cast<double>(n[2]) * s + (q.local[2] - static_cast<double>(dd) * m[2]))};
          const float el = f(std::sqrt(static_cast<double>(e[2]) * e[2] + static_cast<double>(e[1]) * e[1] + static_cast<double>(e[0]) * e[0]));
          if (!(el <= 0.0001f)) {
            e = {f(e[0] / el), f(e[1] / el), f(e[2] / el)};
            const float tt = f(-(static_cast<double>(n[0]) * c[0] + static_cast<double>(n[1]) * c[1] + static_cast<double>(n[2]) * c[2] + d) / dn);
            c = {f(static_cast<double>(q.dirLocal[0]) * tt + c[0]), f(static_cast<double>(q.dirLocal[1]) * tt + c[1]), f(static_cast<double>(q.dirLocal[2]) * tt + c[2])};
            if (0.0 <= (static_cast<double>(c[2]) - a[2]) * e[2] + (static_cast<double>(c[1]) - a[1]) * e[1] + (static_cast<double>(c[0]) - a[0]) * e[0]) {
              point = c;
              if (0.0 < (static_cast<double>(c[2]) - b[2]) * e[2] + (static_cast<double>(c[1]) - b[1]) * e[1] + (static_cast<double>(c[0]) - b[0]) * e[0]) point = {b[0], b[1], b[2]};
            }
            float t0 = 0, t1 = 0;
            if (collision::intersectRaySphere(point, negDir, q.local, r, t0, t1)) {
              t = t0;
              if (t0 < 0.0f) {
                if (!collision::intersectRaySphere(point, q.scratch, q.local, r, t0, t1) || t1 <= 0.0f) {
                  t = FLT_MAX;
                } else {
                  t = f(-static_cast<double>(t1));
                }
              }
            }
          }
        }
      }
      if (t < bestT) {
        bestP = point;
        bestT = t;
      }
    }
    if (bestT < q.best) {
      q.hitPoly = idx;
      q.best = bestT;
      q.hit = bestP;
      q.hitNode = q.current;
      q.hitSphere = q.sphere;
      q.localCopy = q.local;
      q.hitNormal = n;
      q.dirCopy = q.dir;
      q.dotA = dn;
      q.hitKind = 1;
      q.hitPolyCount = count;
      q.dotB = sd;
      q.hitPolyIndex = q.polyIndex;
      q.best2 = f((-(static_cast<double>(negDir[2]) * bestP[2] + static_cast<double>(negDir[1]) * bestP[1] + static_cast<double>(negDir[0]) * bestP[0]) + static_cast<double>(q.local[0]) * negDir[0] +
                   static_cast<double>(q.local[1]) * negDir[1] + static_cast<double>(q.local[2]) * negDir[2]) -
                  r);
      return true;
    }
  } else if (tFace < q.best) {
    q.hitPoly = idx;
    q.best2 = tFace;
    q.best = tFace;
    q.hitSphere = q.sphere;
    q.hitNode = q.current;
    q.hit = p;
    q.localCopy = q.local;
    q.hitNormal = n;
    q.dirCopy = q.dir;
    q.hitKind = 0;
    q.hitPolyCount = count;
    q.dotA = dn;
    q.dotB = sd;
    q.hitPolyIndex = q.polyIndex;
    return true;
  }
  return false;
}

// Ghidra's prototype has six parameters; callers pass eight, only the first six are read. Query box = segment box grown by the radius.
bool CollisionQueries::sweepSegmentObjects(const Vec3& start, const Vec3& end, float radius, Sweep& out) const {
  ORIG_ADDR(0x00444f60);  // SweepSegmentObjects
  ObjectQuery q;
  q.start = start;
  q.end = end;
  q.dir = sub(end, start);
  const float len = f(std::sqrt(dot3(q.dir, q.dir)));
  if (len <= 0.0001f) return false;
  q.dir = {f(q.dir[0] / len), f(q.dir[1] / len), f(q.dir[2] / len)};
  q.actorRadius = radius;
  q.radius = radius;
  q.extra = 0;
  q.only = nullptr;
  float mn[3], mx[3];
  for (int k = 0; k < 3; ++k) {
    const size_t i = static_cast<size_t>(k);
    if (end[i] <= start[i]) {
      mn[k] = f(static_cast<double>(end[i]) - radius);
      mx[k] = f(static_cast<double>(radius) + start[i]);
    } else {
      mn[k] = f(static_cast<double>(start[i]) - radius);
      mx[k] = f(static_cast<double>(radius) + end[i]);
    }
  }
  const float box[6] = {mn[0], mx[0], mn[1], mx[1], mn[2], mx[2]};
  q.best = FLT_MAX;
  world_.queryObjectsInBox(box, [&](const ObjectView& v) { intersectObjectSimple(q, v); });
  if (q.best == FLT_MAX) return false;
  out.hit = q.hit;
  out.normal = q.hitNormal;
  out.distance = q.best;
  return true;
}

// Six of seven parameters read. Same box as `SweepSegmentObjects`, without radius.
bool CollisionQueries::intersectSegmentObjects(const Vec3& start, const Vec3& end, Segment& out, int extra) const {
  ORIG_ADDR(0x00444810);  // IntersectSegmentObjects
  ObjectQuery q;
  q.start = start;
  q.end = end;
  q.dir = sub(end, start);
  const float len = f(std::sqrt(dot3(q.dir, q.dir)));
  if (len <= 0.0001f) return false;
  q.dir = {f(q.dir[0] / len), f(q.dir[1] / len), f(q.dir[2] / len)};
  q.extra = extra;
  q.only = nullptr;
  float mn[3], mx[3];
  for (int k = 0; k < 3; ++k) {
    const size_t i = static_cast<size_t>(k);
    if (end[i] <= start[i]) {
      mn[k] = end[i];
      mx[k] = start[i];
    } else {
      mn[k] = start[i];
      mx[k] = end[i];
    }
  }
  const float box[6] = {mn[0], mx[0], mn[1], mx[1], mn[2], mx[2]};
  q.best = FLT_MAX;
  world_.queryObjectsInBox(box, [&](const ObjectView& v) { intersectObjectRay(q, v); });
  if (q.best == FLT_MAX) return false;
  out.polyIndex = q.hitPolyIndex;
  out.distance = q.best;
  out.node = q.hitNode;
  out.hit = q.hit;
  return true;
}

}  // namespace omikron::game
