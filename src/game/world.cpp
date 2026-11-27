#include "game/world.h"

#include "game/duel.h"
#include "game/shooter.h"

#include <cstring>
#include <string>

#include "core/orig_addr.h"

namespace omikron::game {

// Opcodes handled here:
//   0x40 EnableTagZone (0x403780) / 0x41 DisableTagZone (0x4037f0): `SetTagZoneEnabled(tag, 1/0)` then `AddSceneZonesToCollision`
//   0x57 EnableTagAddress (0x404330) / 0x58 DisableTagAddress (0x404390): `SetTagAddressEnabled(address, 1/0)`
//   0x47 LoadTagLinkedScene (0x403950), 0x48 UnloadTagLinkedScene (0x403af0): slot registry (game/scene_slots)
//   0x38, 0x3B, 0x3C, 0x4E, 0x4F, 0x56, 0x5D, 0x68, 0x69: active characters (game/tag_characters)
//   0x2D SwitchTagArea (0x402ab0), 0x2F HandleAreasTag (0x402d20), 0x30 StartTagAreaTransition (0x402e10), 0x39 ActivateTagAreaScene
//   (0x4030e0), 0x3A LoadTagAreaScene (0x4031e0) and the effect of `AddTagContextParam(ctx, 3)`: area transition (game/area_transition)
// The collision rebuild and context purge of `AddSceneZonesToCollision` are done by the `zonesChanged` observer
// (`ScenarioEngine::zonesChanged`, attached by `GameLoop`).
Result<vm::TagWorldResult> World::world(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x0040d540);  // SetTagZoneEnabled
  ORIG_ADDR(0x0040b090);  // SetTagAddressEnabled

