#include "game/tag_characters.h"

#include <algorithm>
#include <cstring>
#include <string>

#include "core/orig_addr.h"
#include "formats/ctl.h"
#include "game/character_physics.h"
#include "game/scene_objects.h"

namespace omikron::game {

namespace {

constexpr int kStatHealth = 1;
constexpr int kStatMoney = 4;
constexpr int kStatExperience = 5;

struct ScalarStat {
  int stat;
  size_t offset;
  enum Kind { S16, U16, S32 } kind;
};

// `GetCharacterStat` stats that return a value; the others are handled in the function.
constexpr ScalarStat kScalarStats[] = {
    {1, 0xAA, ScalarStat::S16},  {2, 0x9C, ScalarStat::S16},  {3, 0x9E, ScalarStat::S16},  {4, 0xAC, ScalarStat::U16},  {5, 0xAE, ScalarStat::S16},  {7, 0xB0, ScalarStat::S32},
    {8, 0x9A, ScalarStat::S16},  {0x10, 0xA0, ScalarStat::S16}, {0x11, 0xA2, ScalarStat::S16}, {0x12, 0xA4, ScalarStat::S16}, {0x13, 0xA6, ScalarStat::S16}, {0x14, 0xA8, ScalarStat::S16},
    {0x17, 0xC8, ScalarStat::S16}, {0x18, 0xC6, ScalarStat::S16}, {0x19, 0xC0, ScalarStat::S16}, {0x1A, 0xB4, ScalarStat::S16}, {0x1B, 0xBA, ScalarStat::S16}, {0x1C, 0xB8, ScalarStat::S16},
    {0x1D, 0xB6, ScalarStat::S16}, {0x1E, 0xBC, ScalarStat::S16}, {0x1F, 0xBE, ScalarStat::S16}, {0x20, 0xC4, ScalarStat::S16}, {0x21, 0xC2, ScalarStat::S16}, {0x25, 0xFA, ScalarStat::S16},
};

int16_t s16(std::span<const uint8_t> record, size_t offset) {
  int16_t v = 0;
  std::memcpy(&v, record.data() + offset, 2);
  return v;
}
void putS16(std::span<uint8_t> record, size_t offset, int16_t v) { std::memcpy(record.data() + offset, &v, 2); }

}  // namespace

bool TagCharacters::handles(uint16_t opcode) const {
  switch (opcode) {
    case 0x2E: case 0x38: case 0x3B: case 0x3C: case 0x36: case 0x42: case 0x43: case 0x44: case 0x45: case 0x49: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F: case 0x56: case 0x5A: case 0x5B: case 0x5D: case 0x62: case 0x68: case 0x69: case 0x7F: case 0x81: case 0x82: case 0x8A: case 0x8B:
      return true;
    default:
      return false;
  }
}

// In the handlers, tag -1 means the player (active index).
Result<vm::TagWorldResult> TagCharacters::opcode(const vm::TagWorldCall& call) {
  switch (call.opcode) {
    case 0x2E: return swapCameraObject(call);
    case 0x38: return swapActiveCharacter(call);
    case 0x3B: return bindSceneObject(call);
    case 0x3C: return placeSceneObject(call);
    case 0x42: return selectObject(call);
    case 0x43: return activateObject(call);
    case 0x44: return clearActiveObject(call);
    case 0x36:
      if (persos_.activeSceneIndex >= 0) initCameraForPerso(persos_.activeSceneIndex);  // `InitCameraForPerso(GetActiveSceneIndex())`
      return vm::TagWorldResult{};
    case 0x45: return detachCharacterItem(call);
    case 0x49: return gotoSceneAddress(call);
    case 0x4B: return readSelectedObjectId(call);
    case 0x4C: return linkSceneChild(call, true);
    case 0x4D: return linkSceneChild(call, false);
    case 0x4E: return placeCharacter(call);
    case 0x4F: return removeCharacter(call);
    case 0x56: return readStat(call);
    case 0x5A: return replaceSceneObject(call);
    case 0x5B: return readActiveCharacterId(call);
    case 0x62: return positionObjectAtCharacter(call);
    case 0x8A:
    case 0x8B: return setLookAt(call);
    case 0x7F: return resetPlayerMovement(call);
    case 0x81:
    case 0x82:
      updater_.globals.fallReaction = call.opcode == 0x81;  // `SetCharacterFallReactionFlag(1)`: landing no longer triggers a reaction
      return vm::TagWorldResult{};
    case 0x5D: return assignStat(call);
    case 0x68:
    case 0x69:
      if (auto e = setPersoSlotVisible(call.opcode == 0x68)) return *e;
      return vm::TagWorldResult{};
    default:
      return fail("TagCharacters: unknown opcode");
  }
}

// `GetPersoIdBySlot` (0x40aee0).
int16_t TagCharacters::idBySlot(int slot) const {
  if (slot < 0 || slot >= PersoSystem::kCount) return -1;
  return slots_.persoSlotIds[static_cast<size_t>(slot)];
}

// `ShowActivePerso` (0x4050a0) / `HideActivePerso` (0x4050c0). Both bits DISABLE the entries despite the names (see
// `CharacterControl::setHiddenArgument`). `SetPersoSlotVisible(-1, ...)` does nothing; `SetPersoVisibility(perso, v)` is
// `SetPersoControlRenderEnabled(slot, v)` then `SetPersoControlHidden(slot, v == 0)`.
// Deviation: without a control slot (-1) the original writes outside its table; error here.
Status TagCharacters::setPersoSlotVisible(bool visible) {
  ORIG_ADDR(0x0041bd10);  // SetPersoSlotVisible
  ORIG_ADDR(0x00468da0);  // SetPersoVisibility
  const int slot = persos_.activeSceneIndex;
  if (slot == -1) return std::nullopt;
  Perso& p = persos_.at(slot);
  if (!p.control) return fail("SetPersoVisibility: player " + std::to_string(slot) + " has no control slot");
  p.control->setRenderEnabled(visible);
  p.control->setHiddenArgument(!visible);
  return std::nullopt;
}

// The operand is the address (shortkey): `PlaceCharacterAtPosition(player, key)` then `MoveCharacterWithCollision` (floor
// height and capsule levels).
// Deviation: for an unknown address the original reads address 0; error here.
Result<vm::TagWorldResult> TagCharacters::gotoSceneAddress(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00403c30);  // GotoTagSceneAddress
  const formats::SceneShortKey* key = slots_.findShortKey(call.args[0]);
  if (!key) return fail("GotoTagSceneAddress: address " + std::to_string(call.args[0]) + " not found");
  const int slot = persos_.activeSceneIndex;
  if (slot < 0) return fail("GotoTagSceneAddress: no player");
  persos_.placeAtPosition(slot, {static_cast<float>(key->position[0]), static_cast<float>(key->position[1]), static_cast<float>(key->position[2])}, static_cast<float>(key->angle));
  updater_.md.positionInterpolating = 0;
  if (updater_.physics) {
    ObjectRef hitNode;
    Vec3 normal, hit;
    updater_.physics->moveCharacterWithCollision(persos_.at(slot), hitNode, normal, hit);
  }
  return vm::TagWorldResult{};
}

