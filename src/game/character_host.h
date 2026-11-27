#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "formats/animation.h"

namespace omikron::game {

struct Perso;

// Camera mode request: the `CameraModeDescriptor_00930800` descriptor (0x2C bytes) filled by callers of `SetCameraMode`
// (0x414bf0). `SetCameraMode` then resets it, so a field the caller does not write holds the initial value, not the last call's.
struct CameraState;
struct CameraModeRequest {
  const CameraState* state = nullptr;  // +0x00 pCameraState: state to apply (mode 0xC only)
  int mode = -1;                       // +0x04: first argument of `SetCameraMode`
  int persoIndex = -1;                 // +0x08 nPersoIndex
  int persoIndex2 = -1;                // +0x0C nPersoIndex2: followed character
  int field60 = -1;                    // +0x10 nField60
  int field94 = -1;                    // +0x14 nField94
  float transitionDuration = 0;        // +0x18: frames
  int easing = -1;                     // +0x1C nEasingMode
  int updateSource = 0;                // +0x20 nUpdateSourceCamera
  int endCommand = -1;                 // +0x24 nEndCommand: pool slot resumed when the transition ends (-1: none)
  int field10 = -1;                    // +0x28 nField10: scene slot

  // Initial state (`InitializeCameraSystem`, end of `SetCameraMode`).
  void reset() { *this = CameraModeRequest{}; }
};

// Shared globals. The camera descriptor is a global in the original: each caller rewrites only some fields and the others keep
// the last call's value, which a single descriptor reproduces.
struct CharacterGlobals {
  float dt = 1.0f;                       // `g_flFrameDeltaTime` 0x4c30d8: frame duration in 1/30 s (1.0 in game, 0.0 paused)
  bool escapeDown = false;               // `GetAsyncKeyState(VK_ESCAPE) & 0x8000` read by `MainLoop` at iteration start: opens the pause
  // `FlushInputBuffers` (0x43e4f0) call count. The original resets action state and drops pending device events: a held key no
  // longer counts until released and pressed again. The window reads this counter and ignores what is held at the flush until release.
  uint32_t inputFlushes = 0;
  bool gameplaySuspended = false;        // `g_nGameplaySuspended` 0x4e9728
  uint32_t polledInput = 0;              // `g_dwPolledInputState`: frame inputs (bits 1 / 2 / 4 / 8: look keys)
  uint32_t prevPolledInput = 0;          // `g_dwPrevPolledInputState`
  uint32_t inputButtonMask = 0;          // `g_dwInputButtonMask`: 0x203f while a menu is open (`SetInputButtonMask(1)`), else 0
  uint32_t keyTransitions = 0;           // `g_dwKeyTransitionFlags`: keys newly pressed this frame (`UpdateInputButtonTransitions`)
  uint32_t dialogueInputOverride = 0;    // `g_dwDialogueInputOverride` 0x90e0e0: I2D menu keys emulated by `I2DM*` messages
  int dialogueMenuState = 0;             // `g_dwDialogueMenuState`
  // `g_nSecondaryAudioStopped` (`CheckStreamTimeout`): dialogue voice stopped; without audio only `StopSecondaryAudioStream`
  // (a key, dialogue end) stops it.
  bool speechStopped = true;
  bool persoDeathRenderBackup = false;   // `g_dwPersoDeathRenderBackup`: player driver render flag before `StartPersoDeathState`
  bool fallReaction = false;             // `g_bCharacterFallReaction`: true in `ExitSliderInterfaceMode`, landing has no reaction
  int duelCameraPhase = 0;               // `g_nDuelCameraPhase`: non-zero during a duel, where scenario moves and turns are ignored
  CameraModeRequest cameraDescriptor;    // `CameraModeDescriptor_00930800`
  // `g_nPersoActionRequest` 0x91068c: -1 = the character action may start (`TriggerPersoBankMoveCommand`); with `i2dBitmapSlot` != -1,
  // the move table (pointer in the original, index + 1 here) the player plays for a script (`StartPersoAnimationTrack`, opcodes
  // 0x3F / 0x59; its by-name twin `StartPersoActionByName` has no caller): the script resumes when the player leaves it.
  int persoActionRequest = 0;
  // `g_nGlobalI2DBitmapSlot` 0x930744: tag context pool slot waiting for a gesture to end or an I2D screen to close (-1: none).
  int i2dBitmapSlot = -1;
  // `g_nPendingFireProjectile` 0x4e9744: the player fires (set by `UpdateObjectAnimation` / `UpdatePersoAttackAnimation`, read by
  // `RenderGameFrame` after the characters).
  bool pendingFireProjectile = false;
  // `g_nGamePauseState` 0x90e0dc: 0 running, 1 pause requested, 2 paused, 3 resume with the I2D screen (`UpdateScriptStateMachine`),
  // 4 plain resume.
  int gamePauseState = 0;
  bool gameActive = true;               // `g_bGameActive` 0x90e155: 0 while paused (voice, HUD and game rendering stop)
  // `g_nGlobalScriptStateValue` 0x930750: value written to the pending scenario variable when the screen closes (-1 on open).
  int scriptStateValue = -1;
  bool persoBankMovePending = true;      // `g_dwPersoBankMovePending` 0x4c2bcc: 1 in the file; only `TriggerPersoBankMoveCommand` writes it
  // Game clock (`UpdateGameClock` 0x41e600, called at the end of `RenderGameFrame`): `SeedScenarioStart` sets 0x34 and 2,000,000 ms,
  // a loaded save its own values.
  uint32_t gameClockTime = 0x34;         // `g_dwGameClockTime` 0x4c2bd4
  uint32_t gameTimeMs = 2000000;         // `g_dwGameTimeMilliseconds` 0x4c2bd0
  float gameClockAccum = 0.0f;           // `DAT_004e7e88`: accumulated duration, 166 ms of game time every 5.0
  int32_t gameTimeUnitsPerHour = 3600000;  // `g_dwGameTimeUnitsPerHour` 0x4c2c0c
  // 40 s swimming timer (`UpdatePersoFallState`).
  uint32_t fallStartTime = 0;            // `g_dwFallStartTime` 0x68a588: game time of the first frame in water (0: not started)
  int32_t fallTriggered = 0;             // `g_nPersoFallTriggered` 0x68a58c: the drowning zone (type 0xC) was started
};

// What `UpdateAllCharacters` and the `MD*` message handlers ask of other systems (camera, UI, inventory, scene objects, collisions and
// physics, character scripts), wired in game by `GameCharacterHost` and the session. Each method bears the original function's name;
// the base version does nothing and counts the call in `unsupported()`, like `World` for tag opcodes, so test benches see unwired systems.
class CharacterHost {
 public:
  virtual ~CharacterHost() = default;

