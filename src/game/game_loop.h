#pragma once

#include <span>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "game/area_transition.h"
#include "game/async_files.h"
#include "game/camera.h"
#include "game/character_host.h"
#include "game/character_update.h"
#include "game/duel.h"
#include "game/hud.h"
#include "game/perso.h"
#include "game/scenario_engine.h"
#include "game/scenario_zones.h"
#include "game/scene_graph.h"
#include "game/scene_slots.h"
#include "game/world.h"
#include "vm/tag_interpreter.h"

namespace omikron::game {

// Character host with the scenario engine wired in: `CharacterHost` requests from `UpdateAllCharacters` and the `MD*` handlers
// go to the scenario engine, scene slots and action zones. Other systems (camera, UI, inventory, duel, character scripts...)
// are wired by the session through hooks and `std::function`s; an empty hook keeps the base class behavior.
class Dialogue;

class GameCharacterHost : public CharacterHost {
 public:
  // `g_bViewerMode`: `ExecuteScenarCommand` then does nothing (mirrored by `GameLoop::frame`).
  bool demo = false;

  // `PollInputDevices` (0x43d920): one value per call (16 per control frame), the last one repeating when the queue is empty.
  // Without a keyboard, the caller (a test, a replay) fills it.
  std::deque<uint32_t> inputs;
  uint32_t pollInputDevices() override {
    if (!inputs.empty()) {
      lastInput_ = inputs.front();
      inputs.pop_front();
    }
    return lastInput_;
  }

  // `GetMouseDeltas` (0x43d870): one (dx, dy) per call, filled by the caller without a mouse; (0, 0) when empty.
  std::deque<std::pair<int, int>> mouse;
  void mouseDeltas(int& dx, int& dy) override {
    dx = dy = 0;
    if (mouse.empty()) return;
    dx = mouse.front().first;
    dy = mouse.front().second;
    mouse.pop_front();
  }

  // `UpdateScriptStateMachine` (0x466cc0): the player's ScriptPause (and DeathHandled) state, driven by `CharacterGlobals::gamePauseState`.
  void scriptStateMachine(Perso& p) override;
  // `ResumeGame` (0x466b60): end of a pause. The player goes back to Active (PathMove if it was there), game and voices restart;
  // if an I2D screen was waiting, the pending scenario variable gets `scriptStateValue` and the waiting context resumes
  // (`SetScenarioVariable`); a player holding an object restarts the action (`TryStartPersoMove`). Called by the UI
  // (`ResumePausedGameplayInput`) when a screen closes.
  void resumeGame(Perso& p);
  // `FlushPendingI2DBitmap` (0x42b560): `SetScenarioVariable` of the context waiting on the screen, then no waiting context.
  void flushPendingI2DBitmap();
  // `DispatchObjectTick`: set by the session (I2D screens).
  std::function<void()> objectTick;
  void dispatchObjectTick() override {
    if (objectTick) objectTick();
    else CharacterHost::dispatchObjectTick();
  }

