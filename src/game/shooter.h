#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "core/result.h"
#include "formats/effects.h"
#include "game/character_update.h"
#include "game/collision_world.h"
#include "game/combat_slot.h"
#include "game/nav_map.h"
#include "game/passers.h"
#include "game/perso.h"
#include "game/projectiles.h"
#include "game/random_source.h"
#include "game/scene_objects.h"
#include "game/tag_characters.h"
#include "vm/tag_interpreter.h"

namespace omikron::game {

class EffectSystem;

// First-person shooting (camera "mode 4", player state `Shooting`) and the armed enemies' AI: `InitializeTagSpawnScene`
// (0x4222d0, opcode 0x50 `StartTagSpawnSearch`), `StartTagCharacterShooting` (0x422c10, opcode 0x52 `TriggerTagCharacterAction`),
// `PersoCombatAction` (0x423170, opcode 0x54 `HandleCharactersCombatTag`), `UpdatePlayerCharacter` (0x466840) and, for an enemy,
// `DispatchPersoUpdate` (0x4279c0) -> `UpdatePersoCombatState` (0x424de0).
//
// Each character gets a combat array slot (`g_pPersoCombatArray`, 100 x 0xC0 bytes) allocated by opcode 0x50; the navigation map
// (`game/nav_map`) gives its tiles, layers and directions; animations come from the character class of the area's `.ANI` bank
// (`PasserSystem::bankClass`). Also ported: melee hits (`PersoMeleeAttack`), area damage (`ApplyPersoAreaDamage`), the player's
// fall (`ResetAllPersoCombat`, `ClearCombatTarget`, state CombatComplete and the resume in `UpdatePersoObject`), the health
// mirror (`UpdatePersoStatMirror`).
//
// The shooting HUD is `game/hud` (screen 0x22: `shootScreen`, `shootHealth`, `playerHealthForHud`); the I2D screen is `game/i2d`;
// the session loads `shoot2.scx` and its effects (`loadGlobalEffects`); footsteps and the hit sound go through `footsteps` /
// `playSound`; the end of shooting is `endFightScene` (with `Duel::endFightScene`). Projectile clones are drawn by
// `ProjectileNodes` (game/projectile_nodes.h). Not ported: instance objects (passers, traffic) in `RaycastObjects`.
class Shooter {
 public:
  Shooter(PersoSystem& persos, CharacterUpdater& updater, TagCharacters& characters, SceneSlots& slots, NavMap& nav, PasserSystem& passers, SceneObjects& objects)
      : persos_(persos), updater_(updater), characters_(characters), slots_(slots), nav_(nav), passers_(passers), objects_(objects), playerHost_(*this) {
    characters_.statMirror = [this](int slot, int stat, uint32_t value) { mirrorStat(slot, stat, value); };
  }

  // Main thread `rand()` for shooting draws outside the animation lists (those go through `PasserSystem::randomEntry`).
  RandomSource random;

