#include "game/shooter.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/orig_addr.h"
#include "game/character_physics.h"
#include "game/effect_system.h"
#include "game/perso_moves.h"

namespace omikron::game {

namespace {

constexpr int kStatHealth = 1, kStatSpeed = 3, kStatClass = 7, kStatRangeShort = 0x1A, kStatRangeLong = 0x1B, kStatCone = 0x1D, kStatRangeMax = 0x1E, kStatFlags = 0x25, kStatMotion = 0x24;
constexpr uint32_t kDefaultFlags = 0x40;

// Weapon profiles from `Runtime.exe`: `DAT_004c3658` (player) and `DAT_004c36f8` (others), seven rows (the last has id -2, the
// table ends at -1).
const WeaponProfile kPlayerWeapons[] = {{10.0f, 124.8f, 5, 1, 0}, {8.0f, 124.8f, 7, 2, 1}, {2.0f, 124.8f, 5, 3, 2}, {2.0f, 124.8f, 7, 4, 3}, {20.0f, 124.8f, 13, 5, 4}, {25.0f, 124.8f, 20, 6, 5}, {5.0f, 104.0f, 6, -2, 0}};
const WeaponProfile kEnemyWeapons[] = {{15.0f, 124.8f, 5, 1, 0}, {10.0f, 124.8f, 7, 2, 1}, {4.0f, 124.8f, 5, 3, 2}, {4.0f, 124.8f, 7, 4, 3}, {20.0f, 124.8f, 13, 5, 4}, {25.0f, 124.8f, 20, 6, 5}, {10.0f, 31.2f, 6, -2, 0}};

// Aimed-track masks (`DAT_004c3798`: 43 entries, `DAT_004c37e8`: 23 entries for class 0xD).
const int32_t kAimMaskNormal[] = {1, 1, 0, 1, 1, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 0, 0, 1, 1, 0, 1, 1, 1, 1, 1, 1, 0, 0, 1, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 1};
const int32_t kAimMaskClass13[] = {1, 1, 0, 1, 1, 1, 1, 1, 1, 0, 0, 1, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 1};

}  // namespace

std::span<const int32_t> Shooter::kAimMaskFor(const CombatSlot& c) { return c.scaleTable == 2 ? std::span<const int32_t>(kAimMaskClass13) : std::span<const int32_t>(kAimMaskNormal); }

Shooter::Vec4 Shooter::position(int slot) const {
  const Perso& p = persos_.at(slot);
  return {p.position[0], p.position[1], p.position[2], p.yaw};
}

int Shooter::stat(int slot, int which, int arg) {
  const auto v = characters_.getCharacterStat(slot, which, arg);
  if (!v.ok()) {
    fail("Shooter: stat " + std::to_string(which) + " of character " + std::to_string(slot) + ": " + v.error());
    return 0;
  }
  return v.value();
}

// Stats 1 (health; 10 if the sheet has 0), 0x1A (sight range, +0x20), 0x1B (contact range, +0x1C), 0x1E (far range, +0x24) in map
// units (x 39), 0x1D (cone angle: its cosine, +0x28) and 0x25 (flags) fill the slot. An unreadable stat stops loading (the
// original returns 0).
bool Shooter::loadCombatStats(int slot) {
  ORIG_ADDR(0x00422540);  // LoadPersoCombatStats
  CombatSlot& c = combat_[static_cast<size_t>(slot)];
  const auto get = [&](int which) { return characters_.getCharacterStat(slot, which); };
  auto health = get(kStatHealth);
  if (!health.ok()) return false;
  c.health = health.value();
  if (health.value() == 0) c.health = 10;
  const auto scaled = [&](int which, float& out) {
    const auto v = get(which);
    if (!v.ok()) return false;
    out = static_cast<float>(static_cast<int32_t>(static_cast<uint32_t>(v.value()) * 0x27));
    return true;
  };
  if (!scaled(kStatRangeShort, c.sightRange) || !scaled(kStatRangeLong, c.closeRange) || !scaled(kStatRangeMax, c.farRange)) return false;
  const auto cone = get(kStatCone);
  if (!cone.ok()) return false;
  c.coneCosine = static_cast<float>(std::cos(static_cast<double>(cone.value()) * 0.017453292519943295));
  c.flags = combatDirty_ ? 0x8040 : kDefaultFlags;  // 0x8040 when `g_nCombatArrayDirtyFlag` is set (0x6A)
  c.shots = 0;
  const auto flags = get(kStatFlags);
  if (!flags.ok()) return false;
  const uint32_t v = static_cast<uint32_t>(flags.value());
  if (v & 0x10) c.flags |= 0x4000000;
  if (v & 0x04) c.flags |= 0x800000;
  if (v & 0x08) c.flags |= 0x2000000;
  if (v & 0x02) c.flags |= 0x1000000;
  if (v & 0x20) c.flags |= 0x100000;
  return true;
}

// The weapon search index (`g_nScenarioObjectSearchIndex`) is looked up only while still unknown: index (5 to 14) of the object id
// in the `IAM\GLOBAL` table (`LocateTagObjectSlotById`), or 0xB by default; the search is "found" and the object "not yet created"
// (`SpawnScenarioObject` will create the player's weapon).
Result<vm::TagWorldResult> Shooter::startSpawnSearch(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00403e80);  // StartTagSpawnSearch
  if (searchIndex_ == -1) {
    const int16_t id = static_cast<int16_t>(call.args[0]);
    if (id != -1 && scenarioObjects.idAt) {
      for (int i = 5; i < 15; ++i) {
        if (scenarioObjects.idAt(i) == id) {
          searchIndex_ = i;
          break;
        }
      }
    }
    if (searchIndex_ == -1) searchIndex_ = 0xb;
  }
  spawnFound_ = true;
  objectFound_ = false;
  if (auto e = initializeSpawnScene()) return *e;
  return vm::TagWorldResult{};
}

