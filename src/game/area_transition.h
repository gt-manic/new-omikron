#pragma once

#include <cstdint>
#include <optional>

#include "core/result.h"
#include "game/scene_slots.h"
#include "vm/tag_interpreter.h"

namespace omikron::game {

// Area transition state machine. The game loads the neighbouring area into the other scene slot while the player is still
// in the first, then moves the player across by activating two scene objects (A and B). The state is the 8-word record at
// 0x6a0600 (`vm::TagVm::AreaTransitionRecord`), also read by `AdvanceTagContextState`; `UpdateAreaTransition` (0x408530)
// advances it on five commands:
//
//   Request       0x2F `HandleAreasTag` (area, object A, object B): load the area into the other slot, script waits (state 10)
//   Start         0x30 `StartTagAreaTransition` (area): ends a request without objects (state 3 -> 4, or 8 -> idle)
//   ContextReady  `AddTagContextParam(ctx, 3)` on a waiting context (states 9 and 10): the context's block script is done
//   Loaded        `UpdateScenarMode` mode 1: the other slot finished loading
//   Scene         scenario command 3 `TransitionScene(index)`: the sequence asks for the next step
//
// Record states (`record.state`):
//    0 idle
//    1 loading, with objects: on load, activate A and go to 5
//    2 loading, but the script already finished its block: on load, back to idle without activating anything
//    3 loading, without objects: on load, go to 8 (context released); `Start` before that: 4
//    4 `Start` received before the load ended: on load, remove the other slot's area from the active list (no effect: it was
//      never added) and go idle
//    5 A activated, waiting: `Scene` -> 7, `ContextReady` -> 6
//    6 A activated and block done: `Scene` activates B -> 9
//    7 A activated and sequence advanced: `ContextReady` activates B -> 9
//    8 loaded, without objects: `Start` removes the other slot's scene and goes idle
//    9 B activated: `Scene` removes the other slot's scene, goes idle, releases the context
class AreaTransition {
 public:
  enum class Command : int { Request = 0, Start = 1, ContextReady = 2, Loaded = 3, Scene = 4 };

  AreaTransition(vm::TagVm& vm, SceneSlots& slots) : vm_(vm), slots_(slots) {}

  vm::TagVm::AreaTransitionRecord& record() { return vm_.area; }
  const vm::TagVm::AreaTransitionRecord& record() const { return vm_.area; }

  // `g_dwShowTurnCdOverlay` (0x4E9740): "change CD" indicator, set by `HandleAreasTag` when it accepts a request, cleared by
  // `RenderGameFrame` when `RunScenarMode(1)` returns 0 (the neighbouring area just finished loading).
  bool turnCdOverlay = false;

  // `UpdateAreaTransition` (0x408530): true if the transition advances or is accepted. `ctx`'s state and cursor may change;
  // `newArea`, `objectA`, `objectB` are `Request` operands (-1 otherwise). Errors are where the original crashes or reads out
  // of bounds.
  Result<bool> update(Command command, int slot, vm::TagContext& ctx, int32_t newArea, int32_t objectA, int32_t objectB);

  // Script opcodes, called by `World::world` in the execution pass. `0x2D SwitchTagArea` (0x402ab0).
  Status switchTagArea(vm::TagContext& ctx, int32_t areaId);
  // `0x2F HandleAreasTag` (0x402d20): true if consumed, false if it must run again (cursor moved back by 7).
  Result<bool> areasTag(vm::TagContext& ctx, int32_t areaId, int32_t objectA, int32_t objectB);
  // `0x30 StartTagAreaTransition` (0x402e10).
  Status startTagAreaTransition(vm::TagContext& ctx, int32_t areaId);
  // `0x39 ActivateTagAreaScene` (0x4030e0, `load` false) and `0x3A LoadTagAreaScene` (0x4031e0, `load` true): activates the
  // object in the script slot's scene, with a camera transition if it has a player flag. `objectId` is raw (16 bits).
  void activateTagSceneObject(vm::TagContext& ctx, int32_t objectId, int32_t cameraDuration, int32_t flag, bool load);

  // `AddTagContextParam(ctx, 3)` on a context waiting for an area (`ContextReady`).
  Status contextReady(vm::TagContext& ctx);
  // Scenario command 3 `TransitionScene(index)` (`ExecuteScenarOpcode`, 0x4067d0); `contextIndex` is a pool slot.
  Status transitionScene(int contextIndex);
  // End of the context update of `UpdateScenarMode` (mode 1, 0x407dc0): advances the other slot's load and, once done with a
  // context waiting (`activeContextIndex`), unblocks or advances the transition. Updates `turnCdOverlay`.
  Status endOfFrame();
  // What `RunScenarMode(1)` returns to `RenderGameFrame` after the last `endOfFrame`: false when a transition was just
  // unblocked or started (the other slot just finished loading).
  bool frameResult() const { return frameResult_; }

 private:
  vm::TagContext* contextAt(int32_t index);
  // -1 when empty. Deviation: out of the two slots the original reads adjacent memory; we return -1.
  int32_t areaOfSlot(int slot) const { return slot < 0 || slot >= kSceneSlotCount ? -1 : static_cast<int32_t>(slots_.slot(slot).areaId); }
  int32_t inactiveArea() const { return areaOfSlot(1 - slots_.activeSlot); }
  void reset();

  vm::TagVm& vm_;
  SceneSlots& slots_;
  bool frameResult_ = true;
};

}  // namespace omikron::game
