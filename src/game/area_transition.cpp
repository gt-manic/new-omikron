#include "game/area_transition.h"

#include <string>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

Error err(std::string message) { return Error{std::move(message)}; }

using Record = vm::TagVm::AreaTransitionRecord;

}  // namespace

vm::TagContext* AreaTransition::contextAt(int32_t index) {
  if (index < 0 || static_cast<size_t>(index) >= vm::kTagPoolSize) return nullptr;
  return vm_.context(static_cast<size_t>(index));
}

// Ends a transition: all words -1, state 0, timestamp. The original stamps twice (two `GetElapsedTime` calls); only the
// last one matters.
void AreaTransition::reset() {
  vm_.area = Record{};
  vm_.area.lastTime = vm_.host().elapsedTime();
}

// The context waits in state 10 (`kTagStateAreaLoading`, transition in progress) or 9 (`kTagStateAreaPending`, waiting for
// another transition to finish); 1 is running.
Result<bool> AreaTransition::update(Command command, int slot, vm::TagContext& ctx, int32_t newArea, int32_t objectA, int32_t objectB) {
  ORIG_ADDR(0x00408530);  // UpdateAreaTransition
  Record& r = vm_.area;
  vm::TagHost& host = vm_.host();
  auto stamp = [&] { r.lastTime = host.elapsedTime(); };
  // `SwitchAreaSlot(1 - slot, area, -1)`.
  auto loadIntoOtherSlot = [&](int32_t areaId) -> std::optional<Error> {
    if (slot < 0 || slot >= kSceneSlotCount) return err("Area transition: slot " + std::to_string(slot) + " does not exist");
    return slots_.switchAreaSlot(1 - slot, static_cast<uint32_t>(areaId));
  };
  auto activate = [&](int32_t objectId) {
    slots_.hooks().activateSceneObject(objectId, r.currentArea, r.contextIndex, 1);
  };

  switch (command) {
    case Command::Request:
      switch (r.state) {
        case 0:
          r.contextIndex = ctx.poolSlot;
          r.objectA = objectA;
          r.slot = slot;
          r.objectB = objectB;
          r.state = objectA != -1 ? 1 : 3;
          r.currentArea = areaOfSlot(slot);
          r.newArea = newArea;
          if (auto e = loadIntoOtherSlot(newArea)) return fail(e->message);
          ctx.state = vm::kTagStateAreaLoading;
          stamp();
          vm_.activeContextIndex = ctx.poolSlot;
          return true;
        case 1:
          ctx.state = vm::kTagStateAreaPending;
          return false;
        default:
          if (slot == r.slot && ctx.poolSlot == r.contextIndex) return true;
          ctx.state = vm::kTagStateAreaPending;
          return false;
        case 3:
          return true;
        case 4:
          if (newArea != r.newArea) {
            // Another area requested while the first waits: the first context is released (state 5) and replaced, without objects.
            if (vm::TagContext* previous = contextAt(r.contextIndex)) previous->state = 5;
            r.contextIndex = ctx.poolSlot;
            r.newArea = newArea;
            r.objectA = -1;
            r.currentArea = areaOfSlot(slot);
            r.objectB = -1;
            if (auto e = loadIntoOtherSlot(newArea)) return fail(e->message);
            ctx.state = vm::kTagStateAreaLoading;
            r.state = 3;
            stamp();
            vm_.activeContextIndex = ctx.poolSlot;
            return true;
          }
          return false;
        case 8:
          if (objectA == -1) return true;
          ctx.state = vm::kTagStateAreaPending;
          return false;
      }

    case Command::Start:
      if (r.state == 3) {
        r.state = 4;
        stamp();
        return false;
      }
      if (r.state == 8) {
        if (newArea == -1) newArea = inactiveArea();
        slots_.hooks().removeSceneFromActiveList(newArea);
        reset();
        return true;
      }
      return false;

    case Command::ContextReady:
      if (ctx.state == vm::kTagStateAreaPending) {
        if (slot != r.slot || ctx.poolSlot != r.contextIndex) {
          // Waiting on someone else's transition: skip its `0x2F` opcode (7 bytes) and resume.
          ctx.state = vm::kTagStateRunning;
          ctx.cursor += 7;
          return true;
        }
        return false;
      }
      if (r.state == 1) {
        r.state = 2;
        ctx.state = vm::kTagStateAreaLoading;
        stamp();
        return true;
      }
      if (r.state == 5) {
        r.state = 6;
        ctx.state = vm::kTagStateAreaLoading;
        stamp();
        return true;
      }
      if (r.state == 7) {
        activate(r.objectB);
        ctx.state = vm::kTagStateAreaLoading;
        r.state = 9;
        stamp();
        return true;
      }
      return false;

    case Command::Loaded:
      switch (r.state) {
        case 1:
          slots_.hooks().addSceneToActiveList(r.newArea);
          activate(r.objectA);
          r.state = 5;
          ctx.state = vm::kTagStateAreaLoading;
          stamp();
          return false;
        case 3:
          slots_.hooks().addSceneToActiveList(r.newArea);
          r.state = 8;
          ctx.state = vm::kTagStateRunning;
          stamp();
          return false;
        case 4:
          slots_.hooks().removeSceneFromActiveList(inactiveArea());
          [[fallthrough]];
        case 2:
          reset();
          return false;
        default:
          return false;
      }

    case Command::Scene:
      switch (r.state) {
        case 5:
          r.state = 7;
          ctx.state = vm::kTagStateAreaLoading;
          stamp();
          return false;
        case 6:
          activate(r.objectB);
          r.state = 9;
          ctx.state = vm::kTagStateAreaLoading;
          stamp();
          return false;
        case 9:
          slots_.hooks().removeSceneFromActiveList(inactiveArea());
          reset();
          ctx.state = vm::kTagStateRunning;
          return false;
        default:
          return false;
      }
  }
  return false;
}