// Without a combat array: nothing (the original tests `g_pPersoCombatArray`, not the tag block).
void Shooter::setCombatFlag(bool set) {
  ORIG_ADDR(0x00405300);  // SetTagCombatFlag
  ORIG_ADDR(0x00405310);  // ClearTagCombatFlag
  if (!allocated_) return;
  for (CombatSlot& c : combat_) c.flags = set ? (c.flags | 0x8000u) : (c.flags & 0xffff7fffu);
  combatDirty_ = set;
}

void Shooter::resetCollideScale() {
  if (updater_.physics) updater_.physics->constants.probeScale = 1.0f;
}

// Despite the name, shooting resumes afterwards. A player holding an object gives it back (`ClearInventorySlot` then
// `DetachMeshRecordFromPerso(.., 1)`, as `SpawnScenarioObject`). `ResetCombatSceneState` always follows: projectiles freed
// (`FreeSceneObjectNodes(0)`), player model visible again, its graph back at its start table (`FindStartTable`),
// `ClearCombatTarget`, collision probe factor back to 1.0 (`resetCollideScale`), `DispatchObjectTick` (`HandleObjectTickEvent`: the
// end functions of open screens; it frees the shoot screen), enemies no longer updated (`INT_004e9778` = 1, read by
// `DispatchPersoUpdate`) and `ApplyInputBindings(0)`.
Status Shooter::resetInventory() {
  ORIG_ADDR(0x004050e0);  // ResetTagInventory
  ORIG_ADDR(0x00422950);  // ResetCombatSceneState
  Perso* player = persos_.player();
  if (player == nullptr) return Error{"ResetTagInventory: no player"};
  if (SceneObjects::valid(player->objectRecord)) {
    objects_.freeSlot(player->objectRecord);
    objects_.detach(*player, 1);
  }
  for (Projectile& pr : projectiles_) pr.used = false;
  persos_.setModelHiddenUnlessPinned(persos_.activeSceneIndex, false);
  if (player->control && player->ctl) player->control->startTable(player->ctl->firstTable());
  clearCombatTarget();
  resetCollideScale();
  updater_.host().dispatchObjectTick();
  aiPaused_ = true;
  updater_.host().applyInputBindings(0);
  return std::nullopt;
}

// `RestoreTagSpawnCamera` redoes the Shooting entry of `InitializeTagSpawnScene` without touching the combat array or effects:
// state Shooting, player aim mask, shooting camera without transition (player model hidden from rendering), table 200, free-walk
// controller, weapon (`SpawnScenarioObject`), `ApplyInputBindings(2)`, enemies unfrozen.
// Deviation: without a combat array the original dereferences 0; here it is an error.
Status Shooter::resetSpawn() {
  ORIG_ADDR(0x00405130);  // ResetTagSpawn
  Perso* player = persos_.player();
  if (player == nullptr) return Error{"ResetTagSpawn: no player"};
  spawnFound_ = !SceneObjects::valid(player->objectRecord);
  objectFound_ = false;
  return restoreSpawnCamera();
}

Status Shooter::restoreSpawnCamera() {
  ORIG_ADDR(0x004229c0);  // RestoreTagSpawnCamera
  Perso* player = persos_.player();
  if (player == nullptr || !allocated_) return Error{"RestoreTagSpawnCamera: no player or no combat array"};
  const int slot = persos_.activeSceneIndex;
  CombatSlot& mine = combat_[static_cast<size_t>(slot)];
  player->state = PersoState::Shooting;
  mine.scaleTable = 1;  // `DAT_004c3798`: the player's aim mask
  if (player->anim) player->anim->setAimMask(kAimMaskFor(mine));
  openShootScreen(slot);
  if (auto e = enterShootingCamera(*player, slot, 0.0f)) return e;
  startPlayerController(*player, slot, mine);
  resetCollideScale();
  updater_.host().applyInputBindings(2);
  if (player->control) player->control->resetControlSlot();  // `ApplyInputBindings(2)`: `ResetPersoControlSlot`
  aiPaused_ = false;
  return std::nullopt;
}