// The placement is looked up by object id in the context area, then its linked scene; its runtime slot (first word, -1:
// not loaded) is the record the PLAYER (active index) then holds in the left hand. `AttachMeshRecordToPerso` rejects an
// unloaded character.
Result<vm::TagWorldResult> TagCharacters::selectObject(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x0040a910);  // HandleObjectSelectTag
  if (objects_ == nullptr) return vm::TagWorldResult{};
  const int player = persos_.activeSceneIndex;
  const uint32_t areaId = slots_.slot(call.ctx.sceneSlot).areaId;
  const formats::ScenePlacement* pl = slots_.findPlacement(areaId, call.args[0]);
  if (pl == nullptr || pl->slot == -1 || player < 0 || persos_.at(player).active == 0) return vm::TagWorldResult{};
  objects_->attach(persos_.at(player), pl->slot);
  return vm::TagWorldResult{};
}

// Like 0x42, for character `persoId` (slot in the context area). The record remembers the last object taken (+0x10E):
// the same object is not taken twice.
Result<vm::TagWorldResult> TagCharacters::activateObject(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x0040a9d0);  // HandleObjectActivateTag
  const int16_t persoId = static_cast<int16_t>(call.args[0]);
  const int32_t tag = call.args[1];
  if (objects_ == nullptr) return vm::TagWorldResult{};
  const uint32_t areaId = slots_.slot(call.ctx.sceneSlot).areaId;
  const auto slot = slots_.resolvePersoSlot(persoId, areaId);
  const formats::ScenePlacement* pl = slots_.findPlacement(areaId, tag);
  std::span<uint8_t> fiche = persos_.ficheBytes(persoId);
  if (fiche.size() < 0x110) return fail("HandleObjectActivateTag: no record for character " + std::to_string(persoId));
  if (s16(fiche, 0x10E) != static_cast<int16_t>(tag)) {
    if (pl != nullptr && pl->slot != -1 && slot.ok() && slot.value() >= 0 && slot.value() < PersoSystem::kCount && persos_.at(slot.value()).active != 0) objects_->attach(persos_.at(slot.value()), pl->slot);
    putS16(persos_.ficheBytes(persoId), 0x10E, static_cast<int16_t>(tag));
  }
  return vm::TagWorldResult{};
}

// The player drops the held object: if its placement exists with bit 1 of its 2-bit field set, the object goes back to
// its place (mode 0) and bit 2 is cleared; otherwise it is released (mode 1, ported only up to the node returning to its
// model). The player's record forgets the object (+0x10E = -1).
Result<vm::TagWorldResult> TagCharacters::clearActiveObject(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x0040aaf0);  // ClearTagActiveObject
  if (objects_ == nullptr) return vm::TagWorldResult{};
  const int player = persos_.activeSceneIndex;
  if (player < 0) return vm::TagWorldResult{};
  Perso& p = persos_.at(player);
  const int record = p.objectRecord;
  if (record == -1) return vm::TagWorldResult{};
  const uint32_t areaId = slots_.slot(call.ctx.sceneSlot).areaId;
  formats::ScenePlacement* pl = slots_.findPlacementBySlot(areaId, record);
  bool back = false;
  if (pl != nullptr) {
    const auto flag = scenario_.getTwoBitFlag(pl->flagsIndex);
    back = flag.ok() && (flag.value() & 1) != 0;
    if (back) {
      objects_->detach(p, 0);
      scenario_.setTwoBitFlag(pl->flagsIndex, static_cast<uint8_t>(flag.value() & ~2u));
      objects_->relink(record);
    }
  }
  if (!back) {
    slots_.objectSlotIds[static_cast<size_t>(record)] = -1;
    objects_->detach(p, 1);
  }
  const int16_t id = idBySlot(player);
  std::span<uint8_t> fiche = persos_.ficheBytes(id);
  if (fiche.size() >= 0x110) putS16(fiche, 0x10E, -1);
  return vm::TagWorldResult{};
}

// The operand is the scenario variable; it gets the object id (`g_wObjectSlotIdTable`, signed word) of the record the
// PLAYER holds (`Perso+0xA4` via `GetPersoObjectRecordIndex`), -1 when none or the active character is not loaded. The
// interpreter sets context flag bit 2 (`kTagFlagObjectRead`).
Result<vm::TagWorldResult> TagCharacters::readSelectedObjectId(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x0040ac90);  // ReadTagSelectedObjectId
  int record = -1;
  const int player = persos_.activeSceneIndex;
  if (player >= 0 && player < PersoSystem::kCount && persos_.at(player).active != 0) record = persos_.at(player).objectRecord;
  int32_t value = -1;
  if (record > -1 && record < 0x32) value = slots_.objectSlotIds[static_cast<size_t>(record)];
  if (!scenario_.setScenarioVariable(call.args[0], value)) return fail("ReadTagSelectedObjectId: variable " + std::to_string(call.args[0]) + " out of the state");
  return vm::TagWorldResult{};
}