  switch (call.opcode) {
    case 0x40:
    case 0x41:
      if (!scenario_.setTagZoneEnabled(static_cast<uint32_t>(call.args[0]), call.opcode == 0x40)) {
        return fail("World: zone " + std::to_string(call.args[0]) + " outside the scenario state");
      }
      if (listener_) listener_->zonesChanged();
      return vm::TagWorldResult{};
    // 0x88 StartTagCameraShake (0x405b10): shakes the current camera (duration, integer amplitude) unless a tag block is inhibited.
    case 0x88:
      if (listener_) listener_->cameraShake(static_cast<float>(static_cast<int16_t>(call.args[0])), static_cast<int16_t>(call.args[1]));
      return vm::TagWorldResult{};
    case 0x57:
    case 0x58:
      if (!scenario_.setAddressEnabled(call.args[0], call.opcode == 0x57)) {
        return fail("World: address " + std::to_string(call.args[0]) + " outside the scenario state");
      }
      return vm::TagWorldResult{};
    // Object lists: 0x31 HandleObjectCheckTag (0x40a440; list, object, variable: 1 if the object is in the list, else 0),
    // 0x32 AddTaggedObject (0x40a4d0; list, object: nothing for the log and stock if already there; inserted unless consumed, see
    // `ObjectLists::acceptsInsertion`), 0x33 HandleObjectRemoveTag (0x40a5a0) and 0x34 RemoveTaggedObjectsByFlag (0x40a6a0).
    case 0x31:
    case 0x32:
    case 0x33:
    case 0x34: {
      const int list = call.args[0];
      if (!lists_.catalog) {  // no lists without an object catalogue (`IAM\\OBJECT`), i.e. outside a game
        ++unsupported_[call.opcode];
        return vm::TagWorldResult{};
      }
      if (list < 0 || list >= ObjectLists::kCount) return fail("World: no object list " + std::to_string(list));
      const int id = call.args[1];
      switch (call.opcode) {
        case 0x31:
          if (!scenario_.setScenarioVariable(call.args[2], lists_.find(list, id) < 0 ? 0 : 1)) return fail("World: variable " + std::to_string(call.args[2]) + " outside the scenario state");
          break;
        case 0x32: {
          if ((list == 2 || list == 3) && lists_.find(list, id) >= 0) break;
          const ObjectLists::Header* header = lists_.catalog ? lists_.catalog(id) : nullptr;
          if (header == nullptr) return fail("World: object " + std::to_string(id) + " missing from IAM\\OBJECT");
          if (lists_.acceptsInsertion(list, *header)) lists_.insert(list, id);
          break;
        }
        case 0x33: lists_.remove(list, id); break;
        default: lists_.removeTagged(list, id); break;
      }
      return vm::TagWorldResult{};
    }
    // 0x47 LoadTagLinkedScene (area, scene) and 0x48 UnloadTagLinkedScene (area): an area's linked scene (slot registry).
    case 0x47:
    case 0x48:
      if (scenes_) {
        const uint32_t areaId = static_cast<uint32_t>(call.args[0]);
        const auto status = call.opcode == 0x47 ? scenes_->loadLinkedScene(areaId, call.args[1]) : scenes_->unloadLinkedScene(areaId, call.ctx);
        if (status) return fail(status->message);
        return vm::TagWorldResult{};
      }
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    // Area transition: operands already resolved by the VM; 0x39 and 0x3A get the raw object, the camera duration and the flag.
    case 0x2D:
    case 0x2F:
    case 0x30:
    case 0x39:
    case 0x3A:
    case vm::kTagWorldAddParamAreaTransition:
      if (transitions_) return transitionOpcode(call);
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    // Scenario camera: only the script-blocking condition (state 7, waiting for the camera transition) belongs to the VM; the camera
    // itself is behind `Listener::cameraCut`.
    case 0x5F:
    case 0x60:
    case 0x7E:
      return cameraOpcode(call);
    // 0x3F PlayTagPlayerTrack (0x403730) and 0x59 AwaitTagPlayerTrack (0x4043f0): `StartPersoAnimationTrack`. The VM sets the
    // latter's context state 4.
    // 0x46 ShowTagI2DBitmap (0x403860): `g_nPendingScenarioVariable` gets the third operand, the screen is loaded
    // (`SetGlobalI2DBitmapSlot`); state 6 and the start menu (screen 0x1D) scene context are set by the VM.
    case 0x46:
      if (listener_ && listener_->showI2DBitmap(call.args[0], call.ctx.poolSlot, call.args[1], call.args[2])) return vm::TagWorldResult{};
      ++unsupported_[call.opcode];  // no screen host
      return vm::TagWorldResult{};
    case 0x3F:
    case 0x59:
      if (listener_) listener_->startPersoAnimation(static_cast<uint32_t>(static_cast<uint16_t>(call.args[0])), call.opcode == 0x59 ? call.ctx.poolSlot : -1);
      return vm::TagWorldResult{};
    // 0x3D LoadTagDialog (0x403560): `LoadDialogFile` (0x401800) loads the dialogue and sets `g_nScenarioMode` to 3.
    case 0x3D:
      if (scenarioHooks_) {
        scenarioHooks_->startDialogue(call.args[0]);
        return vm::TagWorldResult{};
      }
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    // 0x3E StartTagDuel (0x4035d0): `game/duel`.
    case 0x3E:
      if (duel_) return duel_->startTagDuel(call);
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    // 0x50 StartTagSpawnSearch (0x403e80): first-person shooting (`game/shooter`).
    case 0x50:
      if (shooter_) return shooter_->startSpawnSearch(call);
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    // 0x52 TriggerTagCharacterAction (0x403fb0) and 0x54 HandleCharactersCombatTag (0x404090): shooting opponents (`game/shooter`).
    case 0x52:
      if (shooter_) return shooter_->triggerCharacterAction(call);
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    case 0x54:
      if (shooter_) return shooter_->combatTag(call);
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    // 0x51 EndTagFight (0x403f10): end of the fight.
    case 0x51:
      if (duel_) return duel_->endTagFight(call);
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    // Scenario stopwatch (`game/game_timer`): 0x6E `ResetTagGameTimer` (0x405340), 0x6F `SuspendTagGameTimer` (0x405350),
    // 0x70 `ReactivateTagGameTimer` (0x405360), 0x71 `SetTagTimerLimitSeconds` (0x405370; sets the duration in seconds, waits for
    // nothing), 0x72 `SetTagGameTimerFlags` (0x4053d0), 0x73 `QueryTagGameTimerElapsed` (0x405420).
    case 0x6E:
    case 0x6F:
    case 0x70:
    case 0x71:
    case 0x72:
    case 0x73:
      return timerOpcode(call);
    // Object lists: 0x80 `MoveTagObjectsBetweenLists`, 0x94 `SaveTagObjectSnapshot`, 0x95 `RestoreTagObjectSnapshot`.
    case 0x80:
    case 0x94:
    case 0x95:
      return listOpcode(call);
    // 0x98 `StartTagCinematicScene` (0x406090): `g_dwCinematicSceneActive` = 1.
    case 0x98:
      if (scenarioHooks_) {
        scenarioHooks_->startCinematicScene();
        return vm::TagWorldResult{};
      }
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    // 0x6A `SetTagCombatFlag` (0x405300) / 0x6B `ClearTagCombatFlag` (0x405310): bit 0x8000 of the combat slots (`game/shooter`);
    // 0x74 `ResetTagInventory` (0x4050e0) and 0x75 `ResetTagSpawn` (0x405130): shooting restart.
    case 0x6A:
    case 0x6B:
      if (shooter_) {
        shooter_->setCombatFlag(call.opcode == 0x6A);
        return vm::TagWorldResult{};
      }
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    case 0x74:
    case 0x75:
      if (shooter_) {
        if (auto e = call.opcode == 0x74 ? shooter_->resetInventory() : shooter_->resetSpawn()) return fail(e->message);
        return vm::TagWorldResult{};
      }
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    // 0x67 `PlayTagMusic` (0x404fb0): the track (first operand) starts only if it is not already `g_nScenarioMusicTrackId`, via
    // `PlayMusicTrack(track, second operand)` (non-zero: looped, 2 s fade-in); the third operand only drives async loading.
    // 0x92 `EnableTagRadar` (0x405f00) / 0x93 `DisableTagRadar` (0x405f20): `g_dwRadarEnabled`.
    case 0x67:
      if (scenes_) {
        const int16_t track = static_cast<int16_t>(call.args[0]);
        if (scenes_->musicTrack != track) {
          // Third operand zero: music is read in 64 KB chunks if the current async file is already music (`GetAsyncFileType() == 2`);
          // then `SetAsyncLoadChunkSize(0)`.
          if (call.argCount > 2 && call.args[2] == 0 && scenes_->hooks().asyncFileType() == 2) scenes_->hooks().setAsyncChunkSize(2);
          scenes_->hooks().playAreaMusic(track, call.argCount > 1 ? static_cast<int16_t>(call.args[1]) : 1);
          scenes_->hooks().setAsyncChunkSize(0);
          scenes_->musicTrack = track;
        }
        return vm::TagWorldResult{};
      }
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    case 0x92:
    case 0x93:
      radarEnabled = call.opcode == 0x92;
      return vm::TagWorldResult{};
    // 0x8E `InsertTagBestTimeAndShowScores` (0x405cd0): the time in the second operand's variable enters the best times (page of the
    // third) and the best scores screen opens; not in the resume pass (`g_dwTagBlockActive` = 1), the interpreter only forwards it
    // in the execution pass.
    case 0x8E:
      if (listener_ && listener_->insertBestTime(call.args[0], call.args[1], call.args[2])) return vm::TagWorldResult{};
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    // 0x35 `DebugPrintTagCameraName` (0x402e80): a debug trace in the original, no effect.
    case 0x35:
      return vm::TagWorldResult{};
    // Presentation (interpreted by the display, audio or UI host): 0x5C message, 0x5E image, 0x76 color fade, 0x77 flash, 0x83 music
    // volume, 0x84 / 0x85 screen fade, 0x86 / 0x87 active 3DO scene restored / hidden, 0x89 `StopTagCutscene` (`HandleObjectTickEvent`:
    // closes open screens, relayed by the session), 0x90 voice, 0x96 / 0x97 render backend, 0x7A / 0x7B scene sound emitter and
    // effect paths (`SetScenePathActiveById`: `LoadEffectFile`, `BuildSceneSoundEmitters`).
    case 0x5C:
    case 0x5E:
    case 0x76:
    case 0x77:
    case 0x7A:
    case 0x7B:
    case 0x83:
    case 0x84:
    case 0x85:
    case 0x86:
    case 0x87:
    case 0x89:
    case 0x90:
    case 0x96:
    case 0x97:
      if (listener_ && listener_->presentation(call.opcode, std::span<const int32_t>(call.args.data(), call.argCount), call.ctx)) return vm::TagWorldResult{};
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    // Active and scene characters: `game/tag_characters`.
    case 0x2E:
    case 0x38:
    case 0x3B:
    case 0x3C:
    case 0x42:
    case 0x43:
    case 0x44:
    case 0x36:
    case 0x45:
    case 0x49:
    case 0x4B:
    case 0x4C:
    case 0x4D:
    case 0x4E:
    case 0x4F:
    case 0x56:
    case 0x5A:
    case 0x5B:
    case 0x5D:
    case 0x62:
    case 0x68:
    case 0x69:
    case 0x7F:
    case 0x81:
    case 0x82:
    case 0x8A:
    case 0x8B:
      if (characters_) return characters_->opcode(call);
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
    default:
      ++unsupported_[call.opcode];
      return vm::TagWorldResult{};
  }
}