// The operand is a character id; its slot comes from the spawns of the context's area (`ResolvePersoSlotById`).
Result<vm::TagWorldResult> Shooter::triggerCharacterAction(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00403fb0);  // TriggerTagCharacterAction
  const int16_t persoId = static_cast<int16_t>(call.args[0]);
  const uint32_t areaId = slots_.slot(call.ctx.sceneSlot).areaId;
  const auto slot = slots_.resolvePersoSlot(persoId, areaId);
  if (!slot.ok()) return omikron::fail("TriggerTagCharacterAction: " + slot.error());
  if (slot.value() >= 0) startCharacterShooting(slot.value());
  return vm::TagWorldResult{};
}

// The three operands are the character id, the action and the parameter (a signed word).
Result<vm::TagWorldResult> Shooter::combatTag(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00404090);  // HandleCharactersCombatTag
  const int16_t persoId = static_cast<int16_t>(call.args[0]);
  const int action = static_cast<int16_t>(call.args[1]);
  const int param = static_cast<int16_t>(call.args[2]);
  const uint32_t areaId = slots_.slot(call.ctx.sceneSlot).areaId;
  const auto slot = slots_.resolvePersoSlot(persoId, areaId);
  if (!slot.ok()) return omikron::fail("HandleCharactersCombatTag: " + slot.error());
  if (slot.value() != -1) combatAction(slot.value(), action, param);
  return vm::TagWorldResult{};
}

// Shared entry into shooting mode: the player model is hidden from rendering (`HideObjectSubtreeUnlessPinned`: bit 0x2 of its
// nodes, except the pinned hand and weapon), the camera goes to mode 4 around it (`transition` frames), the move graph plays
// table 200.
Status Shooter::enterShootingCamera(Perso& p, int slot, float transition) {
  persos_.setModelHiddenUnlessPinned(slot, true);
  CameraModeRequest& d = updater_.globals.cameraDescriptor;
  d.persoIndex = slot;
  d.persoIndex2 = slot;
  d.transitionDuration = transition;
  d.easing = 1;
  d.field10 = -1;
  d.mode = 4;
  updater_.host().setCameraMode(d);
  if (!configureBankMove(p, 200)) return Error{"Shooter: player move graph has no table 200"};
  return std::nullopt;
}

// `GetPersoControlClipLength(controlSlot, FindTableStartMove(table))`: length in frames of the first animation of move graph
// table `table` (0 without table or animation).
float Shooter::tableStartLength(const Perso& p, uint32_t table) const {
  if (!p.ctl || !p.anim) return 0.0f;
  const formats::CtlTable* t = p.ctl->findTable(table);
  if (t == nullptr) return 0.0f;
  const formats::CtlRef start = p.ctl->startMove(static_cast<int>(t - p.ctl->tables.data()));
  if (!start.valid()) return 0.0f;
  const formats::CtlMove& move = p.ctl->move(start);
  return move.bank >= 0 ? static_cast<float>(p.anim->animationLength(p.ctl->banks[static_cast<size_t>(move.bank)])) : 0.0f;
}

// Shared tail of entering state Shooting (`InitializeTagSpawnScene` and the resume in `UpdatePersoObject` after combat):
// `InitializePlayerController` with the length of table 200's first animation, mouse look, and, if the player has a left hand,
// the weapon (`SpawnScenarioObject`, `AttachObjectRecordToPersoRef`, `ResolvePersoAnimBank`).
void Shooter::startPlayerController(Perso& player, int slot, CombatSlot& mine) {
  PlayerController::InitStats stats;
  const auto get = [&](int which, int arg) {
    const auto v = characters_.getCharacterStat(slot, which, arg);
    return v.ok() ? v.value() : 0;
  };
  stats.speedStat = get(kStatSpeed, 0);
  stats.jumpStat = get(kStatMotion, 3);
  stats.yawStat = get(kStatMotion, 1);
  stats.classStat = get(kStatClass, 0);
  const formats::Vec3 offset = updater_.host().cameraOffset();
  stats.cameraOffset = {offset[0], offset[1], offset[2]};
  const float cycle = tableStartLength(player, 200);
  updater_.controller.initialize(player, cycle, stats);
  if (player.control) player.control->setMouseLook(true);
  if (player.parts[PartMaing] >= 0) {
    const int record = spawnScenarioObject(player);
    if (record != -1) {
      objects_.attach(player, record);
      resolveAnimBank(player, mine, slot);
      if (weaponChanged) weaponChanged();  // `DAT_0090e104 = 1`
    }
  }
}

// Shared by `InitializeTagSpawnScene` and `RestoreTagSpawnCamera`: player stat 7; if 5 `LoadI2DBitmap(0x21)`, else
// `LoadI2DBitmap(0x22)` then `InitializeHudGauges`.
void Shooter::openShootScreen(int slot) {
  const auto kind = characters_.getCharacterStat(slot, 7);
  const int id = kind.ok() && kind.value() == 5 ? 0x21 : 0x22;
  if (shootScreen)
    shootScreen(id);
  else
    note("LoadI2DBitmap");
}