// Opcode 0x2D (context flag 1 set by the VM). Nothing if the area is already in the active slot; added to the active list
// if it is in the other slot; otherwise loaded into the active slot if empty, else the other one, and the context waits
// (state 8) for the load.
Status AreaTransition::switchTagArea(vm::TagContext& ctx, int32_t areaId) {
  ORIG_ADDR(0x00402ab0);  // SwitchTagArea
  if (areaOfSlot(slots_.activeSlot) == areaId) return std::nullopt;
  int target = slots_.activeSlot;
  if (areaOfSlot(slots_.activeSlot) != -1) target = 1 - slots_.activeSlot;
  if (areaOfSlot(target) != areaId) {
    if (auto e = slots_.switchAreaSlot(target, static_cast<uint32_t>(areaId))) return e;
    ctx.state = vm::kTagStateAreaChange;
    vm_.activeContextIndex = ctx.poolSlot;
    return std::nullopt;
  }
  slots_.hooks().addSceneToActiveList(areaOfSlot(target));
  return std::nullopt;
}

// Opcode 0x2F: requests the neighbouring area, which `UpdateAreaTransition` loads then activates through objects A and B.
Result<bool> AreaTransition::areasTag(vm::TagContext& ctx, int32_t areaId, int32_t objectA, int32_t objectB) {
  ORIG_ADDR(0x00402d20);  // HandleAreasTag
  auto accepted = update(Command::Request, ctx.sceneSlot, ctx, areaId, objectA, objectB);
  if (!accepted.ok()) return fail(accepted.error());
  if (accepted.value()) turnCdOverlay = true;
  return accepted.value();
}

// Opcode 0x30. The `UpdateAreaTransition` result is ignored: the opcode is always consumed.
Status AreaTransition::startTagAreaTransition(vm::TagContext& ctx, int32_t areaId) {
  ORIG_ADDR(0x00402e10);  // StartTagAreaTransition
  auto r = update(Command::Start, slots_.activeSlot, ctx, areaId, -1, -1);
  if (!r.ok()) return Error{r.error()};
  return std::nullopt;
}

// Despite the names, these act on a scene OBJECT (trigger, character or door script), not an area: 0x39 does not bind the
// object to the context (table slot -1), 0x3A binds it to the context's pool slot. Flags (0x10; 0x04 and state 4 for 0x3A)
// are set by the VM.
void AreaTransition::activateTagSceneObject(vm::TagContext& ctx, int32_t objectId, int32_t cameraDuration, int32_t flag, bool load) {
  ORIG_ADDR(0x004030e0);  // ActivateTagAreaScene
  ORIG_ADDR(0x004031e0);  // LoadTagAreaScene
  const int32_t areaId = areaOfSlot(ctx.sceneSlot);
  SceneHooks& hooks = slots_.hooks();
  objectId &= 0xFFFF;  // raw word operand passed as unsigned
  hooks.activateSceneObject(objectId, areaId, load ? ctx.poolSlot : -1, flag);
  if (hooks.objectHasPlayerSlotFlags(objectId, areaId)) hooks.startTransitionCamera(cameraDuration < 0 ? 0 : cameraDuration);
}

// `AddTagContextParam` (0x4063d0), type 3 side effect; see `TagVm::addParam`.
Status AreaTransition::contextReady(vm::TagContext& ctx) {
  auto r = update(Command::ContextReady, ctx.sceneSlot, ctx, -1, -1, -1);
  if (!r.ok()) return Error{r.error()};
  return std::nullopt;
}

// Despite its name, it advances the context's area transition (states 5 -> 7, 6 -> 9, 9 -> idle) and releases a context
// that no longer waits (states 4 and 11).
Status AreaTransition::transitionScene(int contextIndex) {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode, command 3 TransitionScene
  vm::TagContext* ctx = contextAt(contextIndex);
  if (!ctx) return std::nullopt;
  if (ctx->state == 4) {
    ctx->state = vm::kTagStateRunning;
    return std::nullopt;
  }
  if (ctx->state == vm::kTagStateAreaLoaded) {
    slots_.hooks().removeSceneFromActiveList(inactiveArea());
    ctx->state = vm::kTagStateRunning;
    return std::nullopt;
  }
  auto r = update(Command::Scene, slots_.activeSlot, *ctx, -1, -1, -1);
  if (!r.ok()) return Error{r.error()};
  return std::nullopt;
}

// `frameResult_` is false when a transition was just unblocked or started (where `RunScenarMode` returns 0).
Status AreaTransition::endOfFrame() {
  ORIG_ADDR(0x00407dc0);  // UpdateScenarMode, mode 1, end of the context update
  frameResult_ = true;
  auto loaded = slots_.loadSlotAsync(1 - slots_.activeSlot);
  if (!loaded.ok()) return Error{loaded.error()};
  bool result = true;
  if (loaded.value() && vm_.activeContextIndex != -1) {
    vm::TagContext* ctx = contextAt(vm_.activeContextIndex);
    if (!ctx) return err("Area transition: waiting context (slot " + std::to_string(vm_.activeContextIndex) + ") no longer exists");
    if (ctx->state != vm::kTagStateAreaLoading) {
      ctx->state = vm::kTagStateRunning;
    } else {
      auto r = update(Command::Loaded, slots_.activeSlot, *ctx, -1, -1, -1);
      if (!r.ok()) return Error{r.error()};
    }
    vm_.activeContextIndex = -1;
    result = false;
  }
  turnCdOverlay = turnCdOverlay && result;
  frameResult_ = result;
  return std::nullopt;
}

}  // namespace omikron::game
