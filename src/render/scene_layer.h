#pragma once

#include <vector>

#include "game/scene_nodes.h"
#include "render/cpu_pipeline.h"
#include "render/draw_list.h"
#include "render/ui_command_list.h"

namespace omikron::render {

// A 3D scene layer of the 2D list (`Ui2dSceneLayer`, `RenderSceneLayerCommand` 0x4812e0), ready to draw: command camera and
// rectangle, near plane 2, default far distance of a loaded scene (`Parse3DOScene`: 200 m x 39.37), run through the CPU pipeline.
// Vertices are in logical screen space (viewport corner included); the host scales them like 2D commands.
struct SceneLayerFrame {
  std::vector<DrawBatch> batches;
  float nearClip = 2.0f, farClip = 0, fogStart = 0, fogEnd = 0;
  size_t trianglesQueued = 0;
};

// Layer view (`SetSceneActiveCamera`, `SetSceneNearClip`, `SetSceneClipDistances`, `SetSceneViewportRect`); a fov below 1 degree
// becomes 80, like the game camera.
SceneView sceneLayerView(const Ui2dSceneLayer& layer);

// `RenderSceneWithReflection` -> `SubmitObjectDraw` for scene `scene` of `tree`, after root node transforms.
// `grayscale`: render backend 1 is active (`g_pRender3DSceneFn` also serves UI scenes).
SceneLayerFrame buildSceneLayerFrame(const Ui2dSceneLayer& layer, game::SceneNodeTree& tree, int scene, const SceneRasterList::MaterialSource& materials, int logicalWidth,
                                     bool grayscale = false);

}  // namespace omikron::render