  // `RunCharacterScriptState` (0x466990): ScriptControlled state (a scene object drives the character, see
  // `PersoSystem::swapSceneObject`); when the object's sequence ends the character resumes its previous state (player: Active,
  // with a driver restart).
  void scriptState(Perso& p) override;
  // `UpdateTextMenu` (0x46a200) and the SceneReinit state (`ReinitCharacterSceneState` 0x466a60): `game/dialogue` (counted as
  // unported without a dialogue).
  Dialogue* dialogue = nullptr;
  // Screen `bitmapId` just opened (player paused): `I2dScreens::open(screen, arg, mode)`; `mode` and `arg` are the second and
  // third arguments of `LoadI2DBitmap` (-1: default).
  std::function<void(int bitmapId, int arg, int mode)> screenOpened;
  // `ExecuteScenarCommand(SetObjectListContext, list)`: `ExecuteSneakModeCommand` picks the inventory list before opening the Sneak.
  std::function<void(int list)> objectListContext;
  // `g_pCurrentObjectList` = `list` without a scenario command (opcode `ShowTagI2DBitmap` sets it before opening the screen).
  std::function<void(int list)> currentObjectList;
  void updateTextMenu(int state, uint32_t keys) override;
  void sceneReinit(Perso& p) override;
  // `ExecuteScenarCommand(CheckScenarioActive, 4)`: `ScenarioEngine::checkScenarioActive(4)`.
  bool scenarioActive4() override;
  // `ExecuteScenarCommand(AddZoneToScene, {zone, ...})`: `SceneSlots::addZone(zone, active slot, 0)`; the original's further
  // arguments are stack leftovers.
  void addZoneToScene(int zone) override;
  void addZoneToSceneForPerso(int zone, int persoSlot) override;
  // `TryClimbLedge` (0x4a9580, the player falls and acts near a ledge): `CharacterPhysics::tryClimbLedge`, wired by the session.
  std::function<bool(Perso&)> tryClimbLedge;
  // `UpdatePlayerCharacter` (0x427a30, Shooting and CombatComplete states): shooting (`game/shooter`, wired by the session).
  std::function<void(Perso&)> shooterUpdate;
  std::function<void(Perso&, bool&)> attackUpdate;
  void updateAttackAnimation(Perso& p, bool& shootRequested) override {
    if (attackUpdate) attackUpdate(p, shootRequested);
  }
  void playerCharacter(Perso& p) override {
    if (shooterUpdate)
      shooterUpdate(p);
    else
      CharacterHost::playerCharacter(p);
  }
  // Scene objects (`SceneObjects`, `CharacterPhysics::moveTowardTarget`, wired by the session): `FindNearestSceneObject`,
  // `MoveCharacterTowardTarget`, `AttachObjectRecordToPersoRef`, `DetachObjectRecordFromPersoRef`.
  std::function<void(Perso&, int& index, float& distance, float& scratch, int nearestId)> nearestObject;
  std::function<int(Perso&, int record, int mode)> moveToward;
  std::function<void(Perso&, int record)> attachObject;
  std::function<void(Perso&, int mode)> detachObject;
  std::function<bool(Perso&)> putSinkFn;
  std::function<void(int record)> objectDescription;
  std::function<void(int message)> textMessage;  // scenario command `DisplayTextMessage`
  std::function<void()> clearMessage;            // `DisplayTextMessage("")` of `ExecuteSneakModeCommand` (empty string at 0x53b084)
  std::function<void(Perso&)> attachedObject;    // `SpawnAttachedScenarioObject` (`MDGUN`)
  std::function<void(Perso&)> cutsceneSequence;  // `UpdateCutsceneSequence` (Cutscene state: `GameSession::updateCutscene`)
  void cutscene(Perso& p) override {
    if (cutsceneSequence)
      cutsceneSequence(p);
    else
      CharacterHost::cutscene(p);
  }
  std::function<void(Perso&)> childVoices;  // `UpdateChildVoices` (`game/object_voices`)
  std::function<bool()> sliderExists;
  std::function<void(bool, float)> sliderAnimate;
  std::function<void(bool paused)> voicesPaused;   // `PauseAllVoices` / `ResumeAllVoices`
  std::function<void(int32_t)> musicVolumeTarget;  // `g_nMusicVolumeTarget`
  void pauseVoices(bool paused) override {
    if (voicesPaused)
      voicesPaused(paused);
    else
      CharacterHost::pauseVoices(paused);
  }
  void setMusicVolumeTarget(int32_t target) override {
    if (musicVolumeTarget)
      musicVolumeTarget(target);
    else
      CharacterHost::setMusicVolumeTarget(target);
  }
  bool sliderCameraExists() override { return sliderExists && sliderExists(); }
  void animateSliderCamera(bool seated, float time) override {
    if (sliderAnimate) sliderAnimate(seated, time);
  }
  void setPersoVisibility(Perso& p, bool visible) override {
    if (!p.control) return;
    p.control->setRenderEnabled(visible);
    p.control->setHiddenArgument(!visible);
  }
  bool putSink(Perso& p) override { return putSinkFn ? putSinkFn(p) : CharacterHost::putSink(p); }
  void updateChildVoices(Perso& p) override {
    if (childVoices)
      childVoices(p);
    else
      CharacterHost::updateChildVoices(p);
  }
  void displayTextMessage(int message) override {
    if (textMessage)
      textMessage(message);
    else
      CharacterHost::displayTextMessage(message);
  }
  void spawnAttachedObject(Perso& p) override {
    if (attachedObject)
      attachedObject(p);
    else
      CharacterHost::spawnAttachedObject(p);
  }
  void showObjectDescription(int record) override {
    if (objectDescription)
      objectDescription(record);
    else
      CharacterHost::showObjectDescription(record);
  }
  void findNearestSceneObject(Perso& p, int& index, float& distance, float& scratch, int nearestId) override {
    if (nearestObject)
      nearestObject(p, index, distance, scratch, nearestId);
    else
      CharacterHost::findNearestSceneObject(p, index, distance, scratch, nearestId);
  }
  int moveTowardSceneObject(Perso& p, int record, int mode) override { return moveToward ? moveToward(p, record, mode) : CharacterHost::moveTowardSceneObject(p, record, mode); }
  void attachObjectRecord(Perso& p, int record) override {
    if (attachObject)
      attachObject(p, record);
    else
      CharacterHost::attachObjectRecord(p, record);
  }
  void detachObjectRecord(Perso& p, int mode) override {
    if (detachObject)
      detachObject(p, mode);
    else
      CharacterHost::detachObjectRecord(p, mode);
  }
  void climbLedge(Perso& p) override {
    if (tryClimbLedge)
      tryClimbLedge(p);
    else
      CharacterHost::climbLedge(p);
  }
  // Slider (`PasserSystem`, wired by the session): slider branch of `ExecuteMdActionCommand`, `EnterSliderInterfaceMode`
  // (validations) and `ExitSliderInterfaceMode` (after the Active state). Without them the `CharacterHost` base applies.
  std::function<bool(Perso&)> boardSlider;
  std::function<bool(Perso&)> enterSlider;
  std::function<void(Perso&)> leaveSlider;
  std::function<void(int fadeOut)> screenFade;
  // `FindNearbyPersoForInteraction` (`PasserSystem`, wired by the session): talk to the passer stopped in front of the player,
  // after the slider and outside shooting.
  std::function<bool(Perso&)> talkToPasser;
  bool actionNearby(Perso& p) override {
    if (boardSlider && boardSlider(p)) return true;
    if (talkToPasser) return p.state != PersoState::Shooting && talkToPasser(p);
    return CharacterHost::actionNearby(p);
  }
  bool prepareSlider(Perso& p) override { return enterSlider ? enterSlider(p) : CharacterHost::prepareSlider(p); }
  void exitSlider(Perso& p) override {
    if (leaveSlider)
      leaveSlider(p);
    else
      CharacterHost::exitSlider(p);
  }
  void setScreenFadeMode(int fadeOut) override {
    if (screenFade)
      screenFade(fadeOut);
    else
      CharacterHost::setScreenFadeMode(fadeOut);
  }
  // Game camera (`CameraSystem`, wired by the session): `GetCameraMode`, `SetCameraMode` (which then resets the global
  // descriptor to its initial state), `SetCameraFlag`. Without it the `CharacterHost` base applies.
  void attachCamera(CameraSystem* camera) { camera_ = camera; }
  int cameraMode() override { return camera_ ? camera_->current().mode : CharacterHost::cameraMode(); }
  formats::Vec3 cameraOffset() override { return camera_ ? camera_->current().savedPosition : CharacterHost::cameraOffset(); }
  void setCameraOffset(const formats::Vec3& offset) override {
    if (camera_) camera_->current().savedPosition = offset;
  }
  int cameraPivotBindMode() override { return camera_ ? camera_->current().pivotBindMode : CharacterHost::cameraPivotBindMode(); }
  void setCameraMode(const CameraModeRequest& request) override;
  void suspendCameraUpdate() override {
    if (camera_)
      camera_->setFlag(kCameraSuspendUpdate, true);
    else
      CharacterHost::suspendCameraUpdate();
  }
  void setCameraFlag(uint32_t flag, bool value) override {
    if (camera_)
      camera_->setFlag(flag, value);
    else
      CharacterHost::setCameraFlag(flag, value);
  }
  // `LoadI2DBitmap` (0x429bb0), the part that pauses the player (any screen but 0x1F, 0x21 and 0x22).
  void pauseForScreen(int bitmapId, int arg = -1, int mode = -1);
  // `ExecuteSneakModeCommand` (0x46adf0): inventory (screen 9) or dropping the held object.
  void sneakMode(Perso& p) override;
  // End of `EnterSliderInterfaceMode` (0x46b7f0): `SuppressObjectRendering(Perso+0x08, 8)` removes the model from rendering,
  // then `SetGlobalI2DBitmapSlot(7)` opens the slider screen (player paused).
  void openSliderScreen(Perso& p) override {
    if (persos_) persos_->setModelRenderSuppressed(persos_->indexOf(p), true);
    if (globals_) globals_->scriptStateValue = -1;
    pauseForScreen(7);
  }
  // `ScanScenarioZones(perso)` (0x467770): the radius is the model's (`PersoSystem::polygonRadius`).
  void scanScenarioZones(Perso& p) override;

