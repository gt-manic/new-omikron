#pragma once

#include <cstdint>
#include <functional>

#include "core/game_files.h"
#include "core/result.h"
#include "formats/iam_state.h"
#include "game/character_update.h"
#include "game/perso.h"
#include "game/scene_slots.h"
#include "vm/tag_interpreter.h"

namespace omikron::game {

// Tag opcodes acting on the active characters and scene characters (`World::world` forwards them, execution pass only):
//   0x2E SwapTagCameraObject (0x402C30)          like 0x5A, but the context waits for the scene object to end (state 4, object table)
//   0x38 SwapTagActiveCharacter (0x402F60)       another scene character becomes the player
//   0x3B BindSceneObjectToCharacter (0x403300)   a scripted-scene object takes control of a character (`SwapSceneObject`); misleading name
//   0x3C HandleCharacterPlacementTag (0x403430)  like 0x3B, but the context waits for the scene object to end (as 0x2E)
//   0x49 GotoTagSceneAddress (0x403C30)          the player is placed at a scene address (`PlaceCharacterAtPosition`)
//   0x42 HandleObjectSelectTag (0x40A910)        the player takes the placed object with this id
//   0x43 HandleObjectActivateTag (0x40A9D0)      a scene character takes the placed object with this id
//   0x44 ClearTagActiveObject (0x40AAF0)         the player drops the held object
//   0x36 InitTagCamera (0x402ED0)                `InitCameraForPerso` on the active character
//   0x45 DetachTagCharacterItem (0x40AC20)       the character drops the held object, which goes back to its place
//   0x4B ReadTagSelectedObjectId (0x40AC90)      id of the player's held object into a scenario variable (-1: none)
//   0x4C AttachTagSceneChild (0x40ACF0)          a placed, loaded (bit 1) object enters the world: bit 2 of its 2-bit field, node linked
//   0x4D UnlinkTagSceneObject (0x40ADD0)         the reverse: bit 2 cleared, node back to its own model (out of the world)
//   0x4E PlaceTagCharacterInScene (0x403CB0)     links (and places) a character, or shows the player model (tag -1)
//   0x4F RemoveTagCharacterFromScene (0x403DD0)  detaches a character, or hides the player model (tag -1)
//   0x5A ReplaceTagSceneObject (0x404450)        like 0x3B, for the active player
//   0x5B GetTagActiveCharacterId (0x404530)      active character id into a scenario variable
//   0x7F ResetTagPlayerMovement (0x405800)       (misleading name) the player is snapped to its model (`ResetCharacterMovementState`)
//   0x81 / 0x82 (Dis|En)ableTagCharacterFallReaction (0x4059D0 / 0x4059F0): `g_bCharacterFallReaction`
//   0x62 PositionTagObjectAtCharacter (0x404DB0) a placed object is put at a character's position
//   0x8A / 0x8B (En|Dis)ableTagCharacterLookAt (0x405BB0 / 0x405C30): a character looks (or stops looking) at the player
//   0x56 ReadTagCharacterStatIntoVar (0x404230)  a character stat into a scenario variable
//   0x5D AssignTagCharacterStatFromVar (0x404790) a scenario variable into a character stat
//   0x68 ShowActivePerso (0x4050A0), 0x69 HideActivePerso (0x4050C0): `SetPersoSlotVisible` on the player
// plus the state functions they call (`GetCharacterStat`, `SetCharacterStat`, `LoadTagCharacterModelBank`, `InitCameraForPerso`,
// `SetPersoVisibility`).
//
// HUD gauges (`UpdateHudGaugesOnStatChange`) go through `CharacterHost::hudGaugesChanged`; the shooter stat mirror
// (`UpdatePersoStatMirror`) is called from `SetCharacterStat`. Not ported: debug messages (`DebugPrintTagString`).
class TagCharacters {
 public:
  TagCharacters(const GameFiles& files, SceneSlots& slots, SceneGraph& graph, PersoSystem& persos, CharacterUpdater& updater, formats::ScenarioState& scenario)
      : files_(files), slots_(slots), graph_(graph), persos_(persos), updater_(updater), scenario_(scenario) {}

  // Scene objects that opcodes 0x42 / 0x43 / 0x44 put in a character's hand (`SceneObjects::attach` = `AttachMeshRecordToPerso`).
  void attachObjects(class SceneObjects* objects) { objects_ = objects; }