  // `IntersectObjectSegmentAlt` (0x4449e0): does segment (from, to) hit a scene object? (wired to `CollisionQueries`)
  std::function<bool(const std::array<float, 3>&, const std::array<float, 3>&)> segmentBlocked;
  // Same segment, with the impact point (where `TriggerProjectileImpactEffect` spawns the impact) and the object hit (`node`,
  // may be null). Unset: `segmentBlocked`, with the segment end as impact point.
  std::function<bool(const std::array<float, 3>&, const std::array<float, 3>&, std::array<float, 3>& hit, ObjectRef* node)> segmentHit;
  // `FindObjectNodeByName(g_pActiveScene, name)`: a decor node of the active scene (Astaroth's souls). Unset or not found: empty ref.
  std::function<ObjectRef(const std::string& name)> findActiveSceneNode;
  // `StartCameraShakeEffect(g_pCurrentCamera, duration, amplitude)` (0x414db0).
  std::function<void(float duration, int amplitude)> cameraShake;
  // Shot visual effects: the global `shoot2.sfx` bank (`EffectSystem::spawnByDescriptor` & co). Without it, no spawn, trail or impact.
  EffectSystem* fx = nullptr;
  // `ParseEffectFile` + `LoadScptDataScene(shoot2.scx)`: hands the host the `shoot2.sfx` bytes to load the global bank.
  std::function<void(const std::vector<uint8_t>& sfx)> loadGlobalEffects;
  // What `SpawnScenarioObject` reads: `LookupScenarioObjectId` (`IAM\GLOBAL` table +0x20: 0 to 4 ammo, 5 to 14 weapons),
  // `FindObjectIndexInList(0, id)` (the inventory) and the object's model name.
  struct ScenarioObjects {
    std::function<int(int index)> idAt;
    std::function<int(int id)> inventoryIndex;
    std::function<std::string(int id)> name;
    // `QueryInventoryRecord` 3 (`ResolvePersoAnimBank`): the object type, signed word +2 of the `IAM\OBJECT` record
    // (`LoadObjectRecordFromArchive`); unset: the area definition.
    std::function<std::optional<int32_t>(int id)> type;
  };
  ScenarioObjects scenarioObjects;
  // `LoadFileToMemory`: the `SCPTDATA\shoot2.sfx` effect file loaded by `InitializeTagSpawnScene` (wired to `GameFiles`).
  std::function<Result<std::vector<uint8_t>>(const std::string&)> readFile;
  // `RefreshActivePersoShootValue` (0x4248a0, end of frame, state Shooting): the player's health in the combat array, except while
  // enemies are frozen (`INT_004e9778`); none without an array.
  std::optional<int32_t> playerHealthForHud() const {
    const int slot = persos_.activeSceneIndex;
    if (!allocated_ || aiPaused_ || slot < 0 || slot >= PersoSystem::kCount) return std::nullopt;
    return combat_[static_cast<size_t>(slot)].health;
  }
  // `g_nShootHealthDisplay` (`Hud::setShootHealth`): health shown by the shooting gauge, copied by the stat mirror.
  std::function<void(int)> shootHealth;
  // `g_nHudAmmoCount` (0x90e11c, `Hud::setAmmoCount`): ammo shown by the shoot screen (-1: none), written by
  // `ResolvePersoAnimBank`, `AddFireProjectile` and the stat mirror.
  std::function<void(int)> hudAmmo;
  // `DAT_0090e104 = 1`: the shoot screen weapon model must be reloaded (`ReloadSceneObjectForUi`); set when the player takes a
  // weapon and on each shot of an ammo weapon.
  std::function<void()> weaponChanged;
  // `PlayFootstepSounds(combat slot animation, [previous time, current time), model world position)` from `DispatchPersoUpdate`.
  std::function<void(const formats::AniAnimation* animation, float from, float to, const std::array<float, 3>& position)> footsteps;
  // `LoadI2DBitmap(0x21 or 0x22)` from `InitializeTagSpawnScene` and `RestoreTagSpawnCamera`: the shooting HUD screen (0x21 if the
  // player's stat 7 is 5, the mech enemy; else 0x22 and `InitializeHudGauges`). Without a host, the request is counted.
  std::function<void(int bitmapId)> shootScreen;
  // `g_bCombatActionState` (0x90e0b0): shot event consumed by the mech shoot screen log (`game/combat_log`) on its next draw
  // (1 an enemy fires, 2 an enemy is killed, 3 the player is hit, 4 an enemy is hit but not killed).
  uint8_t& combatActionState() { return combatActionState_; }

  // --- Opcodes ---
  // 0x50 `StartTagSpawnSearch` (0x403e80); operand: the searched object id, already resolved.
  Result<vm::TagWorldResult> startSpawnSearch(const vm::TagWorldCall& call);
  // 0x52 `TriggerTagCharacterAction` (0x403fb0): `StartTagCharacterShooting` of the operand character.
  Result<vm::TagWorldResult> triggerCharacterAction(const vm::TagWorldCall& call);
  // 0x54 `HandleCharactersCombatTag` (0x404090): `PersoCombatAction(character, action, parameter)`.
  Result<vm::TagWorldResult> combatTag(const vm::TagWorldCall& call);