// Not ported: see the class. The combat array is allocated and zeroed, the player's stats loaded, its state becomes Shooting
// (camera category 1); the camera goes to mode 4 without transition, the player plays table 200 and its free-walk controller is
// initialized with the length of that table's first animation (the step phase).
Status Shooter::initializeSpawnScene() {
  ORIG_ADDR(0x004222d0);  // InitializeTagSpawnScene
  Perso* player = persos_.player();
  if (player == nullptr) return Error{"Shooter: no player"};
  const int slot = persos_.activeSceneIndex;
  allocated_ = true;
  combat_.fill(CombatSlot{});
  currentSlot_ = 0;
  loadCombatStats(slot);
  CombatSlot& mine = combat_[static_cast<size_t>(slot)];
  mine.layer = -1;
  mine.flags |= 2;
  mine.scaleTable = 1;  // `DAT_004c3798`: the player's aim mask
  if (player->anim) player->anim->setAimMask(kAimMaskFor(mine));  // `CommitAnimationFrame` 7th argument (slot +0x54): aimed nodes take the angles
  player->state = PersoState::Shooting;
  player->cameraCategory = 1;
  // `LoadScptDataScene(shoot2.scx)`: done with the effect bank by `loadGlobalEffects` (the session) below.
  if (fx != nullptr) fx->unloadGlobal();
  effects_.clear();  // `ReleaseEffectFile`, `ParseEffectFile(SCPTDATA\\shoot2.sfx)`: no descriptor if missing or bad magic
  if (readFile) {
    const auto bytes = readFile("SCPTDATA\\shoot2.sfx");
    if (bytes.ok()) {
      auto parsed = formats::parseEffectFile(bytes.value());
      if (parsed.ok()) {
        effects_ = std::move(parsed.value().descriptors);
        if (loadGlobalEffects) loadGlobalEffects(bytes.value());
      } else {
        fail("Shooter: shoot2.sfx: " + parsed.error());
      }
    } else {
      fail("Shooter: shoot2.sfx: " + bytes.error());
    }
  }
  openShootScreen(slot);
  if (auto e = enterShootingCamera(*player, slot, 0.0f)) return e;
  startPlayerController(*player, slot, mine);
  resetCollideScale();
  updater_.host().applyInputBindings(2);
  if (player->control) player->control->resetControlSlot();  // `ApplyInputBindings(2)`: `ResetPersoControlSlot`
  updatePersoObject(*player, slot);
  return std::nullopt;
}

// `ExecuteScenarOpcode` (0x4067d0), command `SpawnScenarioObject`. Until something was created the weapon is the search index's;
// afterwards the search moves to the next inventory weapon (indices 5 to 14; an ammo weapon, 5 to 9, is kept only if the
// character has ammo). A held object is given back (slot freed, object detached). The model (`MESHES\OBJETS\<name>.3DO`) is loaded
// into the character's node pool; returns the record (-1: no weapon).
int Shooter::spawnScenarioObject(Perso& p) {
  const int slot = persos_.indexOf(p);
  int record = SceneObjects::valid(p.objectRecord) ? p.objectRecord : -1;
  const int start = searchIndex_;
  const auto idAt = [&](int index) { return index == -1 || !scenarioObjects.idAt ? -1 : scenarioObjects.idAt(index); };
  int id = idAt(start);
  bool search = true;
  if (objectFound_) {
    ++searchIndex_;
    if (searchIndex_ != start) {
      do {
        if (searchIndex_ == 0xf) searchIndex_ = 5;
        id = idAt(searchIndex_);
        const int inList = scenarioObjects.inventoryIndex ? scenarioObjects.inventoryIndex(id) : -1;
        if (inList != -1 && (searchIndex_ > 9 || stat(slot, 0x23, searchIndex_ - 5) > 0)) {
          spawnFound_ = true;
          break;
        }
        ++searchIndex_;
      } while (searchIndex_ != start);
      if (searchIndex_ != start) search = false;
    }
    if (search) {
      spawnFound_ = false;
      record = -1;
    }
  }
  int result = -1;
  if (spawnFound_) {
    if (record != -1) {
      objects_.freeSlot(record);
      objects_.detach(p, 1);
    }
    if (scenarioObjects.name) result = objects_.spawn(id, scenarioObjects.name(id) + ".3DO", p.homeEntry);
  }
  objectFound_ = true;
  return result;
}

// Command `SpawnScenarioObject` (next inventory weapon), then, if it returns a record, `AttachObjectRecordToPersoRef` and
// `ResolvePersoAnimBank` on the character's combat slot. For the player, `DAT_0090e104` = 1: the shoot screen weapon model
// reloads (`ReloadSceneObjectForUi`).
void Shooter::spawnAttachedObject(Perso& p) {
  ORIG_ADDR(0x0046b740);  // SpawnAttachedScenarioObject
  const int slot = persos_.indexOf(p);
  const int record = spawnScenarioObject(p);
  if (record == -1) return;
  objects_.attach(p, record);
  if (slot >= 0 && slot < PersoSystem::kCount) resolveAnimBank(p, combat_[static_cast<size_t>(slot)], slot);
  if (&p == persos_.player() && weaponChanged) weaponChanged();  // `DAT_0090e104 = 1` (player only)
}

