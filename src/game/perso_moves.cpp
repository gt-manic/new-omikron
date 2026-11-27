#include "game/perso_moves.h"

#include "core/orig_addr.h"
#include "game/animation_math.h"

namespace omikron::game {

// Deviation: a missing table makes the original read address 4 (crash); nothing happens here.
bool configureBankMove(Perso& p, uint32_t tableId) {
  if (!p.control || !p.ctl) return false;
  const formats::CtlTable* table = p.ctl->findTable(tableId);
  if (table == nullptr) return false;
  p.control->startTable(static_cast<int>(table - p.ctl->tables.data()));
  return true;
}

void startPersoDeathState(Perso& p, CharacterHost& host, CharacterGlobals& globals) {
  ORIG_ADDR(0x00468de0);  // StartPersoDeathState
  host.setMusicVolumeTarget(10);  // `g_nMusicVolumeTarget = 10`
  host.note("FlushInputBuffers");
  ++globals.inputFlushes;
  if (p.control) {
    globals.persoDeathRenderBackup = (p.control->flags & CharacterControl::kDisabled) != 0;  // `GetPersoControlRenderFlag`
    p.control->setRenderEnabled(false);
  }
  configureBankMove(p, 400);
  if (p.state == PersoState::ScriptPause) {
    p.state = PersoState::DeathHandled;
  } else {
    p.prevState = p.state;
    p.state = PersoState::Dead;
  }
  if (p.prevState == PersoState::ScriptControlled && p.control) p.control->flags |= CharacterControl::kFrozen;  // `SetPersoControlMovementFrozen(slot, 1)`
}

void endPersoDeathState(Perso& p, CharacterHost& host, CharacterGlobals& globals) {
  ORIG_ADDR(0x00468e80);  // EndPersoDeathState
  host.setMusicVolumeTarget(0);
  configureBankMove(p, 100);
  if (globals.persoDeathRenderBackup && p.control) p.control->setRenderEnabled(true);
  if (p.state == PersoState::DeathHandled) {
    p.prevState = PersoState::Active;
    host.dispatchObjectTick();
  } else {
    p.state = p.prevState;
  }
  if (p.control) p.control->flags &= ~CharacterControl::kFrozen;  // `SetPersoControlMovementFrozen(slot, 0)`
}

// Its by-name twin `StartPersoActionByName` (0x41b600) has no caller. The ScriptControlled player's `pScript` is not carried over.
void startPersoAnimationTrack(Perso& player, CharacterGlobals& globals, MdState& md, uint32_t animationId, int actionSlot) {
  ORIG_ADDR(0x0041b6f0);  // StartPersoAnimationTrack
  const formats::CtlTable* table = player.ctl ? player.ctl->findTable(animationId) : nullptr;
  if (actionSlot != -1) {
    globals.i2dBitmapSlot = actionSlot;
    globals.persoActionRequest = table ? static_cast<int>(table - player.ctl->tables.data()) + 1 : 0;
  }
  if (table != nullptr && player.control) player.control->startTable(static_cast<int>(table - player.ctl->tables.data()));
  player.rotX = 0;
  player.velocity = {0, 0, 0};
  player.moveState = 0;
  player.fallAccum = 0;
  player.fallPeak = 0;
  md.positionInterpolating = 0;
  player.worldMatrix = orientationMatrix(player.rotX, player.yaw, player.rotZ);
}

// `g_dwPersoBankMovePending` starts at 1, so the first call acts. A player holding an object plays table 0x96 when a scenario action
// was requested and no zone answered (role of the table unknown).
void triggerPersoBankMove(PersoSystem& persos, CharacterHost& host, CharacterGlobals& globals, bool demo) {
  ORIG_ADDR(0x0041c770);  // TriggerPersoBankMoveCommand
  Perso* player = persos.player();
  if (player == nullptr) return;  // the original reads `g_pPlayerPerso->…` unchecked
  if (player->state == PersoState::Shooting || globals.persoActionRequest != -1) return;
  if (globals.persoBankMovePending) {
    if (player->objectRecord != -1) {
      configureBankMove(*player, 0x96);
      if (!demo) host.displayTextMessage(2);
    }
    globals.persoBankMovePending = false;
    return;
  }
  globals.persoActionRequest = 0;
  globals.persoBankMovePending = true;
}

// Only caller: `ExecuteMdActionCommand` +0x3d7. Command 0x2B of `ExecuteScenarOpcode` is `AddZoneToScene` (event 0x1A; its other three
// arguments are stack leftovers). The original's `pObjectRecord != 0` is `objectRecord != -1` here.
bool tryStartPersoMove(PersoSystem& persos, CharacterHost& host, CharacterGlobals& globals, Perso& p) {
  ORIG_ADDR(0x00467950);  // TryStartPersoMove
  if (host.scenarioActive4()) return false;
  Perso* player = persos.player();
  if (&p == player && p.objectRecord != -1) {
    if (player->state != PersoState::Shooting) globals.persoActionRequest = -1;
    return true;
  }
  if (p.state == PersoState::Active && configureBankMove(p, 0x2d)) host.addZoneToScene(0x1a);
  return true;
}

// No effect in states DuelAI, Shooting and CombatComplete.
void applyBankMoveFromAnimation(Perso& p, uint32_t tableId) {
  ORIG_ADDR(0x00465340);  // ApplyPersoBankMoveFromAnimation
  const int s = static_cast<int>(p.state);
  if (s < 2 || (3 < s && s != 0xf)) configureBankMove(p, tableId);
}

void startCameraMode(PersoSystem& persos, CharacterHost& host, CharacterGlobals& globals, Perso& p, int mode, int arg) {
  ORIG_ADDR(0x00414de0);  // StartCameraMode
  if (p.state == PersoState::Shooting) return;
  CameraModeRequest& d = globals.cameraDescriptor;
  switch (static_cast<int16_t>(mode)) {
    case 0:
      if (host.cameraMode() != 0x13) return;
      d.transitionDuration = 90.0f;
      d.updateSource = 1;
      break;
    case 0x10:
      if (host.cameraMode() != 0x12) return;
      d.transitionDuration = 30.0f;
      d.updateSource = 0;
      break;
    case 0x12:
      if (host.cameraPivotBindMode() != 0) return;
      if (arg == 0) {
        d.transitionDuration = 30.0f;
        d.updateSource = 1;
      } else {
        d.transitionDuration = 60.0f;
        d.updateSource = 0;
      }
      break;
    case 0x13:
      if (host.cameraMode() != 0x12) return;
      d.transitionDuration = 60.0f;
      d.updateSource = 1;
      break;
    default:
      break;
  }
  d.persoIndex = persos.indexOf(p);
  d.persoIndex2 = d.persoIndex;
  d.easing = 1;
  d.field10 = -1;
  d.mode = mode;
  host.setCameraMode(d);
  if (host.cameraMode() == 0x13) host.suspendCameraUpdate();
}


}  // namespace omikron::game
