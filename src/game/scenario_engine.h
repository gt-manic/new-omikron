#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "game/area_transition.h"
#include "game/character_host.h"
#include "game/perso.h"
#include "game/scenario_zones.h"
#include "game/scene_slots.h"
#include "game/world.h"
#include "vm/tag_interpreter.h"

namespace omikron::game {

// Scenario engine (`RunScenarMode` 0x408410 -> `UpdateScenarMode` 0x407dc0, modes 0 to 4), called by `RenderGameFrame`. In mode 1,
// once per frame before characters update, it advances the 16 scenario block slots (`ScenarioBlocks`, filled by
// `ScanScenarioZones` from the previous frame), the pool tag contexts and the loading of the other scene slot
// (`AreaTransition::endOfFrame`).
//
// Block state machine (one slot per action zone the player is in), run in slot order:
//   1  new zone: create the zone context (or take back the one a recent exit was about to free), run its entry script (mode 1) -> 3
//   2  player in the zone and just refreshed: if an action is pending, run the action script (mode 2) -> 3 (5 for a one-shot zone)
//   3  not refreshed since the previous frame (player left): run the exit script (mode 3), then free the context (4); slot is free
//   4  refreshed during state 5 -> 5     5  one-shot zone after its action: as 3
// Then, if an action was pending and no action script ran: a player without an object fires event 0x1A (`AddZoneToScene`), one
// holding an object starts its gesture (`TriggerPersoBankMoveCommand`). Finally each pool context advances
// (`AdvanceTagContextState`) and runs (`RunTagScript`).
class ScenarioEngine : public World::ScenarioHooks {
 public:
  // What the engine asks other systems (wired by the session) or the player. Default: nothing happens, the player holds no object.
  class Host {
   public:
    virtual ~Host() = default;
    // `g_bViewerMode` (0x910309).
    virtual bool demoMode() { return false; }
    // `GetPersoObjectRecordIndex(GetActiveSceneIndex()) != -1`: the player exists and holds an object.
    virtual bool playerHoldsObject() { return false; }
    // `g_pPlayerPerso->field134_0x194 == Shooting` / `== CombatComplete`.
    virtual bool playerShooting() { return false; }
    virtual bool playerCombatComplete() { return false; }
    // `g_nPersoActionRequest = -1; TriggerPersoBankMoveCommand();`
    virtual void triggerPersoAction() {}
    // `StartScreenFlash(color, duration, 0)` (0x41e020).
    virtual void startScreenFlash(uint32_t /*rgb*/, int /*duration*/) {}
    // Mode 0 `SeedScenarioStart` (0x40e170: seed, `IAM\GLOBAL`, `IAM\START`, tables reset), mode 2 `LoadScenarioStart` (0x40e060),
    // mode 3 `SwapActiveScene` (0x40e260), preceded during a dialogue by `FreeDialogFile` / `StopDialogueScene` /
    // `HandleObjectTickEvent`, mode 4 `FreeScenarioData` (0x40e140).
    virtual void seedScenarioStart() {}
    virtual void loadScenarioStart() {}
    virtual void endDialogue() {}
    // Opcode 0x3D / command `LoadDialog`: `LoadDialogFile(index)` (0x401800); the dialogue itself is `game/dialogue`.
    virtual void loadDialogue(int /*index*/) {}
    virtual void swapActiveScene() {}
    virtual void freeScenarioData() {}
    // Command `LoadPersoAnimBank`: `LoadPersoAnimBank(GetActiveSceneIndex(), BuildPersoControlFilename(GetPersoIdBySlot(…), 0))`
    // (0x419050), the player's move graph.
    virtual void loadPersoAnimBank() {}
    // `RunScenarMode`: `LoadScenarioFromSave(id)` (0x408fc0) when a save load is pending.
    virtual void loadScenarioFromSave(int /*id*/) {}
  };

  ScenarioEngine(World& world, vm::TagVm& vm, SceneSlots& slots, AreaTransition& transitions, ScenarioZones& zones, Host* host = nullptr);
  ~ScenarioEngine() override { world_.attachScenario(nullptr); }
  ScenarioEngine(const ScenarioEngine&) = delete;
  ScenarioEngine& operator=(const ScenarioEngine&) = delete;

  // `RunScenarMode(mode)`: loads the pending save first (if no scene context is waiting), then `UpdateScenarMode`. Returns 1,
  // or 0 in mode 1 when an area transition was just unblocked or started.
  int run(int scenarMode);
  // `UpdateScenarMode(mode)`.
  int update(int scenarMode);