// The profile is the held weapon's: stat 3 of the object record (`QueryInventoryRecord` 3: word +2 of its `IAM\OBJECT` record) is
// the id looked up in the player's or the others' table. Object name test: `_strupr` of the name, 11th character from the end
// "B": -2. No held object: nothing.
const WeaponProfile* Shooter::resolveAnimBank(Perso& p, CombatSlot& c, int) {
  ORIG_ADDR(0x00421fb0);  // ResolvePersoAnimBank
  if (!allocated_) return nullptr;
  if (p.objectRecord < 0) return nullptr;
  c.weapon = nullptr;
  const int16_t objectId = slots_.objectSlotIds[static_cast<size_t>(p.objectRecord)];
  // The original reads the type from `IAM\OBJECT`, not from the loaded areas' objects: the player's weapon is often in no area.
  int32_t weapon = 0;
  std::string model;
  if (scenarioObjects.type) {
    const std::optional<int32_t> type = scenarioObjects.type(objectId);
    if (!type) {
      fail("Shooter: weapon object " + std::to_string(objectId) + " missing from IAM\\OBJECT");
      return nullptr;
    }
    weapon = *type;
    if (scenarioObjects.name) model = scenarioObjects.name(objectId);
  } else {
    const formats::SceneObjectDef* def = objects_.definition(objectId);
    if (def == nullptr) {
      fail("Shooter: weapon object " + std::to_string(objectId) + " has no definition");
      return nullptr;
    }
    weapon = def->type;
    model = def->name;
  }
  if (weapon == 1) {
    std::string name = "MESHES\\OBJETS\\" + model + ".3DO";
    for (char& ch : name) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    if (name.size() >= 11 && name[name.size() - 11] == 'B') weapon = -2;
  }
  const bool isPlayer = &p == persos_.player();
  const WeaponProfile* table = isPlayer ? kPlayerWeapons : kEnemyWeapons;
  for (int i = 0; i < 7; ++i) {
    if (table[i].weapon == weapon) {
      c.weapon = &table[i];
      break;
    }
  }
  // Displayed ammo (`g_nHudAmmoCount`): without a profile (table end, id -1) -1 for any character; for the player, stat 0x23 at
  // the profile index (word +0x10 minus one), or -1 if the weapon has no ammo.
  if (c.weapon == nullptr) {
    if (hudAmmo) hudAmmo(-1);
    return nullptr;
  }
  if (isPlayer && hudAmmo) {
    const int slot = persos_.indexOf(p);
    hudAmmo(c.weapon->ammoStat != 0 ? stat(slot, 0x23, c.weapon->ammoStat - 1) : -1);
  }
  return c.weapon;
}

// Ordinary class only; class 10: `initializeBehaviourSlot` (shooter_behaviour.cpp); class 0xD: `initializeShootAction`
// (shooter_astaroth.cpp). The ordinary class plays an idle animation (type 0xB).
void Shooter::initializeCombatSlot(int slot, Perso& p, int mode) {
  ORIG_ADDR(0x0047dfd0);  // InitializeCombatSlot
  CombatSlot& c = combat_[static_cast<size_t>(slot)];
  if (mode == 10) {
    initializeBehaviourSlot(slot, p);
    return;
  }
  if (mode == 0xd) {
    initializeShootAction(slot, p);
    return;
  }
  c.animation = randomEntry(c.bank, 0xB);
  if (c.animation != nullptr) setMoveAnimation(p, c, c.animation, 0);
}