  // Combat: DuelAI state, collision grid and end of the duel loop.
  void setDuel(Duel* duel) { duel_ = duel; }
  void duelAI(Perso& p) override {
    if (duel_) duel_->updateDuelAI(p);
  }
  void resetGridCellFlags() override {
    if (duel_) duel_->grid.resetFlags();
  }
  // HUD (`game/hud`, wired by the session): gauges animating on player stat changes, `InitializeHudGauges` (swimming), swim time
  // bar, and the end of the frame loop (`UpdateAllCharacters` 0x468a04: Active state gauge, duel gauges,
  // `RefreshActivePersoShootValue` while shooting). Without it the `CharacterHost` base applies.
  void attachHud(Hud* hud) { hud_ = hud; }
  // `RefreshActivePersoShootValue` (0x4248a0, Shooting state): wired to shooting.
  std::function<void()> refreshShootValue;
  void hudGaugesChanged(int stat, int target, int display) override {
    if (hud_)
      hud_->onStatChange(stat, target, display);
    else
      CharacterHost::hudGaugesChanged(stat, target, display);
  }
  void initializeHudGauges() override {
    if (hud_)
      hud_->initializeGauges();
    else
      CharacterHost::initializeHudGauges();
  }
  void drawHudBar(int value, int max) override {
    if (hud_)
      hud_->drawBar(value, max, Hud::kLeft, Hud::kSwimTimer);
    else
      CharacterHost::drawHudBar(value, max);
  }
  void drawHudBarAt(int value, int max, int side, int mode) override {
    if (hud_)
      hud_->drawBar(value, max, side, mode);
    else
      CharacterHost::drawHudBarAt(value, max, side, mode);
  }
  void afterCharacters(Perso& player) override {
    switch (player.state) {
      case PersoState::Active:
        if (hud_) hud_->updateActiveGauge();
        break;
      case PersoState::DuelAI:
        if (duel_ && duel_->afterCharacters() && hud_) hud_->drawCharacterGauges(duel_->fighterA().perso, duel_->fighterB().perso);
        break;
      case PersoState::Shooting:
        if (refreshShootValue) refreshShootValue();
        break;
      default:
        break;
    }
  }

