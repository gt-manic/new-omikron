#include "render/scene_layer.h"

#include <algorithm>

#include "core/orig_addr.h"

namespace omikron::render {

namespace {

constexpr double kMetersToUnits = 39.37007874015748;  // `Parse3DOScene` constant
constexpr double kDefaultClipMeters = 200.0;          // `g_nDefaultClipDistance`

}  // namespace

SceneView sceneLayerView(const Ui2dSceneLayer& layer) {
  SceneView view;
  for (size_t k = 0; k < 3; ++k) {
    view.cameraPosition[k] = layer.camera.position[k];
    view.cameraTarget[k] = layer.camera.target[k];
  }
  view.roll = layer.camera.roll;
  view.fov = layer.camera.fov > 1.0f ? layer.camera.fov : 80.0f;
  view.viewportWidth = static_cast<uint16_t>(std::clamp(layer.rect.right, 1, 65535));
  view.viewportHeight = static_cast<uint16_t>(std::clamp(layer.rect.bottom, 1, 65535));
  view.nearClip = 2.0f;
  view.setClipDistances(static_cast<float>(kDefaultClipMeters * kMetersToUnits));
  return view;
}

// Scene lighting, snow and reflection do not apply to UI scenes. Command flag bit 0 is wireframe.
SceneLayerFrame buildSceneLayerFrame(const Ui2dSceneLayer& layer, game::SceneNodeTree& tree, int scene, const SceneRasterList::MaterialSource& materials, int logicalWidth, bool grayscale) {
  ORIG_ADDR(0x004812e0);  // RenderSceneLayerCommand
  SceneLayerFrame out;
  if (layer.rect.right <= 0 || layer.rect.bottom <= 0 || scene < 0 || static_cast<size_t>(scene) >= tree.sceneCount()) return out;
  const SceneView view = sceneLayerView(layer);
  for (int root = tree.sceneTop(scene); root >= 0; root = tree.node(root).nextSibling) tree.applyTransforms(root);  // `TransformObjectPosition`
  PipelineSettings settings;
  const formats::ThreeDoModel* model = tree.sceneModel(scene);
  const uint32_t gray = static_cast<uint32_t>(std::clamp(model ? model->minBrightness : 0.0f, 0.0f, 1.0f) * 255.0f) & 0xFF;  // `Parse3DOScene`: min = minimum brightness gray
  settings.colorMin = gray * 0x010101u;
  settings.colorMax = 0x00FFFFFFu;
  SceneRasterList list(view, settings);
  list.submitScene(tree, scene, materials);
  DrawListSettings dls;
  dls.viewportLeft = static_cast<float>(layer.rect.left);
  dls.viewportTop = static_cast<float>(layer.rect.top);
  dls.screenWidth = static_cast<float>(logicalWidth);
  dls.wireframe = (layer.flags & 1) != 0;
  dls.grayscale = grayscale;
  out.batches = buildDrawBatches(list, view, dls);
  out.nearClip = view.nearClip;
  out.farClip = view.farClip;
  out.fogStart = view.nearBand;
  out.fogEnd = view.farClip;
  out.trianglesQueued = list.stats.trianglesQueued;
  return out;
}

}  // namespace omikron::render
