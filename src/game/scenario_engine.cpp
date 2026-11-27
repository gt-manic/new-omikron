#include "game/scenario_engine.h"

#include "core/orig_addr.h"
#include "game/perso_moves.h"

namespace omikron::game {

ScenarioEngine::ScenarioEngine(World& world, vm::TagVm& vm, SceneSlots& slots, AreaTransition& transitions, ScenarioZones& zones, Host* host)
    : world_(world), vm_(vm), slots_(slots), transitions_(transitions), zones_(zones), host_(host ? host : &defaultHost_) {
  world_.attachScenario(this);
}

// Called by `RenderGameFrame` (mode 1 each frame outside demo, modes 2 and 3 on return from the menu), `Initialize3DEngine` and
// `ShutdownGameSystems`. Loading a pending save keeps the player's control slot (`Perso+0x18C`); the host does that.
int ScenarioEngine::run(int scenarMode) {
  ORIG_ADDR(0x00408410);  // RunScenarMode
  if (vm_.sceneSlotTagContext == nullptr && pendingScenarioId != -1) {
    host_->loadScenarioFromSave(pendingScenarioId);
    pendingScenarioId = -1;
    host_->startScreenFlash(0xFFFFFF, 0xF);
  }
  if (scenarMode < 0 || scenarMode > 4) fail("ScenarEngine " + std::to_string(scenarMode));
  return update(scenarMode);
}

void ScenarioEngine::resetTransitionRecord() {
  vm_.area = vm::TagVm::AreaTransitionRecord{};
  vm_.area.lastTime = vm_.host().elapsedTime();
}

// Modes 2, 3 and 4 only handle their own state; the rest is behind `Host`. The second argument pushed by callers is never read.
// Returns 1, or 0 in mode 1 when loading the other slot just unblocked or started an area transition (the "turn CD" flag is
// then off).
int ScenarioEngine::update(int scenarMode) {
  ORIG_ADDR(0x00407dc0);  // UpdateScenarMode
  switch (scenarMode) {
    case 0:
      host_->seedScenarioStart();
      resetTransitionRecord();
      mode = 1;
      return 1;
    case 1:
      break;
    case 2:
      host_->loadScenarioStart();
      return 1;
    case 3:
      if (mode == 3) {
        host_->endDialogue();
        mode = 1;
      }
      host_->swapActiveScene();
      objectSearchIndex = -1;
      resetTransitionRecord();
      return 1;
    case 4:
      host_->freeScenarioData();
      return 1;
    default:
      return 1;
  }

  if (cinematicSceneActive) {
    update(3);
    cinematicSceneActive = false;
    update(2);
    host_->startScreenFlash(0xFFFFFF, 0xF);
  }
  if (mode == 0) {
    mode = 1;
    return 1;
  }
  if (mode != 1) return 1;

  updateBlocks();
  for (size_t i = 0; i < vm::kTagPoolSize; ++i) {
    vm::TagContext* ctx = vm_.context(i);
    if (ctx == nullptr) continue;
    vm_.advance(*ctx);
    ctx = vm_.context(i);  // may have been freed: the original rereads the slot and `RunTagScript(NULL)` does nothing
    if (ctx == nullptr) continue;
    auto run = vm_.run(*ctx);
    if (!run.ok()) fail(run.error());
  }
  if (auto e = transitions_.endOfFrame()) fail(e->message);
  return transitions_.frameResult() ? 1 : 0;
}

// First half of mode 1: the block slot machine, then the fallback for an action without a zone.
void ScenarioEngine::updateBlocks() {
  ScenarioBlocks& blocks = zones_.blocks;
  actionCount = 0;
  tagActive = true;
  // A context pointer the original would leave dangling (freed outside `AdvanceTagContextState`) is treated as null.
  auto owned = [&](vm::TagContext* ctx) { return vm_.owns(ctx) ? ctx : nullptr; };

  for (ScenarioBlocks::Slot& slot : blocks.slots) {
    if (slot.tag == -1) continue;
    const std::optional<SceneSlots::ZoneHit> hit = slots_.findZoneByTag(slot.tag);
    switch (slot.state) {
      case 1: {
        vm::TagContext* ctx = owned(slot.context);
        if (ctx == nullptr || ctx->tagId != slot.tag || ctx->paramRing[0] != vm::kTagParamFree) {
          if (!hit) {  // zone is gone: the original reads address 0
            fail("Scenario block: zone of tag " + std::to_string(slot.tag) + " no longer exists");
            slot.state = 3;
            break;
          }
          const SceneSlots::Slot& scene = slots_.slot(hit->slot);
          const std::span<const uint8_t> code = hit->inLinkedScene ? std::span<const uint8_t>(scene.linkedScene->record) : std::span<const uint8_t>(scene.area->record);
          ctx = vm_.createContext(static_cast<uint8_t>(slot.sceneSlot), code, hit->zone->scriptMode[0], hit->zone->scriptMode[1], hit->zone->scriptMode[2]);
          slot.context = ctx;
          if (ctx == nullptr) {
            fail("Scenario block: tag context pool full");
            slot.state = 3;
            break;
          }
          ctx->tagId = slot.tag;
        } else {
          // The player came back before the context was freed: cancel the pending free.
          ctx->paramRing[0] = 0;
          --ctx->paramCount;
        }
        if (!hit) {
          fail("Scenario block: zone of tag " + std::to_string(slot.tag) + " no longer exists");
          slot.state = 3;
          break;
        }
        if (hit->zone->scriptMode[0] != 0) vm_.addParam(*ctx, vm::kTagParamEntry1);
        slot.state = 3;
        break;
      }
      case 2: {
        bool ran = false;
        vm::TagContext* ctx = nullptr;
        if (actionPending) {
          ctx = owned(slot.context);
          if (ctx != nullptr && ctx->entry[1] != 0) {
            if (!host_->playerHoldsObject()) {
              auto r = vm_.executeBlock(*ctx);
              if (!r.ok()) {
                fail(r.error());
              } else {
                if (r.value() != 0) tagActive = false;
                ran = true;
                ++actionCount;
              }
            } else {
              auto r = vm_.resumeOpcodes(*ctx);
              if (!r.ok()) {
                fail(r.error());
              } else if (r.value() != 0) {
                ran = true;
                ++actionCount;
              } else if (host_->playerShooting()) {
                ran = true;
                ++actionCount;
                tagActive = true;
              }
            }
          }
        }
        if (ran) {
          if (vm_.addParam(*ctx, vm::kTagParamEntry2)) ++vm_.activeScriptDepth;
          if ((static_cast<uint16_t>(slot.tag) & 0x8000) != 0) {  // one-shot zone: state 2 never comes back
            slot.state = 5;
            break;
          }
        }
        slot.state = 3;
        break;
      }
      case 3:
      case 5: {
        if (vm::TagContext* ctx = owned(slot.context)) {
          vm_.addParam(*ctx, vm::kTagParamEntry3);
          vm_.addParam(*ctx, vm::kTagParamFree);
        }
        --blocks.activeCount;
        slot.tag = -1;
        slot.state = 0;
        if (blocks.activeCount < 0) blocks.activeCount = 0;
        break;
      }
      case 4:
        slot.state = 5;
        break;
      default:
        break;
    }
  }

  // An action no zone script answered: without an object, event 0x1A; with one, the object's gesture.
  if (actionPending && actionCount == 0) {
    if (!host_->playerHoldsObject()) {
      if (tagActive && !host_->demoMode()) {
        if (auto e = slots_.addZone(0x1A, slots_.activeSlot, 0)) fail(e->message);  // 3rd arg: stack garbage in the original, unused by 0x1A
      }
    } else if (!host_->playerShooting() && !host_->playerCombatComplete()) {
      host_->triggerPersoAction();
    }
  }
  actionPending = false;
}

// Command 6 `CheckScenarioActive`. `ExecuteScenarCommand` (0x4083f0) does nothing in demo mode.
bool ScenarioEngine::checkScenarioActive(int arg) {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode
  if (host_->demoMode()) return false;
  if (mode == 3) return false;
  if (arg == 4 && zones_.blocks.activeCount != 0) {
    actionPending = true;
    return true;
  }
  return false;
}

// Commands 4 `CompleteCameraWait` and 5 `SetScenarioVariable` (callers `UpdateCameraAudioSwitch`, `ResumeGame`).
// Deviation: with no context the original reads address 0; here the command does nothing.
void ScenarioEngine::completeCameraWait(int poolSlot) {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode
  if (host_->demoMode() || poolSlot < 0 || poolSlot >= static_cast<int>(vm::kTagPoolSize)) return;
  vm::TagContext* ctx = vm_.context(static_cast<size_t>(poolSlot));
  if (ctx != nullptr && ctx->state == vm::kTagStateCameraWait) ctx->state = vm::kTagStateRunning;
}

// `LoadDialogFile` writes `g_nScenarioMode`; command 0x3F `EndDialogue` restores it. No context runs in between; the rest of the
// dialogue is behind `Host`.
void ScenarioEngine::startDialogue(int dialogIndex) {
  ORIG_ADDR(0x00401800);  // LoadDialogFile
  mode = 3;
  host_->loadDialogue(dialogIndex);
}

void ScenarioEngine::endDialogue() {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode
  host_->endDialogue();
  mode = 1;
}

void ScenarioEngine::loadPersoAnimBank() {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode
  if (host_->demoMode()) return;
  for (size_t i = 0; i < vm::kTagPoolSize; ++i) {
    vm::TagContext* ctx = vm_.context(i);
    if (ctx != nullptr && ctx->state == vm::kTagStateDuel) {
      ctx->state = vm::kTagStateRunning;
      break;
    }
  }
  host_->loadPersoAnimBank();
}

void ScenarioEngine::setScenarioVariable(int poolSlot, int32_t value) {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode
  if (host_->demoMode()) return;
  if (pendingScenarioVariable != -1) {
    if (!world_.scenario().setScenarioVariable(pendingScenarioVariable, value)) fail("SetScenarioVariable: variable " + std::to_string(pendingScenarioVariable) + " outside the scenario state");
    pendingScenarioVariable = -1;
  }
  vm::TagContext* ctx = poolSlot >= 0 && poolSlot < static_cast<int>(vm::kTagPoolSize) ? vm_.context(static_cast<size_t>(poolSlot)) : nullptr;
  const bool sceneContext = ctx != nullptr && vm_.sceneSlotTagContext == ctx;
  if (ctx != nullptr) ctx->state = vm::kTagStateRunning;
  if (sceneContext && value != 0) vm_.sceneSlotTagContext = nullptr;
}

void ScenarioEngine::zonesChanged() {
  ORIG_ADDR(0x00406560);  // AddSceneZonesToCollision
  if (!zones_.rebuild(slots_, world_.scenario())) fail("AddSceneZonesToCollision: cant add zone !");
  zones_.purgeContexts(slots_, vm_);
}

// `RunTagScript` (0x406460), end of a mode 2 script. The VM has already checked the depth is zero.
void ScenarioEngine::maybeTriggerPersoAction() {
  if (host_->playerHoldsObject() && !host_->playerShooting() && !host_->playerCombatComplete()) host_->triggerPersoAction();
}

void ScenarioEngine::contextFreed(const vm::TagContext& ctx) {
  if (ctx.tagId != -1) zones_.blocks.forgetContext(&ctx);
}

bool PersoScenarioHost::playerHoldsObject() {
  const Perso* player = persos_.player();
  return player != nullptr && player->active != 0 && player->objectRecord != -1;
}

bool PersoScenarioHost::playerShooting() {
  const Perso* player = persos_.player();
  return player != nullptr && player->state == PersoState::Shooting;
}

bool PersoScenarioHost::playerCombatComplete() {
  const Perso* player = persos_.player();
  return player != nullptr && player->state == PersoState::CombatComplete;
}

void PersoScenarioHost::triggerPersoAction() {
  globals_.persoActionRequest = -1;
  triggerPersoBankMove(persos_, host_, globals_, demo);
}

}  // namespace omikron::game
