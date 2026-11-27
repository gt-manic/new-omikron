#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <span>

#include "formats/iam_state.h"
#include "game/object_lists.h"
#include "game/area_transition.h"
#include "game/elapsed_clock.h"
#include "game/game_timer.h"
#include "game/scene_slots.h"
#include "game/tag_characters.h"
#include "vm/tag_interpreter.h"

namespace omikron::game {

class Duel;
class Shooter;

// The game world as seen by the tag VM (`TagHost`): scenario state (variables, active zones, known addresses) and the effects of
// opcodes on other systems (scene, camera, audio, UI, characters), relayed to the systems the session attaches. An opcode whose
// system is not attached (test benches) and the seven opcodes no game script uses are counted in `unsupported()` and do nothing.
class World : public vm::TagHost {
 public:
  explicit World(formats::ScenarioState scenario) : scenario_(std::move(scenario)) {}

  // Observer of changes other systems depend on.
  class Listener {
   public:
    virtual ~Listener() = default;
    // Active zones changed (0x40, 0x41): the original then rebuilds the loaded scenes' collision polygons
    // (`AddSceneZonesToCollision` 0x406560) and frees the tag contexts whose scene object is gone.
    virtual void zonesChanged() {}
    // Scenario camera opcodes `SetTagCameraEntity` (0x5F), `WaitTagCameraEntity` (0x60), `SetTagCameraSceneWait` (0x7E): the camera
    // goes to mode 0xC (the entity's `CameraState`) for `duration` frames. `endCommand`: pool slot of the context to resume
    // (`CompleteCameraWait` command) at the end of the transition, -1: none.
    struct CameraCut {
      int opcode = 0;
      const formats::CameraRecord* entity = nullptr;
      int duration = 0;
      int easing = 0;       // `nEasingMode`
      int endCommand = -1;
      int sceneSlot = 0;    // `nField10`: the context's scene slot
      int sceneRecord = -1; // 0x7E: scene record key (`FindSceneRecordByShortKey`, unresolved)
    };
    virtual void cameraCut(const CameraCut&) {}
    // Opcode 0x88 `StartTagCameraShake`: `StartCameraShakeEffect(current camera, duration, amplitude)`.
    virtual void cameraShake(float /*duration*/, int /*amplitude*/) {}
    // Presentation opcodes the windowless engine does not render (on-screen message, fades, flash, music, rendering, voices), with
    // resolved operands. True if the host handles them (they are then no longer counted as unsupported).
    virtual bool presentation(uint16_t /*opcode*/, std::span<const int32_t> /*args*/, const vm::TagContext& /*ctx*/) { return false; }
    // Opcodes 0x3F `PlayTagPlayerTrack` (`actionSlot` -1) and 0x59 `AwaitTagPlayerTrack` (`actionSlot` = the context's pool slot,
    // which goes to state 4): `StartPersoAnimationTrack`.
    virtual void startPersoAnimation(uint32_t /*animationId*/, int /*actionSlot*/) {}
    // Opcode 0x46 `ShowTagI2DBitmap`: I2D screen `bitmapId` opens for pool context `poolSlot` (waiting in state 6); `variable` is
    // the scenario variable written when the screen closes (`g_nPendingScenarioVariable`). `objectList`: object list to show
    // (-1: unchanged). True if the host opened the screen (otherwise the opcode counts as unsupported).
    virtual bool showI2DBitmap(int /*bitmapId*/, int /*poolSlot*/, int /*objectList*/, int /*variable*/) { return false; }
    // Opcode 0x8E `InsertTagBestTimeAndShowScores(character, variable, page)`: the time in scenario variable `timeVariable` enters
    // page `page`'s ranking under the character's name (-1: active character; index outside 0..99: active profile), then the best
    // scores screen opens on that page. True if the host handled it.
    virtual bool insertBestTime(int /*character*/, int /*timeVariable*/, int /*page*/) { return false; }
  };
  void setListener(Listener* listener) { listener_ = listener; }
  // What the VM asks of the scenario engine (`game/scenario_engine`): `g_nScenarioMode`, end-of-script character action, context release.
  class ScenarioHooks {
   public:
    virtual ~ScenarioHooks() = default;
    virtual int scenarioMode() { return 1; }
    virtual void maybeTriggerPersoAction() {}
    virtual void contextFreed(const vm::TagContext&) {}
    // Opcode 0x3D `LoadTagDialog(index)`: `LoadDialogFile` loads the `IAM\DIALOG` dialogue, sets scenario mode 3 and starts the scene
    // (`game/dialogue`).
    virtual void startDialogue(int /*dialogIndex*/) {}
    // Opcode 0x98 `StartTagCinematicScene`: `g_dwCinematicSceneActive` = 1 (mode 1 reloads the cinematic scene next frame).
    virtual void startCinematicScene() {}
  };
  void attachScenario(ScenarioHooks* hooks) { scenarioHooks_ = hooks; }
  // Scene slot registry; without it, opcodes that load or unload scenes count as unsupported.
  void attachScenes(SceneSlots* scenes) { scenes_ = scenes; }
  SceneSlots* scenes() { return scenes_; }
  // Area transition state machine; without it, opcodes 0x2D, 0x2F, 0x30, 0x39 and 0x3A count as unsupported.
  void attachTransitions(AreaTransition* transitions) { transitions_ = transitions; }
  AreaTransition* transitions() { return transitions_; }
  // Active character opcodes (0x38, 0x4E, 0x4F, 0x56, 0x5D, 0x68, 0x69); unsupported without this system.
  void attachCharacters(TagCharacters* characters) { characters_ = characters; }
  // Combat (opcode 0x3E `StartTagDuel`).
  void attachDuel(Duel* duel) { duel_ = duel; }
  // First-person shooting (opcode 0x50 `StartTagSpawnSearch`).
  void attachShooter(Shooter* shooter) { shooter_ = shooter; }