  // --- Input ---
  // `PollInputDevices` (0x43d920): one bit per hardware input.
  virtual uint32_t pollInputDevices() { return 0; }
  // `GetMouseDeltas` (0x43d870): mouse movement since the last call (then reset).
  virtual void mouseDeltas(int& dx, int& dy) {
    dx = dy = 0;
    note("GetMouseDeltas");
  }
  // `DispatchObjectTick` (0x42a340, `HandleObjectTickEvent`): each open I2D screen gets its end function called (this is how the
  // videophone closes at the end of a dialogue).
  virtual void dispatchObjectTick() { note("DispatchObjectTick"); }
  // `ApplyInputBindings(0)` (0x45bff0): reapplies the default input configuration then resets the player's control slot
  // (`ResetPersoControlSlot`).
  virtual void applyDefaultInputBindings() { applyInputBindings(0); }
  // `ApplyInputBindings(family)`: the family's bindings (0 adventure, 1 swimming, 2 shooting, 3 combat; 1 also after a fall that
  // knocks the player out) become the game's (`g_dwInputConfigIndex`).
  virtual void applyInputBindings(int family) {
    inputConfigIndex_ = family;
    note("ApplyInputBindings");
  }
  // `GetInputConfigIndex` (0x45c070): last applied family (0 initially).
  int inputConfigIndex() const { return inputConfigIndex_; }