// The placement is looked up as for 0x42. If bit 1 of its 2-bit field is set (the object is in place), 0x4C sets bit 2
// and links the node to the scene (`LinkSceneChildToParent`), 0x4D clears bit 2 and gives the node back to its model
// (`RelinkPersoMeshNode`). Placement not found: 0x4D does nothing.
// Deviation: errors where the original crashes (0x4C without placement reads address 0x16) or writes outside its record
// table (placement slot -1: area loaded without the object), before any effect.
Result<vm::TagWorldResult> TagCharacters::linkSceneChild(const vm::TagWorldCall& call, bool link) {
  ORIG_ADDR(0x0040acf0);  // AttachTagSceneChild
  ORIG_ADDR(0x0040add0);  // UnlinkTagSceneObject
  const char* who = link ? "AttachTagSceneChild" : "UnlinkTagSceneObject";
  const uint32_t areaId = slots_.slot(call.ctx.sceneSlot).areaId;
  const formats::ScenePlacement* pl = areaId == kNoArea ? nullptr : slots_.findPlacement(areaId, call.args[0]);
  if (pl == nullptr) {
    if (link) return fail(std::string(who) + ": object " + std::to_string(call.args[0]) + " not in the placements of area " + std::to_string(areaId));
    return vm::TagWorldResult{};
  }
  const auto flag = scenario_.getTwoBitFlag(pl->flagsIndex);
  if (!flag.ok()) return fail(std::string(who) + ": 2-bit field " + std::to_string(pl->flagsIndex) + " out of the state");
  if ((flag.value() & 1) == 0) return vm::TagWorldResult{};
  if (objects_ == nullptr) return vm::TagWorldResult{};
  if (!SceneObjects::valid(pl->slot)) return fail(std::string(who) + ": object " + std::to_string(call.args[0]) + " has no loaded record (slot " + std::to_string(pl->slot) + ")");
  if (link) {
    scenario_.setTwoBitFlag(pl->flagsIndex, static_cast<uint8_t>(flag.value() | 2));
    objects_->linkToScene(pl->slot);
  } else {
    scenario_.setTwoBitFlag(pl->flagsIndex, static_cast<uint8_t>(flag.value() & ~2u));
    objects_->relink(pl->slot);
  }
  return vm::TagWorldResult{};
}

// The operand is the scenario variable; it gets the id of the active slot's character (-1 outside the table).
Result<vm::TagWorldResult> TagCharacters::readActiveCharacterId(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00404530);  // GetTagActiveCharacterId
  if (!scenario_.setScenarioVariable(call.args[0], idBySlot(persos_.activeSceneIndex))) return fail("GetTagActiveCharacterId: variable " + std::to_string(call.args[0]) + " out of the state");
  return vm::TagWorldResult{};
}

// The operand is a character id, resolved in the context area. If it holds an object, the object goes back to its place
// (mode 0, like 0x44 for the player, via `DetachMeshRecordFromPerso`) and the record forgets the last object taken
// (+0x10E = -1, so 0x43 can take it again). A character without a slot (-1) or not loaded holds nothing.
Result<vm::TagWorldResult> TagCharacters::detachCharacterItem(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x0040ac20);  // DetachTagCharacterItem
  if (objects_ == nullptr) return vm::TagWorldResult{};
  const int16_t persoId = static_cast<int16_t>(call.args[0]);
  const uint32_t areaId = slots_.slot(call.ctx.sceneSlot).areaId;
  const auto slot = slots_.resolvePersoSlot(persoId, areaId);
  if (!slot.ok()) return fail("DetachTagCharacterItem: " + slot.error());
  if (slot.value() < 0 || slot.value() >= PersoSystem::kCount) return vm::TagWorldResult{};
  Perso& p = persos_.at(slot.value());
  if (p.active == 0 || !SceneObjects::valid(p.objectRecord)) return vm::TagWorldResult{};
  objects_->detach(p, 0);
  std::span<uint8_t> fiche = persos_.ficheBytes(persoId);
  if (fiche.size() < 0x110) return fail("DetachTagCharacterItem: no record for character " + std::to_string(persoId));
  putS16(fiche, 0x10E, -1);
  return vm::TagWorldResult{};
}

// `ResetCharacterMovementState` (0x41c140): the player is snapped to its model, position interpolation stops, then
// `MoveCharacterWithCollision` finds the floor.
Result<vm::TagWorldResult> TagCharacters::resetPlayerMovement(const vm::TagWorldCall&) {
  ORIG_ADDR(0x00405800);  // ResetTagPlayerMovement
  const int slot = persos_.activeSceneIndex;
  if (slot < 0) return fail("ResetTagPlayerMovement: no player");
  persos_.resetMovement(slot);
  updater_.md.positionInterpolating = 0;
  if (updater_.physics) {
    ObjectRef hitNode;
    Vec3 normal, hit;
    updater_.physics->moveCharacterWithCollision(persos_.at(slot), hitNode, normal, hit);
  }
  return vm::TagWorldResult{};
}