// `SetTagCameraEntity` (0x404940), `WaitTagCameraEntity` (0x404af0), `SetTagCameraSceneWait` (0x405630). Unknown entity: nothing.
// 0x5F: never waits (end of transition -1). 0x60: a mode-4 entity (+0x1A) halves the duration (integer); zero duration does not
// block. 0x7E: always state 7. The context's 0x10 flag and the execution pass belong to the VM.
Result<vm::TagWorldResult> World::cameraOpcode(const vm::TagWorldCall& call) {
  if (scenes_ == nullptr) {
    ++unsupported_[call.opcode];
    return vm::TagWorldResult{};
  }
  const formats::CameraRecord* entity = scenes_->findCameraEntity(static_cast<int16_t>(call.args[0]));
  if (entity == nullptr) return vm::TagWorldResult{};
  Listener::CameraCut cut;
  cut.opcode = call.opcode;
  cut.entity = entity;
  cut.sceneSlot = call.ctx.sceneSlot;
  switch (call.opcode) {
    case 0x5F:
      cut.duration = static_cast<int16_t>(call.args[1]);
      cut.easing = 1;
      break;
    case 0x60: {
      int duration = static_cast<int16_t>(call.args[1]);
      if (entity->mode == 4) duration /= 2;
      cut.duration = duration;
      cut.easing = (static_cast<int16_t>(call.args[2]) >> 1) & 0x10;
      if (duration != 0) {
        call.ctx.state = vm::kTagStateCameraWait;
        cut.endCommand = call.ctx.poolSlot;
      }
      break;
    }
    default:  // 0x7E
      cut.sceneRecord = static_cast<int16_t>(call.args[1]);
      cut.duration = static_cast<int16_t>(call.args[2]);
      cut.easing = 1;
      call.ctx.state = vm::kTagStateCameraWait;
      cut.endCommand = call.ctx.poolSlot;
      break;
  }
  if (listener_) listener_->cameraCut(cut);
  return vm::TagWorldResult{};
}

