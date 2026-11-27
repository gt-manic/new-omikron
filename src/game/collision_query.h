#pragma once

#include <cfloat>
#include <cstdint>
#include <functional>

#include "game/collision_world.h"

namespace omikron::game {

// The original query block (`DAT_006a5100`, 0x1C0+ bytes): one record serves downward rays (`PickNearestObject`,
// `PickObjectInBox`), segments (`SweepSegmentObjects`, `IntersectSegmentObjects`) and capsule sweeps (`ResolveCharacterCollision`).
// Original pointers (nodes, polygons, spheres) become references or indices here.
struct ObjectQuery {
  // --- `PickNearestObject` results (written by `RecordNearestObjectHit`) ---
  Vec3 point = {0, 0, 0};        // +0x00, ray origin (toward +Y)
  int sceneA = 0, sceneB = 0;    // +0x0C / +0x10, scene (1 + rank) of the best object and of the best from ANOTHER scene; 0: none
  ObjectRef nodeA, nodeB;        // +0x14 / +0x18
  float distA = FLT_MAX, distB = FLT_MAX;  // +0x1C / +0x20
  float extA = 0, extB = 0;      // +0x24 / +0x28, copies of `best2`
  Vec3 normalA = {0, 0, 0}, normalB = {0, 0, 0};  // +0x2C / +0x38, world normals
  Vec3 hitA = {0, 0, 0}, hitB = {0, 0, 0};        // +0x44 / +0x50, hit points, node space
  int typeA = 0, typeB = 0;      // +0x5C / +0x60, `hitKind` of the best hit

  // --- Actor (the moving character) ---
  ObjectRef actor;               // +0x64, character root node
  int actorSkip = 0;             // (reserved)
  const Mat3* actorMatrix = nullptr;  // +0x68
  float actorRadius = 0;         // +0x6C, bounding radius of the actor's object

  // --- Query segment or ray ---
  Vec3 start = {0, 0, 0};        // +0x70, world
  Vec3 end = {0, 0, 0};          // +0x7C
  float best = FLT_MAX;          // +0x88, best distance (parameter along the move)
  float best2 = 0;               // +0x8C
  float box[6] = {};             // +0x90, query box (min x, max x, min y, max y, min z, max z)
  Vec3 local = {0, 0, 0};        // +0xA8, start in the current object's space
  Vec3 localEnd = {0, 0, 0};     // +0xB4, end
  float radius = 0;              // +0xC0, actor sphere radius
  collision::VertexView vertices;  // +0xC4, current object's vertices
  ObjectRef current;             // +0xC8, current object
  Vec3 hit = {0, 0, 0};          // +0xCC, hit point
  Vec3 localCopy = {0, 0, 0};    // +0xD8
  Vec3 segA = {0, 0, 0}, segB = {0, 0, 0};  // +0xE4 / +0xF0, swept segment ends
  int hitKind = 0;               // +0x100, 0 face, 1 edge / vertex
  Vec3 hitNormal = {0, 0, 0};    // +0x104, hit polygon normal
  ObjectRef hitNode;             // +0x110
  int hitSphere = -1;            // +0x114
  const uint16_t* hitPoly = nullptr;  // +0x118
  int hitPolyCount = 0;          // +0x11C
  float dotA = 0, dotB = 0;      // +0x120 / +0x124
  Vec3 dirCopy = {0, 0, 0};      // +0x128, `dir` at the best hit
  Vec3 dir = {0, 0, 0};          // +0x134, move direction (world, normalized)
  Vec3 dirLocal = {0, 0, 0};     // +0x140, same in the current object's space
  int skipSphere = -1;           // +0x14C, contact sphere to skip
  int sphere = -1;               // +0x150, current contact sphere
  uint32_t polyIndex = 0;        // +0x154, current polygon index (bit 31: quad)
  uint32_t hitPolyIndex = 0;     // +0x158
  uint32_t flags = 0;            // +0x15C, bit 0 skip `skipSphere`, bit 1 full sphere offset
  uint32_t mask1 = 0, mask2 = 0, mask3 = 0;  // +0x160 / +0x164 / +0x168, move components forbidden
  Vec3 scratch = {0, 0, 0};      // +0x16C
  float yMin = 0, yMax = 0;      // +0x178 / +0x17C
  Vec3 segLocalA = {0, 0, 0}, segLocalB = {0, 0, 0};  // +0x180 / +0x18C, swept segment in the current object's space
  Vec3 outNormal = {0, 0, 0};    // +0x198, contact normal kept
  Vec3 upLocal = {0, 1, 0};      // +0x1A4, Y axis in the current object's space
  int sign = 0;                  // +0x1B0, sign of the move's vertical component
  int hitType = 0;               // +0x1B4
  const ObjectRef* only = nullptr;  // +0x1B8, non-null: only this object is queried (see `CollisionWorld::queryObjectsInBox`)
  int extra = 0;                 // +0x1BC
};

// Ground and segment queries on the collision world, named after the original functions.
class CollisionQueries {
 public:
  explicit CollisionQueries(const CollisionWorld& world) : world_(world) {}

  // `PickNearestObject` (0x443560): ground under (x, y, z), a +Y ray wrapped in a sphere of `radius`. Returns 0 if nothing,
  // else 1 + hit type. `isSingle`: the best object of another scene is not as close (within `threshold`). `normal`, `hit` in world.
  struct Pick {
    ObjectRef node;
    float distance = 0;
    float ext = 0;
    Vec3 normal = {0, 0, 0};
    Vec3 hit = {0, 0, 0};
    bool isSingle = true;
    int type = 0;  // original return value (0: nothing)
  };
  Pick pickNearestObject(float x, float y, float z, float radius, float threshold) const;

