#pragma once

#include <string>
#include <vector>

#include "core/game_files.h"
#include "core/result.h"
#include "formats/scx.h"
#include "game/effect_system.h"

namespace omikron::game {

// Sprites of a scripted scene (`SPRn` blocks of `SCPTDATA/fileName`, each a `.3DO` model followed by its `.3DT` texture
// stream, kept in `ThreeDoModel::embeddedTextures`), one per `Scx::sprites` entry, in order.
Result<std::vector<EffectSpriteModel>> loadScxSprites(const GameFiles& files, const std::string& fileName, const formats::Scx& scx);

}  // namespace omikron::game