// First operand: a character id, searched in ALL slots (`LookupPersoSlotById`), not the context area. Second: the
// placement's 2-bit field (+0x16; `FindScenePlacementByFlagsIndex` does not compare the object id) in the context area.
// The object goes to the character position + `boundMax` - the object's bounding-box Y max. Orientation is unverified.
// Deviation: `SetSceneObjectTransform` reads six floats but gets three, so the angles are uninitialized stack; zero here.
// Deviation: placement or character not found makes the original dereference 0; error here.
Result<vm::TagWorldResult> TagCharacters::positionObjectAtCharacter(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00404db0);  // PositionTagObjectAtCharacter
  const int16_t persoId = static_cast<int16_t>(call.args[0]);
  int slot = -1;
  if (persoId != -1) {
    for (int i = 0; i < PersoSystem::kCount; ++i) {
      if (slots_.persoSlotIds[static_cast<size_t>(i)] == persoId) {
        slot = i;
        break;
      }
    }
  }
  if (slot < 0) return fail("PositionTagObjectAtCharacter: character " + std::to_string(persoId) + " has no slot");
  const uint32_t areaId = slots_.slot(call.ctx.sceneSlot).areaId;
  const formats::ScenePlacement* pl = slots_.findPlacementByFlags(areaId, static_cast<int16_t>(call.args[1]));
  if (pl == nullptr) return fail("PositionTagObjectAtCharacter: no placement with field " + std::to_string(call.args[1]) + " in area " + std::to_string(areaId));
  if (objects_ == nullptr) return vm::TagWorldResult{};
  if (!SceneObjects::valid(pl->slot)) return fail("PositionTagObjectAtCharacter: placement has no loaded record (slot " + std::to_string(pl->slot) + ")");
  const Perso& p = persos_.at(slot);
  const float y = static_cast<float>((static_cast<double>(p.boundMax) + p.position[1]) - objects_->boxTop(pl->slot));
  objects_->setTransform(pl->slot, {p.position[0], y, p.position[2]}, {0.0f, 0.0f, 0.0f});
  return vm::TagWorldResult{};
}

// The character (id resolved in the context area) looks at the active player (`Perso+0x190` = player index) or stops
// (-1); the resulting head motion is `game/head_aim`. The VM sets context flag 0x10.
// Deviation: without a slot (-1) the original writes before its character table; nothing here.
Result<vm::TagWorldResult> TagCharacters::setLookAt(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00405bb0);  // EnableTagCharacterLookAt
  ORIG_ADDR(0x00405c30);  // DisableTagCharacterLookAt
  ORIG_ADDR(0x0041cc60);  // SetPersoLookAtTarget
  const uint32_t areaId = slots_.slot(call.ctx.sceneSlot).areaId;
  const auto slot = slots_.resolvePersoSlot(static_cast<int16_t>(call.args[0]), areaId);
  if (!slot.ok()) return fail("EnableTagCharacterLookAt: " + slot.error());
  if (slot.value() < 0 || slot.value() >= PersoSystem::kCount) return vm::TagWorldResult{};
  persos_.at(slot.value()).lookAtTarget = call.opcode == 0x8A ? persos_.activeSceneIndex : -1;
  return vm::TagWorldResult{};
}

// Tag -1: `SetPersoModelRootInvisible(player, 0)` clears the bit that keeps the model out of the render. Otherwise the
// context scene's character entry (`FindObjectInScene`; not found: the original dereferences 0): if its slot is not -1,
// the character is linked to the scene, its attach bit set and, when `enable` is non-zero, placed at the entry's position
// and heading (floats from the integers).
Result<vm::TagWorldResult> TagCharacters::placeCharacter(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00403cb0);  // PlaceTagCharacterInScene
  const int32_t tag = call.args[0];
  const int32_t enable = call.args[1];
  if (tag == -1) {
    if (persos_.activeSceneIndex >= 0) persos_.setModelSkipsRender(persos_.activeSceneIndex, false);
    return vm::TagWorldResult{};
  }
  formats::SceneSpawn* spawn = slots_.findSpawn(call.ctx.sceneSlot, tag);
  if (!spawn) return fail("PlaceTagCharacterInScene: character " + std::to_string(tag) + " not in the entries of scene " + std::to_string(call.ctx.sceneSlot));
  if (spawn->slot == -1) return vm::TagWorldResult{};
  const int slot = spawn->slot;
  if (slot < 0 || slot >= PersoSystem::kCount) return fail("PlaceTagCharacterInScene: character slot " + std::to_string(slot) + " out of the table");
  persos_.attach(slot);
  scenario_.writeScenarioFlagBit(spawn->flagBit, 1);
  if (enable != 0) {
    persos_.setPosition(slot, {static_cast<float>(spawn->position[0]), static_cast<float>(spawn->position[1]), static_cast<float>(spawn->position[2])}, static_cast<float>(spawn->angle));
  }
  return vm::TagWorldResult{};
}

// Tag -1: `SetPersoModelRootVisible(player, 1)` sets the bit that keeps the model out of the render (the start-menu player
// is not shown). Otherwise, if the entry exists with a slot other than -1, the character is detached from the scene and
// its attach bit cleared; a missing entry does nothing.
Result<vm::TagWorldResult> TagCharacters::removeCharacter(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00403dd0);  // RemoveTagCharacterFromScene
  const int32_t tag = call.args[0];
  if (tag == -1) {
    if (persos_.activeSceneIndex >= 0) persos_.setModelSkipsRender(persos_.activeSceneIndex, true);
    return vm::TagWorldResult{};
  }
  formats::SceneSpawn* spawn = slots_.findSpawn(call.ctx.sceneSlot, tag);
  if (!spawn || spawn->slot == -1) return vm::TagWorldResult{};
  if (spawn->slot < 0 || spawn->slot >= PersoSystem::kCount) return fail("RemoveTagCharacterFromScene: character slot " + std::to_string(spawn->slot) + " out of the table");
  persos_.detachFromScene(spawn->slot);
  scenario_.writeScenarioFlagBit(spawn->flagBit, 0);
  return vm::TagWorldResult{};
}