  // 0x6A `SetTagCombatFlag` (0x405300, `set`) / 0x6B `ClearTagCombatFlag` (0x405310): bit 0x8000 of every combat slot and
  // `g_nCombatArrayDirtyFlag`; nothing without a combat array.
  void setCombatFlag(bool set);
  // 0x74 `ResetTagInventory` (0x4050e0): the player gives back the held weapon (object slot freed, object detached), then
  // `ResetCombatSceneState` (0x422950: projectiles freed, player model visible, move graph at its start table, `ClearCombatTarget`,
  // enemies frozen: `INT_004e9778` = 1).
  Status resetInventory();
  // 0x75 `ResetTagSpawn` (0x405130): weapon search "found" if the player holds nothing, object "not yet created", then
  // `RestoreTagSpawnCamera` (0x4229c0: player back to Shooting, shooting camera, table 200, controller, weapon; enemies unfrozen).
  Status resetSpawn();

  // `g_pPersoCombatArray != 0`.
  bool combatArrayAllocated() const { return allocated_; }
  const CombatSlot& slot(int index) const { return combat_[static_cast<size_t>(index)]; }
  CombatSlot& slotMutable(int index) { return combat_[static_cast<size_t>(index)]; }
  // `UpdatePlayerCharacter` (0x466840), for the player, or an enemy via `DispatchPersoUpdate`.
  void updatePlayer(Perso& p);

  // `DispatchPersoUpdate` (0x4279c0).
  void dispatchPersoUpdate(Perso& p);
  // `UpdateObjectAnimation` (0x45c680), player clip finished: updates its attack animation (nothing without a combat array) and
  // clears `shootRequested` (`g_bShootAnimUpdateFlag`).
  void attackAnimationTick(Perso& p, bool& shootRequested);
  // `AddFireProjectile(g_pPlayerPerso)` for the shot `RenderGameFrame` has pending.
  void fireProjectile(Perso& p) { addFireProjectile(p); }
  // `UpdatePersoObject` (0x427ac0): tiles and path field the player leaves to the enemies.
  void updatePersoObject(Perso& p, int slot);
  // `StartTagCharacterShooting` (0x422c10).
  bool startCharacterShooting(int slot);
  // `PersoCombatAction` (0x423170).
  bool combatAction(int slot, int action, int param);
  // Shooting part of `EndFightScene` (0x422730, opcode 0x51 `EndTagFight`): effects and projectiles freed, each Shooting enemy
  // gives back its tile and path and returns to state 0, the player is active and visible again and drops its controller, the
  // combat array is freed.
  void endFightScene();
  // `UpdateProjectiles` (0x44d930, shooter_hit.cpp).
  void updateProjectiles();
  // `PersoMeleeAttack` (0x423b10) called from outside: `MoveObjectOnPathWithCollision` (a flag-8 object hits the player, damage -1).
  int meleeAttack(int victim, int damage, const float direction[3]) { return persoMeleeAttack(victim, damage, direction); }

  // Assisted replay (like `Duel::forceCollision`): for a projectile, the slot it really hits this frame in the original (-1: none),
  // given the one the engine raycast found (`natural`, -1: none). Isolates the rest of the fight from hits the engine misses or
  // invents by a few pose units (cause unknown). Called once per frame per flying projectile; `closest` says whether this is the
  // same-side projectile closest to a possible target (the newest for the player, the nearest the player for an enemy): the one
  // that gets a hit the engine did not find.
  std::function<int(int natural, bool ownerIsPlayer, bool closest)> projectileHitOverride;

  // Diagnostic: prints to stderr, for each moving projectile, its segment, then for each character node whose sphere is crossed the
  // minimum distance from the segment to its bounding box (node space) and the closest point (`OMIKRON_START_RAYS` in tests).
  // `frameTag` is the frame number the test maintains.
  bool traceRays = false;
  uint32_t frameTag = 0;

  // `g_nDifficultyLevel` (0x90e1a8, low word): shooting difficulty option (1 by default, `InitializeSaveDefaults`).
  int shootDifficulty = 1;

  // Unported calls met, by original function name.
  const std::map<std::string, size_t>& unsupported() const { return unsupported_; }
  const std::vector<std::string>& errors() const { return errors_; }