  // Errors from the wired systems (scenario event not found or not creatable).
  const std::vector<std::string>& wiringErrors() const { return errors_; }

 private:
  friend class GameLoop;
  uint32_t lastInput_ = 0;
  CharacterGlobals* globals_ = nullptr;
  ScenarioEngine* engine_ = nullptr;
  SceneSlots* slots_ = nullptr;
  ScenarioZones* zones_ = nullptr;
  PersoSystem* persos_ = nullptr;
  Duel* duel_ = nullptr;
  Hud* hud_ = nullptr;
  CameraSystem* camera_ = nullptr;
  std::vector<std::string> errors_;
};

// Systems assembled by the frame loop, owned by the caller and outliving the `GameLoop`. The `CharacterUpdater` must be built
// on `characterHost`, and the `SceneSlots` on the `SceneGraph` (as `SceneHooks` handler) so active zone changes reach the
// scenario engine.
struct GameParts {
  World& world;
  vm::TagVm& vm;
  SceneSlots& slots;
  SceneGraph& graph;
  PersoSystem& persos;
  AreaTransition& transitions;
  ScenarioZones& zones;
  CharacterUpdater& characters;
  GameCharacterHost& characterHost;
};

// One game frame: the part of `RenderGameFrame` (0x4200f0) that advances the world (no rendering, sound, UI or music). In the
// original's order, outside demo mode first:
//   1. `RunScenarMode(1)`: scenario blocks, tag contexts, neighbour area loading (`ScenarioEngine::run`);
//   2. sequence scripts of each loaded scene, then `TransitionScene` for linked objects whose script ended (`SceneGraph::update`);
//   3. `UpdateProjectiles`, `UpdatePersoList` (`Host`);
//   4. `UpdateAllCharacters` (`CharacterUpdater::update`); with camera follow on (slider screen), `UpdateCameraSystem` instead
//      (if time advances);
//   5. the pending projectile shot;
//   6. the player's action request: with no screen or script gesture pending (`i2dBitmapSlot` == -1),
//      `TriggerPersoBankMoveCommand`; otherwise, once the player has left the requested table, the waiting tag context resumes
//      (`TransitionScene`);
//   7. `UpdateObjectTimers`, `UpdateCameraAudioSwitch`, then end of frame (`Host::endOfFrame`: async loading; `DrawTimerText`:
//      the scenario timer, whose expiry raises zone event 0x12; the game clock).
// The constructor wires the zone observers (`World::Listener`, `SceneGraph::onZonesChanged`), `SceneGraph::transitionScene`, the
// scenario engine host (`PersoScenarioHost`) and `GameCharacterHost`.
class GameLoop {
 public:
  // What `RenderGameFrame` does that the engine does not port; nothing by default.
  class Host {
   public:
    virtual ~Host() = default;
  // `g_bViewerMode` (0x910309).
    virtual bool demoMode() { return false; }
  // `g_dwCameraFollowEnabled` (0x8f5e04, set by `StartCameraFollow`, cleared by `StopCameraFollow` and `AttachCameraToPlayer`):
  // the player is in slider mode.
    virtual bool cameraFollowEnabled() { return false; }
  // Scenario camera opcodes (0x5F, 0x60, 0x7E): `SetCameraMode(0xC, entity)`. At the end of the transition the camera sends
  // `CompleteCameraWait(endCommand)`.
    virtual void cameraCut(const World::Listener::CameraCut&) {}
  // `UpdateInputButtonTransitions` (start of frame, before `RenderGameFrame`): the frame's new keys for I2D screens.
    virtual void pollInput() {}
  // Presentation opcodes (see `World::Listener::presentation`): true if the host handles them.
  // `ctx`: script context (0x76 and 0x77 tint the fade red for the context of the last type-0 zone).
    virtual bool presentation(uint16_t /*opcode*/, std::span<const int32_t> /*args*/, const vm::TagContext& /*ctx*/) { return false; }
  // Opcode 0x8E (see `World::Listener::insertBestTime`): true if the host handles it.
    virtual bool insertBestTime(int /*character*/, int /*timeVariable*/, int /*page*/) { return false; }
    virtual void cameraShake(float /*duration*/, int /*amplitude*/) {}
    virtual void updateCameraSystem() {}                   // `UpdateCameraSystem` (0x458150)
    virtual void updateProjectiles() {}                    // `UpdateProjectiles` (0x44d930)
    virtual void updatePersoList() {}                      // `UpdatePersoList` (0x454bb0): bank list characters, not the `Perso` array
    virtual void addFireProjectile(Perso*) {}              // `AddFireProjectile(g_pPlayerPerso)`
    virtual void updateObjectTimers() {}                   // `UpdateObjectTimers` (0x429f40)
    virtual void updateCameraAudioSwitch() {}              // `UpdateCameraAudioSwitch` (0x4187b0): `CompleteCameraWait`
    virtual void placeSky() {}                             // sky after `ClearZBufferRect`: follows the shown camera
    virtual void flush2DRenderList() {}                    // `Flush2DRenderList(1)` (0x428b00): HUD particles fire
    virtual void endOfFrame() {}  // `Async_LoadDuringFrame`, `DrawTimerText`, `UpdateAreaSlotObjectColors`, `UpdateGameClock`
    // `DrawTimerText` (0x41e480): the timer is shown (bit 8) as "minutes:seconds:hundredths"; drawn by `drawTimerText`.
    virtual void drawTimerText(const std::string& /*text*/) {}
    // `UpdateAreaSlotObjectColors` (0x41e7a0), after `DrawTimerText`: scene colors and far distance, read by the NEXT frame's
    // effects (camera underwater: 15 m).
    virtual void updateAreaSlotObjectColors() {}
  };

