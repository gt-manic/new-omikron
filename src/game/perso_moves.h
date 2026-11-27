#pragma once

#include <cstdint>

#include "game/character_host.h"
#include "game/md_messages.h"
#include "game/perso.h"

namespace omikron::game {

// Moves shared by the `MD*` handlers and physics: start an animation of the character's move graph, start a camera mode.

// `FindAnimationById` then `ConfigurePersoBankMove`: starts the entry move of table `tableId` of the character's graph.
// Returns true when the table exists. A missing table makes the original read address 4 (crash); nothing happens here.
bool configureBankMove(Perso& p, uint32_t tableId);

// `StartPersoDeathState` (0x468de0) and `EndPersoDeathState` (0x468e80). State 0x10 "Dead" is also the scripted pause of a dialogue.
// Start: saves then clears the driver render flag, plays table 400, state becomes Dead with the old one in `prevState` (a player in
// ScriptPause becomes DeathHandled without saving anything); a ScriptControlled character has its movement frozen.
// End: table 100, render flag restored; DeathHandled sets the next state to Active and restarts object timers, otherwise the character
// goes back to `prevState`; movement is released.
void startPersoDeathState(Perso& p, CharacterHost& host, CharacterGlobals& globals);
void endPersoDeathState(Perso& p, CharacterHost& host, CharacterGlobals& globals);

// `ApplyPersoBankMoveFromAnimation` (0x465340): like `configureBankMove`, except in states DuelAI, Shooting and CombatComplete.
void applyBankMoveFromAnimation(Perso& p, uint32_t tableId);

// `StartPersoAnimationTrack` (0x41b6f0), script opcodes 0x3F `PlayTagPlayerTrack` and 0x59 `AwaitTagPlayerTrack`: the player plays table
// `animationId`. With an `actionSlot` (waiting tag context), the action request remembers the table and `GameLoop` resumes the context when
// the player leaves it. The player is reset: X rotation, velocity, move state, fall accumulators, position interpolation, world matrix.
// A missing table starts nothing (the original passes 0 to `ConfigurePersoBankMove` and crashes) but the request stays 0, so the
// context waits forever, as in the original.
void startPersoAnimationTrack(Perso& player, CharacterGlobals& globals, MdState& md, uint32_t animationId, int actionSlot);

// `TriggerPersoBankMoveCommand` (0x41c770), a two-step machine on the player: unless Shooting or `persoActionRequest != -1`, the first call
// of a pair plays table 0x96 (with message 2) when the player holds an object, then clears `persoBankMovePending`; the next one sets it
// again and sets `persoActionRequest` to 0. `demo`: `ExecuteScenarCommand` does nothing in demo mode (no message).
void triggerPersoBankMove(PersoSystem& persos, CharacterHost& host, CharacterGlobals& globals, bool demo);

// `TryStartPersoMove` (0x467950): last branch of `ExecuteMdActionCommand` (action key with no object, slider or character nearby).
// Returns false if zone action scripts run (`CheckScenarioActive(4)`). Otherwise a player holding an object (not shooting) sets
// `persoActionRequest` to -1 (`TriggerPersoBankMoveCommand` follows next frame); any other Active character plays table 0x2D, then
// scenario event 0x1A (`addZoneToScene`). Returns true in every other case. Demo mode (`ExecuteScenarCommand` does nothing)
// is up to the host.
bool tryStartPersoMove(PersoSystem& persos, CharacterHost& host, CharacterGlobals& globals, Perso& p);

// `StartCameraMode` (0x414de0): durations and update source depend on the requested and current camera modes; the global descriptor
// keeps the fields this function does not write.
void startCameraMode(PersoSystem& persos, CharacterHost& host, CharacterGlobals& globals, Perso& p, int mode, int arg);

}  // namespace omikron::game