// A character that is not Idle does not start. The slot picks its routine from the class (stat 7), the character goes to state
// Shooting, gets a map layer (around it if not on a free tile), occupies its tile (0x80), its model height and combat stats are
// loaded, and the target is the player.
bool Shooter::startCharacterShooting(int slotIndex) {
  ORIG_ADDR(0x00422c10);  // StartTagCharacterShooting
  Perso& p = persos_.at(slotIndex);
  if (!allocated_) return false;
  if (p.state != PersoState::Idle) return false;
  const auto cls = characters_.getCharacterStat(slotIndex, kStatClass);
  if (!cls.ok()) {
    fail("StartTagCharacterShooting: " + cls.error());
    return false;
  }
  const int mode = cls.value();
  CombatSlot& c = combat_[static_cast<size_t>(slotIndex)];
  if (p.anim) p.anim->setOrientation(p.rootMatrix());  // root node points to the character matrix (from the end of the previous frame)
  c.bank = passers_.bankClass(mode);
  if (c.bank == nullptr) return false;
  c.behaviour = mode == 7 ? 0x47fba0 : mode == 10 ? 0x47f6f0 : mode == 0xd ? 0x4800c0 : 0x424de0;
  p.state = PersoState::Shooting;
  p.cameraCategory = 1;
  if (p.needsUpdate == 2) {
    p.needsUpdate = 0;
    p.yaw = p.aimAngle;
  }
  if ((c.flags & 0x40) == 0) {
    Vec4 pos = position(slotIndex);
    if (!assignPersoMapLayer(slotIndex, pos, mode, -1)) {
      float at[4] = {pos[0], pos[1], pos[2], pos[3]};
      bool placed = false;
      if (nav_.findWalkableNearPoint(c.layer, at)) {
        pos = {at[0], at[1], at[2], at[3]};
        placed = assignPersoMapLayer(slotIndex, pos, mode, -1);
      }
      if (!placed) {
        if (!assignPersoMapLayer(slotIndex, pos, mode, c.layer)) return false;
      } else {
        p.position[0] = pos[0];
        p.position[2] = pos[2];
        persos_.setNodePosition(slotIndex, {pos[0], pos[1], pos[2]});
      }
      pos = position(slotIndex);
    }
    c.mode = mode;
    c.scaleTable = mode == 0xd ? 2 : 1;
    if (p.anim) p.anim->setAimMask(mode == 0xd ? std::span<const int32_t>(kAimMaskClass13) : std::span<const int32_t>(kAimMaskNormal));
    if (c.state != 2 && c.layer != -1) {
      const int type = nav_.tileType(c.layer, c.tile[0], c.tile[1]);
      c.flags = nav_.enterDoorCell(c.layer, type, c.flags);
      if (type == 1) {
        c.tilePosition[0] = p.position[0];
        c.tilePosition[1] = p.position[2];
      }
      c.tileType = static_cast<int8_t>(type);
      nav_.setTileType(c.layer, c.tile[0], c.tile[1], 0x80);
    }
    float height = 0.0f;
    for (const formats::TouchSphere& s : p.model->touchSpheres) {
      const float top = static_cast<float>(static_cast<double>(s.radius) + s.y);
      if (height < top) height = top;
    }
    c.height = height;
    if (c.layer != -1) c.floorY = static_cast<float>(static_cast<double>(nav_.layer(c.layer).origin[3]) - height);
    loadCombatStats(slotIndex);
    c.target = persos_.activeSceneIndex;
    c.timer = 0;
    persos_.setNodePosition(slotIndex, {pos[0], c.floorY, pos[2]});
    c.previous[0] = pos[0];
    c.previous[1] = pos[2];
    c.state = 0;
    int found = 0;
    for (const formats::AniAnimation& a : c.bank->animations) {
      if (a.kind == 0xC) {
        c.fire[static_cast<size_t>(found)] = static_cast<int32_t>(a.id);
        if (++found == 4) break;
      }
    }
    initializeCombatSlot(slotIndex, p, mode);
  }
  resolveAnimBank(p, c, slotIndex);
  p.position[1] = persos_.nodePosition(slotIndex)[1];
  return true;
}

// The layer (byte +0xBC) is written even when -1; class 10 forces layer 1; a character crossing (state 2) or on a blocked tile has
// no tile. Otherwise the tile (16-bit column, row) is stored.
int Shooter::assignPersoMapLayer(int slot, const Vec4& pos, int mode, int exclude) {
  ORIG_ADDR(0x00420ab0);  // AssignPersoMapLayer
  CombatSlot& c = combat_[static_cast<size_t>(slot)];
  const int layer = mode == 10 ? 1 : nav_.findLayerAtPoint(pos[0], pos[1], pos[2], exclude);
  c.layer = static_cast<int8_t>(layer);
  if (layer == -1) return 0;
  const uint32_t index = static_cast<uint32_t>(nav_.worldPointToTileIndex(layer, pos[0], pos[2]));
  if (c.state == 2) return 0;
  if (nav_.isTileBlocked(layer, static_cast<int>(index & 0xFF), static_cast<int>(static_cast<int32_t>(index) >> 16)) != 0) return 0;
  c.tile[1] = static_cast<int32_t>(index) >> 16;
  c.tile[0] = static_cast<int32_t>(index & 0xFFFF);
  return 1;
}