// The record is that of the slot's character id (`FindPersoById`); a slot outside the table gives -1, the active
// character's record. Pointer stats (0, 6, 9 to 0xF) have no value here.
// Deviation: the original does not bound the indices of stats 0x22 to 0x24 (reads past the record); error here.
Result<int32_t> TagCharacters::getCharacterStat(int slot, int stat, int32_t arg) {
  ORIG_ADDR(0x0040b360);  // GetCharacterStat
  const std::span<uint8_t> record = persos_.ficheBytes(idBySlot(slot));
  if (record.empty()) return fail("GetCharacterStat: no record for slot " + std::to_string(slot));
  for (const ScalarStat& s : kScalarStats) {
    if (s.stat != stat) continue;
    switch (s.kind) {
      case ScalarStat::S16: return static_cast<int32_t>(s16(record, s.offset));
      case ScalarStat::U16: return static_cast<int32_t>(static_cast<uint16_t>(s16(record, s.offset)));
      case ScalarStat::S32: {
        int32_t v = 0;
        std::memcpy(&v, record.data() + s.offset, 4);
        return v;
      }
    }
  }
  switch (stat) {
    case 0x15:
    case 0x16: {  // key in four words at +0xE2; value in four words at +0xEA (default 2) or +0xF2 (default 1)
      for (size_t i = 0; i < 4; ++i) {
        if (s16(record, 0xE2 + 2 * i) == arg) return static_cast<int32_t>(s16(record, (stat == 0x15 ? 0xEA : 0xF2) + 2 * i));
      }
      return stat == 0x15 ? 2 : 1;
    }
    case 0x22:
    case 0x23:
    case 0x24: {
      if (arg < 0 || 0x104 + 2 * static_cast<size_t>(arg) + 2 > record.size()) return fail("GetCharacterStat: index " + std::to_string(arg) + " past the record");
      const size_t i = static_cast<size_t>(arg);
      if (stat == 0x22) return static_cast<int32_t>((static_cast<uint32_t>(static_cast<uint16_t>(s16(record, 0xD2 + 2 * i))) << 16) | static_cast<uint16_t>(s16(record, 0xDA + 2 * i)));
      return static_cast<int32_t>(s16(record, (stat == 0x23 ? 0x104 : 0xFC) + 2 * i));
    }
    default:
      return fail("GetCharacterStat: stat " + std::to_string(stat) + " is a pointer or does not exist");
  }
}

// Stat 0x22: `*(short *)(param_1 + 4) = record[+0xCA + 2 x i]`, then `param_1[2] = CONCAT22(+0xD2, +0xDA)`; callers read
// `[EBP-0x14]` after the call (`SpawnProjectile` 0x44ceb6, `AddFireProjectile` 0x44d6ae).
Result<TagCharacters::FireProfile> TagCharacters::fireProfile(int slot, int index) {
  ORIG_ADDR(0x0040b360);  // GetCharacterStat
  const std::span<uint8_t> record = persos_.ficheBytes(idBySlot(slot));
  if (record.empty()) return fail("GetCharacterStat: no record for slot " + std::to_string(slot));
  if (index < 0 || 0xDA + 2 * static_cast<size_t>(index) + 2 > record.size()) return fail("GetCharacterStat: index " + std::to_string(index) + " past the record");
  const size_t i = static_cast<size_t>(index);
  return FireProfile{s16(record, 0xCA + 2 * i), s16(record, 0xD2 + 2 * i), s16(record, 0xDA + 2 * i)};
}

// `GetCharacterStat` pointer stats (0, 6, 9 to 0xF): `param_1[3]` = record + offset, or the record word for 0xE / 0xF.
// The two texts come from the scenario state.
std::string TagCharacters::characterStatText(int slot, int stat) const {
  const std::span<const uint8_t> record = persos_.ficheBytes(idBySlot(slot));
  if (record.empty()) return {};
  const auto cString = [](std::span<const uint8_t> bytes) {
    size_t n = 0;
    while (n < bytes.size() && bytes[n] != 0) ++n;
    return std::string(reinterpret_cast<const char*>(bytes.data()), n);
  };
  size_t offset;
  switch (stat) {
    case 0: offset = 0x6C; break;
    case 6: offset = 0x08; break;
    case 9: offset = 0x80; break;
    case 10: offset = 0x88; break;
    case 11: offset = 0x28; break;
    case 12: offset = 0x74; break;
    case 13: offset = 0x7C; break;
    case 0xF: return cString(scenario_.signsText());
    case 0xE: return cString(scenario_.interestsText());
    default: return {};
  }
  return offset < record.size() ? cString(record.subspan(offset)) : std::string();
}

// The stat is read, increased (capped at 0xFFFF) and written back, with the ammo index in the high 16 bits for stat 0x23.
// An unknown type writes nothing.
void TagCharacters::applyInventoryStatModifiers(int slot, uint16_t flags, uint16_t type, uint16_t statId, int16_t effectAmount, int16_t quantity) {
  ORIG_ADDR(0x00409780);  // ApplyInventoryStatModifiers
  int stat = -1;
  int index = 0;
  int amount;
  if ((flags & 0x20) == 0) {
    switch (statId) {
      case 1: stat = 2; break;
      case 2: stat = 3; break;
      case 3: stat = 0x10; break;
      case 4: stat = 0x11; break;
      case 5: stat = 0x12; break;
      case 6: stat = 1; break;
      case 7: stat = 0x13; break;
      case 8: stat = 0x14; break;
      default: break;
    }
    amount = effectAmount;
  } else {
    amount = quantity;
    if (type >= 2 && type <= 6) {
      stat = 0x23;
      index = type - 2;
    } else if (type >= 7 && type <= 0xb) {
      stat = 0x23;
      index = type - 7;
    } else if (type == 0xc) {
      stat = 4;
    } else if (type == 0xd) {
      stat = 5;
    }
  }
  if (stat == -1) return;
  const auto current = getCharacterStat(slot, stat, index);
  if (!current.ok()) return;
  int64_t value = static_cast<int64_t>(static_cast<uint32_t>(current.value())) + amount;
  if (value > 0xffff) value = 0xffff;
  setCharacterStat(slot, stat, static_cast<int32_t>((static_cast<uint32_t>(index) << 16) | (static_cast<uint32_t>(value) & 0xffff)));
}

