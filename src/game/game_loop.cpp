#include "game/game_loop.h"
#include "game/dialogue.h"

#include <cmath>

#include "core/orig_addr.h"
#include "game/perso_moves.h"

namespace omikron::game {

void GameCharacterHost::updateTextMenu(int state, uint32_t keys) {
  if (dialogue != nullptr) dialogue->update(state, keys);
  else CharacterHost::updateTextMenu(state, keys);
}

void GameCharacterHost::sceneReinit(Perso& p) {
  if (dialogue != nullptr) dialogue->reinitCharacterSceneState(p);
  else CharacterHost::sceneReinit(p);
}

bool GameCharacterHost::scenarioActive4() {
  return engine_ != nullptr && engine_->checkScenarioActive(4);
}

// `ExecuteScenarOpcode` (0x4067d0), command 0x2B AddZoneToScene: `AddZoneToScene(args[0], g_nActiveSceneSlot, args[1], args[2],
// args[3])`; the extra arguments are stack leftovers for engine callers (0 here). Event 1 also clears two object search flags
// (no caller raises it).
void GameCharacterHost::addZoneToScene(int zone) {
  if (demo || slots_ == nullptr) return;
  if (auto e = slots_->addZone(zone, slots_->activeSlot, 0)) errors_.push_back("AddZoneToScene(" + std::to_string(zone) + "): " + e->message);
}

void GameCharacterHost::addZoneToSceneForPerso(int zone, int persoSlot) {
  if (demo || slots_ == nullptr) return;
  if (auto e = slots_->addZone(zone, slots_->activeSlot, persoSlot)) errors_.push_back("AddZoneToScene(" + std::to_string(zone) + "): " + e->message);
}

// No script: error message. Nothing happens while the object's sequence plays (non-zero activity); at its end the script is
// dropped. The player goes back to Active with a driver restart (`bNeedsUpdate` = 1); another character resumes its previous
// state, its heading taken from its root node (written to the aim angle, +0x1AC), and `bNeedsUpdate` = 2.
void GameCharacterHost::scriptState(Perso& p) {
  ORIG_ADDR(0x00466990);  // RunCharacterScriptState
  if (persos_ == nullptr) return;
  const int count = persos_->scriptInstructionCount(p);
  if (count < 0) {
    showError("perso has no script assigned ! ");
    return;
  }
  if (count != 0) return;
  persos_->clearScript(p);
  if (&p == persos_->player()) {
    p.state = PersoState::Active;
    p.needsUpdate = 1;
    return;
  }
  p.state = p.prevState;
  const Mat3 m = persos_->rootWorldRotation(persos_->indexOf(p));
  const formats::Vec3 forward = transform({0.0f, 0.0f, -1.0f}, m);
  p.needsUpdate = 2;
  p.aimAngle = static_cast<float>(std::atan2(static_cast<double>(forward[2]), static_cast<double>(forward[0])) * 57.29577951308232 - -90.0);
}

// State 1: voices paused, game inactive, state 2; 3: resume with the screen (`ResumeGame` without its first test); 4: plain
// resume; others: nothing. `ScanScenarioZones` runs after every case, as in the original (a paused player still scans zones).
void GameCharacterHost::scriptStateMachine(Perso& p) {
  ORIG_ADDR(0x00466cc0);  // UpdateScriptStateMachine
  if (globals_ == nullptr) return;
  CharacterGlobals& g = *globals_;
  switch (g.gamePauseState) {
    case 1:
      pauseVoices(true);
      g.gameActive = false;
      g.gamePauseState = 2;
      break;
    case 3:
      resumeGame(p);
      break;
    case 4:
      p.state = p.prevState == PersoState::PathMove ? PersoState::PathMove : PersoState::Active;
      g.gameActive = true;
      g.gamePauseState = 0;
      break;
    default:
      break;
  }
  scanScenarioZones(p);
}

// `TryStartPersoMove` is inlined in the original: a player holding an object follows it.
void GameCharacterHost::resumeGame(Perso& p) {
  ORIG_ADDR(0x00466b60);  // ResumeGame
  if (globals_ == nullptr) return;
  CharacterGlobals& g = *globals_;
  p.state = p.prevState == PersoState::PathMove ? PersoState::PathMove : PersoState::Active;
  g.gameActive = true;
  g.gamePauseState = 0;
  g.inputButtonMask = 0;  // `ReleaseObjectSlot` (last instance): `g_dwInputButtonMask = 0`
  if (g.i2dBitmapSlot != -1) {
    if (engine_ != nullptr) engine_->setScenarioVariable(g.i2dBitmapSlot, g.scriptStateValue);
    g.i2dBitmapSlot = -1;
  }
  pauseVoices(false);
  if (p.objectRecord != -1 && persos_ != nullptr) tryStartPersoMove(*persos_, *this, g, p);
}

void GameCharacterHost::flushPendingI2DBitmap() {
  ORIG_ADDR(0x0042b560);  // FlushPendingI2DBitmap
  if (globals_ == nullptr || globals_->i2dBitmapSlot == -1) return;
  if (engine_ != nullptr) engine_->setScenarioVariable(globals_->i2dBitmapSlot, globals_->scriptStateValue);
  globals_->i2dBitmapSlot = -1;
}

// End of `SetCameraMode` (0x414bf0): the global descriptor (`CameraModeDescriptor_00930800`) is reset to its initial state after
// every call, whatever the result.
void GameCharacterHost::setCameraMode(const CameraModeRequest& request) {
  if (!camera_) {
    CharacterHost::setCameraMode(request);
    return;
  }
  camera_->setCameraMode(request);
  if (globals_ && &request == &globals_->cameraDescriptor) globals_->cameraDescriptor.reset();
}

void GameCharacterHost::scanScenarioZones(Perso& p) {
  if (zones_ == nullptr || persos_ == nullptr) return;
  zones_->scan(p, persos_->polygonRadius(persos_->indexOf(p)));
}

GameLoop::GameLoop(GameParts parts, Host* host, ScenarioEngine::Host* scenarioHost)
    : p_(parts),
      host_(host ? host : &defaultHost_),
      scenarioHost_(parts.persos, parts.characterHost, parts.characters.globals),
      engine_(parts.world, parts.vm, parts.slots, parts.transitions, parts.zones, &scenarioHost_) {
  scenarioHost_.next = scenarioHost;
  engine_.mode = 1;
  listener_.loop = this;
  p_.world.setListener(&listener_);
  p_.graph.onZonesChanged = [this](int) { engine_.zonesChanged(); };
  p_.graph.transitionScene = [this](int index) { transitionScene(index); };
  p_.persos.polygons = &p_.zones.grid();
  GameCharacterHost& c = p_.characterHost;
  c.engine_ = &engine_;
  c.slots_ = &p_.slots;
  c.zones_ = &p_.zones;
  c.persos_ = &p_.persos;
  c.globals_ = &p_.characters.globals;
}

GameLoop::~GameLoop() {
  p_.world.setListener(nullptr);
  p_.graph.onZonesChanged = nullptr;
  p_.graph.transitionScene = nullptr;
  GameCharacterHost& c = p_.characterHost;
  c.engine_ = nullptr;
  c.slots_ = nullptr;
  c.zones_ = nullptr;
  c.persos_ = nullptr;
  c.globals_ = nullptr;
}

void GameLoop::ZoneListener::startPersoAnimation(uint32_t animationId, int actionSlot) {
  if (Perso* player = loop->p_.persos.player()) startPersoAnimationTrack(*player, loop->p_.characters.globals, loop->p_.characters.md, animationId, actionSlot);
}

// `ShowTagI2DBitmap` (0x403860). The third operand is the variable written on close; the pool slot is the context's
// (`SetGlobalI2DBitmapSlot` only keeps it when not -1); the screen itself opens through `CharacterHost::pauseForScreen` (`game/i2d`).
bool GameLoop::ZoneListener::showI2DBitmap(int bitmapId, int poolSlot, int objectList, int variable) {
  loop->engine_.pendingScenarioVariable = variable;
  if (objectList != -1 && loop->p_.characterHost.currentObjectList) loop->p_.characterHost.currentObjectList(objectList);
  CharacterGlobals& g = loop->p_.characters.globals;
  if (poolSlot != 0xFF) {
    g.i2dBitmapSlot = poolSlot;
    g.scriptStateValue = -1;
  }
  loop->p_.characterHost.pauseForScreen(bitmapId);
  return true;
}

// Every screen pauses the player (`PauseGame`, ScriptPause state, previous state kept) except `PAUSE GAME` (0x1F), `SHOOT MECA`
// (0x21) and `SHOOT HUMAN` (0x22). The screen table flag 0x40000 is read for the `0x20000000` renderer, the only one assumed in
// play. The rest of the screen (instance, elements, bitmap, sounds) is `game/i2d` (`screenOpened`).
void GameCharacterHost::pauseForScreen(int bitmapId, int arg, int mode) {
  ORIG_ADDR(0x00429bb0);  // LoadI2DBitmap (pause part)
  Perso* player = persos_ ? persos_->player() : nullptr;
  if (player == nullptr || globals_ == nullptr || bitmapId == 0x1F || bitmapId == 0x21 || bitmapId == 0x22) return;
  CharacterGlobals& g = *globals_;
  if (g.gamePauseState == 0) {
    g.gamePauseState = 1;
    pauseVoices(true);  // `PauseGame` (0x466b30)
    g.gameActive = false;
    g.gamePauseState = 2;
  }
  if (player->state != PersoState::ScriptPause) {
    player->prevState = player->state;
    player->state = PersoState::ScriptPause;
  }
  g.inputButtonMask = 0x203f;  // `SetInputButtonMask(1)`: the menu opens on its entry; screens filter held keys this way
  if (screenOpened) screenOpened(bitmapId, arg, mode);  // screen instance (`game/i2d`)
}

// A player holding an object puts it away (`ReleaseSceneRecordCommand(g_pPlayerPerso)`); otherwise the current object list
// becomes the inventory, the bottom message is cleared and screen 9 opens (`SetGlobalI2DBitmapSlot`: player paused,
// `g_nGlobalScriptStateValue` back to -1). The screen itself is `game/i2d` (`game/sneak`).
void GameCharacterHost::sneakMode(Perso&) {
  ORIG_ADDR(0x0046adf0);  // ExecuteSneakModeCommand
  Perso* player = persos_ ? persos_->player() : nullptr;
  if (player != nullptr && player->objectRecord != -1) {
    putSink(*player);
    return;
  }
  if (objectListContext) objectListContext(0);
  if (clearMessage) clearMessage();  // `DisplayTextMessage(&DAT_0053b084)`, an empty string
  if (player == nullptr) return;
  if (globals_) globals_->scriptStateValue = -1;
  pauseForScreen(9);
}

// `ExecuteScenarOpcode` (0x4067d0), command 3 TransitionScene; `ExecuteScenarCommand` does nothing in demo mode.
void GameLoop::transitionScene(int contextIndex) {
  if (host_->demoMode()) return;
  if (auto e = p_.transitions.transitionScene(contextIndex)) errors_.push_back("TransitionScene(" + std::to_string(contextIndex) + "): " + e->message);
}

// Frame time accumulates (as a float); past 5.0, 5.0 is removed, game time advances 166 ms and the game hour by the difference of
// the quotients by `g_dwGameTimeUnitsPerHour`.
void GameLoop::updateGameClock() {
  ORIG_ADDR(0x0041e600);  // UpdateGameClock
  CharacterGlobals& g = p_.characters.globals;
  g.gameClockAccum = g.gameClockAccum + g.dt;
  if (!(5.0f < g.gameClockAccum)) return;
  g.gameClockAccum = g.gameClockAccum - 5.0f;
  const int32_t t = static_cast<int32_t>(g.gameTimeMs);
  g.gameClockTime += static_cast<uint32_t>((t + 0xa6) / g.gameTimeUnitsPerHour - t / g.gameTimeUnitsPerHour);
  g.gameTimeMs += 0xa6;
}

// Not ported here: waiting for the intro music to end (`FindPoolSlotById(0x1d)`, `RunScenarMode(3)` / `(2)` after 1800 units
// without input), rendering, 3D sound, UI, music; the rest sits behind `Host`.
void GameLoop::frame(float dt) {
  ORIG_ADDR(0x004200f0);  // RenderGameFrame
  const bool demo = host_->demoMode();
  scenarioHost_.demo = demo;
  p_.characterHost.demo = demo;
  p_.characters.globals.dt = dt;
  host_->pollInput();
  p_.characters.globals.dialogueInputOverride = 0;  // `UpdateFrameClock` clears `g_dwDialogueInputOverride` first; `I2DM*` messages set it

  // `AreaTransition::endOfFrame` (in `UpdateScenarMode`) already does `g_dwShowTurnCdOverlay &= result`.
  if (!demo) engine_.run(1);

  p_.graph.update(dt);

  host_->updateProjectiles();
  if (updateCrowd) updateCrowd(dt);
  host_->updatePersoList();
  if (!host_->cameraFollowEnabled()) {
    p_.characters.update();
  } else if (dt != 0.0f) {
    host_->updateCameraSystem();
  }
  if (pendingFireProjectile()) {
    host_->addFireProjectile(p_.persos.player());
    pendingFireProjectile() = false;
  }

  CharacterGlobals& g = p_.characters.globals;
  if (g.persoActionRequest != 0) {
    if (g.i2dBitmapSlot == -1) {
      triggerPersoBankMove(p_.persos, p_.characterHost, g, demo);
    } else if (Perso* player = p_.persos.player()) {
      // `GetPersoControlAnimationId(slot)` = `pAnimationClip->pTable`: current move table
      // (index + 1, see `CharacterGlobals::persoActionRequest`).
      const int table = player->control ? player->control->clip().table + 1 : 0;
      if (g.persoActionRequest != table) {
        transitionScene(g.i2dBitmapSlot);
        g.i2dBitmapSlot = -1;
        g.persoActionRequest = 0;
      }
    }
  }

  host_->updateObjectTimers();
  host_->updateCameraAudioSwitch();
  if (updateEffects) updateEffects(dt);
  host_->placeSky();
  host_->flush2DRenderList();
  host_->endOfFrame();
  if (asyncFiles) asyncFiles->loadDuringFrame();  // `Async_LoadDuringFrame`
  // `DrawTimerText`: scenario timer (display and expiry: zone event 0x12).
  const TimerFrame timer = p_.world.timer().frame(g.gameTimeMs);
  if (timer.visible) host_->drawTimerText(timer.text());
  if (timer.fireZone) p_.characterHost.addZoneToScene(0x12);
  host_->updateAreaSlotObjectColors();
  updateGameClock();
  ++frames_;
}

std::vector<std::string> GameLoop::errors() const {
  std::vector<std::string> all = errors_;
  for (const std::string& e : engine_.errors()) all.push_back(e);
  for (const std::string& e : p_.characterHost.wiringErrors()) all.push_back(e);
  return all;
}

}  // namespace omikron::game