  // `PickObjectInBox` (0x4433b0): object under the point (thin +Y ray). True if found; `distance` along the ray.
  struct InBox {
    ObjectRef node;
    Vec3 normal = {0, 0, 0};
    float distance = 0;
  };
  bool pickObjectInBox(float x, float y, float z, InBox& out) const;

  // `SweepSegmentObjects` (0x444f60): sweeps a sphere of `radius` along [start, end] (world). True on the first collision;
  // `distance` is the length travelled before contact.
  struct Sweep {
    Vec3 hit = {0, 0, 0};
    Vec3 normal = {0, 0, 0};
    float distance = 0;
  };
  bool sweepSegmentObjects(const Vec3& start, const Vec3& end, float radius, Sweep& out) const;
  // `IntersectSegmentObjects` (0x444810): thin segment [start, end] against polygons.
  struct Segment {
    Vec3 hit = {0, 0, 0};
    float distance = 0;
    ObjectRef node;
    uint32_t polyIndex = 0;
  };
  // Non-zero `extra` = `IntersectObjectSegmentAlt` (0x4449e0): same body, nodes with flag 0x800 skipped.
  bool intersectSegmentObjects(const Vec3& start, const Vec3& end, Segment& out, int extra = 0) const;

  // `ResolveCharacterCollision` (0x469580): moves the character by `move`, sliding along surfaces (up to three passes), through
  // `moveBy`. `pushOut`: the part of the move due to sliding. True if there was a collision.
  struct Actor {
    ObjectRef node;                         // character root node
    const formats::ThreeDoModel* model = nullptr;  // for the contact spheres
    float radius = 0;                       // bounding radius of the character's object (`object+0x58`)
    Mat3 matrix = kIdentity3;               // `Perso.aWorldMatrix`
    Vec3 position = {0, 0, 0};
  };
  struct Params {
    float stepHeight = 11.811024f;   // `_DAT_00910340`
    float slopeAngle = 30.0f;        // `_DAT_0091033c`
    float probeScale = 1.0f;         // `_DAT_00910358`
    const ObjectRef* only = nullptr;  // `param_10` (copied to context +0x1B8): non-null, only this object is swept
  };
  // Calls to `CollideWithPolygonEdges`, the fallback for sweeps that hit nothing by planes.
  mutable size_t edgeFallbacks = 0;
  // `INT_006a5210` (+0x110 of the global context `DAT_006a5100`): object of the last hit kept by a sweep. Global in the original,
  // so it stays the last hit until another one is kept (read by `MoveObjectOnPathWithCollision`).
  mutable ObjectRef lastHitNode;
  bool resolveCharacterCollision(Actor& actor, const Vec3& move, Vec3& pushOut, int mode, int type, const Params& params, const std::function<void(const Vec3&)>& moveBy) const;

 private:
  void recordNearestObjectHit(ObjectQuery& q, const ObjectView& node) const;
  void recordObjectInBoxHit(ObjectQuery& q, const ObjectView& node) const;
  void cullPolygonsToBounds(ObjectQuery& q, const ObjectView& node) const;
  void cullPolygonsToBox(ObjectQuery& q, const ObjectView& node) const;
  void raycastPolygon(ObjectQuery& q, const Vec3& normal, const uint16_t* idx, int count, const collision::VertexView& verts) const;
  void intersectRayPolygons(ObjectQuery& q, const Vec3& normal, const uint16_t* idx, int count, const collision::VertexView& verts) const;
  void intersectObjectRay(ObjectQuery& q, const ObjectView& node) const;
  bool intersectRayTriangle(ObjectQuery& q, const Vec3& normal, const uint16_t* idx, int count, const collision::VertexView& verts) const;
  void intersectObjectSimple(ObjectQuery& q, const ObjectView& node) const;
  void intersectObjectBounds(ObjectQuery& q, const ObjectView& node) const;
  bool intersectSphereTriangle(ObjectQuery& q, const Vec3& normal, const uint16_t* idx, int count) const;
  // Sweeps the character's capsule (type 1) and contact spheres (type 0).
  bool queryBoundingBoxObjects(ObjectQuery& q, const formats::ThreeDoModel& actorModel) const;
  void processBoundingBoxCandidate(ObjectQuery& q, const ObjectView& node, const formats::ThreeDoModel& actorModel) const;
  bool queryCollisionBox(ObjectQuery& q) const;
  void handleMeshColliderQuery(ObjectQuery& q, const ObjectView& node) const;
  void processMeshCollision(ObjectQuery& q, const ObjectView& node) const;
  bool collideSphereWithMesh(ObjectQuery& q, const Vec3& normal, const uint16_t* idx, int count) const;
  bool collideWithPolygonEdges(ObjectQuery& q, const Vec3& normal, const uint16_t* idx, int count) const;
  void setupObjectCollisionQuery(ObjectQuery& q) const;
  void reinitObjectTransform(ObjectQuery& q, const formats::ThreeDoModel& actorModel) const;
  void prepareSegmentFrame(ObjectQuery& q, const ObjectView& node) const;

  const CollisionWorld& world_;
};

}  // namespace omikron::game
