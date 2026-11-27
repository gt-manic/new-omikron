#include "render/cpu_pipeline.h"

#include <algorithm>
#include <cstring>
#include <cmath>
#include <limits>

#include "core/orig_addr.h"
#include "render/lighting.h"

namespace omikron::render {

using formats::kLinkedVertexBit;
using formats::kNoTexture;

namespace {

float f(double v) { return static_cast<float>(v); }

int32_t ftol(double v) {
  if (std::isnan(v) || v >= 2147483648.0 || v < -2147483648.0) return std::numeric_limits<int32_t>::min();
  return static_cast<int32_t>(v);
}

// Node flags the pipeline reads (`.3DO` object +0x00).
constexpr uint32_t kNodeNoVertices = 0x1;        // no projected vertices (redirect link)
constexpr uint32_t kNodeLinkedRequired = 0x10;   // linked vertices must exist
constexpr uint32_t kNodeNoCull = 0x40;           // top-level object not submitted (bit 0x40 in `CullAndRenderSceneObjects`)
constexpr uint32_t kNodeSkipMask = 0x800043;     // not drawn
constexpr uint32_t kNodeNoScreenReject = 0x20000;
constexpr uint32_t kNodeDoubleSided = 0x20000000;
constexpr uint32_t kNodeScrollU = 0x1000000, kNodeScrollV = 0x2000000;
constexpr uint32_t kNodeEnvironment = 0x4000000;

// Bucket bits taken from node flags (`SubmitMeshGeometry`).
uint32_t baseBucketFlags(uint32_t nodeFlags, bool environmentMap) {
  uint32_t b = 0;
  if (nodeFlags & 0x10000) b = 0x800;
  if (nodeFlags & 0x800) b |= 0x400;
  if (nodeFlags & 0x8000) b |= 0x400;
  if (nodeFlags & 0x1000) b |= 0x2000;
  if (nodeFlags & 0x2000) b |= 0x100;
  if (nodeFlags & 0x4000) b |= 0x200;
  if (environmentMap && (nodeFlags & kNodeEnvironment)) b |= 0x40;
  return b;
}

// Screen-space winding cross product: negative = back face.
double orientation(const ProjectedVertex& a, const ProjectedVertex& b, const ProjectedVertex& c) {
  return (static_cast<double>(a.sy) - b.sy) * (static_cast<double>(a.sx) - c.sx) - (static_cast<double>(a.sx) - b.sx) * (static_cast<double>(a.sy) - c.sy);
}

// Copies a corner's enhanced-lighting data (`PipelineSettings::enhancedLighting`) from the projected vertex.
QueuedCorner withLighting(QueuedCorner c, const ProjectedVertex& v) {
  c.viewX = v.view[0];
  c.viewY = v.view[1];
  std::copy(v.normal, v.normal + 3, c.normal);
  c.ambient = v.ambient;
  c.lightSet = v.lightSet;
  return c;
}

}  // namespace

struct SceneRasterList::Context {
  game::SceneNodeTree& tree;
  int scene;
  const MaterialSource& materials;

  struct NodeState {
    game::Mat3 matrix = game::kIdentity3;  // node+0x5C: camera-space object matrix
    formats::Vec3 translation = {};        // node+0x2C: camera-space object position
    std::vector<ProjectedVertex> vertices;
    bool projected = false;                // node+0x1C != 0
  };
  std::vector<NodeState> nodes;  // one per tree node

  uint32_t meshFlags = 0;        // g_dwMeshGeometryFlags
  uint32_t bucketBase = 0;       // g_wMeshGeometryBaseFlags
  std::vector<ViewLight> lights; // scene lights, view space
  std::vector<std::pair<formats::Vec3, formats::Vec3>> lightBoxes;  // their boxes (`AllocateObjectLight`)
  const void* lightModel = nullptr;  // model holding them (`LightFade`)
  int fadeId = -1;                   // instance id for `LightFade` (negative: no fade); otherwise the root is the id
  bool instance = false;

