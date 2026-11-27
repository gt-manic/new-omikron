#include "render/crowd.h"

#include <functional>
#include <vector>

namespace omikron::render {

namespace {

void submitOne(SceneRasterList& list, game::PasserSystem& passers, const game::PasserSystem::RenderInstance& inst, int detailLevel, float lodScale, const formats::ThreeDoModel* lightModel,
               const SceneRasterList::MaterialSource& materials, std::vector<SceneRasterList::ObjectInstance::Lod>& chain) {
  chain.clear();
  if (inst.lodChain)
    for (const auto& l : inst.skin->chain) chain.push_back({l.node, l.threshold});
  SceneRasterList::ObjectInstance oi;
  oi.tree = inst.skin->tree.get();
  oi.model = inst.model;
  oi.chain = chain;
  oi.position = inst.position;
  oi.matrix = inst.matrix;
  oi.animation = inst.animation;
  oi.time = inst.time;
  oi.detailLevel = detailLevel;
  oi.lodScale = lodScale;
  oi.lightModel = lightModel;
  oi.fadeId = inst.slot;
  passers.setInstanceSeen(inst.slot, list.submitInstance(oi, materials));  // state bit 0: seen (gets a shadow)
}

}  // namespace

void submitCrowd(SceneRasterList& list, game::PasserSystem& passers, int detailLevel, float lodScale, const formats::ThreeDoModel* lightModel, const SceneRasterList::MaterialSource& materials) {
  std::vector<SceneRasterList::ObjectInstance::Lod> chain;
  for (const game::PasserSystem::RenderInstance& inst : passers.renderInstances()) submitOne(list, passers, inst, detailLevel, lodScale, lightModel, materials, chain);
}

void submitHostedInstances(SceneRasterList& list, game::PasserSystem& passers, uint32_t areaId, bool active, const std::function<bool(uint32_t)>& loaded, int detailLevel, float lodScale,
                           const formats::ThreeDoModel* lightModel, const SceneRasterList::MaterialSource& materials) {
  std::vector<SceneRasterList::ObjectInstance::Lod> chain;
  for (const game::PasserSystem::RenderInstance& inst : passers.hostedInstances(areaId, active, loaded)) submitOne(list, passers, inst, detailLevel, lodScale, lightModel, materials, chain);
}

void submitShadows(SceneRasterList& list, const game::PasserSystem& passers, const SceneRasterList::MaterialSource& materials) {
  game::SceneNodeTree* tree = passers.shadowTree();
  if (!tree) return;
  const int root = passers.shadowRoot();
  for (const game::PasserSystem::RenderShadow& shadow : passers.renderShadows()) {
    game::SceneNode& node = tree->node(root);
    node.position = shadow.position;
    node.localRotation = shadow.rotation;
    list.submitSceneRoot(*tree, 0, root, materials);
  }
}

}  // namespace omikron::render