  // False for any other opcode (`result` is then untouched).
  bool handles(uint16_t opcode) const;
  Result<vm::TagWorldResult> opcode(const vm::TagWorldCall& call);

  // --- Original state functions, exposed for tests ---
  // Combat stat mirror (`UpdatePersoStatMirror`, called by `SetCharacterStat` after the write): wired to `Shooter::mirrorStat`.
  std::function<void(int slot, int stat, uint32_t value)> statMirror;

  // `GetCharacterStat` (0x40b360): scalar value of `stat` (`arg`: key or index for stats 0x15, 0x16, 0x22 to 0x24). Fails
  // for pointer stats (0, 6, 9 to 0xF: the command block then has no value), an unknown id or a missing record.
  Result<int32_t> getCharacterStat(int slot, int stat, int32_t arg = 0);
  // `GetCharacterStat(0x22, index)` returns two values: speed (high word, +0xD2 + 2 x index) and damage (low word, +0xDA) in
  // the value word, and the reload delay (+0xCA) over the argument block's slot word (`param_1 + 4`). `getCharacterStat`
  // returns only the first; `SpawnProjectile` and `AddFireProjectile` read both.
  struct FireProfile {
    int16_t delay = 0, speed = 0, damage = 0;
  };
  Result<FireProfile> fireProfile(int slot, int index);
  // `FetchCharacterStatPointer` (pointer stats): the NUL-terminated CP1252 text. 6 the name (record +0x08), 0 (+0x6C),
  // 9 (+0x80), 10 (+0x88), 0xB (+0x28), 0xC (+0x74), 0xD (+0x7C); 0xF "Signs" and 0xE "Interests" from the scenario state
  // (the record holds their pointers). Empty for other stats or without a record.
  std::string characterStatText(int slot, int stat) const;
  // `SetCharacterStat` (0x40b8d0) + `UpdatePersoStatMirror`, `UpdateHudGaugesOnStatChange`.
  Status setCharacterStat(int slot, int stat, int32_t value);
  // `ApplyInventoryStatModifiers` (0x409780): an `IAM\OBJECT` object without bit 0x20 adds `effectAmount` to stat `statId`;
  // a weapon or ammo object (bit 0x20) adds its quantity to ammo (stat 0x23, index by type) or, for types 0xC and 0xD, to
  // stats 4 and 5.
  void applyInventoryStatModifiers(int slot, uint16_t flags, uint16_t type, uint16_t statId, int16_t effectAmount, int16_t quantity);
  // `InitCameraForPerso` (0x41ddb0).
  bool initCameraForPerso(int slot);
  // `LoadTagCharacterModelBank(slot, 0)` (0x40d590): loads the record's `ANIMS\<control bank>.CTL`, makes the character the
  // player (`LoadAndActivateSceneByIndex`) and starts its motion graph.
  Status loadTagCharacterModelBank(int slot);
  // `LoadPersoAnimBank(slot, BuildPersoControlFilename(GetPersoIdBySlot(slot), bank))` (0x419cb0): loads the `.CTL` graph of
  // control bank `bank` (0 exploration, 1 shooting, 2 fighting). The player restarts its graph (`RegisterPersoBankList`,
  // active entries), another character only keeps the bank; the character goes back to Active and loses its scene object.
  Status loadAnimBank(int slot, int bank);

 private:
  Result<vm::TagWorldResult> swapActiveCharacter(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> bindSceneObject(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> placeSceneObject(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> replaceSceneObject(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> swapCameraObject(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> swapAndFrameCamera(int slot, int16_t objectId, int16_t duration, uint32_t areaId, int tableSlot, const char* who);
  Result<vm::TagWorldResult> placeCharacter(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> selectObject(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> activateObject(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> clearActiveObject(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> readSelectedObjectId(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> readActiveCharacterId(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> detachCharacterItem(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> resetPlayerMovement(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> positionObjectAtCharacter(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> setLookAt(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> linkSceneChild(const vm::TagWorldCall& call, bool link);
  Result<vm::TagWorldResult> removeCharacter(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> gotoSceneAddress(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> readStat(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> assignStat(const vm::TagWorldCall& call);
  Status setPersoSlotVisible(bool visible);
  int16_t idBySlot(int slot) const;

  const GameFiles& files_;
  SceneSlots& slots_;
  SceneGraph& graph_;
  PersoSystem& persos_;
  CharacterUpdater& updater_;
  formats::ScenarioState& scenario_;
  class SceneObjects* objects_ = nullptr;
};

}  // namespace omikron::game