// A character walking a path (bit 8) stores the action (bit 0x8000000) for the end of the animation. Cases 0, 2 to 4 and 9 play
// their animation with the class "aim" flag (bit 0 of its flags), the others without.
bool Shooter::combatAction(int slot, int action, int param) {
  ORIG_ADDR(0x00423170);  // PersoCombatAction
  Perso& p = persos_.at(slot);
  if (!allocated_) {
    fail("PersoCombatAction: no combat array");
    return false;
  }
  if (p.state != PersoState::Shooting) {
    fail("error : perso is not in shoot mode");
    return false;
  }
  CombatSlot& c = combat_[static_cast<size_t>(slot)];
  if (p.anim) p.anim->setOrientation(p.rootMatrix());
  if (c.flags & 8) {
    c.pendingAction = action;
    c.flags |= 0x8000000;
    c.pendingParam = param;
    return true;
  }
  if (c.nState == 1) NavMap::clearPointBusy(c.point);
  const formats::AniClass* bank = c.bank;
  const bool aimMode = bank != nullptr && (bank->flags & 1) != 0;
  int act = action;
  int effective;
  if (param == 0) {
    c.lastAction = -1;
    effective = action;
  } else {
    c.field80 = param;
    c.lastAction = action;
    effective = param;
    if (0 < param) act = 1;
  }
  if (static_cast<uint32_t>(effective) == 0xFFFFFFFFu) act = 0;
  const uint32_t before = c.flags;
  c.flags &= 0xffdfffff;
  const formats::AniAnimation* entry = nullptr;
  const auto idle = [&]() -> bool {  // cases 0 and 5: idle, armed one time in two (types 0x19 / 0xB)
    if (--c.counter < 1) {
      const int r = random.rand(act == 0 ? 0x423300u : 0x423792u);
      if ((r & 1) == 0) {
        entry = randomEntry(bank, 0x19);
        c.flags |= 0x600000;
      } else {
        entry = randomEntry(bank, 0xB);
        c.flags &= 0xff9fffff;
      }
      c.counter = 10;
    } else if ((before & 0x19) == 0) {
      entry = randomEntry(bank, 0xB);
      c.flags &= 0xff9fffff;
    } else {
      entry = randomEntry(bank, 0x19);
      c.flags |= 0x600000;
    }
    if (entry == nullptr) {
      entry = randomEntry(bank, 0xB);
      c.flags &= 0xff9fffff;
      if (entry == nullptr) return false;
    }
    return true;
  };
  const auto runOrWalk = [&]() {
    entry = randomEntry(bank, 10);
    if (entry == nullptr) entry = randomEntry(bank, 9);
    return entry != nullptr;
  };
  bool applyAim = false;
  switch (act) {
    case 0:
      if (!idle()) {
        fail("PersoCombatAction: idle animation not found");
        return false;
      }
      c.nState = 0;
      c.state = 3;
      c.flags &= 0xffffffdd;
      applyAim = aimMode;
      break;
    case 1: {
      entry = randomEntry(bank, 9);
      if (entry == nullptr) {
        fail("PersoCombatAction: walk animation not found");
        return false;
      }
      c.nState = 1;
      c.state = 4;
      c.flags &= 0xfffffffd;
      c.point = nav_.findPointEntry(c.layer, c.tile[0], c.tile[1], param & 0xFF);
      c.cursor = 0;
      float out[2] = {0, 0};
      nav_.pointNodeWorldPosition(c.point, c.layer, 0, out);
      c.destination[0] = out[0];
      c.destination[1] = out[1];
      setMoveAnimation(p, c, entry, 0);
      return true;
    }
    case 2:
    case 3: {
      if (!runOrWalk()) {
        fail("PersoCombatAction: run animation not found");
        return false;
      }
      c.state = 6;
      c.flags = (c.flags & 0xfffffffd) | 0x20;
      c.nState = act;
      setMoveAnimation(p, c, entry, aimMode ? 1 : 0);
      c.timer1 = static_cast<float>(stat(slot, 0x1f) * 0x1e);
      return true;
    }
    case 4: {
      if (!runOrWalk()) {
        fail("PersoCombatAction: retreat animation not found");
        return false;
      }
      const int duration = stat(slot, 0x17);
      c.flags &= 0xfffffffd;
      c.nState = 4;
      c.state = 7;
      c.field68 = 0;
      c.timer1 = static_cast<float>(static_cast<double>(duration) * 30.0);
      setMoveAnimation(p, c, entry, aimMode ? 1 : 0);
      return true;
    }
    case 5:
      if (!idle()) {
        fail("PersoCombatAction: idle animation (5) not found");
        return false;
      }
      c.nState = 5;
      c.state = 3;
      c.flags |= 2;
      break;
    case 6:
      if (!runOrWalk()) {
        fail("PersoCombatAction: animation (6) not found");
        return false;
      }
      c.nState = 6;
      c.flags |= 2;
      break;
    case 7:
      if (!runOrWalk()) {
        fail("PersoCombatAction: animation (7) not found");
        return false;
      }
      c.state = 0xe;
      c.nState = 7;
      c.flags &= 0xfffffffd;
      break;
    case 8:
      entry = randomEntry(bank, 0xB);
      if (entry == nullptr) {
        fail("PersoCombatAction: animation (8) not found");
        return false;
      }
      c.state = 0xf;
      c.nState = 8;
      c.flags = (c.flags & 0xfffffffd) | 0x2000;
      break;
    case 9: {
      if (!runOrWalk()) {
        fail("PersoCombatAction: animation (9) not found");
        return false;
      }
      const int duration = stat(slot, 0x19);
      c.nState = 9;
      c.flags &= 0xfffffffd;
      c.timer1 = static_cast<float>(static_cast<double>(duration) * 30.0);
      p.yaw = static_cast<float>(static_cast<double>(p.yaw) - -180.0);
      c.state = 7;
      c.field68 = 0;
      setMoveAnimation(p, c, entry, aimMode ? 1 : 0);
      return true;
    }
    case 10:
      entry = randomEntry(bank, 0x19);
      if (entry == nullptr) {
        fail("PersoCombatAction: animation (10) not found");
        return false;
      }
      c.state = 0xf;
      c.nState = 8;
      c.flags = (c.flags & 0xfffffffd) | 0x202000;
      break;
    default:
      return false;
  }
  setMoveAnimation(p, c, entry, applyAim ? 1 : 0);
  return true;
}

