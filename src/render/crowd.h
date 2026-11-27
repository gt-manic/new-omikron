#pragma once

#include <cstdint>
#include <functional>

#include "game/passers.h"
#include "render/cpu_pipeline.h"

namespace omikron::render {

// Crowd and traffic instances (`RenderObjectInstances`, 0x48d7f0), drawn after the top-level objects of the crowd's scene.
// `lightModel`: that scene's decor, whose lights light the instances.
void submitCrowd(SceneRasterList& list, game::PasserSystem& passers, int detailLevel, float lodScale, const formats::ThreeDoModel* lightModel, const SceneRasterList::MaterialSource& materials);

// Crowd instances hosted by area `areaId`'s scene instead of the crowd's (camera object copy, driven slider), drawn first.
// The active scene also takes those whose area is no longer loaded.
void submitHostedInstances(SceneRasterList& list, game::PasserSystem& passers, uint32_t areaId, bool active, const std::function<bool(uint32_t)>& loaded, int detailLevel, float lodScale,
                           const formats::ThreeDoModel* lightModel, const SceneRasterList::MaterialSource& materials);

// Passer shadows: crowd-scene roots that `CullAndRenderSceneObjects` submits with the decor. Submit them BEFORE the decor:
// the original links them at the head of the list, newest first.
void submitShadows(SceneRasterList& list, const game::PasserSystem& passers, const SceneRasterList::MaterialSource& materials);

}  // namespace omikron::render
