#pragma once

#include <functional>
#include <memory>

#include "game/character_host.h"
#include "game/md_messages.h"
#include "game/perso.h"
#include "game/player_controller.h"

namespace omikron::game {

class CharacterPhysics;
class Duel;

// Character update: `UpdateAllCharacters` (0x4681c0, called every frame by `RenderGameFrame`) and its callees:
// `FollowCharacterPath` (0x466580: `.CTL` driver, then collisions and physics), `ValidateGotoNextMovement` (0x466b00),
// `CheckCharacterControl` (0x466950), the player's `MD*` message queue (`QueueScriptCommand`, `MdQueue`) and its handlers
// (`md_messages`), the world matrix and free head look.
//
// States depending on other systems (duel, shooting, character scripts, scene reset, pause, cutscene, dead-character dialogue,
// voices) go through `CharacterHost`, wired in game by `GameCharacterHost` (base version: nothing, counted in `unsupported()`).
// A `CharacterUpdater` must outlive the `PersoSystem` it drives (the `Perso` driver hosts reference it).
class CharacterUpdater {
 public:
  CharacterUpdater(PersoSystem& persos, CharacterHost& host);

  CharacterGlobals globals;
  PlayerController controller;
  MdState md;
  MdQueue mdQueue;
  // Character physics (collisions, gravity); when set, `FollowCharacterPath` uses it instead of `CharacterHost`.
  CharacterPhysics* physics = nullptr;
  // `g_dwInputRepeatCounter`: input reads per frame, shared by all drivers.
  uint32_t inputRepeatCounter = 0;
  int activeDuelPerso = -1;  // `g_pActiveDuelPersoSceneObject` (index into the `Perso` array)
  // Copied into each driver created afterwards (`CharacterControl::finishOnExactEnd`): on in the game window, off in trace replays.
  bool finishOnExactEnd = false;
  // Duel collision grid, fed by the fighters' animation (`UpdateObjectAnimation`, DuelAI state).
  Duel* duel = nullptr;
  // Message handler observer (trace event 19, `md` module): called before and after each player handler.
  std::function<void(Md id, bool before, const Perso& player)> onMessage;

  // `RegisterPersoBankList` (0x45a700) for one character: gives it its movement graph and starts the first table's start
  // movement. The character must be loaded (`PersoSystem::load`). The player (`PersoSystem::activeSceneIndex`) is never
  // blended. False if the graph has no table or start movement.
  bool startControl(int slot, std::shared_ptr<const formats::CtlFile> ctl, bool inputEnabled = true);

  // `UpdateAllCharacters` (0x4681c0): one frame.
  void update();
  // One frame of a character's driver (`UpdateCharacterControl`); `error` is the original's failure message.
  void updateControl(Perso& p, const char* error);

  // `FollowCharacterPath` (0x466580): driver, collisions, physics and zones (also called by the shooting player update).
  void followCharacterPath(Perso& p);

  PersoSystem& persos() { return persos_; }
  CharacterHost& host() { return host_; }

 private:
  friend class PersoControlHost;

  void runQueuedMessages(Perso& p);
  void freeHeadLook(Perso& p, int slot);
  void dialogueMenu();

  PersoSystem& persos_;
  CharacterHost& host_;
};

}  // namespace omikron::game
