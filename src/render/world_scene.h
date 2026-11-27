#pragma once

#include <vector>

#include "formats/iam_area.h"
#include "render/cpu_pipeline.h"
#include "render/day_cycle.h"
#include "render/draw_list.h"
#include "render/env_animation.h"
#include "render/projection.h"

namespace omikron::game {
class GameSession;
class SceneNodeTree;
}  // namespace omikron::game

namespace omikron::render {

// One entry of the world scene chain, as `RenderSceneLayerCommand` (0x4812e0) draws it through `RenderSceneWithReflection`: the
// reflection pass (if the mirror node is in this scene and the camera is in front of its plane), then the normal pass, sharing one
// depth buffer (`Render3DScene` does not clear it).
struct WorldEntryFrame {
  bool ok = false;               // entry loaded, with a scene model
  SceneView view;                // normal pass view (area distances, water)
  AreaColors colors;             // time-of-day colors (fog)
  std::vector<DrawBatch> batches;  // reflection batches first, then the normal pass
  size_t mirrorBatches = 0;      // leading batches from the reflection
  size_t mirrorTriangles = 0;
  SceneRasterList::Stats stats;  // normal pass
};

// `baseView` / `baseSettings`: the layer's camera and viewport; `env`: color wave and scrolling of the last frame.
WorldEntryFrame buildWorldEntryFrame(game::GameSession& session, int entryIndex, const formats::Area& area, const SceneView& baseView, const DrawListSettings& baseSettings,
                                     const EnvironmentAnimation& env, const SceneRasterList::MaterialSource& materials);

// Reflects the camera and target of `RenderSceneWithReflection` through the plane of `node` (point: object position plus first
// vertex; normal: first triangle's, else first quad's). False unless the camera is strictly in front. Roll becomes
// `2 (acos(-ny) - pi/2)` degrees.
bool reflectView(const game::SceneNodeTree& tree, int node, SceneView& view);

}  // namespace omikron::render