  // `scenarioHost`: start modes and other scenario engine requests (see `PersoScenarioHost::next`).
  explicit GameLoop(GameParts parts, Host* host = nullptr, ScenarioEngine::Host* scenarioHost = nullptr);
  ~GameLoop();
  GameLoop(const GameLoop&) = delete;
  GameLoop& operator=(const GameLoop&) = delete;

  // `UpdatePersoList` (0x454bb0): crowd and traffic (`PasserSystem::update`), just before `host->updatePersoList()`.
  std::function<void(float dt)> updateCrowd;
  // `Async_LoadDuringFrame` (0x41f320), at end of frame (before `DrawTimerText`): async file reads advance one step (`game/async_files`).
  AsyncFiles* asyncFiles = nullptr;
  // `UpdateActiveScenePaths` (0x451600) then `Update3DSoundEmitters` (0x46db80), in `RenderGameFrame` after
  // `UpdateCameraAudioSwitch` and before `Flush2DRenderList`: scene paths, emitters and particles.
  std::function<void(float dt)> updateEffects;
  // Replaces the host of the unported parts (nullptr: base host).
  void setHost(Host* host) { host_ = host ? host : &defaultHost_; }

  // `ResumeGame(g_pPlayerPerso)`.
  void resumeGame() {
    if (Perso* player = p_.persos.player()) p_.characterHost.resumeGame(*player);
  }