  // --- Camera ---
  // `GetCameraMode(g_pCurrentCamera)` (0x413360) / `g_pCurrentCamera->nPivotBindMode`.
  virtual int cameraMode() {
    note("GetCameraMode");
    return 0;
  }
  virtual int cameraPivotBindMode() { return 0; }
  // `GetCameraOffsetPtr(g_pCurrentCamera)` / `SetCameraOffset(g_pCurrentCamera, offset)`: current camera offset (`CameraObject + 0x7C`).
  virtual formats::Vec3 cameraOffset() { return {0, 0, 0}; }
  virtual void setCameraOffset(const formats::Vec3& /*offset*/) {}
  // `SetCameraMode(mode, &CameraModeDescriptor_00930800)` (0x414bf0).
  virtual void setCameraMode(const CameraModeRequest&) { note("SetCameraMode"); }
  // `SetScreenFadeMode(fadeOut)` (0x41e1b0): screen fade (1 out, 0 in).
  virtual void setScreenFadeMode(int /*fadeOut*/) { note("SetScreenFadeMode"); }
  // `GetCameraObject() != 0`: the slider (traffic camera object) is in service.
  virtual bool sliderCameraExists() { return false; }
  // `UpdateObjectAnimation`, GotoMovement / PathMove states: the slider instance follows the player's animation
  // (`PasserSystem::animateCameraObject`), if it exists.
  virtual void animateSliderCamera(bool /*seated*/, float /*time*/) { note("BindInstanceAnimationTrack"); }
  // `SetPersoVisibility(perso, visible)` (0x468da0): `SetPersoControlRenderEnabled(slot, visible)` then
  // `SetPersoControlHidden(slot, visible == 0)`.
  virtual void setPersoVisibility(Perso&, bool /*visible*/) { note("SetPersoVisibility"); }
  // `g_pCurrentCamera->field71_0x164 |= SuspendUpdate` (end of `StartCameraMode` in mode 0x13).
  virtual void suspendCameraUpdate() { note("SuspendCameraUpdate"); }
  // `SetCameraFlag(g_pCurrentCamera, flag, value)` (0x4137d0).
  virtual void setCameraFlag(uint32_t, bool) { note("SetCameraFlag"); }

  // --- Scenario ---
  // `UpdateHudGaugesOnStatChange(player, stat, target value, displayed health)` (0x41ce50), once its conditions hold (the character is
  // the player, not shooting, stat neither 4 nor 5): HUD gauges animate (mode 0 for health, 2 otherwise).
  virtual void hudGaugesChanged(int /*stat*/, int /*target*/, int /*display*/) { note("UpdateHudGaugesOnStatChange"); }
  // `ExecuteScenarCommand(AddZoneToScene, {zone})`.
  virtual void addZoneToScene(int) { note("AddZoneToScene"); }
  // `ExecuteScenarCommand(AddZoneToScene, {zone, character slot})`: the drowning zone (type 0xC) takes the character slot.
  virtual void addZoneToSceneForPerso(int zone, int /*persoSlot*/) { addZoneToScene(zone); }
  // `InitializeHudGauges` (0x448fa0, first swimming frame) and `DrawHudBar(value, max, 0, 1)` (0x447b10, remaining swim time bar):
  // `game/hud` (`GameCharacterHost::attachHud`).
  virtual void initializeHudGauges() { note("InitializeHudGauges"); }
  virtual void drawHudBar(int /*value*/, int /*max*/) { note("DrawHudBar"); }
  // `DrawHudBar(value, max, side, mode)` with any side and mode (a class-10 opponent's health gauge: side 1, mode 0).
  virtual void drawHudBarAt(int /*value*/, int /*max*/, int /*side*/, int /*mode*/) { note("DrawHudBar"); }

