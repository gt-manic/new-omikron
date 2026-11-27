#pragma once

#include <array>
#include <cstdint>

#include "formats/animation.h"
#include "formats/mpt.h"

namespace omikron::game {

// Weapon profile: a 0x14-byte row of `DAT_004c3658` (player) or `DAT_004c36f8` (others), tables ended by weapon id -1
// (`ResolvePersoAnimBank`, 0x421fb0). Words: delay between shots (frames), projectile speed (read by `LaunchProjectile`),
// range / damage (stored in `FLOAT_00531350` by `AddFireProjectile`), held object's weapon id (-2 for a name ending in `B`),
// ammo stat 0x23 index plus one.
struct WeaponProfile {
  float delay = 0;
  float speed = 0;
  int32_t damage = 0;
  int32_t weapon = 0;
  int32_t ammoStat = 0;
};

// `PersoCombatSlot` (0xC0 bytes, one per `Perso` in `g_pPersoCombatArray`, 0x90E10C). The original's pointers point here to
// the engine structures that replace them.
struct CombatSlot {
  uint32_t behaviour = 0;                                // +0x00 update routine address (0x424de0 `UpdatePersoCombatState`, 0x47fba0, 0x47f6f0, 0x4800c0)
  const formats::MptLink* link = nullptr;                // +0x04 layer link being crossed (state 2)
  const formats::AniAnimation* animation = nullptr;      // +0x08
  const formats::AniAnimation* lastAnimation = nullptr;  // +0x0C (`SetPersoMoveAnimation` with bit 2)
  const formats::AniAnimation* turnAnimation = nullptr;  // +0x10 pending turn animation
  const formats::AniClass* bank = nullptr;               // +0x14 character class of the `.ANI` bank
  formats::MptPoint* point = nullptr;                    // +0x18 patrol path
  float closeRange = 0;                                  // +0x1C stat 0x1B x 39
  float sightRange = 0;                                  // +0x20 stat 0x1A x 39
  float farRange = 0;                                    // +0x24 stat 0x1E x 39
  float coneCosine = 0;                                  // +0x28 cos(stat 0x1D)
  float destination[2] = {0, 0};                         // +0x2C / +0x30 target point (x, z)
  float previous[2] = {0, 0};                            // +0x34 / +0x38 position at the start of `UpdateCharacterMovement`
  float floorY = 0;                                      // +0x3C layer floor y minus model height
  float height = 0;                                      // +0x40 model height
  float remaining = 0;                                   // +0x44 distance left (state 2)
  float tilePosition[2] = {0, 0};                        // +0x48 / +0x4C position when the tile is type 1
  int32_t mode = 0;                                      // +0x50 behaviour class (stat 7)
  int32_t scaleTable = 0;                                // +0x54 1 `DAT_004c3798`, 2 `DAT_004c37e8` (aim mask of `CommitAnimationFrame`)
  int32_t counter = 0;                                   // +0x58 idle animation countdown
  int32_t health = 0;                                    // +0x5C
  int32_t target = 0;                                    // +0x60 target slot (the player)
  int32_t cursor = 0;                                    // +0x64 path point index
  int32_t field68 = 0;                                   // +0x68
  int32_t action = 0;                                    // +0x6C track id picked by `PickRandomAction`
  std::array<int32_t, 4> fire = {0, 0, 0, 0};            // +0x70 bank tracks of type 0xC (fire)
  int32_t field80 = 0;                                   // +0x80
  int32_t pendingParam = 0;                              // +0x84 deferred action parameter
  int32_t tile[2] = {0, 0};                              // +0x88 / +0x8C occupied tile (column, row)
  int32_t nState = 0;                                    // +0x90 `PersoCombatAction`
  int32_t lastAction = 0;                                // +0x94
  int32_t pendingAction = 0;                             // +0x98
  int32_t state = 0;                                     // +0x9C AI state (1 to 0x1C)
  uint32_t flags = 0;                                    // +0xA0
  float timer = 0;                                       // +0xA4 countdown between shots
  float timer1 = 0;                                      // +0xA8 state duration (`PersoCombatAction` 2 to 4 and 9)
  float shotTimer = 0;                                   // +0xAC fire animation countdown
  float aimBlend = 0;                                    // +0xB0 aim weight
  const WeaponProfile* weapon = nullptr;                 // +0xB4 held weapon
  float turnRate = 0;                                    // +0xB8 degrees per frame of the current turn
  int8_t layer = 0;                                      // +0xBC map layer (-1: none)
  int8_t tileType = 0;                                   // +0xBD occupied tile type before the character wrote 0x80 there
  uint8_t shots = 0;                                     // +0xBE shots fired
  uint8_t spare = 0;                                     // +0xBF

  static constexpr uint32_t kFlagFirst = 0x1;            // set by `DispatchPersoUpdate` before the update
  static constexpr uint32_t kFlagFrozen = 0x2;
  static constexpr uint32_t kFlagPathMove = 0x8;
  static constexpr uint32_t kFlagActive = 0x40;
  static constexpr uint32_t kFlagAnimating = 0x200;
  static constexpr uint32_t kFlagDoorBlocked = 0x400;
  static constexpr uint32_t kFlagPlayer = 0x80000000;
};

}  // namespace omikron::game