  // One frame of `dt` units of 1/30 s (`FrameClock::deltaTime`; 0 when paused).
  void frame(float dt);

  ScenarioEngine& scenario() { return engine_; }
  // `g_nPendingFireProjectile` (0x4e9744): written by shooting animations (`CharacterGlobals::pendingFireProjectile`).
  bool& pendingFireProjectile() { return p_.characters.globals.pendingFireProjectile; }
  // `ExecuteScenarCommand(TransitionScene, index)` (0x4067d0).
  void transitionScene(int contextIndex);
  uint64_t frames() const { return frames_; }
  // Errors of all wired systems (scenario engine, character host, area transitions triggered by the loop).
  std::vector<std::string> errors() const;

 private:
  // `UpdateGameClock`: end of each frame.
  void updateGameClock();
  // Observers called by the engine, the zones and the world.
  struct ZoneListener : World::Listener {
    GameLoop* loop = nullptr;
    void zonesChanged() override { loop->engine_.zonesChanged(); }
    void cameraCut(const CameraCut& cut) override { loop->host_->cameraCut(cut); }
    void cameraShake(float duration, int amplitude) override { loop->host_->cameraShake(duration, amplitude); }
    bool presentation(uint16_t opcode, std::span<const int32_t> args, const vm::TagContext& ctx) override { return loop->host_->presentation(opcode, args, ctx); }
    void startPersoAnimation(uint32_t animationId, int actionSlot) override;
    bool showI2DBitmap(int, int poolSlot, int objectList, int variable) override;
    bool insertBestTime(int character, int timeVariable, int page) override { return loop->host_->insertBestTime(character, timeVariable, page); }
  };

  GameParts p_;
  Host defaultHost_;
  Host* host_;
  PersoScenarioHost scenarioHost_;
  ScenarioEngine engine_;
  ZoneListener listener_;
  uint64_t frames_ = 0;
  std::vector<std::string> errors_;
};

}  // namespace omikron::game
