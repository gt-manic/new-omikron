#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "formats/three_do.h"
#include "game/inserted_polygons.h"
#include "game/material_pool.h"
#include "game/scene_nodes.h"
#include "render/light_fade.h"
#include "render/lighting.h"
#include "render/projection.h"

namespace omikron::render {

// The original CPU pipeline, from a scene's node tree to the projected triangle lists ("buckets") that `Render3DScene` turns
// into GPU vertices: `SubmitObjectDraw` (0x441030) -> `CullAndRenderSceneObjects` (0x48d3b0, distance, frustum) ->
// `TransformObjectPosition` (0x494650) -> `UpdateLightObjects` -> `ProjectLitVertexList` (0x4947f0) -> `SubmitMeshGeometry`
// (0x4951c0) -> `ClipTriangleNearPlane` (0x495e40) -> `EnqueueTriangle` (0x496740).
//
// Lighting (`UpdateLightObjects`, 0x440ca0): a top-level object marked `SceneNode::lit` (characters, objects:
// `RegisterObjectLight`) is projected by `ProjectScaledVertexList` (0x494e80) with the scene minimum color as base, not the
// model's, then gets each scene light whose box overlaps its own (`ComputeVertexLighting`, `render/lighting`). Unmarked objects
// (all scenery) keep their clamped model color. Animated colors (node flag 0x08000000) follow the `g_acVertexColorWave` wave,
// whose start phase is a heap address in the original (`PipelineSettings::waveBase`), plus 2 per model vertex.
//
// Environment map (node flag 0x04000000, `PipelineSettings::environmentMap`): second UV set of `projectVertices`. Animated colors
// of lit objects: `applyAnimatedVertexColor`. Billboards (scene effect sprites): `render/billboards`.

// Projected vertex (0x30 bytes in the original).
struct ProjectedVertex {
  float view[3] = {0, 0, 0};  // +0x00..+0x08: camera-space position (z at +0x08)
  float rhw = 0;              // +0x0C: 1 / z
  int32_t zFixed = 0;         // +0x10: ftol(z * 16384)
  float sx = 0, sy = 0;       // +0x14 / +0x18: screen position
  float u = 0, v = 0;         // +0x1C / +0x20: current face UVs
  float u2 = 0, v2 = 0;       // +0x24 / +0x28: environment map UVs
  uint32_t color = 0;         // +0x2C: B, G, R bytes (plus the source color's high byte)
  uint32_t source = 0;        // model vertex color before clamping (diagnostics)
  // Deviation (`PipelineSettings::enhancedLighting`): for lit-object vertices, camera-space normal, color before lights and the
  // object's light set (`SceneRasterList::lightSets`); -1: the per-vertex `color` is drawn, as in the original.
  float normal[3] = {0, 0, 0};
  uint32_t ambient = 0;
  int lightSet = -1;
};

// Corner of a queued triangle (9 words of the 0x7C-byte entry).
struct QueuedCorner {
  float sx = 0, sy = 0, u = 0, v = 0, u2 = 0, v2 = 0;
  float z = 0;     // camera-space depth
  float rhw = 0;
  uint32_t color = 0;
  uint32_t source = 0;  // diagnostics
  // Enhanced lighting (see `ProjectedVertex`): camera-space position and normal, color before lights, light set (-1: none).
  float viewX = 0, viewY = 0;
  float normal[3] = {0, 0, 0};
  uint32_t ambient = 0;
  int lightSet = -1;
};

struct QueuedTriangle {
  QueuedCorner corner[3];
  int32_t alphaMax = 255;     // entry+0x6C: ftol(node alpha * 255)
  uint16_t material = 0;      // texture descriptor material page (`+0x40`)
  uint32_t flags = 0;         // bucket index (14 bits)
  int next = -1;              // bucket chain (head insertion)
  int node = -1;              // source tree node (diagnostics)
};

// Scene settings the pipeline reads besides the projection.
struct PipelineSettings {
  uint32_t colorMin = 0, colorMax = 0x00FFFFFF;  // scene+0x1A0 / +0x1A4 (`Parse3DOScene`: max white, min = `.3DO` minimum brightness gray)
  float scrollU = 0, scrollV = 0;                // 0x00907304 / 0x00907300: texture scroll (node flags 0x01000000 / 0x02000000)
  bool environmentMap = false;                   // `IsEnvironmentMapEnabled`
  size_t maxTriangles = 0x20000;                 // `g_dwMaxMeshEntryCount`
  // Animated color wave start phase: (model vertex array address >> 4) & 0xFF in the original, a per-load constant (`projectNode`).
  int waveBase = 0;
  float envMapAngle = 0;                         // `g_flEnvMapAngle` (0x4e974c): animated color wave angle (+2 per frame, mod 256)
  bool lighting = true;                          // light marked objects (else they keep their model color)
  // Deviation (`EngineSettings::enhancedLighting`): lit-object vertices keep what per-pixel lighting needs (`ProjectedVertex::lightSet`).
  // Original per-vertex colors are still computed: drawing without it, and the tests, read them.
  bool enhancedLighting = false;
  // Deviation (`EngineSettings::smoothLightTransitions`): non-null, lights fade in and out of lit objects (`LightFade`) at game time
  // `lightFadeMs`.
  LightFade* lightFade = nullptr;
  uint32_t lightFadeMs = 0;
};

// Lights a lit object receives (boxes overlapping its own, `UpdateLightBounds`): `count` entries of
// `SceneRasterList::setLights` from `first`.
struct LightSet {
  uint32_t first = 0, count = 0;
};

// Node inputs to vertex projection: matrix (node+0x5C, camera space, WITHOUT scale), position (node+0x2C), scale
// (node+0x80 / 0x84 / 0x88) and coloring mode.
struct VertexProjectionParams {
  game::Mat3 matrix = game::kIdentity3;
  formats::Vec3 translation = {};
  formats::Vec3 scale = {1, 1, 1};
  bool lit = false;          // `ProjectScaledVertexList`: color = scene minimum (lighting adds to it)
  bool animated = false;     // node flag 0x08000000 (unlit objects only): byte + wave
  bool environment = false;  // `IsEnvironmentMapEnabled` and node flag 0x04000000: UV set 2
  uint32_t firstVertex = 0;  // first vertex index in the model array (wave phase)
};
// `ProjectLitVertexList` (0x4947f0) / `ProjectScaledVertexList` (0x494e80) over a node's vertices, one `ProjectedVertex` each.
void projectVertices(const Projection& projection, const PipelineSettings& settings, const VertexProjectionParams& params, std::span<const formats::Vertex> vertices, std::vector<ProjectedVertex>& out);
// `ApplyAnimatedVertexColor` (0x494180, end of `UpdateLightObjects`): animated colors of a LIT node with flag 0x08000000 (the
// player underwater). Each lit color becomes the model source color plus wave `w`: blue `T[B + 2w - 128]`, green
// `T[G + 2w - 96]`, red `T[R + 3w - 128]` (high byte kept), `T` being the `InitializeColorTables` clamp table (`colorClampAt`).
// Wave phase as in `projectVertices` (`waveBase`, two per vertex).
void applyAnimatedVertexColor(const Projection& projection, const PipelineSettings& settings, uint32_t firstVertex, std::span<const formats::Vertex> vertices, std::vector<ProjectedVertex>& out);
// Clamp table read by `ApplyAnimatedVertexColor`: `g_abColorRemapTable` (0x6a2ce0) indexed -256..511 (`g_abColorClampLow`, 256
// zeros; identity; `g_abColorClampHigh`, 256 x 255). Red goes down to -320: for -320..-257 the original reads the 64 bytes
// before (0x006A2BA0..0x006A2BDF), the current projection variables (`SetupCameraProjection`).
uint8_t colorClampAt(const Projection& projection, int k);

class SceneRasterList {
 public:
  SceneRasterList(const SceneView& view, const PipelineSettings& settings);