// Stats 1 to 3 and 0x10 to 0x14 are capped at 200 (unsigned compare: a negative value gives 200), 4 at 0xFFFF, 5 not
// capped; 0x23 (ammo) stores the low word at index (value >> 16); other ids change nothing but still trigger the updates.
// `UpdateHudGaugesOnStatChange` (0x41ce50): its condition is here, its effect is `Hud::onStatChange` behind `CharacterHost`.
Status TagCharacters::setCharacterStat(int slot, int stat, int32_t value) {
  ORIG_ADDR(0x0040b8d0);  // SetCharacterStat
  ORIG_ADDR(0x00423a40);  // UpdatePersoStatMirror
  uint32_t v = static_cast<uint32_t>(value);
  const std::span<uint8_t> record = persos_.ficheBytes(idBySlot(slot));
  const auto write = [&](size_t offset) {
    if (record.empty()) return false;
    putS16(record, offset, static_cast<int16_t>(v));
    return true;
  };
  bool ok = true;
  switch (stat) {
    case 1: v = std::min<uint32_t>(v, 200); ok = write(0xAA); break;
    case 2: v = std::min<uint32_t>(v, 200); ok = write(0x9C); break;
    case 3: v = std::min<uint32_t>(v, 200); ok = write(0x9E); break;
    case 4: v = std::min<uint32_t>(v, 0xFFFF); ok = write(0xAC); break;
    case 5: ok = write(0xAE); break;
    case 0x10: v = std::min<uint32_t>(v, 200); ok = write(0xA0); break;
    case 0x11: v = std::min<uint32_t>(v, 200); ok = write(0xA2); break;
    case 0x12: v = std::min<uint32_t>(v, 200); ok = write(0xA4); break;
    case 0x13: v = std::min<uint32_t>(v, 200); ok = write(0xA6); break;
    case 0x14: v = std::min<uint32_t>(v, 200); ok = write(0xA8); break;
    case 0x23: {
      const size_t offset = 0x104 + static_cast<size_t>(v >> 16) * 2;
      ok = !record.empty() && offset + 2 <= record.size();
      if (ok) putS16(record, offset, static_cast<int16_t>(v));
      break;
    }
    default: break;
  }
  if (!ok) return fail("SetCharacterStat: stat " + std::to_string(stat) + " of slot " + std::to_string(slot) + ": no record or index past the record");
  if (statMirror) statMirror(slot, stat, v);
  if (stat != kStatHealth) {
    // UpdateHudGaugesOnStatChange(slot, stat, value, active scenario health +0xAA)
    const Perso* player = persos_.player();
    if (player != nullptr && slot == persos_.activeSceneIndex && player->state != PersoState::Shooting && stat != kStatExperience && stat != kStatMoney) {
      updater_.host().hudGaugesChanged(stat, static_cast<int>(v), s16(scenario_.activePersoRecord(), 0xAA));
    }
  }
  return std::nullopt;
}

// Object -1: the player; otherwise the character entry of the ACTIVE scene (`g_nActiveSceneSlot`, not the context's)
// gives the slot.
// Deviation: for keyed or indexed stats (0x15, 0x16, 0x22 to 0x24) the original reads the key from an uninitialized stack
// variable; 0 here.
Result<vm::TagWorldResult> TagCharacters::readStat(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00404230);  // ReadTagCharacterStatIntoVar
  const int32_t object = call.args[0];
  const int stat = call.args[1];
  const int32_t variable = call.args[2];
  int slot = persos_.activeSceneIndex;
  if (object != -1) {
    const formats::SceneSpawn* spawn = slots_.findSpawn(slots_.activeSlot, object);
    if (!spawn) return fail("ReadTagCharacterStatIntoVar: character " + std::to_string(object) + " not in the active scene entries");
    slot = spawn->slot;
  }
  const auto value = getCharacterStat(slot, stat);
  if (!value.ok()) return fail(value.error());
  if (!scenario_.setScenarioVariable(variable, value.value())) return fail("ReadTagCharacterStatIntoVar: variable " + std::to_string(variable) + " out of the state");
  return vm::TagWorldResult{};
}

// For the player (object -1) the HUD is updated BEFORE the write, with the record's previous health (also for stat 1,
// which `SetCharacterStat` skips); `SetCharacterStat` follows in all cases.
Result<vm::TagWorldResult> TagCharacters::assignStat(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00404790);  // AssignTagCharacterStatFromVar
  const int32_t object = call.args[0];
  const int stat = call.args[1];
  const int32_t variable = call.args[2];
  const auto value = scenario_.getScenarioVariable(variable);
  if (!value.ok()) return fail(value.error());
  int slot;
  if (object == -1) {
    slot = persos_.activeSceneIndex;
    const Perso* player = persos_.player();
    if (player != nullptr && player->state != PersoState::Shooting && stat != kStatExperience && stat != kStatMoney) {
      updater_.host().hudGaugesChanged(stat, value.value(), s16(scenario_.activePersoRecord(), 0xAA));
    }
  } else {
    const formats::SceneSpawn* spawn = slots_.findSpawn(slots_.activeSlot, object);
    if (!spawn) return fail("AssignTagCharacterStatFromVar: character " + std::to_string(object) + " not in the active scene entries");
    slot = spawn->slot;
  }
  if (auto e = setCharacterStat(slot, stat, value.value())) return *e;
  return vm::TagWorldResult{};
}