// A character other than the player: `DispatchPersoUpdate`, then its collision entry follows its position. A player with
// `bNeedsUpdate` set (back from a cutscene) puts the camera back in mode 4 (8 transition frames) and restarts table 200; then the
// free-walk controller, `UpdatePersoObject` and `FollowCharacterPath`.
void Shooter::updatePlayer(Perso& p) {
  ORIG_ADDR(0x00466840);  // UpdatePlayerCharacter
  const int slot = persos_.indexOf(p);
  if (&p != persos_.player()) {
    dispatchPersoUpdate(p);
    persos_.collisions.setPosition(p.collisionEntryId, p.position);
    return;
  }
  if (p.needsUpdate != 0) {
    if (auto e = enterShootingCamera(p, slot, 8.0f)) errors_.push_back(e->message);
    p.needsUpdate = 0;
  }
  updater_.controller.update(p, updater_.globals.dt, playerHost_);
  updatePersoObject(p, slot);
  updater_.followCharacterPath(p);
}

// Each frame: the player's layer and tile (around it if on a blocked tile), the path field built by `InitializePathField` /
// `PropagatePathField` that enemies descend (`PickWalkDirection`), its tile occupancy (0x80), doors, then its tile goes back to
// its previous type.
void Shooter::updatePersoObject(Perso& p, int slot) {
  ORIG_ADDR(0x00427ac0);  // UpdatePersoObject
  if (!allocated_) return;
  CombatSlot& c = combat_[static_cast<size_t>(slot)];
  if (p.state == PersoState::CombatComplete) {
    // A downed player waits for its animation to end (`_DAT_004e975c`), then is Shooting again: scene zone 1, health reread from
    // stat 1, shooting camera without transition, table 200, free-walk controller, weapon and collision probe factor at 1.0
    // (`resetCollideScale`).
    if (0.0f < deathTimer_) {
      deathTimer_ = static_cast<float>(static_cast<double>(deathTimer_) - dt());
      return;
    }
    p.state = PersoState::Shooting;
    addZoneToScene(1, slot);
    c.health = stat(slot, kStatHealth);
    if (auto e = enterShootingCamera(p, slot, 0.0f)) errors_.push_back(e->message);
    startPlayerController(p, slot, c);
    resetCollideScale();
    return;
  }
  Vec4 pos = position(slot);
  const int previousLayer = c.layer;
  const int assigned = assignPersoMapLayer(slot, pos, 0, -1);
  c.flags &= 0xffffefff;
  const int layer = c.layer;
  int px = 0, pz = 0;
  if (layer != -1) {
    if (assigned == 0) {
      float at[4] = {pos[0], pos[1], pos[2], pos[3]};
      nav_.findWalkableNearPoint(layer, at);
      const formats::MptLayer& l = nav_.layer(layer);
      px = static_cast<int>((static_cast<double>(at[0]) - l.origin[0]) / nav_.cellSize());
      pz = static_cast<int>((static_cast<double>(at[2]) - l.origin[4]) / nav_.cellSize());
    } else {
      px = c.tile[0];
      pz = c.tile[1];
    }
    if (previousLayer != layer || nav_.mapReloadFlag()) {
      nav_.initializePathField(layer, px, pz);
      nav_.clearMapReloadFlag();
    }
    if (nav_.propagatePathField()) nav_.initializePathField(layer, px, pz);
  }
  if (c.state != 2 && c.layer != -1) {
    const int type = nav_.tileType(c.layer, c.tile[0], c.tile[1]);
    c.flags = nav_.enterDoorCell(c.layer, type, c.flags);
    if (type == 1) {
      c.tilePosition[0] = p.position[0];
      c.tilePosition[1] = p.position[2];
    }
    c.tileType = static_cast<int8_t>(type);
    nav_.setTileType(c.layer, c.tile[0], c.tile[1], 0x80);
  }
  nav_.updateDoorCellTriggers();
  if (0 < c.health && (c.state != 2 || c.health < 0) && c.layer != -1) {
    nav_.leaveDoorCell(c.layer, c.tileType);
    nav_.setTileType(c.layer, c.tile[0], c.tile[1], c.tileType);
  }
}

}  // namespace omikron::game
