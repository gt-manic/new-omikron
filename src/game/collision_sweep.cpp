#include <algorithm>
#include <cmath>
#include <vector>

#include "core/orig_addr.h"
#include "game/animation_math.h"
#include "game/collision_internal.h"
#include "game/collision_query.h"

namespace omikron::game {

using collision::add;
using collision::clampByMask;
using collision::dominantAxis;
using collision::dot3;
using collision::f;
using collision::insidePolygon;
using collision::length;
using collision::neg;
using collision::scaled;
using collision::sub;
using collision::VertexView;

namespace {
constexpr double kDegToRad = 0.017453292519943295;
}

// For an object hit by the query segment: the object's local frame (segment ends, direction, Y axis) and the capsule's
// swept segment (`yMin` to `yMax` above the start). Shared by `HandleMeshColliderQuery` and `SetupObjectCollisionQuery`.
void CollisionQueries::prepareSegmentFrame(ObjectQuery& q, const ObjectView& node) const {
  q.dirLocal = collision::rotateVector(q.dir, node.matrix());
  const Vec3& pos = node.position();
  q.local = collision::rotateVector(sub(q.start, pos), node.matrix());
  q.localEnd = collision::rotateVector(sub(q.end, pos), node.matrix());
  q.upLocal = collision::rotateVector({0.0f, 1.0f, 0.0f}, node.matrix());
  const Vec3 low = collision::rotateVector({0.0f, q.yMin, 0.0f}, node.matrix());
  const Vec3 high = collision::rotateVector({0.0f, q.yMax, 0.0f}, node.matrix());
  const float vertical = f(static_cast<double>(q.dirLocal[2]) * q.upLocal[2] + static_cast<double>(q.dirLocal[1]) * q.upLocal[1] + static_cast<double>(q.dirLocal[0]) * q.upLocal[0]);
  q.segLocalA = add(low, q.local);
  q.segLocalB = add(high, q.local);
  q.sign = vertical <= 0.0001f ? (-0.0001f <= vertical ? 0 : -1) : 1;
}

void CollisionQueries::handleMeshColliderQuery(ObjectQuery& q, const ObjectView& node) const {
  ORIG_ADDR(0x004ad460);  // HandleMeshColliderQuery
  if ((node.flags() & 0x20000000) != 0 || (node.flags() & 0x41) != 0) return;
  prepareSegmentFrame(q, node);
  processMeshCollision(q, node);
}

// Replays the test against the single polygon hit before (`hitNode` / `hitPoly`), the segment having been moved back.
void CollisionQueries::setupObjectCollisionQuery(ObjectQuery& q) const {
  ORIG_ADDR(0x004ad6f0);  // SetupObjectCollisionQuery
  const ObjectView node = world_.view(q.hitNode);
  q.vertices = node.vertices();
  q.current = q.hitNode;
  q.best = FLT_MAX;
  prepareSegmentFrame(q, node);
  collideSphereWithMesh(q, q.hitNormal, q.hitPoly, q.hitPolyCount);
}

// Same role for the touch-sphere sweep: replays `IntersectSphereTriangle` on the hit polygon with the sphere that hit it.
void CollisionQueries::reinitObjectTransform(ObjectQuery& q, const formats::ThreeDoModel& actorModel) const {
  ORIG_ADDR(0x0049a2f0);  // ReinitObjectTransform
  q.best = FLT_MAX;
  q.current = q.hitNode;
  const ObjectView node = world_.view(q.hitNode);
  q.vertices = node.vertices();
  const formats::TouchSphere& s = actorModel.touchSpheres[static_cast<size_t>(q.hitSphere)];
  q.radius = s.radius;
  const Vec3 off = collision::transformVector((q.flags & 2) == 0 ? Vec3{0.0f, s.y, 0.0f} : Vec3{s.x, s.y, s.z}, *q.actorMatrix);
  const Vec3 a = add(q.start, off), b = add(q.end, off);
  q.dirLocal = collision::rotateVector(q.dir, node.matrix());
  const Vec3& pos = node.position();
  q.local = collision::rotateVector(sub(a, pos), node.matrix());
  q.localEnd = collision::rotateVector(sub(b, pos), node.matrix());
  intersectSphereTriangle(q, q.hitNormal, q.hitPoly, q.hitPolyCount);
}

// The box is the segment's, widened by the actor object's radius; each hit node goes through `processBoundingBoxCandidate`.
bool CollisionQueries::queryBoundingBoxObjects(ObjectQuery& q, const formats::ThreeDoModel& actorModel) const {
  ORIG_ADDR(0x00499fe0);  // QueryBoundingBoxObjects
  const float r = q.actorRadius;
  float a, b;
  if (q.end[0] <= q.start[0]) {
    a = f(static_cast<double>(q.end[0]) - r);
    b = f(static_cast<double>(r) + q.start[0]);
  } else {
    a = f(static_cast<double>(q.start[0]) - r);
    b = f(static_cast<double>(r) + q.end[0]);
  }
  q.box[0] = a;
  q.box[1] = b;
  float hi, lo;
  if (q.end[1] <= q.start[1]) {
    hi = q.start[1];
    lo = q.end[1];
  } else {
    hi = q.end[1];
    lo = q.start[1];
  }
  q.box[2] = f(static_cast<double>(lo) - r);
  q.box[3] = f(static_cast<double>(hi) + r);
  if (q.end[2] <= q.start[2]) {
    lo = f(static_cast<double>(q.end[2]) - r);
    hi = q.start[2];
  } else {
    lo = f(static_cast<double>(q.start[2]) - r);
    hi = q.end[2];
  }
  q.box[4] = lo;
  q.box[5] = f(static_cast<double>(r) + hi);
  q.best = FLT_MAX;
  world_.queryObjectsInBox(q.box, [&](const ObjectView& v) { processBoundingBoxCandidate(q, v, actorModel); }, q.only);
  return q.best != FLT_MAX;
}

// For each actor touch sphere (except the skipped one), the query segment offset by the sphere center is brought into
// the node's frame and swept by `IntersectObjectBounds`.
void CollisionQueries::processBoundingBoxCandidate(ObjectQuery& q, const ObjectView& node, const formats::ThreeDoModel& actorModel) const {
  ORIG_ADDR(0x0049a0e0);  // ProcessBoundingBoxCandidate
  if ((node.flags() & 0x20000000) != 0 || (node.flags() & 0x41) != 0) return;
  for (size_t i = 0; i < actorModel.touchSpheres.size(); ++i) {
    if ((q.flags & 1) != 0 && static_cast<int>(i) == q.skipSphere) continue;
    const formats::TouchSphere& s = actorModel.touchSpheres[i];
    const Vec3 off = collision::transformVector((q.flags & 2) == 0 ? Vec3{0.0f, s.y, 0.0f} : Vec3{s.x, s.y, s.z}, *q.actorMatrix);
    const Vec3 a = add(q.start, off), b = add(q.end, off);
    q.dirLocal = collision::rotateVector(q.dir, node.matrix());
    const Vec3& pos = node.position();
    q.local = collision::rotateVector(sub(a, pos), node.matrix());
    q.localEnd = collision::rotateVector(sub(b, pos), node.matrix());
    q.sphere = static_cast<int>(i);
    q.radius = s.radius;
    intersectObjectBounds(q, node);
  }
}

// Segment box, widened by the capsule radius in x and z and by the capsule (`yMin` / `yMax`) in y.
bool CollisionQueries::queryCollisionBox(ObjectQuery& q) const {
  ORIG_ADDR(0x004ad360);  // QueryCollisionBox
  const float r = q.radius;
  float a = std::min(q.end[0], q.start[0]), b = std::max(q.end[0], q.start[0]);
  q.box[0] = f(static_cast<double>(a) - r);
  q.box[1] = f(static_cast<double>(r) + b);
  a = std::min(q.end[1], q.start[1]);
  b = std::max(q.end[1], q.start[1]);
  q.box[2] = f(static_cast<double>(q.yMin) + a);
  q.box[3] = f(static_cast<double>(q.yMax) + b);
  a = std::min(q.end[2], q.start[2]);
  b = std::max(q.end[2], q.start[2]);
  q.box[4] = f(static_cast<double>(a) - r);
  q.box[5] = f(static_cast<double>(r) + b);
  q.best = FLT_MAX;
  world_.queryObjectsInBox(q.box, [&](const ObjectView& v) { handleMeshColliderQuery(q, v); }, q.only);
  return q.best != FLT_MAX;
}

// Outcode of each vertex against the swept segment's box (widened by the capsule radius and height), then
// `CollideSphereWithMesh` for the polygons the box does not reject.
void CollisionQueries::processMeshCollision(ObjectQuery& q, const ObjectView& node) const {
  ORIG_ADDR(0x004a9ab0);  // ProcessMeshCollision
  const float r = q.radius;
  const float minX = f(static_cast<double>(std::min(q.localEnd[0], q.local[0])) - r), maxX = std::max(q.localEnd[0], q.local[0]);
  const float minY = f(static_cast<double>(q.yMin) + std::min(q.localEnd[1], q.local[1])), maxY = std::max(q.localEnd[1], q.local[1]);
  const float minZ = std::min(q.localEnd[2], q.local[2]), maxZ = std::max(q.localEnd[2], q.local[2]);
  const VertexView verts = node.vertices();
  if (verts.base == nullptr) return;
  q.vertices = verts;
  q.current = node.ref;
  std::vector<uint8_t> code(node.vertexCount(), 0);
  for (uint32_t i = 0; i < node.vertexCount(); ++i) {
    const float* v = verts.at(i);
    uint8_t b = f(static_cast<double>(r) + maxX) < v[0] ? 1 : 0;
    if (v[0] < minX) b |= 2;
    if (f(static_cast<double>(q.yMax) + maxY) < v[1]) b |= 4;
    if (v[1] < minY) b |= 8;
    if (f(static_cast<double>(r) + maxZ) < v[2]) b |= 0x10;
    if (v[2] < f(static_cast<double>(minZ) - r)) b |= 0x20;
    code[i] = b;
  }
  for (uint32_t t = 0; t < node.triangleCount(); ++t) {
    const formats::Triangle& tri = node.triangle(t);
    if ((code[tri.v[1]] & code[tri.v[0]] & code[tri.v[2]]) == 0) {
      q.polyIndex = t;
      collideSphereWithMesh(q, {tri.normal[0], tri.normal[1], tri.normal[2]}, tri.v, 3);
    }
  }
  for (uint32_t t = 0; t < node.quadCount(); ++t) {
    const formats::Quad& quad = node.quad(t);
    if ((code[quad.v[1]] & code[quad.v[0]] & code[quad.v[2]] & code[quad.v[3]]) == 0) {
      q.polyIndex = t | 0x80000000u;
      collideSphereWithMesh(q, {quad.normal[0], quad.normal[1], quad.normal[2]}, quad.v, 4);
    }
  }
}


// The capsule (segment [segLocalA, segLocalB], radius `radius`) moves along `dirLocal`; a polygon counts only if
// front-facing (`dirLocal . n < 0`) and the segment is not fully behind its plane. First, for a move with a vertical
// component (`sign` +1: toward the capsule top, -1: bottom), the relevant segment end is brought onto the plane and the
// contact sought in the polygon, then along its edges, with the components forbidden by masks 2 and 3. Second, the
// swept segment (offset inward by the radius) cuts the polygon plane along two lines, inside the polygon or against its
// edges. No contact: `CollideWithPolygonEdges`. Rounding is less certain than the structure.
bool CollisionQueries::collideSphereWithMesh(ObjectQuery& q, const Vec3& n, const uint16_t* idx, int cnt) const {
  ORIG_ADDR(0x004a9d30);  // CollideSphereWithMesh
  const float local_158 = f(static_cast<double>(q.dirLocal[2]) * n[2] + static_cast<double>(q.dirLocal[1]) * n[1] + static_cast<double>(q.dirLocal[0]) * n[0]);
  if (-0.0001f <= local_158) return false;
  const VertexView& verts = q.vertices;
  const float* v0 = verts.at(idx[0]);
  const float fVar4 = f(-(static_cast<double>(v0[1]) * n[1] + static_cast<double>(v0[2]) * n[2] + static_cast<double>(v0[0]) * n[0]));
  const float d1 = f(static_cast<double>(q.segLocalA[0]) * n[0] + static_cast<double>(q.segLocalA[1]) * n[1] + static_cast<double>(q.segLocalA[2]) * n[2] + fVar4);
  const float d2 = f(static_cast<double>(q.segLocalB[0]) * n[0] + static_cast<double>(q.segLocalB[1]) * n[1] + static_cast<double>(q.segLocalB[2]) * n[2] + fVar4);
  int side = 0;
  if (d1 <= 0.0001f) {
    if (d1 < -0.0001f) side = -1;
  } else {
    side = 1;
  }
  if (d2 <= 0.0001f) {
    if (d2 < -0.0001f) side -= 1;
  } else {
    side += 1;
  }
  if (side < 0) return false;
  const ObjectView cur = world_.view(q.current);
  const int axis = dominantAxis(n);
  const float r = q.radius;
  const float r2 = f(static_cast<double>(r) * r);

  // --- First: vertical component of the move ---
  if (q.sign == 1 || q.sign == -1) {
    const Vec3 P = q.sign == 1 ? q.segLocalB : q.segLocalA;
    const uint32_t mask = q.sign == 1 ? q.mask2 : q.mask3;
    Vec3 w = collision::transformVector(n, cur.matrix());
    clampByMask(w, mask);
    const float wl = length(w);
    if (0.01f < wl) {
      const Vec3& up = q.upLocal;
      const float planeUp[4] = {up[0], up[1], up[2], f(-(static_cast<double>(up[2]) * P[2] + static_cast<double>(up[1]) * P[1] + static_cast<double>(up[0]) * P[0]))};
      const float planePoly[4] = {n[0], n[1], n[2], fVar4};
      Vec3 pdir, ppoint;
      Vec3 Q = P;
      if (collision::planeIntersection(planePoly, planeUp, pdir, ppoint)) {
        float len2 = f(static_cast<double>(pdir[2]) * pdir[2] + static_cast<double>(pdir[1]) * pdir[1] + static_cast<double>(pdir[0]) * pdir[0]);
        float s = 0.0f;
        if (!(len2 <= 0.0001f)) s = f(((static_cast<double>(P[2]) - ppoint[2]) * pdir[2] + (static_cast<double>(P[1]) - ppoint[1]) * pdir[1] + (static_cast<double>(P[0]) - ppoint[0]) * pdir[0]) / len2);
        const Vec3 proj = {f(static_cast<double>(s) * pdir[0] + ppoint[0]), f(static_cast<double>(s) * pdir[1] + ppoint[1]), f(static_cast<double>(s) * pdir[2] + ppoint[2])};
        const Vec3 delta = sub(proj, P);
        const float dist = length(delta);
        if (dist < r) {
          if (!(dist < 0.0001f)) Q = proj;
        } else {
          const float k = f(static_cast<double>(r) / dist);
          Q = {f(static_cast<double>(k) * delta[0] + P[0]), f(static_cast<double>(k) * delta[1] + P[1]), f(static_cast<double>(k) * delta[2] + P[2])};
        }
      }
      const float fq = f(static_cast<double>(Q[0]) * n[0] + static_cast<double>(n[2]) * Q[2] + static_cast<double>(n[1]) * Q[1] + fVar4);
      if (0.0f <= fq) {
        const float tHit = f(-static_cast<double>(fq) / local_158);
        const Vec3 P2 = {f(static_cast<double>(q.dirLocal[0]) * tHit + Q[0]), f(static_cast<double>(q.dirLocal[1]) * tHit + Q[1]), f(static_cast<double>(q.dirLocal[2]) * tHit + Q[2])};
        const bool inside = insidePolygon(verts, idx, cnt, axis, P2);
        const auto record = [&](const Vec3& contact, const Vec3& outNormal, float best, int kind) {
          q.best = best;
          q.hitType = q.sign;
          q.hitNode = q.current;
          q.hitPolyCount = cnt;
          q.hit = contact;
          q.outNormal = outNormal;
          q.localCopy = q.local;
          q.segA = q.segLocalA;
          q.segB = q.segLocalB;
          q.hitNormal = n;
          q.dirCopy = q.dir;
          q.hitKind = kind;
          q.hitPoly = idx;
          q.hitPolyIndex = q.polyIndex;
        };
        if (!inside) {
          const Vec3 negDir = neg(q.dirLocal);
          float bestU = FLT_MAX;
          Vec3 bestContact = {0, 0, 0}, bestNormal = {0, 0, 0};
          for (int i = 0; i < cnt; ++i) {
            const int next = (i + 1) == cnt ? 0 : i + 1;
            const float* a = verts.at(idx[i]);
            const float* b = verts.at(idx[next]);
            const Vec3 va = {a[0], a[1], a[2]}, vb = {b[0], b[1], b[2]};
            const Vec3 e = sub(vb, va);
            const float cx = f(static_cast<double>(negDir[2]) * e[1] - static_cast<double>(negDir[1]) * e[2]);
            float cy = f(static_cast<double>(negDir[0]) * e[2] - static_cast<double>(negDir[2]) * e[0]);
            float cz = f(static_cast<double>(negDir[1]) * e[0] - static_cast<double>(negDir[0]) * e[1]);
            const float cl = f(std::sqrt(static_cast<double>(cz) * cz + static_cast<double>(cy) * cy + static_cast<double>(cx) * cx));
            if (!(0.0001f < cl)) continue;
            const Vec3 m = {f(-(static_cast<double>(cx) / cl)), f(-(static_cast<double>(cy) / cl)), f(-(static_cast<double>(cz) / cl))};
            (void)cy;
            (void)cz;
            const float planeEdge[4] = {m[0], m[1], m[2], f(-(static_cast<double>(m[2]) * va[2] + static_cast<double>(m[1]) * va[1] + static_cast<double>(m[0]) * va[0]))};
            Vec3 edir, epoint;
            if (!collision::planeIntersection(planeEdge, planeUp, edir, epoint)) continue;
            float el2 = f(static_cast<double>(edir[2]) * edir[2] + static_cast<double>(edir[1]) * edir[1] + static_cast<double>(edir[0]) * edir[0]);
            float es = 0.0f;
            if (!(el2 <= 0.0001f)) es = f(((static_cast<double>(P[2]) - epoint[2]) * edir[2] + (static_cast<double>(P[1]) - epoint[1]) * edir[1] + (static_cast<double>(P[0]) - epoint[0]) * edir[0]) / el2);
            const Vec3 pr = {f(static_cast<double>(es) * edir[0] + epoint[0]), f(static_cast<double>(es) * edir[1] + epoint[1]), f(static_cast<double>(es) * edir[2] + epoint[2])};
            const float dd2 = f((static_cast<double>(pr[2]) - P[2]) * (static_cast<double>(pr[2]) - P[2]) + (static_cast<double>(pr[1]) - P[1]) * (static_cast<double>(pr[1]) - P[1]) +
                                (static_cast<double>(pr[0]) - P[0]) * (static_cast<double>(pr[0]) - P[0]));
            if (!(dd2 <= r2)) continue;
            const float h = f(std::sqrt(static_cast<double>(r2) - dd2));
            const Vec3 segStart = {f(static_cast<double>(pr[0]) - static_cast<double>(h) * edir[0]), f(static_cast<double>(pr[1]) - static_cast<double>(h) * edir[1]), f(static_cast<double>(pr[2]) - static_cast<double>(h) * edir[2])};
            const Vec3 segEnd = {f(static_cast<double>(h) * edir[0] + pr[0]), f(static_cast<double>(h) * edir[1] + pr[1]), f(static_cast<double>(h) * edir[2] + pr[2])};
            const Vec3 segVec = sub(segEnd, segStart);
            Vec3 pt;
            float sp = 0, u = 0;
            if (collision::lineIntersection(segStart, segVec, va, negDir, pt, sp, u) == 1 && u < bestU) {
              bestU = u;
              bestContact = va;
              bestNormal = pt;
            }
            if (collision::lineIntersection(segStart, segVec, vb, negDir, pt, sp, u) == 1 && u < bestU) {
              bestU = u;
              bestContact = vb;
              bestNormal = pt;
            }
            if (collision::lineIntersection(va, e, segStart, q.dirLocal, pt, sp, u) == 1 && u < bestU) {
              bestU = u;
              bestContact = pt;
              bestNormal = segStart;
            }
            if (collision::lineIntersection(va, e, segEnd, q.dirLocal, pt, sp, u) == 1 && u < bestU) {
              bestU = u;
              bestContact = pt;
              bestNormal = segEnd;
            }
          }
          if (bestU < q.best) record(bestContact, bestNormal, bestU, 1);
        } else if (tHit < q.best) {
          record(P2, Q, tHit, 0);
        }
      }
    }
  }

  // --- Second: the swept segment against the polygon's edges and plane ---
  Vec3 w = collision::transformVector(n, cur.matrix());
  clampByMask(w, q.mask1);
  if (length(w) <= 0.01f) return false;
  const Vec3 negDir = neg(q.dirLocal);
  const Vec3 seg = sub(q.segLocalB, q.segLocalA);
  const float cx = f(static_cast<double>(seg[1]) * negDir[2] - static_cast<double>(seg[2]) * negDir[1]);
  const float cy = f(static_cast<double>(seg[2]) * negDir[0] - static_cast<double>(seg[0]) * negDir[2]);
  const float cz = f(static_cast<double>(seg[0]) * negDir[1] - static_cast<double>(seg[1]) * negDir[0]);
  const float cl = f(std::sqrt(static_cast<double>(cz) * cz + static_cast<double>(cy) * cy + static_cast<double>(cx) * cx));
  if (cl <= 0.0001f) return false;
  const Vec3 pn = {f(-(static_cast<double>(cx) / cl)), f(-(static_cast<double>(cy) / cl)), f(-(static_cast<double>(cz) / cl))};
  Vec3 swept[2];
  collision::buildSphereSweptSegment(neg(n), q.segLocalA, q.segLocalB, r, swept);
  const Vec3 P0 = swept[0], P1 = swept[1];
  const float planeSweep[4] = {pn[0], pn[1], pn[2], f(-(static_cast<double>(P0[2]) * pn[2] + static_cast<double>(P0[1]) * pn[1] + static_cast<double>(P0[0]) * pn[0]))};
  const float planePoly[4] = {n[0], n[1], n[2], fVar4};
  float bestT = FLT_MAX;
  Vec3 bestContact = {0, 0, 0}, bestNormal = {0, 0, 0};
  int bestType = 0;
  Vec3 lineDir, linePoint;
  if (collision::planeIntersection(planePoly, planeSweep, lineDir, linePoint)) {
    int hitCount = 0;
    Vec3 pt;
    float sp = 0, u = 0, scratch = 0;
    if (collision::lineIntersection(P0, q.dirLocal, linePoint, lineDir, pt, sp, u) != 0) {
      const bool inside = insidePolygon(verts, idx, cnt, axis, pt);
      if (inside && (0.0f <= sp || collision::pointNearSegment(pt, q.segLocalA, q.segLocalB, r, scratch))) {
        bestT = sp;
        bestContact = pt;
        hitCount = 1;
        bestNormal = P0;
        bestType = -1;
      }
    }
    if (collision::lineIntersection(P1, q.dirLocal, linePoint, lineDir, pt, sp, u) != 0) {
      const bool inside = insidePolygon(verts, idx, cnt, axis, pt);
      if (inside && (0.0f <= sp || collision::pointNearSegment(pt, q.segLocalA, q.segLocalB, r, scratch))) {
        ++hitCount;
        if (sp < bestT) {
          bestT = sp;
          bestContact = pt;
          bestNormal = P1;
          bestType = 1;
        }
      }
    }
    if (hitCount != 2 && cnt != 0) {
      for (int i = 0; i < cnt; ++i) {
        const int next = (i + 1) == cnt ? 0 : i + 1;
        const float* a = verts.at(idx[i]);
        const float* b = verts.at(idx[next]);
        const Vec3 va = {a[0], a[1], a[2]};
        const Vec3 e = sub({b[0], b[1], b[2]}, va);
        Vec3 ep, onSeg;
        float s1 = 0, u1 = 0, s2 = 0, u2 = 0;
        if (collision::lineIntersection(va, e, linePoint, lineDir, ep, s1, u1) == 1 && collision::lineIntersection(P0, seg, ep, negDir, onSeg, s2, u2) == 1 &&
            (0.0f <= u2 || collision::pointNearSegment(ep, q.segLocalA, q.segLocalB, r, scratch)) && u2 < bestT) {
          bestT = u2;
          bestContact = ep;
          bestNormal = onSeg;
          bestType = 0;
        }
      }
    }
  }
  if (bestT == FLT_MAX) return collideWithPolygonEdges(q, n, idx, cnt);
  if (q.best <= bestT) return false;
  q.hitType = bestType;
  q.best = bestT;
  q.hit = bestContact;
  q.hitNode = q.current;
  q.hitPolyCount = cnt;
  q.outNormal = bestNormal;
  q.localCopy = q.local;
  q.segA = q.segLocalA;
  q.segB = q.segLocalB;
  q.hitNormal = n;
  q.dirCopy = q.dir;
  q.hitPolyIndex = q.polyIndex;
  q.hitKind = 0;
  q.hitPoly = idx;
  return true;
}


// Last resort of `CollideSphereWithMesh` when neither planes nor edges gave a contact: per edge, the capsule's swept
// segment (`segLocalA` to `segLocalB`) is tested against the edge plane (containing the edge and the move direction).
// Two cases, by where the move direction cuts that plane:
//  - outside [yMin, yMax[: the sphere's section is a circle; contacts of the edge ends (cylinder around the swept
//    segment) and of the edge with the two offset segment ends (closest lines);
//  - inside: the contact on the circle is found in a rotated frame (two rotations built with acos / BuildRotationMatrix)
//    where the plane normal is vertical, then brought back to the object frame.
// The smallest parameter over all edges is kept if it beats `q.best`. Trap: the decompiler loses the `_CIacos` argument
// (-x for the first of each pair, x for the second). Values left on the stack when `lineIntersection` returns 0 carry
// over to the next edge, like the original's locals.
bool CollisionQueries::collideWithPolygonEdges(ObjectQuery& q, const Vec3& normal, const uint16_t* idx, int count) const {
  ORIG_ADDR(0x004abd30);  // CollideWithPolygonEdges
  ++edgeFallbacks;
  constexpr double kRadToDeg = 57.29577951308232;
  const float eps = 0.0001f;
  const Vec3 d = q.dirLocal, up = q.upLocal, negD = neg(d);
  const float r = q.radius;
  const Vec3 &segA = q.segLocalA, &segB = q.segLocalB;
  const bool dirNonZero = !(std::fabs(d[0]) < eps && std::fabs(d[1]) < eps && std::fabs(d[2]) < eps);
  float bestE = FLT_MAX;
  Vec3 bestHit = {0, 0, 0};
  // The original's locals that survive from one edge to the next.
  Vec3 X = {0, 0, 0};
  float sKept = 0, uKept = 0;
  const auto cosSinMatrix = [](double angleExt, float angleStored) {
    const float c = f(std::cos(angleExt)), sn = f(std::sin(static_cast<double>(angleStored)));
    return Mat3{c, 0.0f, sn, 0.0f, 1.0f, 0.0f, -sn, 0.0f, c};
  };
  for (int i = 0; i < count; ++i) {
    const int next = (i + 1) == count ? 0 : i + 1;
    float res = FLT_MAX;
    const float* pa = q.vertices.at(idx[i]);
    const float* pb = q.vertices.at(idx[next]);
    const Vec3 P = {pa[0], pa[1], pa[2]}, Q = {pb[0], pb[1], pb[2]};
    const Vec3 e = sub(Q, P);
    const bool edgeNonZero = !(std::fabs(e[0]) < eps && std::fabs(e[1]) < eps && std::fabs(e[2]) < eps);
    const float c0 = f(static_cast<double>(negD[2]) * e[1] - static_cast<double>(negD[1]) * e[2]);
    const float c1 = f(static_cast<double>(negD[0]) * e[2] - static_cast<double>(negD[2]) * e[0]);
    const float c2 = f(static_cast<double>(negD[1]) * e[0] - static_cast<double>(negD[0]) * e[1]);
    const float cl = f(std::sqrt(static_cast<double>(c2) * c2 + static_cast<double>(c1) * c1 + static_cast<double>(c0) * c0));
    if (eps < cl) {
      const Vec3 ne = {f(-(static_cast<double>(c0) / cl)), f(-(static_cast<double>(c1) / cl)), f(-(static_cast<double>(c2) / cl))};
      const float D = f(-(static_cast<double>(ne[2]) * P[2] + static_cast<double>(ne[1]) * P[1] + static_cast<double>(ne[0]) * P[0]) + static_cast<double>(q.local[0]) * ne[0] +
                        static_cast<double>(q.local[2]) * ne[2] + static_cast<double>(q.local[1]) * ne[1]);
      float t = f(static_cast<double>(up[2]) * ne[2] + static_cast<double>(up[1]) * ne[1] + static_cast<double>(up[0]) * ne[0]);
      t = std::fabs(t) <= eps ? FLT_MAX : f(-static_cast<double>(D) / t);
      if (t < q.yMin || q.yMax <= t) {
        // --- Outside the swept segment: contacts of the edge ends and the edge itself ---
        const float r2 = f(static_cast<double>(r) * r - static_cast<double>(D) * D);
        if (0.0f <= r2) {
          Vec3 sw[2];
          collision::buildSphereSweptSegment(d, segA, segB, f(std::sqrt(static_cast<double>(r2))), sw);
          const float offY = f(-(static_cast<double>(D) * ne[1])), offZ = f(-(static_cast<double>(D) * ne[2]));
          const double offX = -(static_cast<double>(D) * ne[0]);
          const Vec3 S0 = {f(sw[0][0] + offX), f(static_cast<double>(sw[0][1]) + offY), f(static_cast<double>(sw[0][2]) + offZ)};
          const Vec3 S1 = {f(sw[1][0] + offX), f(static_cast<double>(sw[1][1]) + offY), f(static_cast<double>(sw[1][2]) + offZ)};
          float tScratch = 0;
          const auto endpoint = [&](const Vec3& V, int& param) {
            bool outside = false;
            float t0 = 0, t1 = 0;
            if (!collision::segmentSphereIntersection(V, negD, segA, segB, r, t0, t1)) {
              outside = true;
              param = collision::segmentParam(V, segA, segB);
            } else {
              const Vec3 pt = {f(static_cast<double>(t0) * negD[0] + V[0]), f(static_cast<double>(t0) * negD[1] + V[1]), f(static_cast<double>(t0) * negD[2] + V[2])};
              param = collision::segmentParam(pt, segA, segB);
              if (0.0f <= t0 || collision::pointNearSegment(V, segA, segB, r, tScratch)) {
                if (t0 < res) {
                  res = t0;
                  X = V;
                }
              } else {
                outside = true;
              }
            }
            return outside;
          };
          int paramA = 0, paramB = 0;
          endpoint(P, paramA);
          endpoint(Q, paramB);
          bool lineFromS0 = false, lineFromS1 = false;
          switch (3 * paramA + 4 + paramB) {
            case 0:
            case 8:
              res = FLT_MAX;
              break;
            case 1:
            case 3:
              lineFromS0 = true;
              break;
            case 2:
            case 6:
              lineFromS0 = true;
              lineFromS1 = true;
              break;
            case 5:
            case 7:
              lineFromS1 = true;
              break;
            default:
              break;
          }
          const auto edgeToSweptLine = [&](const Vec3& S) {
            Vec3 pt;
            float s = 0, u = 0;
            if (collision::lineIntersection(P, e, S, d, pt, s, u) == 1 && (0.0f <= u || collision::pointNearSegment(pt, segA, segB, r, tScratch)) && u < res) {
              res = u;
              X = pt;
            }
          };
          if (lineFromS0 && dirNonZero && edgeNonZero) edgeToSweptLine(S0);
          if (lineFromS1 && dirNonZero && edgeNonZero) edgeToSweptLine(S1);
        }
      } else {
        // --- Inside the swept segment: contact on the circular section, in a frame where the plane normal is vertical ---
        res = FLT_MAX;
        const Vec3 hc = {f(static_cast<double>(t) * up[0] + q.local[0]), f(static_cast<double>(t) * up[1] + q.local[1]), f(static_cast<double>(t) * up[2] + q.local[2])};
        const float x0 = f(static_cast<double>(ne[2]) * e[1] - static_cast<double>(ne[1]) * e[2]);
        const float x1 = f(static_cast<double>(ne[0]) * e[2] - static_cast<double>(ne[2]) * e[0]);
        const float x2 = f(static_cast<double>(ne[1]) * e[0] - static_cast<double>(ne[0]) * e[1]);
        const float xl = f(std::sqrt(static_cast<double>(x2) * x2 + static_cast<double>(x1) * x1 + static_cast<double>(x0) * x0));
        if (eps < xl) {
          const Vec3 w = {f(-(static_cast<double>(x0) / xl)), f(-(static_cast<double>(x1) / xl)), f(-(static_cast<double>(x2) / xl))};
          // First rotation: around Y, bringing `up`'s horizontal component onto X, then BuildRotationMatrix(0, yaw, roll).
          const auto yawOf = [&](const Vec3& v, float& storedRad, double& cosArg) {
            const float h = f(std::sqrt(static_cast<double>(v[2]) * v[2] + static_cast<double>(v[0]) * v[0]));
            double deg = 0.0;
            if (eps <= h) {
              const float nx = f(static_cast<double>(v[0]) / h);
              deg = std::acos(-static_cast<double>(nx)) * kRadToDeg;
              if (v[2] < 0.0f) deg = -deg;
            }
            cosArg = deg * kDegToRad;
            storedRad = f(cosArg);
          };
          const auto rollOf = [&](const Vec3& rotated) {
            const float len = f(std::sqrt(static_cast<double>(rotated[2]) * rotated[2] + static_cast<double>(rotated[1]) * rotated[1] + static_cast<double>(rotated[0]) * rotated[0]));
            const float nx = f(static_cast<double>(rotated[0]) / len), ny = f(static_cast<double>(rotated[1]) / len);
            double deg = std::acos(static_cast<double>(nx)) * kRadToDeg;
            if (ny < 0.0f) deg = -deg;
            return f((deg - -90.0) * kDegToRad);
          };
          float yaw1 = 0;
          double yaw1Ext = 0;
          yawOf(up, yaw1, yaw1Ext);
          const Vec3 upTurned = collision::transformVector(up, cosSinMatrix(yaw1Ext, yaw1));
          const Mat3 m11c = buildRotationMatrix(0.0f, yaw1, rollOf(upTurned));
          const Vec3 w1 = collision::transformVector(w, m11c);
          const Vec3 n1 = collision::transformVector(ne, m11c);
          float yaw2 = 0;
          double yaw2Ext = 0;
          yawOf(n1, yaw2, yaw2Ext);
          const Vec3 n1Turned = collision::transformVector(n1, cosSinMatrix(yaw2Ext, yaw2));
          const Mat3 m140 = buildRotationMatrix(0.0f, yaw2, rollOf(n1Turned));
          const Vec3 w2 = collision::transformVector(w1, m140);
          const float ratio = f(std::sqrt(static_cast<double>(n1[2]) * n1[2] + static_cast<double>(n1[0]) * n1[0]) / n1[1]);
          const Vec3 inRotated = {f(std::sqrt(static_cast<double>(ratio) * ratio - -1.0) * r * w2[0]), 0.0f, f(static_cast<double>(r) * w2[2])};
          const Vec3 back = collision::rotateVector(collision::rotateVector(inRotated, m11c), m140);
          const Vec3 Pc = {f(static_cast<double>(back[0]) + hc[0]), f(static_cast<double>(back[1]) + hc[1]), f(static_cast<double>(back[2]) + hc[2])};
          int lineCode = 0;
          if (dirNonZero && edgeNonZero) {
            lineCode = collision::lineIntersection(P, e, Pc, d, X, sKept, uKept);
            // `X`, `sKept` and `uKept` are only written if the lines intersect; code 2 above is 1 in the original once `s` is in [0, 1].
          }
          float tScratch = 0;
          bool done = false;
          if (collision::segmentParam(Pc, segA, segB) == 0 && lineCode == 1) {
            res = uKept;
            if (uKept < 0.0f && !collision::pointNearSegment(X, segA, segB, r, tScratch)) res = FLT_MAX;
            done = true;
          }
          if (!done) {
            X = 0.0f <= sKept ? Q : P;
            float t0 = 0, t1 = 0;
            if (collision::segmentSphereIntersection(X, negD, segA, segB, r, t0, t1)) {
              const Vec3 pt = {f(static_cast<double>(t0) * negD[0] + X[0]), f(static_cast<double>(t0) * negD[1] + X[1]), f(static_cast<double>(t0) * negD[2] + X[2])};
              if (collision::segmentParam(pt, segA, segB) == 0) {
                res = t0;
                if (t0 < 0.0f && !collision::pointNearSegment(X, segA, segB, r, tScratch)) res = FLT_MAX;
              }
            }
          }
        }
      }
    }
    if (res < bestE) {
      bestE = res;
      bestHit = X;
    }
  }
  if (bestE < q.best) {
    q.best = bestE;
    q.hitNode = q.current;
    q.hitPolyCount = count;
    q.hitSphere = q.sphere;
    q.hit = bestHit;
    q.localCopy = q.local;
    q.segA = q.segLocalA;
    q.segB = q.segLocalB;
    q.hitNormal = normal;
    q.dirCopy = q.dir;
    q.hitType = 0;
    q.hitKind = 1;
    q.hitPoly = idx;
    q.hitPolyIndex = q.polyIndex;
    return true;
  }
  return false;
}

// The mode (0..6) picks the forbidden-component masks (`mask1` for sphere sweeps, `mask2` / `mask3` for the capsule
// ends), the retry count (3, or 1 for mode 6) and whether the backed-off step is limited. Each retry: the move segment,
// lengthened by 2 units, is tested against the scenery; without a contact before the end the character moves the whole
// way; otherwise it moves to 1 unit from the contact (or backs off in growing 10 % steps until the hit object no longer
// blocks), then the rest of the move is projected on the surface (component against the normal removed) and replayed.
bool CollisionQueries::resolveCharacterCollision(Actor& actor, const Vec3& move, Vec3& pushOut, int mode, int type, const Params& params,
                                                 const std::function<void(const Vec3&)>& moveBy) const {
  ORIG_ADDR(0x00469580);  // ResolveCharacterCollision
  uint32_t flagBit0, mask1, mask3, mask2 = 0;
  int vertical, maxIter;
  Vec3 mv = move;
  Mat3 matrix = actor.matrix;
  switch (mode) {
    case 0: flagBit0 = 1; mask1 = 0; mask3 = 0xc000c; vertical = 0; maxIter = 3; break;
    case 1: flagBit0 = 1; mask1 = 0xc000c; mask3 = 0xc000c; vertical = 1; maxIter = 3; break;
    case 2: flagBit0 = 0; mask1 = 0xc000c; mask3 = 0xc000c; vertical = 0; maxIter = 3; break;
    case 3:
      flagBit0 = 1;
      mask1 = 0xc000c;
      mask3 = 0xc000c;
      vertical = 0;
      maxIter = 3;
      matrix = collision::multiplyMatrix(world_.view(actor.node).matrix(), actor.matrix);
      break;
    case 4: flagBit0 = 1; mask1 = 0xc000c; mask3 = 0xc000c; vertical = 1; maxIter = 3; mv[1] = 0.0f; break;
    case 5: flagBit0 = 1; mask1 = 0; mask3 = 0; vertical = 0; maxIter = 3; break;
    case 6: flagBit0 = 1; mask1 = 0; mask3 = 0; vertical = 0; maxIter = 1; break;
    default: return false;
  }
  bool collided = false;
  Vec3 push = {0, 0, 0};
  float len = f(std::sqrt(dot3(mv, mv)));
  Vec3 dir = {0, 0, 0};
  if (len <= 0.0001f) {
    len = 0.0f;
  } else {
    dir = {f(static_cast<double>(mv[0]) / len), f(static_cast<double>(mv[1]) / len), f(static_cast<double>(mv[2]) / len)};
  }
  ObjectQuery q;
  q.actor = actor.node;
  q.actorMatrix = &matrix;
  q.flags = flagBit0;
  const formats::ThreeDoModel& model = *actor.model;
  int iter = 0;
  int qtype = type;
  for (;;) {
    if (len <= 0.0f || maxIter <= iter) {
      pushOut = push;
      if (q.hitNode.valid()) lastHitNode = q.hitNode;
      return collided;
    }
    const float ext = f(static_cast<double>(len) - -2.0);
    const Vec3 extVec = scaled(dir, ext);
    q.extra = 0;
    q.mask1 = mask1;
    // FindTwoHighestSurfaces: the lowest sphere and the next one; if identical, touch-sphere sweep only.
    int lowest = -1, second = -1;
    float bestBottom = -FLT_MAX, secondBottom = -FLT_MAX;
    for (size_t i = 0; i < model.touchSpheres.size(); ++i) {
      const float bottom = model.touchSpheres[i].radius + model.touchSpheres[i].y;
      if (bestBottom < bottom) {
        lowest = static_cast<int>(i);
        bestBottom = bottom;
      }
    }
    for (size_t i = 0; i < model.touchSpheres.size(); ++i) {
      const float bottom = model.touchSpheres[i].radius + model.touchSpheres[i].y;
      if (secondBottom < bottom && bottom < bestBottom) {
        second = static_cast<int>(i);
        secondBottom = bottom;
      }
    }
    if (second < 0) second = lowest;
    q.skipSphere = lowest;
    q.only = params.only;  // `_DAT_006a52b8 = param_10`
    q.actorRadius = actor.radius;
    q.start = actor.position;
    q.end = add(extVec, actor.position);
    q.dir = dir;
    if (q.skipSphere == second) {
      qtype = 0;
      q.skipSphere = -1;
      q.flags = (q.flags & ~1u) | 2;
    }
    if (qtype == 0) {
      queryBoundingBoxObjects(q, model);
    } else if (qtype == 1) {
      float maxRadius = 0.0f;
      q.yMax = -FLT_MAX;
      float minBottom = FLT_MAX;
      for (const formats::TouchSphere& s : model.touchSpheres) {
        if (maxRadius < s.radius) maxRadius = s.radius;
        const float top = f(static_cast<double>(s.y) + s.radius);
        if (f(static_cast<double>(s.y) - s.radius) < minBottom) minBottom = f(static_cast<double>(s.y) - s.radius);
        if (q.yMax < top) q.yMax = top;
      }
      if ((q.flags & 1) != 0) q.yMax = f(static_cast<double>(q.yMax) - params.stepHeight);
      q.radius = f(static_cast<double>(maxRadius) * params.probeScale);
      q.yMin = minBottom;
      q.mask2 = mask2;
      q.mask3 = mask3;
      queryCollisionBox(q);
    }
    float slide = 0, retreat = 0, advance = 0;
    Vec3 out = {0, 0, 0};  // normalized push-out vector (local_20, local_1c, local_18)
    if (q.best != FLT_MAX) {
      const ObjectView hitView = world_.view(q.hitNode);
      const Vec3 nWorld = collision::transformVector(q.hitNormal, hitView.matrix());
      uint32_t useMask = mask1;
      if (qtype == 1 && q.hitType != 0) {
        if (q.hitType == 1) {
          useMask = mask2;
          if (vertical != 0 && dir[1] <= 0.0f) {
            const double cosv = std::cos(static_cast<double>(params.slopeAngle) * kDegToRad);
            if (-static_cast<double>(nWorld[1]) < cosv) {
              useMask = mask2 | 0xc000c;
              mask2 = useMask;
            }
          }
        } else {
          useMask = mask3;
        }
      }
      const bool ok = collision::clampDirection(useMask, false, nWorld, out);
      if (ok) {
        if (qtype == 0) {
          if (q.best < 0.0f) {
            float t0 = 0, t1 = 0;
            const formats::TouchSphere& hs = model.touchSpheres[static_cast<size_t>(q.hitSphere)];
            if (collision::intersectRaySphere(q.hit, neg(out), q.localCopy, hs.radius, t0, t1)) {
              if (t1 < 0.0f) {
                if (!collision::intersectRaySphere(q.hit, neg(dir), q.localCopy, hs.radius, t0, t1) || t0 < 0.0f)
                  q.best = FLT_MAX;
                else
                  q.best = t0;
              } else {
                q.best = f(-static_cast<double>(t1));
              }
            }
          }
        } else if (qtype == 1 && q.best < 0.0f) {
          const Vec3 a = {q.localCopy[0], f(static_cast<double>(q.localCopy[1]) + q.yMin), q.localCopy[2]};
          const Vec3 b = {q.localCopy[0], f(static_cast<double>(q.localCopy[1]) + q.yMax), q.localCopy[2]};
          float t0 = 0, t1 = 0;
          if (collision::segmentSphereIntersection(q.hit, neg(out), a, b, q.radius, t0, t1)) {
            if (t1 < 0.0f) {
              if (!collision::segmentSphereIntersection(q.hit, neg(dir), a, b, q.radius, t0, t1) || t0 < 0.0f)
                q.best = FLT_MAX;
              else
                q.best = t0;
            } else {
              q.best = f(-static_cast<double>(t1));
            }
          }
        }
      }
    }
    if (len < q.best) {
      advance = len;
      slide = 0.0f;
      retreat = 0.0f;
    } else {
      if (1.0f <= q.best) {
        advance = f(static_cast<double>(q.best) - 1.0);
        retreat = 0.0f;
        slide = f(static_cast<double>(len) - advance);
      } else {
        slide = len;
        retreat = f(1.0 - static_cast<double>(q.best));
        advance = 0.0f;
        for (;;) {
          for (;;) {
            const Vec3 r = scaled(out, retreat);
            q.start = add(r, actor.position);
            if (q.start != actor.position) break;
            retreat = f(static_cast<double>(retreat) * 1.1);
          }
          q.end = add(extVec, q.start);
          if (qtype == 0)
            reinitObjectTransform(q, model);
          else if (qtype == 1)
            setupObjectCollisionQuery(q);
          if (1.0f <= q.best) break;
          retreat = f(static_cast<double>(retreat) * 1.1);
        }
      }
      collided = true;
    }
    Vec3 step;
    if (q.best == FLT_MAX) {
      step = {0, 0, 0};
    } else {
      step = scaled(out, retreat);
    }
    step = {f(static_cast<double>(advance) * dir[0] + step[0]), f(static_cast<double>(advance) * dir[1] + step[1]), f(static_cast<double>(advance) * dir[2] + step[2])};
    actor.position = add(actor.position, step);
    moveBy(step);
    if (slide != 0.0f) {
      float proj = f(-(static_cast<double>(out[2]) * dir[2] + static_cast<double>(out[1]) * dir[1] + static_cast<double>(out[0]) * dir[0]));
      if (proj < 0.0f) proj = 0.0f;
      proj = f(static_cast<double>(proj) * slide);
      const Vec3 pv = {f(static_cast<double>(out[0]) * proj), f(static_cast<double>(out[1]) * proj), f(static_cast<double>(out[2]) * proj)};
      const Vec3 nm = {f(static_cast<double>(slide) * dir[0] + pv[0]), f(static_cast<double>(slide) * dir[1] + pv[1]), f(static_cast<double>(slide) * dir[2] + static_cast<double>(proj) * out[2])};
      push = {f(static_cast<double>(pv[0]) + push[0]), f(static_cast<double>(pv[1]) + push[1]), f(static_cast<double>(proj) * out[2] + push[2])};
      len = f(std::sqrt(dot3(nm, nm)));
      if (len <= 0.0001f) {
        len = 0.0f;
      } else {
        dir = {f(nm[0] / len), f(nm[1] / len), f(nm[2] / len)};
      }
    }
    len = f(static_cast<double>(len) - advance);
    if (len < 0.0f) len = 0.0f;
    ++iter;
  }
}

}  // namespace omikron::game