// False for a slot outside the table or free. The descriptor is the original's global (`CameraModeDescriptor_00930800`):
// only its character indices, duration and +0x10 are rewritten. Not ported: `g_bFreeCameraActive = 0`.
bool TagCharacters::initCameraForPerso(int slot) {
  ORIG_ADDR(0x0041ddb0);  // InitCameraForPerso
  if (slot < 0 || slot >= PersoSystem::kCount || persos_.at(slot).active == 0) return false;
  CameraModeRequest& d = updater_.globals.cameraDescriptor;
  d.persoIndex = d.persoIndex2 = slot;
  d.transitionDuration = 0;
  d.field10 = -1;
  d.mode = 0;
  updater_.host().setCameraMode(d);
  return true;
}

// The only caller (`SwapTagActiveCharacter`) passes bank 0: the record's first control bank (+0x48) with `.CTL`.
// `LoadBankList` (0x45d970) reads only that `.CTL` (`InitControlFile`); body animations are part of it (`CtlFile::banks`),
// no `.ANI` is read. No effect in the game, not ported: `ResetSpriteSystem` (nothing fills the script sprite table),
// `AssignAnimationBankToRecords` (no records), `LoadBankList`'s four-bank by-name cache (the engine rereads the file).
// Camera category (+0x516) is reset. `LoadPersoAnimBank` sets state Active (1) and frees the commanding scene object;
// `LoadAndActivateSceneByIndex` makes the character the player with its control slot (`RegisterPersoBankList` starts the graph).
Status TagCharacters::loadTagCharacterModelBank(int slot) {
  ORIG_ADDR(0x0040d590);  // LoadTagCharacterModelBank
  if (slot < 0 || slot >= PersoSystem::kCount) return fail("LoadTagCharacterModelBank: slot " + std::to_string(slot) + " out of the table");
  const formats::ScenePerso* fiche = persos_.findFicheConst(idBySlot(slot));
  if (!fiche) return fail("LoadTagCharacterModelBank: record of character " + std::to_string(idBySlot(slot)) + " not found");
  Perso& p = persos_.at(slot);
  if (p.active == 0) return std::nullopt;  // `LoadPersoAnimBank` returns 0: nothing happens
  const std::string path = "ANIMS/" + fiche->controlBank[0] + ".CTL";
  auto file = files_.read(path);
  if (!file.ok()) return fail(path + ": " + file.error());
  auto ctl = formats::parseCtl(file.value());
  if (!ctl.ok()) return fail(path + ": " + ctl.error());
  p.control.reset();
  p.controlHost.reset();
  p.cameraCategory = 0;  // `*(short *)(perso + 0x516) = 0`
  p.state = PersoState::Active;
  persos_.activate(slot);
  if (!updater_.startControl(slot, std::make_shared<formats::CtlFile>(std::move(ctl.value())))) return fail(path + ": motion graph has no start move");
  return std::nullopt;
}

// Unloaded character: nothing. The previous bank is freed (an ordinary fighter's driver goes with it) and the state reset
// to Idle (+0x194 = 0), then the new one is read. Only the player registers it (`RegisterPersoBankList(control slot, 1,
// bank)`: active entries), so in the previous state or Idle; at Idle `UpdateObjectAnimation` neither poses nor moves
// anything (the root stays where `SetObjectAnimation` put it, without the first frame's displacement). Then the character
// goes Active and loses its scene object. Camera category (+0x516: adventure, shooting, fighting) restarts from 0; only an
// `MDCAM*` message of the new graph changes it. `.ANI` banks are not ported.
Status TagCharacters::loadAnimBank(int slot, int bank) {
  ORIG_ADDR(0x00419cb0);  // LoadPersoAnimBank
  if (slot < 0 || slot >= PersoSystem::kCount) return std::nullopt;
  Perso& p = persos_.at(slot);
  if (p.active == 0) return std::nullopt;
  const formats::ScenePerso* fiche = persos_.findFicheConst(idBySlot(slot));
  if (!fiche) return fail("LoadPersoAnimBank: record of character " + std::to_string(idBySlot(slot)) + " not found");
  const std::string path = "ANIMS/" + fiche->controlBank[bank] + ".CTL";
  auto file = files_.read(path);
  if (!file.ok()) return fail(path + ": " + file.error());
  auto ctl = formats::parseCtl(file.value());
  if (!ctl.ok()) return fail(path + ": " + ctl.error());
  if (p.ctl) p.state = PersoState::Idle;  // `g_apPersoAnimBanks` non-null: banks freed, `+0x194 = 0`
  persos_.resetScript(slot);
  p.control.reset();
  p.controlHost.reset();
  p.cameraCategory = 0;  // `*(short *)(perso + 0x516) = 0`
  auto shared = std::make_shared<const formats::CtlFile>(std::move(ctl.value()));
  if (slot == persos_.activeSceneIndex) {
    if (!updater_.startControl(slot, shared, true)) return fail(path + ": motion graph has no start move");
  } else {
    p.ctl = shared;
    p.controlSlot = -1;
  }
  p.state = PersoState::Active;
  return std::nullopt;
}

// Misleading name: no character is swapped. The runtime slot of character `tag` (context area spawns,
// `ResolveTaggedObjectId`) goes to `SwapSceneObject` with scene object `args[1]` of the same area, which then drives the
// character's model (body animations). The third operand is a camera transition duration (negative: 0), started only if
// the object has a camera mount key (`CheckObjectPlayerSlotFlags`): mode 0xD, easing 1, +0x10 = -1. The VM sets flag 0x10
// (block waiting) before the call.
Result<vm::TagWorldResult> TagCharacters::bindSceneObject(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00403300);  // BindSceneObjectToCharacter
  const int32_t tag = call.args[0];
  const uint32_t areaId = slots_.slot(call.ctx.sceneSlot).areaId;
  const auto slot = slots_.resolvePersoSlot(tag, areaId);
  if (!slot.ok()) return fail("BindSceneObjectToCharacter: " + slot.error());
  return swapAndFrameCamera(slot.value(), static_cast<int16_t>(call.args[1]), static_cast<int16_t>(call.args[2]), areaId, -1, "BindSceneObjectToCharacter");
}