  // Compared by tests: `_DAT_0090e108` & co (distance to target) and `g_dwCurrentPersoSlot`.
  int currentSlot() const { return currentSlot_; }
  // "Tire" node shots (`AddFireProjectile`, `SpawnProjectile`) and projectile slots, for tests.
  bool fireForTest(Perso& p) { return addFireProjectile(p); }
  bool spawnForTest(Perso& p, int node, const formats::Vec3& target) { return spawnProjectile(p, node, target); }
  const std::array<Projectile, Projectile::kCount>& projectiles() const { return projectiles_; }
  int destroyedSouls() const { return shootActionCount_; }
  void impactForTest(const ObjectRef& node) { if (astarothImpact_) handleProjectileImpact(node); }
  int strikeForTest(int victim, int damage, const Projectile& projectile, const float segment[6]) { return persoAttackSecondStrike(victim, damage, projectile, segment); }
  const ObjectRef& shootTargetForTest() const { return shootTarget_; }
  const ObjectRef& demonHeadForTest() const { return demonHead_; }

 private:
  class PlayerHost : public PlayerController::Host {
   public:
    explicit PlayerHost(Shooter& s) : s_(s) {}
    void setCameraOffset(const CameraOffset& offset) override { s_.updater_.host().setCameraOffset({offset.x, offset.y, offset.z}); }
    void offsetNode(const Perso& perso, float dx, float dy, float dz) override { s_.persos_.offsetNode(s_.persos_.indexOf(perso), {dx, dy, dz}); }

   private:
    Shooter& s_;
  };

  using Vec4 = std::array<float, 4>;

  // --- Setup (shooter.cpp) ---
  Status initializeSpawnScene();
  Status restoreSpawnCamera();
  bool loadCombatStats(int slot);
  Status enterShootingCamera(Perso& p, int slot, float transition);
  void openShootScreen(int slot);
  void initializeCombatSlot(int slot, Perso& p, int mode);
  // Scenario command `SpawnScenarioObject`: picks the weapon, loads its model; returns the object record (-1: none).
  int spawnScenarioObject(Perso& p);

 public:
  // `SpawnAttachedScenarioObject` (0x46b740, message `MDGUN`): the next weapon taken in hand and its profile.
  void spawnAttachedObject(Perso& p);

 private:
  const WeaponProfile* resolveAnimBank(Perso& p, CombatSlot& c, int slot);
  void note(const char* what) { ++unsupported_[what]; }
  // `_DAT_00910358 = 1.0f` (`InitializeTagSpawnScene`, `RestoreTagSpawnCamera`, `ResetCombatSceneState`, `UpdatePersoObject`, as
  // `EndFightScene`): the capsule sweep probe radius factor (`CharacterPhysics::constants.probeScale`, config key `collidescale`,
  // default 1.0) goes back to 1.0. Every write in the binary stores 1.0.
  void resetCollideScale();
  void fail(std::string message) { errors_.push_back(std::move(message)); }
  Vec4 position(int slot) const;
  int stat(int slot, int which, int arg = 0);
  float dt() const { return updater_.globals.dt; }

  // --- Enemy animation (shooter_move.cpp) ---
  // The slot's aimed-track table (`DAT_004c3798` / `DAT_004c37e8`).
  static std::span<const int32_t> kAimMaskFor(const CombatSlot& c);
  uint32_t frameCount(const formats::AniAnimation* a) const { return a != nullptr ? a->bank.frameCount : 0; }
  const formats::AniAnimation* randomEntry(const formats::AniClass* bank, uint32_t kind) { return passers_.randomEntry(bank, kind); }
  const formats::AniAnimation* entryById(const formats::AniClass* bank, uint32_t id) const;
  const formats::AnimBank* randomBank(const formats::AniClass* bank, uint32_t kind);
  void setMoveAnimation(Perso& p, CombatSlot& c, const formats::AniAnimation* animation, int flags);
  // `CommitAnimationFrame(perso, bank, prev, cur, out, aim, mask)`.
  void commitFrame(Perso& p, CombatSlot& c, float prev, float cur, formats::Vec3& out, const AnimationState::AimInput* aim);
  int updatePersoPathMove(Perso& p, CombatSlot& c, Vec4& pos, float step);
  int moveCharacterAlongPath(CombatSlot& c, const float path[4], int count);
  void updateCharacterMovement(Perso& p, CombatSlot& c, Vec4& pos, float step);
  void updateCharacterFrame(Perso& p, CombatSlot& c);
  int updatePersoAnimationState(Perso& p, CombatSlot& c, int param);
  void enterTile(Perso& p, CombatSlot& c);
  void leaveTile(CombatSlot& c);