  // `PauseAllVoices` / `ResumeAllVoices`: character voices stop during the pause.
  virtual void pauseVoices(bool paused) { note(paused ? "PauseAllVoices" : "ResumeAllVoices"); }
  // `g_nMusicVolumeTarget`: target music attenuation (10 while the player dies, 0 after; `UpdateAudioVolumes` moves one step per frame).
  virtual void setMusicVolumeTarget(int32_t target) { note(target != 0 ? "g_nMusicVolumeTarget = 10" : "g_nMusicVolumeTarget = 0"); }

  // `ShowErrorMessage`: on-screen error message (recorded by the base version).
  virtual void showError(const char* message) { errors_.push_back(message); }
  // Scenario command `DisplayTextMessage(n)`: long text of message object `n` of `IAM\\GLOBAL` (+0x42) at the bottom of the screen,
  // with the `JINGOFF2.ADP` jingle.
  virtual void displayTextMessage(int) { note("DisplayTextMessage"); }

  // --- Player interactions (message handlers) ---
  // `ExecuteSneakModeCommand` (0x46adf0): inventory (`GetPersoObjectRecordIndex`, `ReleaseSceneRecordCommand`), Sneak screen
  // (`SetGlobalI2DBitmapSlot(9)`).
  virtual void sneakMode(Perso&) { note("ExecuteSneakModeCommand"); }
  // Branches of `ExecuteMdActionCommand` (0x46aec0) that look for a nearby object or character (`FindNearestSceneObject`,
  // `MoveCharacterTowardTarget`, the slider cursor `GetCameraObject`, `FindNearbyPersoForInteraction`): true when one took the action;
  // otherwise the handler goes on to `TryStartPersoMove` (`tryStartPersoMove`). The base version finds nothing.
  virtual bool actionNearby(Perso&) {
    note("ExecuteMdActionCommand");
    return false;
  }
  // `FindNearestSceneObject` (0x41c810): nearest placed scene object (`index` -1: none) and its distance; `scratch` (`DAT_0053b078`)
  // and `nearestId` (`g_nNearestSceneObjectId`) are state the original keeps between calls.
  virtual void findNearestSceneObject(Perso&, int& index, float& distance, float& /*scratch*/, int /*nearestId*/) {
    index = -1;
    distance = -1.0f;
    note("FindNearestSceneObject");
  }
  // `MoveCharacterTowardTarget` (0x465d30) toward scene object `record`: 0 (nothing), 1 (approach or high pickup), 2 (low pickup).
  virtual int moveTowardSceneObject(Perso&, int /*record*/, int /*mode*/) {
    note("MoveCharacterTowardTarget");
    return 0;
  }
  virtual void climbLedge(Perso&) { note("TryClimbLedge"); }
  // `ExecuteScenarCommand(CheckScenarioActive, 4)`: true when action zones are active (`ScenarioEngine::checkScenarioActive(4)`,
  // which then requests their scripts).
  virtual bool scenarioActive4() {
    note("CheckScenarioActive");
    return false;
  }
  // Inventory objects of `MDGETOBJ` / `MDLETOBJ` / `MDPUTSNK`: `AttachObjectRecordToPersoRef`, `DetachObjectRecordFromPersoRef`, text and
  // ADP animation of the picked object (`QueryInventoryRecord`, `DisplayTextMessage`, `LoadADPAnimation`).
  virtual void attachObjectRecord(Perso&, int) { note("AttachObjectRecordToPersoRef"); }
  virtual void detachObjectRecord(Perso&, int) { note("DetachObjectRecordFromPersoRef"); }
  virtual void showObjectDescription(int) { note("QueryInventoryRecord"); }
  // `ReleaseSceneRecordCommand`: true when the drop is handled (otherwise the object is detached and message 0 of `IAM\\GLOBAL`
  // shown: `displayTextMessage(0)`).
  virtual bool putSink(Perso&) {
    note("ReleaseSceneRecordCommand");
    return false;
  }
  // `SpawnAttachedScenarioObject` (0x46b740).
  virtual void spawnAttachedObject(Perso&) { note("SpawnAttachedScenarioObject"); }
  // `EnterSliderInterfaceMode` (0x46b7f0): after the state test, `prepareSlider` does the checks (`GetCameraObject`, slider instance in
  // state 3 then 4) and returns false (with an error message) if the player cannot board; the handler then sets CameraFollow, and
  // `openSliderScreen` hides the character and opens I2D screen 7 (`SetGlobalI2DBitmapSlot`, which pauses the player: the state seen
  // at the end of the handler is ScriptPause).
  virtual bool prepareSlider(Perso&) {
    note("EnterSliderInterfaceMode");
    return false;
  }
  virtual void openSliderScreen(Perso&) { note("SetGlobalI2DBitmapSlot"); }
  // `ExitSliderInterfaceMode` (0x46b890) after the switch to Active: collisions, placement, slider instance, camera.
  virtual void exitSlider(Perso&) { note("ExitSliderInterfaceMode"); }