  // `ExecuteScenarOpcode`, command `CheckScenarioActive` (0x4067d0): called with 4 by the player's action (`TryStartPersoMove`,
  // `ExecuteMdActionCommand` in water, pause resume) to request the action scripts of the player's zones. True if zones are
  // active; any other argument returns false.
  bool checkScenarioActive(int arg);
  // `ExecuteScenarOpcode` commands. `TransitionScene(n)`: see `AreaTransition::transitionScene`. `CompleteCameraWait(n)`: the camera
  // cut of pool context `n` is over (state 7 -> 1). `SetScenarioVariable(n, value)`: the I2D screen of pool context `n` is closed
  // (state -> 1) and the variable deferred by `ShowTagI2DBitmap` (`pendingScenarioVariable`) gets `value`; if this is the scene
  // context (`sceneSlotTagContext`) and the value is nonzero, it stops waiting.
  void completeCameraWait(int poolSlot);
  // Commands `LoadDialog` (`LoadDialogFile` sets scenario mode 3: contexts stop advancing) and `EndDialogue` (frees it, mode 1).
  void startDialogue(int dialogIndex) override;
  void startCinematicScene() override { cinematicSceneActive = true; }
  void endDialogue();
  // Command `LoadPersoAnimBank` (end of a duel, `ResetDuelCamera`): the first pool context in state 3 (duel started by opcode 0x3E)
  // resumes (state 1), then the player's move graph is reloaded.
  void loadPersoAnimBank();
  void setScenarioVariable(int poolSlot, int32_t value);
  // `AddSceneZonesToCollision` (0x406560): call when active zones or loaded scenes change (`SceneHooks::zonesChanged`,
  // `World::Listener::zonesChanged`).
  void zonesChanged();

  // --- State (original globals) -------------------------------------------------------------------------
  int mode = 0;                      // `g_nScenarioMode` (0x4e6c74): 0 before start, 1 in game, 3 dialogue (contexts frozen)
  bool actionPending = false;        // `g_dwScenarActionPending` (0x4e6c90): player action for the next frame
  bool cinematicSceneActive = false; // `g_dwCinematicSceneActive` (0x4e6c9c): cinematic scene to reload
                                     // (set by `StartTagCinematicScene`, `EnableCinematicScene`; read by `ReleaseCinematicSceneResources`)
  int pendingScenarioId = -1;        // `g_nPendingScenarioId`: save to load
  int pendingScenarioVariable = -1;  // `g_nPendingScenarioVariable` (0x4e6b28): set when the opcode 0x46 I2D screen closes
  int objectSearchIndex = -1;        // `g_nScenarioObjectSearchIndex` (0x4c0134): reset by mode 3
  int actionCount = 0;               // `g_nScenarioActionCount` (0x4e61e0): action scripts run this frame
  bool tagActive = false;            // `g_dwScenarioTagActive` (0x4e66b8)
  const std::vector<std::string>& errors() const { return errors_; }

  // --- World::ScenarioHooks ---------------------------------------------------------------------------
  int scenarioMode() override { return mode; }
  void maybeTriggerPersoAction() override;
  void contextFreed(const vm::TagContext& ctx) override;

 private:
  void updateBlocks();
  void resetTransitionRecord();
  void fail(std::string message) { errors_.push_back(std::move(message)); }

  World& world_;
  vm::TagVm& vm_;
  SceneSlots& slots_;
  AreaTransition& transitions_;
  ScenarioZones& zones_;
  Host defaultHost_;
  Host* host_;
  std::vector<std::string> errors_;
};

// The player side of the scenario engine: its states, its object, the `TriggerPersoBankMoveCommand` gesture.
class PersoScenarioHost : public ScenarioEngine::Host {
 public:
  PersoScenarioHost(PersoSystem& persos, CharacterHost& host, CharacterGlobals& globals) : persos_(persos), host_(host), globals_(globals) {}
  bool demo = false;
  // The rest of the host (modes 0 to 4, dialogue, screen flashes, player anim bank) is forwarded to `next` if set.
  ScenarioEngine::Host* next = nullptr;
  bool demoMode() override { return demo; }
  bool playerHoldsObject() override;
  bool playerShooting() override;
  bool playerCombatComplete() override;
  void triggerPersoAction() override;
  void startScreenFlash(uint32_t rgb, int duration) override { if (next) next->startScreenFlash(rgb, duration); }
  void seedScenarioStart() override { if (next) next->seedScenarioStart(); }
  void loadScenarioStart() override { if (next) next->loadScenarioStart(); }
  void endDialogue() override { if (next) next->endDialogue(); }
  void loadDialogue(int index) override { if (next) next->loadDialogue(index); }
  void swapActiveScene() override { if (next) next->swapActiveScene(); }
  void freeScenarioData() override { if (next) next->freeScenarioData(); }
  void loadPersoAnimBank() override { if (next) next->loadPersoAnimBank(); }
  void loadScenarioFromSave(int id) override { if (next) next->loadScenarioFromSave(id); }

 private:
  PersoSystem& persos_;
  CharacterHost& host_;
  CharacterGlobals& globals_;
};

}  // namespace omikron::game