// The six stopwatch handlers, 0x405340 to 0x405420; see `GameTimer` for the states. 0x71: the (resolved) operand is seconds,
// times 1000 as unsigned; 0x73: the scenario variable gets the elapsed time.
Result<vm::TagWorldResult> World::timerOpcode(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00405340);  // ResetTagGameTimer
  const uint32_t now = gameTimeMs ? gameTimeMs() : 0;
  switch (call.opcode) {
    case 0x6E: timer_.reset(); break;
    case 0x6F: timer_.halt(); break;
    case 0x70: timer_.resume(now); break;
    case 0x71: timer_.setDuration(static_cast<uint32_t>(call.args[0]) * 1000u); break;
    case 0x72: timer_.setFlags(static_cast<uint32_t>(call.args[0])); break;
    default: {
      uint32_t elapsed = 0;
      timer_.elapsed(now, elapsed);
      if (!scenario_.setScenarioVariable(call.args[0], static_cast<int32_t>(elapsed))) return fail("World: QueryTagGameTimerElapsed variable " + std::to_string(call.args[0]) + " outside the scenario state");
      break;
    }
  }
  return vm::TagWorldResult{};
}

// 0x80 (source list, destination list, count variable, result variable): the count is the variable's value (-1: all), capped by
// the source content and the destination room; each object moves from the source head to the destination head (order reverses);
// the result variable (unless -1) gets the moved count. 0x94 copies the inventory (list 0) and the five words of the active state at
// +0x104; 0x95 empties the inventory, reinserts the copied ids one by one at the head (order reverses too; with a full inventory the
// original loop reads up to the 19th word, the first of the five copied words), then restores the five words.
Result<vm::TagWorldResult> World::listOpcode(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00405810);  // MoveTagObjectsBetweenLists
  if (call.opcode == 0x80) {
    const int from = call.args[0];
    const int to = call.args[1];
    if (from < 0 || from >= ObjectLists::kCount || to < 0 || to >= ObjectLists::kCount) return fail("World: MoveTagObjectsBetweenLists has no list " + std::to_string(from < 0 || from >= ObjectLists::kCount ? from : to));
    const auto asked = scenario_.getScenarioVariable(call.args[2]);
    if (!asked.ok()) return fail("World: MoveTagObjectsBetweenLists: " + asked.error());
    int n = asked.value();
    if (n == -1) n = lists_.count(from);
    if (lists_.count(from) < n) n = lists_.count(from);
    if (lists_.capacity(to) - lists_.count(to) < n) n = lists_.capacity(to) - lists_.count(to);
    for (int i = 0; i < n; ++i) {
      lists_.insert(to, lists_.slot(from, 0));
      lists_.removeAt(from, 0);
    }
    if (call.args[3] != -1 && !scenario_.setScenarioVariable(call.args[3], n)) return fail("World: MoveTagObjectsBetweenLists variable " + std::to_string(call.args[3]) + " outside the scenario state");
    return vm::TagWorldResult{};
  }
  auto record = scenario_.activePersoRecordMutable();
  if (record.size() < 0x10E) return fail("World: no active profile record");
  if (call.opcode == 0x94) {
    ORIG_ADDR(0x00405f40);  // SaveTagObjectSnapshot
    int i = 0;
    for (; i < lists_.count(0); ++i) snapshot_[static_cast<size_t>(i)] = lists_.slot(0, static_cast<size_t>(i));
    for (; i < 0x12; ++i) snapshot_[static_cast<size_t>(i)] = -1;
    for (size_t k = 0; k < 5; ++k) {
      int16_t v;
      std::memcpy(&v, record.data() + 0x104 + 2 * k, 2);
      snapshot_[18 + k] = v;
    }
    return vm::TagWorldResult{};
  }
  ORIG_ADDR(0x00405fc0);  // RestoreTagObjectSnapshot
  while (lists_.count(0) != 0) lists_.removeAt(0, 0);
  if (snapshot_[0] != -1) {
    size_t at = 0;
    do {
      lists_.insert(0, static_cast<int16_t>(snapshot_[at]));
      ++at;
      if (at > 18) break;
    } while (snapshot_[at] != -1);
  }
  for (size_t k = 0; k < 5; ++k) {
    const int16_t v = static_cast<int16_t>(snapshot_[18 + k]);
    std::memcpy(record.data() + 0x104 + 2 * k, &v, 2);
  }
  return vm::TagWorldResult{};
}

Result<vm::TagWorldResult> World::transitionOpcode(const vm::TagWorldCall& call) {
  vm::TagWorldResult result;
  switch (call.opcode) {
    case 0x2D:
      if (auto e = transitions_->switchTagArea(call.ctx, call.args[0])) return fail(e->message);
      break;
    case 0x2F: {
      auto accepted = transitions_->areasTag(call.ctx, call.args[0], call.args[1], call.args[2]);
      if (!accepted.ok()) return fail(accepted.error());
      result.rewind = !accepted.value();
      break;
    }
    case 0x30:
      if (auto e = transitions_->startTagAreaTransition(call.ctx, call.args[0])) return fail(e->message);
      break;
    case 0x39:
    case 0x3A:
      transitions_->activateTagSceneObject(call.ctx, call.args[0], call.args[1], call.args[2], call.opcode == 0x3A);
      break;
    default:  // kTagWorldAddParamAreaTransition
      if (auto e = transitions_->contextReady(call.ctx)) return fail(e->message);
      break;
  }
  return result;
}

}  // namespace omikron::game
