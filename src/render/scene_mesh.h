#pragma once

#include "formats/three_do.h"
#include "game/scene_nodes.h"
#include "render/model_mesh.h"

namespace omikron::render {

// Mesh of a 3D scene (an area's scene model) as the original renders it: each node is placed by child kinematics
// (`ApplyParentTransform` (0x4942a0) via `SceneNodeTree::applyTransforms`, from each top-level object as `CullAndRenderSceneObjects`
// does), so doors moved by sequence commands appear in place. Without moved nodes this equals `buildRestPoseMesh(model)`.
// `model` is the model `tree` was built or `addScene`d with; vertex selection, hidden nodes and axes follow `buildPosedMesh`.
// Scales (`SceneNode::scale`) and culling propagation are not applied. Recomputes render positions and matrices in `tree`.
ModelMesh buildSceneMesh(const formats::ThreeDoModel& model, game::SceneNodeTree& tree, int scene = 0);

}  // namespace omikron::render