  // --- IA (shooter_ai.cpp) ---
  void updatePersoCombatState(Perso& p, int slot);
  // --- Class 10 routine (shooter_behaviour.cpp): `UpdatePersoCombatBehavior` (0x47f6f0) and its two routine tables ---
  void initializeBehaviourSlot(int slot, Perso& p);
  void updatePersoCombatBehavior(Perso& p, int slot);
  bool updateBehaviour(Perso& p, CombatSlot& c, int slot);
  void enterBehaviour(Perso& p, CombatSlot& c, int index);
  int32_t nextBehaviourCode(CombatSlot& c);
  int32_t advanceBehaviourSequence(CombatSlot& c, const void* table);
  bool behaviourRiposte(Perso& p, CombatSlot& c, uint32_t randCaller);
  int blendObjectPosition(Perso& p, const formats::AniAnimation* animation, formats::Vec3& out, bool zeroAtEnd);
  void stepPathMovement(CombatSlot& c, Perso& p, float step[2], float speed);
  bool touchesPlayer(Perso& p);
  // --- Astaroth, class 0xD (shooter_astaroth.cpp): `DispatchPersoAction` (0x4800c0) ---
  void initializeShootAction(int slot, Perso& p);
  void dispatchPersoAction(Perso& p, int slot);
  void handleProjectileImpact(const ObjectRef& node);
  void advanceAstarothTime(Perso& p);
  void astarothStep(Perso& p, CombatSlot& c, float prev, float cur, Vec4& pos, formats::Vec3& out);
  void astarothMove(Perso& p, int slot, const formats::Vec3& d, Vec4& pos);
  bool updatePersoAimAngle(Perso& p);
  void computePersoAimFrame(Perso& p);
  void setupPersoAnimation(Perso& p, int slot, CombatSlot& c, const formats::AniAnimation* animation, Vec4& pos);
  void startAstarothAnimation(Perso& p, int slot, CombatSlot& c, int which, Vec4& pos);
  bool updatePersoShootAction(Perso& p, int slot, CombatSlot& c, Vec4& pos);
  bool updatePersoRangedAttack(Perso& p, int slot, CombatSlot& c, Vec4& pos);
  bool updatePersoApproachMelee(Perso& p, int slot, CombatSlot& c, Vec4& pos);
  bool updatePersoMeleeWindup(Perso& p, int slot, CombatSlot& c, Vec4& pos);
  bool updatePersoMeleeLeap(Perso& p, int slot, CombatSlot& c, Vec4& pos);
  bool updatePersoMeleeStrike(Perso& p, int slot, CombatSlot& c, Vec4& pos);
  void updatePersoWalkAction(Perso& p, CombatSlot& c, Vec4& pos);
  // `UpdatePersoAttackAnimation` (0x47c2a0), `AddFireProjectile` (0x44d110), `PersoMeleeAttack` (0x423b10) (shooter_fire.cpp).
  int updatePersoAttackAnimation(Perso& p, int targetSlot, int mode, CombatSlot& c);
  bool addFireProjectile(Perso& p);
  // The "model nodes" branch of `AddFireProjectile` (shooter holds no weapon with a "tir" node): each reloaded "Tire" node fires
  // along its direction (shooter_fire.cpp).
  bool addFireNodeProjectiles(Perso& p);
  // `SpawnProjectile` (0x44cdf0): "Tire" node `node` fires toward `target`; true if the projectile was born (shooter_fire.cpp).
  bool spawnProjectile(Perso& p, int node, const formats::Vec3& target);
  // `LaunchProjectile` (0x44d7f0): projectile matrix, velocity (`direction` rotated by the matrix, times the slot speed), effect
  // (shooter_fire.cpp).
  void launchProjectile(Projectile& pr, const Mat3& rotation, const formats::Vec3& direction);
  // `CloneObjectNode(shooter scene, source, 0x14)`: what the renderer draws for the projectile (node `node` of `nodes`, its flags
  // and scale); `revealed`: `ClearObjectSubtreeInvisible` and object bit 0x8 cleared ("Tire" nodes are hidden at model load).
  void cloneNode(Projectile& pr, const SceneNodeTree& nodes, int node, int entry, bool revealed);
  // `UpdatePersoStatMirror` (0x423a40). While the combat array exists: a character's stat 1 (health) is copied into its combat
  // slot (and into `g_nShootHealthDisplay` for the player); stat 0x23 (ammo, value = index << 16 | count) of ANY character becomes
  // the displayed ammo when its weapon id (low word of profile +0x0C) is above 5 and equals index + 2: only profile weapon 6
  // (index 4) does.
  void mirrorStat(int slot, int stat, uint32_t value) {
    if (!allocated_ || slot < 0 || slot >= PersoSystem::kCount) return;
    CombatSlot& c = combat_[static_cast<size_t>(slot)];
    if (stat == 1) {
      c.health = static_cast<int32_t>(value);
      if (slot == persos_.activeSceneIndex && shootHealth) shootHealth(static_cast<int>(value));  // `g_nShootHealthDisplay`
    }
    if (stat == 0x23 && c.weapon != nullptr) {
      const int16_t weapon = static_cast<int16_t>(c.weapon->weapon);
      if (weapon > 5 && weapon == static_cast<int32_t>(value >> 16) + 2 && hudAmmo) hudAmmo(static_cast<int>(value & 0xFFFF));
    }
  }
  // `PersoMeleeAttack` (0x423b10, shooter_hit.cpp): -1 without a hit, else bit 0x100000 of the victim's slot.
  int persoMeleeAttack(int victim, int damage, const float direction[3]);
  int applyStrike(int victim, Perso& target, CombatSlot& c, bool victimIsPlayer, int damage, const Vec4& position, const float direction[3], uint32_t result);
  static int reduceDamage(int damage, int defence);
  // `ResetAllPersoCombat` (0x423fc0): the player is down.
  void resetAllPersoCombat(int victim);
  // `ClearCombatTarget` (0x47ce70).
  void clearCombatTarget();
  // Length of the first animation of a move graph table; the shared tail of entering state Shooting (`shooter.cpp`).
  float tableStartLength(const Perso& p, uint32_t table) const;
  void startPlayerController(Perso& player, int slot, CombatSlot& mine);
  int updateCombatAIBehaviour(CombatSlot& c, const Vec4& pos, CombatSlot& target, const Vec4& targetPos);
  bool checkTargetInRange(const CombatSlot& c, const Vec4& pos, const Vec4& targetPos);
  bool checkTargetBeyondRange(const CombatSlot& c, const Vec4& pos, const Vec4& targetPos);
  int steerTowardTarget(Perso& p, bool allowFastTurn);
  int turnPersoTowardTarget(Perso& p, CombatSlot& c, int mode);
  int computePersoApproachAngle(Perso& p, CombatSlot& c, const Vec4& pos);
  int pickRandomAction(CombatSlot& c);
  void startTurn(Perso& p, CombatSlot& c, int code, uint32_t randCaller);
  void addZoneToScene(int zone, int slot);
  int assignPersoMapLayer(int slot, const Vec4& pos, int mode, int exclude);
  // --- Projectiles and hits taken (shooter_hit.cpp) ---
  struct RayHit {
    int entry = -1;  // scene entry whose tree holds the node hit
    int node = -1;
    float distance = 0;
  };
  // `RaycastObjects` (0x45e9c0), on characters only (instance objects not ported): the segment (6 floats), excluding character
  // `exclude`. `only` (fifth argument, if valid): only that node may be kept; invalid or null: any node.
  bool raycastObjects(const float segment[6], int exclude, RayHit& hit, const ObjectRef* only = nullptr);
  void traceNodeDistance(SceneNodeTree& nodes, int node, const formats::Vec3& origin, const formats::Vec3& direction, float length, bool sphereHit) const;
  void raycastNode(SceneNodeTree& nodes, int entry, int node, const formats::Vec3& origin, const formats::Vec3& direction, float length, RayHit& best, const ObjectRef* only);
  // `PersoAttackSecondStrike` (0x4240e0): -1 without a hit, else bit 0x100000 of the victim's slot. `segment`: the projectile
  // segment (6 floats).
  int persoAttackSecondStrike(int victim, int damage, const Projectile& projectile, const float segment[6]);
  // `CheckCombatRaycastHit` (0x47fd90, Astaroth, class 0xD) and `RaycastAndTriggerEffect` (0x47df60, class 10): the damage if the
  // segment hits the aimed node (`AstDos` / `D3Tete`), else 0.
  int checkCombatRaycastHit(int slot, Perso& p, int damage, const float segment[6]);
  int raycastAndTriggerEffect(int damage, const float segment[6]);
  // `ClearObjectProjectiles` (0x44deb0): projectiles of `owner` still waiting to arm disappear.
  void clearObjectProjectiles(int owner);
  // `ApplyPersoAreaDamage` (0x424470): area damage of a hit above 10 points.
  void applyPersoAreaDamage(const formats::Vec3& impact, int power, int excluded, int attacker);
  // `CheckCombatHitDamages` (0x4246e0): enemies near the impact (except `attacker`) react.
  void checkCombatHitDamages(int attacker, const formats::Vec3& impact);
  // `CalculateHitDirection` (0x423e20).
  int calculateHitDirection(const Vec4& victim, const float direction[3]) const;
  // `UpdateCombatActionState` (0x423ef0).
  void updateCombatActionState(int slot);
  // `StartPlayerHitRecoil` (0x47d1f0).
  void startPlayerHitRecoil(int direction);
  const formats::EffectDescriptor* findEffectDescriptor(const std::string& weaponName) const;
  // `GetPersoSlotIndex` of the player (`g_pPlayerPerso`).
  bool isPlayer(const Perso& p) const { return persos_.activeSceneIndex >= 0 && &p == &persos_.at(persos_.activeSceneIndex); }