  // --- Character states (`UpdateAllCharacters`) ---
  // Frame start: `ResetGridCellFlags` (0x45b6f0, collision grid).
  virtual void resetGridCellFlags() {}
  virtual void duelAI(Perso&) { note("UpdateDuelAI"); }                    // DuelAI state
  virtual void playerCharacter(Perso&) { note("UpdatePlayerCharacter"); }  // Shooting, CombatComplete states
  // `UpdateObjectAnimation` (0x45c680), control clip finished (active, stunned, climbing, falling, swimming, dead and shooting states):
  // `UpdatePersoAttackAnimation(perso, -1, ...)` when the combat table exists; `shootRequested` is `g_bShootAnimUpdateFlag` (reset
  // by the caller).
  virtual void updateAttackAnimation(Perso&, bool& /*shootRequested*/) {}
  virtual void scriptState(Perso&) { note("RunCharacterScriptState"); }    // ScriptControlled state
  virtual void sceneReinit(Perso&) { note("ReinitCharacterSceneState"); }  // SceneReinit state
  virtual void scriptStateMachine(Perso&) { note("UpdateScriptStateMachine"); }  // ScriptPause, DeathHandled states
  virtual void cutscene(Perso&) { note("UpdateCutsceneSequence"); }        // Cutscene state
  // End of `FollowCharacterPath` outside PathMove / CameraFollow: `ResolveCollisions` returns the displacement to add to the position;
  // then `ApplyCharacterPhysics` and `ScanScenarioZones`.
  virtual void resolveCollisions(Perso&, float delta[3]) {
    delta[0] = delta[1] = delta[2] = 0;
    note("ResolveCollisions");
  }
  virtual void applyCharacterPhysics(Perso&) { note("ApplyCharacterPhysics"); }
  virtual void scanScenarioZones(Perso&) {}
  virtual void updateChildVoices(Perso&) { note("UpdateChildVoices"); }
  virtual void updateTextMenu(int /*state*/, uint32_t /*keys*/) { note("UpdateTextMenu"); }
  // Character shadow (`SuppressObjectRendering` / `RestoreObjectRendering` / `BuildCharacterShadow` on `Perso+0x50`): no-op here, the
  // engine builds it at render time (`GameSession::buildCharacterShadows`).
  virtual void renderCharacter(Perso&) {}
  // End of the loop, by player state: HUD gauge (Active), duel fight (DuelAI, outside the camera phase),
  // `RefreshActivePersoShootValue` (Shooting).
  virtual void afterCharacters(Perso&) {}

  // Unported calls encountered, by original function name.
  const std::map<std::string, size_t>& unsupported() const { return unsupported_; }
  const std::vector<std::string>& errors() const { return errors_; }
  void note(const char* what) { ++unsupported_[what]; }

 private:
  std::map<std::string, size_t> unsupported_;
  int inputConfigIndex_ = 0;  // `g_dwInputConfigIndex`
  std::vector<std::string> errors_;
};

}  // namespace omikron::game
