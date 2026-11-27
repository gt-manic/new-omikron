#pragma once

#include "formats/three_do.h"
#include "game/skeleton_pose.h"

namespace omikron::game {

struct Perso;

// Head orientation: the angles `Perso+0x1B0` / `+0x1B4` (`flTargetX` / `flTargetY`, degrees in [0, 360)) move toward a target
// clamped to ±40° / ±70°; the derived matrix `Perso+0x144` (`headMatrix`) becomes the external matrix of the `Tete` node.

// `dt` is `g_flFrameDeltaTime`. Does not touch the head node (the caller points it at `headMatrix`).
void setCharacterHeadAim(Perso& p, float angleX, float angleY, float dt);

// Angles `UpdateAllCharacters` (0x4681c0) passes to `SetCharacterHeadAim` to look at a target (0x4687c8 to 0x4688d7).
// `headRotation` / `headPosition` are the world matrix (`+0x5C`) and position (`+0x2C`) of the character's `Tete` node,
// `targetHeadPosition` that of the target's `Tete`, after `ResetXForm` of the head and `ApplyToObjectChildren` on both models.
struct HeadAimAngles {
  float angleX = 0, angleY = 0;
};
HeadAimAngles headAimToward(const Mat3& headRotation, const formats::Vec3& headPosition, const formats::Vec3& targetHeadPosition);

}  // namespace omikron::game
