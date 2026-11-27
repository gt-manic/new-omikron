#pragma once

#include <span>

#include "game/effect_system.h"
#include "render/cpu_pipeline.h"

namespace omikron::render {

// A scene's sprites (`SubmitBillboardQuads`, 0x4969c0, called by `SubmitObjectDraw` between `CullAndRenderSceneObjects` and
// `RenderObjectInstances`): one screen-facing quad per sprite, two triangles in its blend bucket.
// `sprites`: the scene's list, newest first (`EffectSystem::spritesOf`).
void submitBillboards(SceneRasterList& list, std::span<const game::EffectSprite* const> sprites, const SceneRasterList::MaterialSource& materials);

}  // namespace omikron::render