  // --- Player shooting (shooter_player.cpp) ---
  // `CalculateAttackRay` (0x47ca50): the player's aim ray (15 floats: range, distance, cosines, angle thresholds, result, origin,
  // forward).
  struct AttackRay {
    float range = 100000.0f, distance = 100000.0f, cosH = 0, cosV = 0, thresholdH = 0, thresholdV = 0;
    float dx = 0, dy = 0, dz = 0;
    float origin[3] = {0, 0, 0};
    float forward[3] = {0, 0, 0};
  };
  void calculateAttackRay(int slot, const Perso& p, AttackRay& ray);
  // `RaycastToTarget` (0x47cb30): is `target` inside the aim cone? (updates the ray)
  bool raycastToTarget(const Perso& shooter, int target, AttackRay& ray);
  // `GetPersoShootParam` (0x4230e0): 0 health (negative clamped to 0), 1 bit 2 of the flags; else -1.
  int shootParam(int slot, int which);
  // `ChooseCloseAttackAnimation` (0x4248c0): enemy `attacker` strikes back in melee (animations 0x16, 0x15, 0x14) when the target is
  // close enough.
  void chooseCloseAttackAnimation(int attacker, int victim);
  // `ProbeSideStepCellA` (0x424b20) / `ProbeSideStepCellB` (0x424c80): true if the tile half a tile ahead of the position (behind
  // for B) is blocked.
  bool probeSideStepCell(bool behind, int slot, const Vec4& pos, int layer);
  // Player shooting globals: `g_flAttackAnimationValue` (0x6579a0, current horizontal aim angle, radians), `g_flViewAngleCurrent`
  // (0x6579a4, vertical), `g_flAimAngleTarget` (0x6a4714), `g_flPersoAttackRayLength` (0x4cf6fc, actually the index of the last
  // aimed target, -1: none), `g_nTargetModeOverride`.
  float attackValue_ = 0, viewCurrent_ = 0, aimTarget_ = 0;
  float deathTimer_ = 0;  // `_DAT_004e975c`: countdown, in frames, of the player-down animation
  int aimedTarget_ = -1;
  int lastAimed_ = -1;  // diagnostic: this frame's aimed target (`traceRays`)
  // `g_nTargetModeOverride` (0x4cf7cc) is 1 in the data section and its two accessors (0x47d350, 0x47d360) are never called:
  // `IsTargetModeActive` is always true, so the player's aim pitch is the camera's, not the target's elevation.
  int targetModeOverride_ = 1;

