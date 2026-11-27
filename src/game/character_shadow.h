#pragma once

#include <array>

#include "game/collision_query.h"
#include "game/inserted_polygons.h"
#include "game/perso.h"
#include "game/scene_nodes.h"

namespace omikron::game {

// Character shadows: ground blobs added to the inserted geometry of the character's scene. The `Perso+0x50` node that
// `LoadPersoModel` clones from `shadows.3DO` is only a template: its four vertices, its quad, its scale (0.07) and its flags.
struct CharacterShadowContext {
  PersoSystem* persos = nullptr;
  const CollisionQueries* queries = nullptr;  // `PickObjectInBox` (all meshes: first argument -1)
  const SceneNodeTree* shadowTree = nullptr;  // `g_pShadowScene` (`PasserSystem::shadowTree`)
  int shadowRoot = -1;
  int detailLevel = 2;           // `g_dwGameSettings._3_1_`
  bool characterRender = true;   // `g_bCharacterRenderActive`
  bool hidePlayer = false;       // Deviation: `GameSession::playerOutsideOriginalFrame`; the original draws it
  int duelOpponent = -1;         // `g_pActiveDuelPersoSceneObject`
};

// The shadow part of `UpdateAllCharacters`, into `scenes[entry]` (cleared first). Call after the poses are updated
// (`PersoSystem::prepareRender`): the original reads body part positions right after `ApplyToObjectChildren`.
void buildCharacterShadows(const CharacterShadowContext& ctx, std::array<InsertedPolygons, 2>& scenes);

}  // namespace omikron::game