  Context(game::SceneNodeTree& t, int s, const MaterialSource& m) : tree(t), scene(s), materials(m), nodes(t.size()) {}
  NodeState& state(int node) { return nodes[static_cast<size_t>(node)]; }
};

SceneRasterList::SceneRasterList(const SceneView& view, const PipelineSettings& settings) : view_(view), settings_(settings), projection_(setupCameraProjection(view)), frustum_(computeFrustum(view, projection_)), buckets_(0x4000, -1) {}

std::vector<int> SceneRasterList::bucket(uint32_t index) const {
  std::vector<int> out;
  for (int i = buckets_[index]; i >= 0; i = triangles_[static_cast<size_t>(i)].next) out.push_back(i);
  return out;
}

std::vector<uint32_t> SceneRasterList::usedBuckets() const {
  std::vector<uint32_t> out;
  for (uint32_t i = 0; i < buckets_.size(); ++i)
    if (buckets_[i] >= 0) out.push_back(i);
  return out;
}

void SceneRasterList::submitScene(game::SceneNodeTree& tree, int scene, const formats::ThreeDoModel& model, std::span<const uint16_t> materials) {
  submitScene(tree, scene, [&](const formats::ThreeDoModel& m) { return ModelMaterials{&m == &model || tree.sceneModel(scene) == &m ? materials : std::span<const uint16_t>{}, nullptr}; });
}

// Per top-level object: rejected if flag 0x40 is set or farther than (radius + far distance); a childless object is tested
// against the four planes with its bounding sphere center (position + `+0x4C`), one with children with its position only.
// Then the subtree kinematics (`TransformObjectPosition`), vertex projection (`UpdateLightObjects` ->
// `WalkObjectSubtree(ProjectLitVertexList)`, or `ProjectScaledVertexList` plus lights when lit) and geometry submission.
void SceneRasterList::submitScene(game::SceneNodeTree& tree, int scene, const MaterialSource& materials, int hiddenRoot) {
  ORIG_ADDR(0x0048d3b0);  // CullAndRenderSceneObjects
  if (scene < 0 || static_cast<size_t>(scene) >= tree.sceneCount()) return;
  Context ctx(tree, scene, materials);
  initLights(ctx, tree.sceneModel(scene));
  for (int root = tree.sceneTop(scene); root >= 0; root = tree.node(root).nextSibling) {
    if (root == hiddenRoot) {
      rootVisits.emplace_back(root, false);  // like an object out of view
      continue;
    }
    submitCulledRoot(ctx, root);
  }
}

// One top-level object of `CullAndRenderSceneObjects`: flag, distance and frustum tests, then `submitRoot`.
void SceneRasterList::submitCulledRoot(Context& ctx, int root) {
  game::SceneNodeTree& tree = ctx.tree;
  const game::SceneNode& node = tree.node(root);
  const auto geometry = tree.geometry(root);
  if (!geometry.source) return;
  const formats::Node& src = *geometry.source;
  ++stats.objectsConsidered;
  rootVisits.emplace_back(root, false);  // `piVar1[7] = 0`
  if (node.flags & kNodeNoCull) return;
  const double dx = static_cast<double>(node.position[0]) - view_.cameraPosition[0];
  const double dy = static_cast<double>(node.position[1]) - view_.cameraPosition[1];
  const double dz = static_cast<double>(node.position[2]) - view_.cameraPosition[2];
  const double reach = static_cast<double>(src.boundsRadius) + projection_.farClip;
  if (!(dz * dz + dy * dy + dx * dx < reach * reach)) return;
  const bool leaf = node.firstChild < 0;
  const float px = leaf ? node.position[0] + src.boundsCenter[0] : node.position[0];
  const float py = leaf ? node.position[1] + src.boundsCenter[1] : node.position[1];
  const float pz = leaf ? node.position[2] + src.boundsCenter[2] : node.position[2];
  if (outsideFrustum(frustum_, px, py, pz, src.boundsRadius)) return;
  ++stats.objectsVisible;
  submitRoot(ctx, root, src.boundsRadius);
  rootVisits.back().second = ctx.state(root).projected;
}

// One top-level object (`CullAndRenderSceneObjects` on it alone): passer shadows, which the original links at the head of the
// crowd scene's root list.
void SceneRasterList::submitSceneRoot(game::SceneNodeTree& tree, int scene, int root, const MaterialSource& materials) {
  if (scene < 0 || static_cast<size_t>(scene) >= tree.sceneCount() || root < 0) return;
  Context ctx(tree, scene, materials);
  submitCulledRoot(ctx, root);
}

// Scene lights (from the scenery `.3DO`), transformed once to view space (`TransformPointsByMatrix`, at the first lit object).
void SceneRasterList::initLights(Context& ctx, const formats::ThreeDoModel* sceneModel) {
  if (!sceneModel) return;
  ctx.lightModel = sceneModel;
  for (const formats::Light& l : sceneModel->lights) {
    ctx.lights.push_back(transformLight(l, projection_.view, projection_.translation));
    formats::Vec3 lo, hi;
    float mn[3], mx[3];
    l.bounds(mn, mx);
    lo = {mn[0], mn[1], mn[2]};
    hi = {mx[0], mx[1], mx[2]};
    ctx.lightBoxes.emplace_back(lo, hi);
  }
}

// Instances attached to the scene go from last attached to first. An instance is a model (`instance+0x08`, a top-level root)
// drawn at `+0x10` with matrix `+0x0C`: rejected beyond (model radius + far distance) or outside the frustum (center = its
// position). The LOD chain (`+0x20`) picks the drawn root: advance while the level threshold <= the position's view depth;
// game detail 0 skips one level up front. With an animation (`+0x1C`), each subtree node takes track "node id - (skipped levels
// * model node count)" at key `ftol(time)` (`+0x24`), identity without a track. Then the root is placed (`SetObjectWorldMatrix`)
// and the subtree projected and lit like any top-level object, with the lights of the attach scene's scenery.
bool SceneRasterList::submitInstance(const ObjectInstance& in, const MaterialSource& materials) {
  ORIG_ADDR(0x0048d7f0);  // RenderObjectInstances
  if (!in.tree || in.model < 0 || static_cast<size_t>(in.model) >= in.tree->size()) return false;
  game::SceneNodeTree& tree = *in.tree;
  const auto modelGeometry = tree.geometry(in.model);
  if (!modelGeometry.source) return false;
  const float radius = modelGeometry.source->boundsRadius;
  ++stats.objectsConsidered;
  const double dx = static_cast<double>(in.position[0]) - view_.cameraPosition[0];
  const double dy = static_cast<double>(in.position[1]) - view_.cameraPosition[1];
  const double dz = static_cast<double>(in.position[2]) - view_.cameraPosition[2];
  const double reach = static_cast<double>(radius) + projection_.farClip;
  if (!(dz * dz + dy * dy + dx * dx < reach * reach)) return false;
  if (outsideFrustum(frustum_, in.position[0], in.position[1], in.position[2], radius)) return false;
  ++stats.objectsVisible;
  int node = in.model;
  int trackOffset = 0;
  if (!in.chain.empty()) {
    int nodeCount = 0;
    tree.walkSubtree(in.model, [&](int) { ++nodeCount; });
    const game::Mat3& m = projection_.view;
    const double x = in.position[0], y = in.position[1], z = in.position[2];
    const float depth = f(m[5] * y + m[8] * z + m[2] * x + projection_.translation[2]);
    size_t k = 0;
    if (in.lodScale > 0.0f) {
      for (int skip = 1 - in.detailLevel; skip > 0 && k + 1 < in.chain.size(); --skip, ++k) trackOffset += nodeCount;
      while (in.chain[k].threshold * in.lodScale <= depth && k + 1 < in.chain.size()) {
        trackOffset += nodeCount;
        ++k;
      }
    }
    node = in.chain[k].node;
  }
  if (in.animation) {
    const size_t key = static_cast<size_t>(std::max(ftol(in.time), 0));
    tree.walkSubtree(node, [&](int i) {
      const auto g = tree.geometry(i);
      const int64_t wanted = g.source ? static_cast<int64_t>(g.source->trackId) - trackOffset : -1;
      const formats::AnimTrack* track = wanted >= 0 ? in.animation->findTrack(static_cast<uint32_t>(wanted)) : nullptr;
      if (!track || track->rotationKeys.empty()) {
        tree.node(i).localRotation = game::kIdentity3;  // `g_flDefaultTransformMatrix`
      } else {
        tree.node(i).localRotation = game::quaternionToMatrix(track->rotationKeys[std::min(key, track->rotationKeys.size() - 1)]);
      }
    });
  }
  game::SceneNode& root = tree.node(node);
  root.position = in.position;
  if (in.matrix) {
    root.external = *in.matrix;
    root.hasExternal = true;
  }
  root.lit = in.lit;
  Context ctx(tree, in.scene, materials);
  ctx.instance = true;
  ctx.fadeId = in.fadeId;
  initLights(ctx, in.lightModel);
  submitRoot(ctx, node, radius);
  return true;  // `instance+0x00` bit 0: seen this frame
}

// Rest of `CullAndRenderSceneObjects` for a top-level object past distance and frustum tests (also used by
// `RenderObjectInstances`): subtree kinematics, vertex projection, lighting, submission. `lightRadius`: the box radius
// `UpdateLightBounds` uses.
void SceneRasterList::submitRoot(Context& ctx, int root, float lightRadius) {
  game::SceneNodeTree& tree = ctx.tree;
  const game::SceneNode& node = tree.node(root);
  // Object subtree, in walk order.
  std::vector<int> subtree;
  tree.walkSubtree(root, [&](int i) { subtree.push_back(i); });
  for (const int i : subtree) {
    // `TransformObjectPosition` (0x494650): camera-space object (same as `ApplyParentTransform`, with the view matrix as root).
    game::SceneNode& n = tree.node(i);
    Context::NodeState& st = ctx.state(i);
    const game::Mat3 local = n.hasExternal ? game::multiply(n.localRotation, n.external) : n.localRotation;
    if (n.parent < 0) {
      const double x = n.position[0], y = n.position[1], z = n.position[2];
      const game::Mat3& m = projection_.view;
      st.translation = {f(m[3] * y + m[0] * x + m[6] * z + projection_.translation[0]), f(m[1] * x + m[7] * z + m[4] * y + projection_.translation[1]),
                        f(m[2] * x + m[5] * y + m[8] * z + projection_.translation[2])};
      st.matrix = game::multiply(local, m);
    } else {
      const game::SceneNode& parent = tree.node(n.parent);
      const Context::NodeState& ps = ctx.state(n.parent);
      n.position = {parent.position[0] + n.offset[0], parent.position[1] + n.offset[1], parent.position[2] + n.offset[2]};
      const double ox = n.offset[0], oy = n.offset[1], oz = n.offset[2];
      const game::Mat3& p = ps.matrix;
      st.translation = {f(p[3] * oy + p[0] * ox + p[6] * oz + ps.translation[0]), f(p[1] * ox + p[7] * oz + p[4] * oy + ps.translation[1]),
                        f(p[2] * ox + p[5] * oy + p[8] * oz + ps.translation[2])};
      st.matrix = game::multiply(local, p);
    }
  }
  // `UpdateLightObjects` (0x440ca0): unlit objects project with vertex colors; lit ones with the ambient color, then get lights.
  const bool lit = settings_.lighting && node.lit;
  for (const int i : subtree) projectNode(ctx, i, lit);
  if (lit) {
    ++stats.litObjects;
    // `UpdateLightBounds(+0xB4, position, radius)`: object box (position +- root radius), then lights overlapping it on all axes.
    const double r = lightRadius;
    const auto overlaps = [&](size_t li) {
      const auto& [lo, hi] = ctx.lightBoxes[li];
      bool overlap = true;
      for (int a = 0; a < 3; ++a) {
        const double c = node.position[static_cast<size_t>(a)];
        overlap = overlap && c - r <= hi[static_cast<size_t>(a)] && lo[static_cast<size_t>(a)] <= c + r;
      }
      return overlap;
    };
    // Light weight: 1 if it overlaps the object, else 0 (original). Deviation: faded across frames with `lightFade`.
    std::vector<float> overlapWeights;
    const std::vector<float>* weights = nullptr;
    const int fadeId = ctx.instance ? (ctx.fadeId >= 0 ? -2 - ctx.fadeId : -1) : root;
    if (settings_.lightFade && fadeId != -1) {
      weights = &settings_.lightFade->weights(&tree, fadeId, ctx.lightModel, ctx.lights.size(), overlaps, settings_.lightFadeMs);
    } else {
      overlapWeights.resize(ctx.lights.size());
      for (size_t li = 0; li < ctx.lights.size(); ++li) overlapWeights[li] = overlaps(li) ? 1.0f : 0.0f;
      weights = &overlapWeights;
    }
    if (settings_.enhancedLighting) prepareEnhancedLighting(ctx, subtree, *weights);
    for (size_t li = 0; li < ctx.lights.size(); ++li) {
      const float weight = (*weights)[li];
      if (!(weight > 0.0f)) continue;
      ViewLight light = ctx.lights[li];
      if (weight < 1.0f) light.intensity *= weight;
      for (const int i : subtree) {
        Context::NodeState& st = ctx.state(i);
        if (!st.projected) continue;
        const auto g = tree.geometry(i);
        if (!g.source) continue;
        std::vector<uint32_t> colors(st.vertices.size());
        for (size_t k = 0; k < colors.size(); ++k) colors[k] = st.vertices[k].color;
        computeVertexLighting(light, st.translation, st.matrix, tree.node(i).flags, tree.vertices(i), colors);
        for (size_t k = 0; k < colors.size(); ++k) st.vertices[k].color = colors[k];
        ++stats.lightApplications;
      }
    }
  }
  if (lit) {
    // `WalkSubtreeWithCallback(.., ApplyAnimatedVertexColor)` after the lights, on all subtree nodes (unprojected ones: nothing to do).
    for (const int i : subtree) {
      Context::NodeState& st = ctx.state(i);
      const auto g = tree.geometry(i);
      if ((tree.node(i).flags & 0x8000000) == 0 || !st.projected || !g.source) continue;
      applyAnimatedVertexColor(projection_, settings_, g.source->vertexStart, tree.vertices(i), st.vertices);
    }
  }
  for (const int i : subtree)
    if ((tree.node(i).flags & kNodeSkipMask) == 0 && ctx.state(i).projected) submitNode(ctx, i);
}

// Deviation (`PipelineSettings::enhancedLighting`): the object's light set (same as `ComputeVertexLighting`'s), and per projected
// vertex its camera-space normal and color before lights. `ComputeVertexLighting` brings direction `d` into node space by `W d`
// (W = node matrix) and forms `n . (W d)` = `(Wᵀ n) . d`, so the view normal is `Wᵀ n` (unscaled, like the original). Unlit nodes
// (flag 0x3000000) and those `ApplyAnimatedVertexColor` recolors (flag 0x08000000) keep per-vertex color.
void SceneRasterList::prepareEnhancedLighting(Context& ctx, const std::vector<int>& subtree, const std::vector<float>& weights) {
  LightSet set;
  set.first = static_cast<uint32_t>(setLights_.size());
  for (size_t li = 0; li < ctx.lights.size(); ++li) {
    if (!(weights[li] > 0.0f)) continue;
    setLights_.push_back(ctx.lights[li]);
    if (weights[li] < 1.0f) setLights_.back().intensity *= weights[li];
  }
  set.count = static_cast<uint32_t>(setLights_.size()) - set.first;
  if (set.count == 0) return;
  const int index = static_cast<int>(lightSets_.size());
  lightSets_.push_back(set);
  for (const int i : subtree) {
    Context::NodeState& st = ctx.state(i);
    if (!st.projected || (ctx.tree.node(i).flags & (0x3000000 | 0x8000000)) != 0) continue;
    const std::span<const formats::Vertex> normals = ctx.tree.vertices(i);
    const game::Mat3& w = st.matrix;
    for (size_t k = 0; k < st.vertices.size() && k < normals.size(); ++k) {
      const formats::Vertex& n = normals[k];
      ProjectedVertex& p = st.vertices[k];
      for (int j = 0; j < 3; ++j) p.normal[j] = w[j] * n.nx + w[3 + j] * n.ny + w[6 + j] * n.nz;
      p.ambient = p.color;
      p.lightSet = index;
    }
  }
}

// Model vertex transformed by the scaled node matrix (columns * scale X, Y, Z), translated; z * 16384 as integer; behind the
// near plane, screen position 0; else rhw = 1/z and screen = (x * rhw) * scale + half window. Color: vertex color clamped as an
// unsigned dword to `colorMin`..`colorMax`; with flag 0x08000000, source byte + wave (same for all three channels, saturated);
// lit objects (`ProjectScaledVertexList`): the scene minimum color, ignoring the model.
void SceneRasterList::projectNode(Context& ctx, int node, bool lit) {
  ORIG_ADDR(0x004947f0);  // ProjectLitVertexList
  const game::SceneNode& n = ctx.tree.node(node);
  const auto geometry = ctx.tree.geometry(node);
  Context::NodeState& st = ctx.state(node);
  st.projected = false;
  if (!geometry.source) return;
  const formats::Node& src = *geometry.source;
  if ((n.flags & kNodeNoVertices) || src.vertexCount == 0) return;
  st.projected = true;
  VertexProjectionParams params;
  params.matrix = st.matrix;
  params.translation = st.translation;
  params.scale = n.scale;
  params.lit = lit;
  params.animated = (n.flags & 0x8000000) != 0 && !lit;
  params.environment = settings_.environmentMap && (n.flags & kNodeEnvironment) != 0;
  params.firstVertex = src.vertexStart;
  projectVertices(projection_, settings_, params, ctx.tree.vertices(node), st.vertices);
}

// Vertex loop of `ProjectScaledVertexList` (lit objects) and of `ProjectLitVertexList` (0x4947f0, see `projectNode`).
void projectVertices(const Projection& projection, const PipelineSettings& settings, const VertexProjectionParams& in, std::span<const formats::Vertex> vertices, std::vector<ProjectedVertex>& out) {
  ORIG_ADDR(0x00494e80);  // ProjectScaledVertexList
  out.assign(vertices.size(), ProjectedVertex{});
  const game::Mat3& w = in.matrix;
  const double sx = in.scale[0], sy = in.scale[1], sz = in.scale[2];
  const float f2 = f(sx * w[0]), f3 = f(sx * w[1]), f4 = f(sx * w[2]);
  const float f5 = f(sy * w[3]), f6 = f(sy * w[4]), f7 = f(sy * w[5]);
  const float f8 = f(sz * w[6]), f9 = f(sz * w[7]), f10 = f(sz * w[8]);
  // Animated color wave index: `((vertex array address >> 4) & 0xFF) + (ftol(angle) >> 2)) & 0x1F`, +2 per vertex.
  static constexpr int8_t kWave[32] = {0, 10, 13, 18, 28, 32, 48, 56, 64, 56, 48, 32, 28, 18, 13, 10, 0, -10, -13, -18, -28, -32, -48, -56, -64, -56, -48, -32, -28, -18, -13, -10};
  const int angle = static_cast<uint8_t>(ftol(settings.envMapAngle)) >> 2;
  for (uint32_t k = 0; k < vertices.size(); ++k) {
    const formats::Vertex& v = vertices[k];
    ProjectedVertex& p = out[k];
    // `FST` stores z as float but keeps the stack value: z * 16384 uses the UNROUNDED sum (80-bit in the original), then truncates.
    const double z = static_cast<double>(v.z) * f10 + static_cast<double>(v.y) * f7 + static_cast<double>(v.x) * f4 + in.translation[2];
    p.view[2] = f(z);
    p.zFixed = ftol(z * kZFixedScale);
    p.view[0] = f(static_cast<double>(v.z) * f8 + static_cast<double>(v.y) * f5 + static_cast<double>(v.x) * f2 + in.translation[0]);
    p.view[1] = f(static_cast<double>(v.z) * f9 + static_cast<double>(v.y) * f6 + static_cast<double>(v.x) * f3 + in.translation[1]);
    // The env-map path compares integer z * 16384 to the UNSCALED near plane (`g_flNearClipZ`, `FILD` then `FCOMP`: rejected if <=).
    if (in.environment ? static_cast<double>(p.zFixed) <= static_cast<double>(projection.nearClip) : p.zFixed < projection.nearClipZ) {
      p.sx = p.sy = 0;
    } else {
      const double rhw = 1.0 / p.view[2];
      p.rhw = f(rhw);
      p.sx = f(p.view[0] * rhw * projection.scaleX + projection.halfWidth);
      p.sy = f(rhw * projection.scaleY * p.view[1] + projection.halfHeight);
    }
    if (in.environment) {
      // UV set 2: spherical projection of the normal rotated by the unscaled node matrix; `centreU` / `centreV` are the scroll counters.
      const double nx = v.nx, ny = v.ny, nz = v.nz;
      const double ax = static_cast<double>(w[6]) * nz + static_cast<double>(w[3]) * ny + static_cast<double>(w[0]) * nx;
      const double ay = static_cast<double>(w[7]) * nz + static_cast<double>(w[4]) * ny + static_cast<double>(w[1]) * nx;
      p.u2 = f(std::asin(ax) * 0.6366197723675814 + static_cast<double>(settings.scrollU) * 2.5 - -0.5);
      p.v2 = f(std::asin(ay) * 0.6366197723675814 + static_cast<double>(settings.scrollV) * 2.5 - -0.5);
    }
    p.source = v.color;
    if (in.lit) {
      p.color = settings.colorMin;
    } else if (in.animated) {
      const int wave = kWave[((2 * static_cast<int>(in.firstVertex + k)) + settings.waveBase + angle) & 0x1f];
      uint32_t c = 0;
      for (int shift = 0; shift < 24; shift += 8) c |= static_cast<uint32_t>(std::clamp(static_cast<int>((v.color >> shift) & 0xff) + wave, 0, 255)) << shift;
      p.color = c;
    } else {
      uint32_t color = v.color;
      if (color < settings.colorMin) color = settings.colorMin;
      if (color > settings.colorMax) color = settings.colorMax;
      p.color = color;
    }
  }
}

namespace {

void putBytes(std::array<uint8_t, 64>& out, size_t offset, const void* value) { std::memcpy(out.data() + offset, value, 4); }

}  // namespace

// The clamp table of `InitializeColorTables`, plus the 64 bytes before it written by `SetupCameraProjection` (0x4943d0,
// 0x006A2BA0..0x006A2BDC).
uint8_t colorClampAt(const Projection& p, int k) {
  ORIG_ADDR(0x00494240);  // InitializeColorTables
  if (k >= 256) return 255;
  if (k >= 0) return static_cast<uint8_t>(k);
  if (k >= -256) return 0;
  if (k < -320) return 0;  // beyond what the original reaches
  std::array<uint8_t, 64> bytes{};
  const int32_t width = static_cast<int32_t>(p.screenWidth), height = static_cast<int32_t>(p.screenHeight);
  const int32_t halfW = width >> 1, halfH = height >> 1;
  putBytes(bytes, 0x00, &p.screenWidth);   // 0x006A2BA0
  putBytes(bytes, 0x04, &p.screenHeight);  // 0x006A2BA4
  putBytes(bytes, 0x08, &halfW);           // 0x006A2BA8
  putBytes(bytes, 0x0C, &halfH);           // 0x006A2BAC
  putBytes(bytes, 0x10, &p.nearBand);      // 0x006A2BB0: scene+0x148
  putBytes(bytes, 0x14, &p.fadeZ);         // 0x006A2BB4: g_nCameraFarClipZ
  putBytes(bytes, 0x18, &p.invNearClip);   // 0x006A2BB8
  putBytes(bytes, 0x1C, &p.nearClip);      // 0x006A2BBC
  putBytes(bytes, 0x20, &p.screenClipZ);   // 0x006A2BC0
  putBytes(bytes, 0x24, &p.nearBandZ);     // 0x006A2BC4: g_nProjectionNearClipZ
  putBytes(bytes, 0x28, &p.nearScaleX);    // 0x006A2BC8
  putBytes(bytes, 0x2C, &p.nearScaleY);    // 0x006A2BCC
  putBytes(bytes, 0x30, &p.scaleX);        // 0x006A2BD0: scene+0xE4
  putBytes(bytes, 0x34, &p.scaleY);        // 0x006A2BD4: scene+0xE8
  putBytes(bytes, 0x38, &width);           // 0x006A2BD8: scene+0x19C
  putBytes(bytes, 0x3C, &height);          // 0x006A2BDC: scene+0x19E
  return bytes[static_cast<size_t>(k + 320)];
}

// Source bytes +0x1C/+0x1D/+0x1E of the 0x20-byte vertex to +0x2C/+0x2D/+0x2E of the 0x30-byte projected vertex; wave
// `g_acVertexColorWave` (0x4ddbb0) times 2, 2 and 3; table bases 0x006A2C60 / 0x006A2C80 / 0x006A2C60.
// The original's wave phase depends on the model vertex array address (not reproducible: `waveBase`).
void applyAnimatedVertexColor(const Projection& projection, const PipelineSettings& settings, uint32_t firstVertex, std::span<const formats::Vertex> vertices, std::vector<ProjectedVertex>& out) {
  ORIG_ADDR(0x00494180);  // ApplyAnimatedVertexColor
  static constexpr int8_t kWave[32] = {0, 10, 13, 18, 28, 32, 48, 56, 64, 56, 48, 32, 28, 18, 13, 10, 0, -10, -13, -18, -28, -32, -48, -56, -64, -56, -48, -32, -28, -18, -13, -10};
  const int angle = static_cast<uint8_t>(ftol(settings.envMapAngle)) >> 2;
  const size_t count = std::min(vertices.size(), out.size());
  for (size_t k = 0; k < count; ++k) {
    const int w = kWave[((2 * static_cast<int>(firstVertex + k)) + settings.waveBase + angle) & 0x1f];
    const uint32_t c = vertices[k].color;
    const uint32_t b = colorClampAt(projection, static_cast<int>(c & 0xff) + 2 * w - 128);
    const uint32_t g = colorClampAt(projection, static_cast<int>((c >> 8) & 0xff) + 2 * w - 96);
    const uint32_t r = colorClampAt(projection, static_cast<int>((c >> 16) & 0xff) + 3 * w - 128);
    out[k].color = (out[k].color & 0xFF000000u) | (r << 16) | (g << 8) | b;
  }
}

// Face UVs are the table bytes * 1/256, plus the node offset (`+0x8C` / `+0x90`, zero here) and the scroll.
void SceneRasterList::submitNode(Context& ctx, int node) {
  ORIG_ADDR(0x004951c0);  // SubmitMeshGeometry
  const game::SceneNode& n = ctx.tree.node(node);
  const auto geometry = ctx.tree.geometry(node);
  const formats::ThreeDoModel& model = *geometry.model;
  const formats::Node& src = *geometry.source;
  const ModelMaterials mm = ctx.materials(model);
  const std::span<const uint16_t> pages = mm.pages;
  ctx.meshFlags = n.flags;
  // Source of 0x8000 vertices: the parent, or the grandparent if the parent has flag 1.
  int link = n.parent;
  if (link >= 0 && (ctx.tree.node(link).flags & kNodeNoVertices)) link = ctx.tree.node(link).parent;
  if ((ctx.meshFlags & kNodeLinkedRequired) && link >= 0 && !ctx.state(link).projected) return;
  if (triangles_.size() >= settings_.maxTriangles) return;
  ++stats.nodesSubmitted;
  ctx.bucketBase = baseBucketFlags(ctx.meshFlags, settings_.environmentMap);
  const bool noScreenReject = (ctx.meshFlags & kNodeNoScreenReject) != 0;
  const bool doubleSided = (ctx.meshFlags & kNodeDoubleSided) != 0;
  const int32_t alphaMax = ftol(static_cast<double>(src.sizeFactor) * 255.0f);

  const auto vertexOf = [&](uint16_t index) -> ProjectedVertex* {
    const int owner = (index & kLinkedVertexBit) ? link : node;
    if (owner < 0) return nullptr;
    Context::NodeState& st = ctx.state(owner);
    const size_t k = index & 0x7fff;
    return k < st.vertices.size() ? &st.vertices[k] : nullptr;
  };
  const auto uv = [&](uint8_t byte, float offset) { return f(static_cast<double>(byte) / 256.0 + offset); };
  const auto materialOf = [&](uint32_t texture) -> uint16_t { return texture < pages.size() ? pages[texture] : static_cast<uint16_t>(texture); };

  const auto screenAccept = [&](std::initializer_list<const ProjectedVertex*> vs) {
    bool xLow = false, xHigh = false, yLow = false, yHigh = false;
    for (const ProjectedVertex* v : vs) {
      xLow |= !(v->sx < 0.0f);
      xHigh |= v->sx <= projection_.screenWidth;
      yLow |= !(v->sy < 0.0f);
      yHigh |= v->sy <= projection_.screenHeight;
    }
    return xLow && xHigh && yLow && yHigh;
  };

  // Triangles.
  for (uint32_t t = 0; t < src.triangleCount; ++t) {
    const formats::Triangle& tri = model.triangles[src.triangleStart + t];
    ProjectedVertex* a = vertexOf(tri.v[0]);
    ProjectedVertex* b = vertexOf(tri.v[1]);
    ProjectedVertex* c = vertexOf(tri.v[2]);
    if (!a || !b || !c) continue;
    ++stats.trianglesTested;
    if (!screenAccept({a, b, c})) continue;
    int32_t minZ = std::min({a->zFixed, b->zFixed, c->zFixed});
    int32_t maxZ = std::max({a->zFixed, b->zFixed, c->zFixed});
    if (!(minZ <= projection_.screenClipZ || noScreenReject)) continue;
    if (maxZ < projection_.nearClipZ) continue;
    uint8_t tb[3][2] = {{tri.uv[0][0], tri.uv[0][1]}, {tri.uv[1][0], tri.uv[1][1]}, {tri.uv[2][0], tri.uv[2][1]}};
    if (mm.uvs && src.triangleStart + t < mm.uvs->triangles.size()) {
      const auto& a = mm.uvs->triangles[src.triangleStart + t];
      for (int k = 0; k < 3; ++k) { tb[k][0] = a[static_cast<size_t>(2 * k)]; tb[k][1] = a[static_cast<size_t>(2 * k + 1)]; }
    }
    float u0 = uv(tb[0][0], 0), v0 = uv(tb[0][1], 0), u1 = uv(tb[1][0], 0), v1 = uv(tb[1][1], 0), u2 = uv(tb[2][0], 0), v2 = uv(tb[2][1], 0);
    QueuedTriangle templ;
    templ.node = node;
    templ.alphaMax = alphaMax;
    templ.material = materialOf(tri.texture);
    if (tri.texture == kNoTexture) templ.material = 0;
    if (minZ < projection_.nearClipZ) {
      a->u = u0; a->v = v0; b->u = u1; b->v = v1; c->u = u2; c->v = v2;
      clipTriangle(ctx, templ, a, b, c);
      continue;
    }
    ProjectedVertex *first = a, *second = b, *third = c;
    float fu = u0, fv = v0, su = u1, sv = v1, tu = u2, tv = v2;
    if (!(0.0 <= orientation(*a, *b, *c))) {
      if (!doubleSided) continue;
      first = c; third = a;
      fu = u2; fv = v2; tu = u0; tv = v0;
    }
    if (ctx.meshFlags & kNodeScrollU) { fu += settings_.scrollU; su += settings_.scrollU; tu += settings_.scrollU; }
    if (ctx.meshFlags & kNodeScrollV) { fv += settings_.scrollV; sv += settings_.scrollV; tv += settings_.scrollV; }
    if (triangles_.size() >= settings_.maxTriangles) return;
    QueuedTriangle q = templ;
    const ProjectedVertex* vs[3] = {first, second, third};
    const float us[3] = {fu, su, tu}, vsv[3] = {fv, sv, tv};
    for (int k = 0; k < 3; ++k) {
      q.corner[k] = withLighting({vs[k]->sx, vs[k]->sy, us[k], vsv[k], 0, 0, vs[k]->view[2], vs[k]->rhw, vs[k]->color, vs[k]->source}, *vs[k]);
      if (ctx.meshFlags & kNodeEnvironment) { q.corner[k].u2 = vs[k]->u2; q.corner[k].v2 = vs[k]->v2; }
    }
    q.flags = static_cast<uint32_t>(q.material) | ctx.bucketBase;
    if (maxZ < projection_.nearBandZ) q.flags |= 0x80;
    if (projection_.fadeZ <= maxZ && !(q.flags & 0x800)) q.flags |= 0x1000;
    q.next = buckets_[q.flags & 0x3fff];
    buckets_[q.flags & 0x3fff] = static_cast<int>(triangles_.size());
    triangles_.push_back(q);
    ++stats.trianglesQueued;
  }

  // Quads: triangles (0, 1, 2) and (0, 2, 3), winding judged on the first.
  for (uint32_t k = 0; k < src.quadCount; ++k) {
    const formats::Quad& quad = model.quads[src.quadStart + k];
    ProjectedVertex* q[4] = {vertexOf(quad.v[0]), vertexOf(quad.v[1]), vertexOf(quad.v[2]), vertexOf(quad.v[3])};
    if (!q[0] || !q[1] || !q[2] || !q[3]) continue;
    ++stats.trianglesTested;
    if (!screenAccept({q[0], q[1], q[2], q[3]})) continue;
    int32_t minZ = q[0]->zFixed, maxZ = q[0]->zFixed;
    for (int i = 1; i < 4; ++i) {
      minZ = std::min(minZ, q[i]->zFixed);
      maxZ = std::max(maxZ, q[i]->zFixed);
    }
    if (!(minZ <= projection_.screenClipZ || noScreenReject)) continue;
    if (maxZ < projection_.nearClipZ) continue;
    float qu[4], qv[4];
    for (int i = 0; i < 4; ++i) {
      uint8_t bu = quad.uv[i][0], bv = quad.uv[i][1];
      if (mm.uvs && src.quadStart + k < mm.uvs->quads.size()) {
        const auto& a = mm.uvs->quads[src.quadStart + k];
        bu = a[static_cast<size_t>(2 * i)];
        bv = a[static_cast<size_t>(2 * i + 1)];
      }
      qu[i] = uv(bu, 0);
      qv[i] = uv(bv, 0);
    }
    // Scroll (node 0x1000000 / 0x2000000) is added BEFORE the near-plane test, so clipped quads scroll too (sky at the zenith);
    // clipped triangles do not.
    if (ctx.meshFlags & kNodeScrollU) for (float& u : qu) u += settings_.scrollU;
    if (ctx.meshFlags & kNodeScrollV) for (float& v : qv) v += settings_.scrollV;
    QueuedTriangle templ;
    templ.node = node;
    templ.alphaMax = alphaMax;
    templ.material = quad.texture == kNoTexture ? uint16_t{0} : materialOf(quad.texture);
    if (minZ < projection_.nearClipZ) {
      for (int i = 0; i < 4; ++i) { q[i]->u = qu[i]; q[i]->v = qv[i]; }
      clipTriangle(ctx, templ, q[0], q[1], q[2]);
      clipTriangle(ctx, templ, q[0], q[2], q[3]);
      continue;
    }
    ProjectedVertex *p0 = q[0], *p1 = q[1], *p2 = q[2], *p3 = q[3];
    float u0 = qu[0], v0 = qv[0], u1 = qu[1], v1 = qv[1], u2 = qu[2], v2 = qv[2], u3 = qu[3], v3 = qv[3];
    if (orientation(*q[0], *q[1], *q[2]) < 0.0) {
      if (!doubleSided) continue;
      // Vertices 0 and 2 swapped (UVs too).
      std::swap(p0, p2);
      std::swap(u0, u2);
      std::swap(v0, v2);
    }
    if (triangles_.size() + 2 >= settings_.maxTriangles) return;
    uint32_t flags = static_cast<uint32_t>(templ.material) | ctx.bucketBase;
    if (maxZ < projection_.nearBandZ) flags |= 0x80;
    if (projection_.fadeZ <= maxZ && !(flags & 0x800)) flags |= 0x1000;
    const auto corner = [&](const ProjectedVertex* vtx, float u, float v) {
      return withLighting({vtx->sx, vtx->sy, u, v, ctx.meshFlags & kNodeEnvironment ? vtx->u2 : 0.0f, ctx.meshFlags & kNodeEnvironment ? vtx->v2 : 0.0f, vtx->view[2], vtx->rhw, vtx->color, vtx->source}, *vtx);
    };
    QueuedTriangle first = templ, second = templ;
    first.corner[0] = corner(p0, u0, v0);
    first.corner[1] = corner(p1, u1, v1);
    first.corner[2] = corner(p2, u2, v2);
    second.corner[0] = corner(p0, u0, v0);
    second.corner[1] = corner(p2, u2, v2);
    second.corner[2] = corner(p3, u3, v3);
    first.flags = second.flags = flags;
    // First triangle at the bucket head, then the second on top: the walk sees the second first.
    const size_t base = triangles_.size();
    first.next = buckets_[flags & 0x3fff];
    second.next = static_cast<int>(base);
    triangles_.push_back(first);
    triangles_.push_back(second);
    buckets_[flags & 0x3fff] = static_cast<int>(base + 1);
    stats.trianglesQueued += 2;
  }
}

bool SceneRasterList::queueQuad(QueuedTriangle first, QueuedTriangle second, uint32_t flags) {
  if (settings_.maxTriangles < triangles_.size() + 2) return false;
  first.flags = second.flags = flags;
  const size_t base = triangles_.size();
  first.next = buckets_[flags & 0x3fff];
  second.next = static_cast<int>(base);
  triangles_.push_back(first);
  triangles_.push_back(second);
  buckets_[flags & 0x3fff] = static_cast<int>(base + 1);
  stats.trianglesQueued += 2;
  return true;
}

void SceneRasterList::enqueue(Context& ctx, const QueuedTriangle& templ, const ProjectedVertex* a, const ProjectedVertex* b, const ProjectedVertex* c) {
  ORIG_ADDR(0x00496740);  // EnqueueTriangle
  const bool xLow = !(a->sx < 0.0f) || !(b->sx < 0.0f) || !(c->sx < 0.0f);
  const bool xHigh = a->sx <= projection_.screenWidth || b->sx <= projection_.screenWidth || c->sx <= projection_.screenWidth;
  const bool yLow = !(a->sy < 0.0f) || !(b->sy < 0.0f) || !(c->sy < 0.0f);
  const bool yHigh = a->sy <= projection_.screenHeight || b->sy <= projection_.screenHeight || c->sy <= projection_.screenHeight;
  if (!(xLow && xHigh && yLow && yHigh)) return;
  const ProjectedVertex *first = a, *third = c;
  if (!(0.0 <= orientation(*a, *b, *c))) {
    if (!(ctx.meshFlags & kNodeDoubleSided)) return;
    first = c;
    third = a;
  }
  if (triangles_.size() >= settings_.maxTriangles) return;
  QueuedTriangle q = templ;
  const ProjectedVertex* vs[3] = {first, b, third};
  for (int k = 0; k < 3; ++k) {
    q.corner[k] = withLighting({vs[k]->sx, vs[k]->sy, vs[k]->u, vs[k]->v, vs[k]->u2, vs[k]->v2, vs[k]->view[2], vs[k]->rhw, vs[k]->color, vs[k]->source}, *vs[k]);
  }
  const int32_t maxZ = std::max({first->zFixed, b->zFixed, third->zFixed});
  q.flags = static_cast<uint32_t>(templ.material) | ctx.bucketBase;
  if (maxZ < projection_.nearBandZ) q.flags |= 0x80;
  if (projection_.fadeZ <= maxZ && !(q.flags & 0x800)) q.flags |= 0x1000;
  q.next = buckets_[q.flags & 0x3fff];
  buckets_[q.flags & 0x3fff] = static_cast<int>(triangles_.size());
  triangles_.push_back(q);
  ++stats.trianglesQueued;
}

// One vertex behind gives two triangles, two behind give one. Colors interpolate like the original: start byte +
// ftol(delta * t), clamped to 0..255, with `t` not rounded to `float`.
void SceneRasterList::clipTriangle(Context& ctx, const QueuedTriangle& templ, ProjectedVertex* a, ProjectedVertex* b, ProjectedVertex* c) {
  ORIG_ADDR(0x00495e40);  // ClipTriangleNearPlane
  ++stats.trianglesClipped;
  const int32_t nearZ = projection_.nearClipZ;
  ProjectedVertex* vs[3] = {a, b, c};
  int behind = 0;
  for (ProjectedVertex* v : vs)
    if (v->zFixed < nearZ) ++behind;
  if (behind == 0) {
    enqueue(ctx, templ, a, b, c);
    return;
  }
  // Intersection of edge (front -> back) with the near plane.
  const auto intersect = [&](const ProjectedVertex& front, const ProjectedVertex& back) {
    const double t = (static_cast<double>(projection_.nearClip) - front.view[2]) / (static_cast<double>(back.view[2]) - front.view[2]);
    ProjectedVertex r;
    const auto lerp = [&](float fa, float fb) { return f((static_cast<double>(fb) - fa) * t + fa); };
    r.view[0] = lerp(front.view[0], back.view[0]);
    r.view[1] = lerp(front.view[1], back.view[1]);
    r.view[2] = projection_.nearClip;
    r.rhw = projection_.invNearClip;
    r.zFixed = nearZ;
    r.sx = f(static_cast<double>(r.view[0]) * projection_.nearScaleX + projection_.halfWidth);
    r.sy = f(static_cast<double>(r.view[1]) * projection_.nearScaleY + projection_.halfHeight);
    r.u = lerp(front.u, back.u);
    r.v = lerp(front.v, back.v);
    r.u2 = lerp(front.u2, back.u2);
    r.v2 = lerp(front.v2, back.v2);
    uint32_t color = 0;
    for (int shift = 0; shift < 24; shift += 8) {
      const int lo = (front.color >> shift) & 0xff, hi = (back.color >> shift) & 0xff;
      int value = ftol(static_cast<double>(hi - lo) * t) + lo;
      value = value > 255 ? 255 : (value < 0 ? 0 : value);
      color |= static_cast<uint32_t>(value) << shift;
    }
    r.color = color;
    // Enhanced lighting: interpolated normal, light set and object base color (same for all its vertices).
    for (int j = 0; j < 3; ++j) r.normal[j] = lerp(front.normal[j], back.normal[j]);
    r.ambient = front.ambient;
    r.lightSet = front.lightSet;
    return r;
  };
  if (behind == 1) {
    // The vertex behind and the other two, in cyclic order.
    int k = a->zFixed < nearZ ? 0 : (b->zFixed < nearZ ? 1 : 2);
    ProjectedVertex* back = vs[k];
    ProjectedVertex* f1 = vs[(k + 1) % 3];
    ProjectedVertex* f2 = vs[(k + 2) % 3];
    ProjectedVertex n1 = intersect(*f1, *back);
    ProjectedVertex n2 = intersect(*f2, *back);
    enqueue(ctx, templ, f1, f2, &n2);
    enqueue(ctx, templ, f1, &n2, &n1);
  } else if (behind == 2) {
    int k = !(a->zFixed < nearZ) ? 0 : (!(b->zFixed < nearZ) ? 1 : 2);
    ProjectedVertex* front = vs[k];
    ProjectedVertex* b1 = vs[(k + 1) % 3];
    ProjectedVertex* b2 = vs[(k + 2) % 3];
    ProjectedVertex na = intersect(*front, *b1);
    ProjectedVertex nb = intersect(*front, *b2);
    // Original bug kept: the second point's UV2 interpolation starts from `pfVar9[7]` / `[8]` (u, v) instead of `[9]` / `[10]`.
    nb.u2 = f((static_cast<double>(b2->u2) - front->u) * ((static_cast<double>(projection_.nearClip) - front->view[2]) / (static_cast<double>(b2->view[2]) - front->view[2])) + front->u2);
    nb.v2 = f((static_cast<double>(b2->v2) - front->v) * ((static_cast<double>(projection_.nearClip) - front->view[2]) / (static_cast<double>(b2->view[2]) - front->view[2])) + front->v2);
    enqueue(ctx, templ, front, &na, &nb);
  }
}

// Inserted vertices are world positions projected by the camera matrix alone (fixed z compared to the UNSCALED near plane, as
// in the env-map path; color forced to 0x00FFFFFF, which only near clipping interpolates). Triangles, last inserted first:
// screen test, bucket flags from object flags (`baseBucketFlags`), max alpha `ftol(alpha * 255)`, far rejection (unless flag
// 0x20000) and near, UVs as bytes / 256. Near-crossing triangles go through `ClipTriangleNearPlane`; others are written directly,
// without the 0x80 near-band bit `SubmitMeshGeometry` sets, with each corner's color in triangle order (even when the winding
// swaps vertices).
void SceneRasterList::submitInserted(const game::InsertedPolygons& geometry, const MaterialSource& materials) {
  ORIG_ADDR(0x00496fc0);  // SubmitMeshVertices
  if (geometry.vertices.empty()) return;
  static game::SceneNodeTree kEmpty;
  Context ctx(kEmpty, 0, materials);
  const game::Mat3& w = projection_.view;
  std::vector<ProjectedVertex> pv(geometry.vertices.size());
  for (size_t k = 0; k < geometry.vertices.size(); ++k) {
    const formats::Vec3& v = geometry.vertices[k];
    ProjectedVertex& p = pv[k];
    const double z = static_cast<double>(v[2]) * w[8] + static_cast<double>(v[1]) * w[5] + static_cast<double>(v[0]) * w[2] + projection_.translation[2];
    p.view[2] = f(z);
    p.zFixed = ftol(z * kZFixedScale);
    p.view[0] = f(static_cast<double>(v[2]) * w[6] + static_cast<double>(v[1]) * w[3] + static_cast<double>(v[0]) * w[0] + projection_.translation[0]);
    p.view[1] = f(static_cast<double>(v[2]) * w[7] + static_cast<double>(v[1]) * w[4] + static_cast<double>(v[0]) * w[1] + projection_.translation[1]);
    if (static_cast<double>(p.zFixed) > static_cast<double>(projection_.nearClip)) {
      const double rhw = 1.0 / p.view[2];
      p.rhw = f(rhw);
      p.sx = f(rhw * projection_.scaleX * p.view[0] + projection_.halfWidth);
      p.sy = f(rhw * projection_.scaleY * p.view[1] + projection_.halfHeight);
    }
    p.color = 0x00FFFFFF;
  }
  const auto uv = [](uint8_t byte) { return f(static_cast<double>(byte) / 256.0); };
  for (auto it = geometry.triangles.rbegin(); it != geometry.triangles.rend(); ++it) {
    if (triangles_.size() >= settings_.maxTriangles) return;
    const game::InsertedPolygons::Triangle& t = *it;
    if (t.v[0] >= pv.size() || t.v[1] >= pv.size() || t.v[2] >= pv.size()) continue;
    ProjectedVertex* a = &pv[t.v[0]];
    ProjectedVertex* b = &pv[t.v[1]];
    ProjectedVertex* c = &pv[t.v[2]];
    ++stats.trianglesTested;
    const bool xLow = !(a->sx < 0.0f) || !(b->sx < 0.0f) || !(c->sx < 0.0f);
    const bool xHigh = a->sx <= projection_.screenWidth || b->sx <= projection_.screenWidth || c->sx <= projection_.screenWidth;
    const bool yLow = !(a->sy < 0.0f) || !(b->sy < 0.0f) || !(c->sy < 0.0f);
    const bool yHigh = a->sy <= projection_.screenHeight || b->sy <= projection_.screenHeight || c->sy <= projection_.screenHeight;
    if (!(xLow && xHigh && yLow && yHigh)) continue;
    ctx.meshFlags = t.flags;
    ctx.bucketBase = baseBucketFlags(t.flags, settings_.environmentMap);
    const int32_t alphaMax = ftol(static_cast<double>(t.alpha) * 255.0f);
    const int32_t minZ = std::min({a->zFixed, b->zFixed, c->zFixed});
    const int32_t maxZ = std::max({a->zFixed, b->zFixed, c->zFixed});
    if (!(minZ <= projection_.screenClipZ || (t.flags & kNodeNoScreenReject))) continue;
    if (maxZ < projection_.nearClipZ) continue;
    uint16_t material = 0;
    if (t.model) {
      const ModelMaterials mm = materials(*t.model);
      material = t.texture < mm.pages.size() ? mm.pages[t.texture] : static_cast<uint16_t>(t.texture);
    }
    QueuedTriangle templ;
    templ.alphaMax = alphaMax;
    templ.material = material;
    float u0 = uv(t.uv[0][0]), v0 = uv(t.uv[0][1]), u1 = uv(t.uv[1][0]), v1 = uv(t.uv[1][1]), u2 = uv(t.uv[2][0]), v2 = uv(t.uv[2][1]);
    if (minZ < projection_.nearClipZ) {
      a->u = u0; a->v = v0; b->u = u1; b->v = v1; c->u = u2; c->v = v2;
      clipTriangle(ctx, templ, a, b, c);
      continue;
    }
    const ProjectedVertex *first = a, *third = c;
    float fu = u0, fv = v0, tu = u2, tv = v2;
    if (!(0.0 <= orientation(*a, *b, *c))) {
      if (!(t.flags & kNodeDoubleSided)) continue;
      first = c; third = a;
      fu = u2; fv = v2; tu = u0; tv = v0;
    }
    if (t.flags & kNodeScrollU) { fu += settings_.scrollU; u1 += settings_.scrollU; tu += settings_.scrollU; }
    if (t.flags & kNodeScrollV) { fv += settings_.scrollV; v1 += settings_.scrollV; tv += settings_.scrollV; }
    QueuedTriangle q = templ;
    const ProjectedVertex* vs[3] = {first, b, third};
    const float us[3] = {fu, u1, tu}, vsv[3] = {fv, v1, tv};
    for (int k = 0; k < 3; ++k) q.corner[k] = {vs[k]->sx, vs[k]->sy, us[k], vsv[k], 0, 0, vs[k]->view[2], vs[k]->rhw, t.color[k], t.color[k]};
    q.flags = static_cast<uint32_t>(q.material) | ctx.bucketBase;
    if (projection_.fadeZ <= maxZ && !(q.flags & 0x800)) q.flags |= 0x1000;
    q.next = buckets_[q.flags & 0x3fff];
    buckets_[q.flags & 0x3fff] = static_cast<int>(triangles_.size());
    triangles_.push_back(q);
    ++stats.trianglesQueued;
  }
}

}  // namespace omikron::render