  formats::ScenarioState& scenario() { return scenario_; }
  // Scenario object lists (inventory, chest, hint log, shop stock): opcodes 0x31 to 0x34.
  ObjectLists& objectLists() { return lists_; }
  const formats::ScenarioState& scenario() const { return scenario_; }

  // World opcodes received with no system to handle them, with their call counts.
  const std::map<uint16_t, size_t>& unsupported() const { return unsupported_; }

  // --- TagHost ---------------------------------------------------------------------------------------
  Result<int32_t> getVariable(int32_t index) override { return scenario_.getScenarioVariable(index); }
  bool setVariable(int32_t index, int32_t value) override { return scenario_.setScenarioVariable(index, value); }
  Result<vm::TagWorldResult> world(const vm::TagWorldCall& call) override;
  void contextFreed(const vm::TagContext& ctx) override {
    if (scenes_) scenes_->forgetContext(&ctx);
    if (scenarioHooks_) scenarioHooks_->contextFreed(ctx);
  }
  int scenarioMode() override { return scenarioHooks_ ? scenarioHooks_->scenarioMode() : 1; }
  // `GetElapsedTime`: `timeGetTime` minus the clock start, frozen by pause (`ElapsedClock`). `elapsedMs` is `timeGetTime`, the
  // system time advanced by the host (0 until someone does).
  uint32_t elapsedTime() override { return clock.get(elapsedMs); }
  uint32_t elapsedMs = 0;
  ElapsedClock clock;
  // `g_dwGameTimeMilliseconds`: game time (`CharacterGlobals::gameTimeMs`) read by the scenario stopwatch (0x6E to 0x73); 0 if unset.
  std::function<uint32_t()> gameTimeMs;
  GameTimer& timer() { return timer_; }
  // `g_dwRadarEnabled` (0x4eb8c8): 0x92 / 0x93 (read by the radar display).
  bool radarEnabled = false;
  void maybeTriggerPersoAction() override {
    if (scenarioHooks_) scenarioHooks_->maybeTriggerPersoAction();
  }
  void activateSceneObject(int32_t objectId, int32_t areaId, int32_t tableSlot, int32_t flag) override {
    if (scenes_) scenes_->hooks().activateSceneObject(objectId, areaId, tableSlot, flag);
  }

 private:
  Result<vm::TagWorldResult> transitionOpcode(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> cameraOpcode(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> timerOpcode(const vm::TagWorldCall& call);
  Result<vm::TagWorldResult> listOpcode(const vm::TagWorldCall& call);

  formats::ScenarioState scenario_;
  ObjectLists lists_{scenario_};
  GameTimer timer_;
  // `SaveTagObjectSnapshot` / `RestoreTagObjectSnapshot` (0x94 / 0x95): the 18 inventory ids (`INT_004e66c0`, -1 past the last)
  // then the five 32-bit words of the active state at +0x104 (`DAT_004e6708`); initially zero.
  std::array<int32_t, 23> snapshot_ = {};
  Listener* listener_ = nullptr;
  ScenarioHooks* scenarioHooks_ = nullptr;
  SceneSlots* scenes_ = nullptr;
  AreaTransition* transitions_ = nullptr;
  TagCharacters* characters_ = nullptr;
  Duel* duel_ = nullptr;
  Shooter* shooter_ = nullptr;
  std::map<uint16_t, size_t> unsupported_;
};

}  // namespace omikron::game