  // `CullAndRenderSceneObjects` on scene `scene` of `tree`: per top-level object, culling (distance, frustum), camera-space
  // kinematics, vertex projection, triangle submission. Nodes come from their source scenes' models (`SceneNodeTree::geometry`:
  // scenery, but also characters linked to the scene); `materials` gives each model's per-texture-descriptor material pages.
  struct ModelMaterials {
    std::span<const uint16_t> pages;                 // material page per texture descriptor (`TextureEntry+0x40`)
    // Face UVs with atlas offsets (`Load3DOTexturesAndPalettes` rewrites them into the model); null: file UVs.
    const game::MaterialPool::AtlasUvs* uvs = nullptr;
  };
  using MaterialSource = std::function<ModelMaterials(const formats::ThreeDoModel&)>;
  // `hiddenRoot`: a top-level object not to submit, -1 for none (deviation: `GameSession::playerOutsideOriginalFrame`).
  void submitScene(game::SceneNodeTree& tree, int scene, const MaterialSource& materials, int hiddenRoot = -1);

  // Object instance of `RenderObjectInstances` (0x48d7f0; crowd, vehicles): a `tree` model drawn at a position and matrix,
  // animated by a bank, at the distance-chosen LOD. Submit AFTER the scenes (the original draws instances last, last attached first).
  struct ObjectInstance {
    struct Lod {
      int node = -1;           // top-level object root (`BuildObjectLodChains`: block objects from `param_2 + 1`)
      float threshold = 0;     // view depth below which this level draws
    };
    game::SceneNodeTree* tree = nullptr;  // model tree (a scene)
    int scene = 0;
    int model = -1;                       // `instance+0x08`: root node whose radius is tested and whose subtree counts tracks
    std::span<const Lod> chain;           // `instance+0x20`: empty = model only
    formats::Vec3 position = {};          // `instance+0x10`
    const game::Mat3* matrix = nullptr;   // `instance+0x0C`
    const formats::AnimBank* animation = nullptr;  // `instance+0x1C` (object class): null keeps last local matrices
    float time = 0;                       // `instance+0x24`
    bool lit = true;                      // `instance+0x28 != -1` (`LightInstance`)
    int detailLevel = 2;                  // `g_dwGameSettings` byte 3
    // Deviation (`EngineSettings::crowdDetail`): `chain` thresholds scaled by this (1 = original); 0: always the first level,
    // without the `detailLevel` skip.
    float lodScale = 1.0f;
    const formats::ThreeDoModel* lightModel = nullptr;  // attach scene scenery, for its lights
    int fadeId = -1;                      // instance id across frames (`PipelineSettings::lightFade`); negative: no fade
  };
  bool submitInstance(const ObjectInstance& instance, const MaterialSource& materials);
  // One top-level object (`CullAndRenderSceneObjects` on it alone): passer shadows.
  void submitSceneRoot(game::SceneNodeTree& tree, int scene, int root, const MaterialSource& materials);
  // One model (scenery only).
  void submitScene(game::SceneNodeTree& tree, int scene, const formats::ThreeDoModel& model, std::span<const uint16_t> materials);
  // `SubmitMeshVertices` (0x496fc0): per-frame inserted geometry (character shadows), between sprites and instances.
  void submitInserted(const game::InsertedPolygons& geometry, const MaterialSource& materials);
  // Top-level objects `CullAndRenderSceneObjects` visited (node, +0x1C projected or not), in order; next frame reads the flag
  // (character shadows).
  std::vector<std::pair<int, bool>> rootVisits;

