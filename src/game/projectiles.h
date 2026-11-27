#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include "formats/effects.h"
#include "formats/three_do.h"
#include "game/skeleton_pose.h"

namespace omikron::game {

// A projectile slot (`g_pProjectileSlots` 0x531348, 256 slots of 15 words). The original keeps the cloned scene node of
// the flying object there (`CloneObjectNode(scene, source, 0x14)`: the node alone, arrays copied, linked at the head of
// the shooter's control scene); here, that node's position (`object + 0x24`) and matrix (`node + 0x38`), and what the
// renderer draws: source model and node, clone flags and scale (`ProjectileNodes`). Fields keep their content when the
// slot is freed, as in the original (the arming delay is only written if the weapon has a descriptor).
struct Projectile {
  bool used = false;                     // word 0: the cloned node exists
  formats::Vec3 position = {0, 0, 0};    // node position (`SetObjectWorldPosition` of a root node)
  Mat3 rotation = kIdentity3;            // node matrix (`SetObjectRotationMatrix`)
  float speed = 0;                       // word 2
  float distance = 0;                    // word 3: distance travelled (destroyed beyond 1968.5 units)
  formats::Vec3 velocity = {0, 0, 0};    // words 4 to 6
  std::array<float, 3> scale = {1, 1, 1};  // words 7 to 9
  float growthTimer = 0;                 // word 10
  int owner = -1;                        // word 11: shooter's slot
  const formats::EffectDescriptor* effect = nullptr;  // word 12
  float armingDelay = 0;                 // word 13: while positive the projectile does not fly (counts down)
  int32_t damage = 0;                    // word 14

  // The clone as drawn: the source node's `.3DO` model and node index, the clone flags (the source's, bit 0x2 cleared for
  // a "Tire" node, 0x80 set by `LaunchProjectile`, 0x2 while the player's projectile arms), its scale
  // (`SetObjectScaleX/Y/Z` while growing) and the shooter's scene entry.
  std::shared_ptr<const formats::ThreeDoModel> model;
  int modelNode = -1;
  uint32_t nodeFlags = 0;
  std::array<float, 3> nodeScale = {1, 1, 1};
  int entry = -1;

  static constexpr int kCount = 256;
  static constexpr float kMaxDistance = 1968.5039f;
};

}  // namespace omikron::game