  // The character has a fire node (`Perso+0x54` nonzero: `Perso::fireNodes[0]`, loaded by `PersoSystem::installFireNodes`).
  bool hasFireNode(const Perso& p) const { return p.fireNodes[0] >= 0; }

  PersoSystem& persos_;
  CharacterUpdater& updater_;
  TagCharacters& characters_;
  SceneSlots& slots_;
  NavMap& nav_;
  PasserSystem& passers_;
  SceneObjects& objects_;
  PlayerHost playerHost_;
  bool allocated_ = false;
  std::array<CombatSlot, PersoSystem::kCount> combat_ = {};
  int currentSlot_ = 0;  // `g_dwCurrentPersoSlot`
  uint8_t combatActionState_ = 0;  // `g_bCombatActionState`
  int searchIndex_ = -1;           // `g_nScenarioObjectSearchIndex`: player weapon index (5 to 14) in the `IAM\GLOBAL` table
  bool spawnFound_ = false;        // `g_dwScenarioSpawnFound`
  bool objectFound_ = false;       // `g_nScenarioObjectFound`
  int enemiesLeft_ = 0;            // `_DAT_004e9764`: decremented for each enemy killed
  bool combatDirty_ = false;       // `g_nCombatArrayDirtyFlag`: slot bit 0x8000 must be cleared
  bool aiPaused_ = false;          // `INT_004e9778`: enemies not updated between `ResetCombatSceneState` and `RestoreTagSpawnCamera`
  std::array<Projectile, Projectile::kCount> projectiles_ = {};
  std::vector<formats::EffectDescriptor> effects_;  // `g_pEffectSlotDescriptors`
  // `CheckTargetInRange` globals (then read by `SteerTowardTarget` and `PickRandomAction`): `_DAT_0090e108` distance,
  // `_DAT_0090e118` squared horizontal distance, `_DAT_0090e114`, `_DAT_0090e0f0`, `_DAT_0090e0f4`, `_DAT_0090e0e4`, `_DAT_0090e0f8`.
  float distance_ = 0, horizontalSq_ = 0, projected_ = 0, aheadDot_ = 0, sideDot_ = 0, forwardX_ = 0, forwardZ_ = 0;
  // Astaroth: `g_flPersoMoveStep` (0x6a062c, animation step), `g_flShootDifficultyScale` (0x657af8), `g_nShootActionCount`
  // (destroyed souls), souls `g_apAstarothSoulNodes` (0x657b00) and their hits `g_anAstarothSoulHits` (0x657b18), the impact callback
  // (`PTR_DefaultProjectileImpactCallback_004c8444` = `HandleProjectileImpact`), `g_pShootEffectDescriptor` and the strike velocity
  // (`g_flMeleeStrikeVelX/Z`).
  float persoMoveStep_ = 1.0f, difficultyScale_ = 1.0f;
  int shootActionCount_ = 0;
  std::array<ObjectRef, 6> souls_ = {};
  std::array<int, 6> soulHits_ = {};
  bool astarothImpact_ = false;
  // `g_pShootTargetSubObject` (node `AstDos` of Astaroth's model, `InitializeShootAction`) and `g_pDemonHeadNode` (0x657a24, `D3Tete`,
  // `InitializeCombatSlot` mode 10): the only nodes hits from type 0x4000 weapons can touch.
  ObjectRef shootTarget_, demonHead_;
  formats::EffectDescriptor* shootEffect_ = nullptr;
  float strikeVelocity_[2] = {0, 0};
  bool behaviourForced_ = false;  // `g_nBehaviourStepForced` (0x657a28): contact dodge forces the next class 10 sequence state
  std::map<std::string, size_t> unsupported_;
  std::vector<std::string> errors_;
};

}  // namespace omikron::game