// Same body and operands as 0x3B, but flag 0x10 is not set and `SwapSceneObject` gets the context slot (+0x1E) as for
// 0x2E: the object goes into the scene object table and the context (state 4, set by the VM) resumes when it ends.
Result<vm::TagWorldResult> TagCharacters::placeSceneObject(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00403430);  // HandleCharacterPlacementTag
  const int32_t tag = call.args[0];
  const uint32_t areaId = slots_.slot(call.ctx.sceneSlot).areaId;
  const auto slot = slots_.resolvePersoSlot(tag, areaId);
  if (!slot.ok()) return fail("HandleCharacterPlacementTag: " + slot.error());
  return swapAndFrameCamera(slot.value(), static_cast<int16_t>(call.args[1]), static_cast<int16_t>(call.args[2]), areaId, call.ctx.poolSlot, "HandleCharacterPlacementTag");
}

// Same body as 0x3B, but the driven character is always the player (`GetActiveSceneIndex()`): operands are the scene
// object (raw word) and the camera transition duration.
Result<vm::TagWorldResult> TagCharacters::replaceSceneObject(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00404450);  // ReplaceTagSceneObject
  const uint32_t areaId = slots_.slot(call.ctx.sceneSlot).areaId;
  return swapAndFrameCamera(persos_.activeSceneIndex, static_cast<int16_t>(call.args[0]), static_cast<int16_t>(call.args[1]), areaId, -1, "ReplaceTagSceneObject");
}

// Like 0x5A, but `SwapSceneObject` gets the context slot (+0x1E): the object goes into the scene object table and the
// context (state 4, set by the VM) resumes when it ends (`TransitionScene`).
// Deviation: a context outside the pool makes the original write outside the table; error here.
Result<vm::TagWorldResult> TagCharacters::swapCameraObject(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00402c30);  // SwapTagCameraObject
  const uint32_t areaId = slots_.slot(call.ctx.sceneSlot).areaId;
  return swapAndFrameCamera(persos_.activeSceneIndex, static_cast<int16_t>(call.args[0]), static_cast<int16_t>(call.args[1]), areaId, call.ctx.poolSlot, "SwapTagCameraObject");
}

// Shared body of 0x2E, 0x3B and 0x5A: `SwapSceneObject(slot, objectId, areaId, tableSlot)`, then `SetCameraMode(0xD)` if
// the object has a camera mount key.
Result<vm::TagWorldResult> TagCharacters::swapAndFrameCamera(int slot, int16_t objectId, int16_t duration, uint32_t areaId, int tableSlot, const char* who) {
  if (!persos_.swapSceneObject(slot, objectId, static_cast<int32_t>(areaId), tableSlot)) {
    const auto& errors = persos_.errors();
    return fail(std::string(who) + ": " + (errors.empty() ? std::string("SwapSceneObject failed") : errors.back()));
  }
  if (graph_.objectHasPlayerSlotFlags(objectId, static_cast<int32_t>(areaId))) {
    CameraModeRequest& d = updater_.globals.cameraDescriptor;
    d.transitionDuration = duration < 0 ? 0.0f : static_cast<float>(duration);
    d.easing = 1;
    d.field10 = -1;
    d.mode = 0xD;
    updater_.host().setCameraMode(d);
  }
  return vm::TagWorldResult{};
}

// Character `tag` becomes the player unless it already is. Its context scene entry (`FindObjectInScene`) gives its slot;
// the entry is then REWRITTEN for the old player (id and slot, -1 if none), so a second swap brings it back. The old
// player is deactivated (`LoadAndActivateSceneByIndex(-1)`); the new one is put back where it was (`SetPersoPosition`),
// linked, given its control bank and activated, the camera frames it, and its record is copied into the scenario
// state's active character (texts, then the body from +0x08).
// Deviation: a new player whose entry has slot -1 (never loaded) makes the original read garbage; error here.
Result<vm::TagWorldResult> TagCharacters::swapActiveCharacter(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00402f60);  // SwapTagActiveCharacter
  const int32_t tag = call.args[0];
  const int oldSlot = persos_.activeSceneIndex;
  const int16_t oldId = idBySlot(oldSlot);
  if (tag == oldId) return vm::TagWorldResult{};
  formats::SceneSpawn* spawn = slots_.findSpawn(call.ctx.sceneSlot, tag);
  if (!spawn) return fail("SwapTagActiveCharacter: character " + std::to_string(tag) + " not in the entries of scene " + std::to_string(call.ctx.sceneSlot));
  const int slot = spawn->slot;
  if (slot < 0 || slot >= PersoSystem::kCount || persos_.at(slot).active == 0) return fail("SwapTagActiveCharacter: character " + std::to_string(tag) + " is not loaded (slot " + std::to_string(slot) + ")");
  const formats::Vec3 position = persos_.at(slot).position;
  const float yaw = persos_.at(slot).yaw;
  if (oldSlot != -1) {
    spawn->persoId = oldId;
    persos_.activate(-1);  // LoadAndActivateSceneByIndex(-1)
    updater_.controller.controlled = nullptr;
  }
  spawn->slot = static_cast<int16_t>(oldSlot);
  persos_.setPosition(slot, position, yaw);
  persos_.attach(slot);
  if (auto e = loadTagCharacterModelBank(slot)) return *e;
  initCameraForPerso(slot);
  if (scenario_.activePersoId() != tag) {
    if (const formats::ScenePerso* fiche = persos_.findFicheConst(static_cast<int16_t>(tag))) {
      if (!scenario_.copyActivePerso(fiche->raw, fiche->signsRaw, fiche->signsOffset != 0, fiche->interestsRaw, fiche->interestsOffset != 0)) {
        return fail("SwapTagActiveCharacter: record texts of character " + std::to_string(tag) + " too long for the scenario state");
      }
    }
  }
  return vm::TagWorldResult{};
}

}  // namespace omikron::game