  const Projection& projection() const { return projection_; }
  const SceneView& view() const { return view_; }
  const PipelineSettings& settings() const { return settings_; }
  const Frustum& frustum() const { return frustum_; }
  // `SubmitBillboardQuads` (0x4969c0, `render/billboards`): two projected triangles into bucket `flags` (the walk sees the second
  // first). False when the queue is full (`g_dwMaxMeshEntryCount < g_dwSubmittedTriangleCount + 2`; the original stops sprites).
  bool queueQuad(QueuedTriangle first, QueuedTriangle second, uint32_t flags);
  const std::vector<QueuedTriangle>& triangles() const { return triangles_; }
  // Enhanced lighting: light sets of lit objects and their lights (view space).
  const std::vector<LightSet>& lightSets() const { return lightSets_; }
  const std::vector<ViewLight>& setLights() const { return setLights_; }
  // Bucket triangles in `Render3DScene` walk order (head insertion: last submitted first).
  std::vector<int> bucket(uint32_t index) const;
  // Non-empty bucket indices, ascending.
  std::vector<uint32_t> usedBuckets() const;

  // Frame statistics.
  struct Stats {
    size_t objectsConsidered = 0, objectsVisible = 0, nodesSubmitted = 0;
    size_t trianglesTested = 0, trianglesQueued = 0, trianglesClipped = 0, litObjects = 0, lightApplications = 0;
  } stats;

 private:
  struct Context;  // submission state (model, materials, projected vertices per node)
  void initLights(Context& ctx, const formats::ThreeDoModel* sceneModel);
  void submitCulledRoot(Context& ctx, int root);
  void submitRoot(Context& ctx, int root, float lightRadius);
  void prepareEnhancedLighting(Context& ctx, const std::vector<int>& subtree, const std::vector<float>& weights);
  void projectNode(Context& ctx, int node, bool lit);
  void submitNode(Context& ctx, int node);
  void clipTriangle(Context& ctx, const QueuedTriangle& templ, ProjectedVertex* a, ProjectedVertex* b, ProjectedVertex* c);
  void enqueue(Context& ctx, const QueuedTriangle& templ, const ProjectedVertex* a, const ProjectedVertex* b, const ProjectedVertex* c);

  SceneView view_;
  PipelineSettings settings_;
  Projection projection_;
  Frustum frustum_;
  std::vector<QueuedTriangle> triangles_;
  std::vector<int> buckets_;  // 0x4000 list heads
  std::vector<LightSet> lightSets_;
  std::vector<ViewLight> setLights_;
};

}  // namespace omikron::render
