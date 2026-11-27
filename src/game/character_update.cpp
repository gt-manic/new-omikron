#include "game/character_update.h"

#include <cmath>

#include "core/orig_addr.h"
#include "game/character_physics.h"
#include "game/duel.h"
#include "game/animation_math.h"
#include "game/head_aim.h"

namespace omikron::game {

using formats::Vec3;

namespace {

// The original's loops (`while (360 < v) v -= 360; while (v < 0) v += 360`) on the x angle and yaw; the z angle is not wrapped.
void wrapAngles(Perso& p) {
  for (float* v : {&p.rotX, &p.yaw}) {
    while (360.0f < *v) *v -= 360.0f;
    while (*v < 0.0f) *v += 360.0f;
  }
}

constexpr double kRadToDeg = 57.29577951308232;

}  // namespace

// `.CTL` driver host of a `Perso`: input comes from the engine host, moves and rotations apply to the character (position,
// angles, model root node) and messages go to the player's handler queue.
class PersoControlHost : public ControlHost {
 public:
  PersoControlHost(CharacterUpdater& updater, int slot) : u_(updater), slot_(slot) {}

  uint32_t pollInput() override { return u_.host_.pollInputDevices(); }
  float frameDelta() override { return u_.globals.dt; }

  // No effect when `g_flFrameDeltaTime` is 0 or during a duel; the vector is rotated by the character matrix (+0x120), then
  // added to its position and root node.
  void translate(const Vec3& v) override {
    ORIG_ADDR(0x0045c2f0);  // ApplyPersoTranslation
    if (u_.globals.dt == 0.0f || u_.globals.duelCameraPhase != 0) return;
    Perso& p = u_.persos_.at(slot_);
    const Vec3 w = transform(v, p.worldMatrix);
    for (int a = 0; a < 3; ++a) p.position[static_cast<size_t>(a)] += w[static_cast<size_t>(a)];
    u_.persos_.offsetNode(slot_, w);
  }

  // No effect when `g_flFrameDeltaTime` is 0 or during a duel.
  void addRotation(const Vec3& d) override {
    ORIG_ADDR(0x0045c1b0);  // AddObjectRotation
    if (u_.globals.dt == 0.0f || u_.globals.duelCameraPhase != 0) return;
    Perso& p = u_.persos_.at(slot_);
    p.rotX += d[0];
    p.yaw += d[1];
    p.rotZ += d[2];
    wrapAngles(p);
  }

  // Degrees per frame, times `dt`; no effect during a duel (no `dt` == 0 test: the product is zero).
  void rotatePerFrame(const Vec3& d) override {
    ORIG_ADDR(0x0045c080);  // ApplyObjectRotation
    if (u_.globals.duelCameraPhase != 0) return;
    Perso& p = u_.persos_.at(slot_);
    p.rotX += d[0] * u_.globals.dt;
    p.yaw += d[1] * u_.globals.dt;
    p.rotZ += d[2] * u_.globals.dt;
    wrapAngles(p);
  }

  // `RotateCameraFromMouseDelta(owner, dx, dy)`: the player controller turns the yaw and pitches the view.
  void mouseLook() override {
    int dx = 0, dy = 0;
    u_.host_.mouseDeltas(dx, dy);
    u_.controller.rotateByMouse(dx, dy, u_.globals.dt, u_.globals.gameplaySuspended);
  }

  // `QueueScriptCommand(pOwner, name)`: only the player queues its messages.
  void script(const std::string& message) override { u_.mdQueue.queue(&u_.persos_.at(slot_), u_.persos_.player(), message); }

  // Animation displacement (active, knocked down, climbing, falling, swimming states): `flPosX` and `flPosZ` get it, `flPosY`
  // too in the last four; the root node gets all of it.
  void moved(const Vec3& unscaled) override {
    ORIG_ADDR(0x0045c680);  // UpdateObjectAnimation
    Perso& p = u_.persos_.at(slot_);
    Vec3 delta = unscaled;
    if (u_.md.scaleMovement != 0 && &p == u_.persos_.player()) {  // `ScaleVectorXZ` (0x466540): approach step scale
      delta[0] = unscaled[0] * u_.md.moveScale;
      delta[2] = unscaled[2] * u_.md.moveScale;
    }
    p.position[0] += delta[0];
    if (p.state == PersoState::Falling || p.state == PersoState::Swimming || p.state == PersoState::KnockedDown || p.state == PersoState::Climbing) p.position[1] += delta[1];
    p.position[2] += delta[2];
    u_.persos_.offsetNode(slot_, delta);
    // GotoMovement / CameraFollow / PathMove (player in the slider): the last safe position gets the displacement too. In
    // GotoMovement and PathMove, while the camera object exists, its instance follows the player's animation (`slf_112` boarding:
    // the door opens; `slf_113` seated) at this frame's clamped time; in PathMove the screen leaves the fade and the player is
    // hidden every frame (`SetScreenFadeMode(0)`, `SetPersoVisibility(player, 0)`).
    if (p.state == PersoState::GotoMovement || p.state == PersoState::CameraFollow || p.state == PersoState::PathMove) {
      p.saved[0] += delta[0];
      p.saved[2] += delta[2];
      if (p.state != PersoState::CameraFollow && u_.host_.sliderCameraExists()) {
        u_.host_.animateSliderCamera(p.state == PersoState::PathMove, p.anim ? p.anim->prevTime() : 1.0f);
        if (p.state == PersoState::PathMove) {
          u_.host_.setScreenFadeMode(0);
          u_.host_.setPersoVisibility(p, false);
        }
      }
    }
  }

  // Position part: the root node takes the character position (without it a duel opponent's root drifts and hits miss).
  void animationSet() override {
    ORIG_ADDR(0x0045c3b0);  // SetObjectAnimation
    const Perso& p = u_.persos_.at(slot_);
    u_.persos_.setNodePosition(slot_, p.position);
  }

  // `UpdateObjectAnimation` (0x45c680), shooting part. In active, knocked down, climbing, falling, swimming, dead and shooting
  // states, a shot request (`g_bShootAnimUpdateFlag`, set by `MDSHOOT0`) becomes a pending shot while the clip runs; a finished
  // clip updates the attack animation (nothing without a combat table) and clears the request.
  bool shootStates() const {
    switch (u_.persos_.at(slot_).state) {
      case PersoState::Active:
      case PersoState::KnockedDown:
      case PersoState::Climbing:
      case PersoState::Falling:
      case PersoState::Swimming:
      case PersoState::Dead:
      case PersoState::Shooting: return true;
      default: return false;
    }
  }
  void shootRequestPending() override {
    if (!shootStates() || !u_.md.shootAnimUpdate) return;
    u_.globals.pendingFireProjectile = true;
    u_.md.shootAnimUpdate = false;
  }
  bool combatCompleteAnimation() override {
    if (u_.persos_.at(slot_).state != PersoState::CombatComplete) return false;
    u_.md.shootAnimUpdate = false;
    return true;
  }
  void attackAnimationFinished() override {
    if (!shootStates()) return;
    u_.host_.updateAttackAnimation(u_.persos_.at(slot_), u_.md.shootAnimUpdate);
  }

  // `FinishObjectAnimation` (0x45cf50), combat effects and displacement: no state test, so the player's shot countdown is updated
  // twice in a frame where its clip loops. Invisible at `dt` = 1, where a clip is never overrun.
  void finishShootRequest() override {
    if (!u_.md.shootAnimUpdate) return;
    u_.globals.pendingFireProjectile = true;
    u_.md.shootAnimUpdate = false;
  }
  void finishAttackAnimation() override { u_.host_.updateAttackAnimation(u_.persos_.at(slot_), u_.md.shootAnimUpdate); }
  void finishMoved(const Vec3& delta) override {
    ORIG_ADDR(0x0045cf50);  // FinishObjectAnimation
    Perso& p = u_.persos_.at(slot_);
    p.position[0] += delta[0];
    p.position[2] += delta[2];
    u_.persos_.offsetNode(slot_, delta);
  }

  // `UpdateObjectAnimation`, DuelAI state: the duel collision grid.
  DuelAnim duelAnimation() override {
    const Perso& p = u_.persos_.at(slot_);
    if (p.state != PersoState::DuelAI) return DuelAnim::NotDuel;
    if (p.gridCell == -1 || !u_.duel) return DuelAnim::NoCell;
    return u_.globals.duelCameraPhase == 0 ? DuelAnim::Substeps : DuelAnim::Single;
  }
  // `UpdateObjectAnimation` jump table (0x45ce40, 17 entries, `CMP EAX,0x10 ; JA 0x0045ce11`): these states get no
  // displacement (e.g. the player Idle during `RegisterPersoBankList` misses the first frame's).
  bool animatedState() override {
    switch (u_.persos_.at(slot_).state) {
      case PersoState::Idle:
      case PersoState::ScriptControlled:
      case PersoState::SceneReinit:
      case PersoState::ScriptPause:
      case PersoState::Cutscene:
      case PersoState::DeathHandled: return false;
      default: return true;
    }
  }
  void duelBegin() override { u_.duel->gridBegin(u_.persos_.at(slot_).gridCell); }
  void duelStepDone() override { u_.duel->gridStepDone(u_.persos_.at(slot_).gridCell); }

 private:
  CharacterUpdater& u_;
  int slot_;
};

CharacterUpdater::CharacterUpdater(PersoSystem& persos, CharacterHost& host) : persos_(persos), host_(host) {}

bool CharacterUpdater::startControl(int slot, std::shared_ptr<const formats::CtlFile> ctl, bool inputEnabled) {
  Perso& p = persos_.at(slot);
  if (!p.anim || !ctl) return false;
  p.ctl = std::move(ctl);
  p.controlSlot = slot;
  p.controlHost = std::make_unique<PersoControlHost>(*this, slot);
  p.anim->isPlayer = slot == persos_.activeSceneIndex;
  p.anim->setOrientation(p.worldMatrix);
  p.control = std::make_unique<CharacterControl>(*p.ctl, *p.anim, *p.controlHost);
  p.control->shareRepeatCounter(&inputRepeatCounter);
  p.control->shareFlushCounter(&globals.inputFlushes);
  p.control->finishOnExactEnd = finishOnExactEnd;
  return p.control->start(inputEnabled);
}

void CharacterUpdater::updateControl(Perso& p, const char* error) {
  if (!p.control) return;
  p.anim->setOrientation(p.rootMatrix());  // the root node's matrix (+0x120 unless linked)
  if (!p.control->update()) host_.showError(error);
}

// Misleading original name: this is the active character update (`.CTL` driver, collisions, physics). With `bNeedsUpdate` set,
// the character takes its yaw from its root node and restarts the start table (the death table, id 400, when dead). Outside
// PathMove and CameraFollow (and not just leaving it), collisions offset the position (unless dead), then physics and zones.
void CharacterUpdater::followCharacterPath(Perso& p) {
  ORIG_ADDR(0x00466580);  // FollowCharacterPath
  const int slot = persos_.indexOf(p);
  if (p.needsUpdate != 0) {
    p.needsUpdate = 0;
    const Mat3 m = persos_.rootWorldRotation(slot);
    const Vec3 forward = transform({0.0f, 0.0f, -1.0f}, m);
    p.yaw = static_cast<float>(std::atan2(static_cast<double>(forward[2]), static_cast<double>(forward[0])) * kRadToDeg - -90.0);
    if (p.control) {
      p.control->startTable(p.ctl->firstTable());
      if (p.state == PersoState::Dead || p.state == PersoState::DeathHandled) {
        if (const formats::CtlTable* death = p.ctl->findTable(400)) p.control->startTable(static_cast<int>(death - p.ctl->tables.data()));
      }
    }
  }
  updateControl(p, "can't use goto next movement ! : ");
  if (p.state != PersoState::PathMove && p.state != PersoState::CameraFollow && p.prevState != PersoState::CameraFollow) {
    float delta[3];
    if (physics) {
      const Vec3 d = physics->resolveCollisions(p);
      delta[0] = d[0], delta[1] = d[1], delta[2] = d[2];
    } else {
      host_.resolveCollisions(p, delta);
    }
    if (p.state != PersoState::Dead) {
      for (int a = 0; a < 3; ++a) p.position[static_cast<size_t>(a)] += delta[a];
      persos_.offsetNode(slot, {delta[0], delta[1], delta[2]});
    }
    if (physics)
      physics->applyCharacterPhysics(p);
    else
      host_.applyCharacterPhysics(p);
    host_.scanScenarioZones(p);
  }
}

// Step 4 of `UpdateAllCharacters`: flag bit 0 is cleared, then queued handlers run in order. A handler can queue more messages
// (by starting a movement: `MDSTOPW`...); the original rereads the count each turn, so they run in the same pass.
void CharacterUpdater::runQueuedMessages(Perso& p) {
  p.flags &= ~1u;
  MdContext ctx{persos_, host_, globals, controller, md};
  for (size_t i = 0; i < mdQueue.pending().size(); ++i) {
    const Md id = mdQueue.pending()[i];
    if (onMessage) onMessage(id, true, p);
    runMdHandler(id, ctx, p);
    if (onMessage) onMessage(id, false, p);
  }
  mdQueue.clear();
}

// Step 6: a dead character's dialogue menu, driven by `g_dwDialogueMenuState`.
void CharacterUpdater::dialogueMenu() {
  uint32_t keys = globals.dialogueInputOverride;
  int menu;
  switch (globals.dialogueMenuState) {
    case 0: keys = 0; menu = 0; break;
    case 1: keys = 0; menu = 1; break;
    case 2:
    case 7:
    case 8: menu = 2; keys = (globals.polledInput & 0xc) | globals.dialogueInputOverride; break;
    case 3: keys = 0; menu = 3; break;
    case 4: menu = 4; break;
    case 5: menu = 5; break;
    case 6: keys = 0; menu = 6; break;
    default: return;
  }
  host_.updateTextMenu(menu, keys);
}

// Step 7: free head look of an active or falling character (look keys, 6 per frame x dt, and mouse), bounds ±40° (X) and ±70° (Y).
// The player switches the camera to mode 3.
void CharacterUpdater::freeHeadLook(Perso& p, int slot) {
  if (180.0f <= p.target[0]) p.target[0] -= 360.0f;
  if (180.0f <= p.target[1]) p.target[1] -= 360.0f;
  const uint32_t keys = globals.polledInput;
  const float step = globals.dt * 6.0f;
  if (keys & 4) p.target[0] -= step;
  if (keys & 8) p.target[0] += step;
  if (keys & 1) p.target[1] += step;
  if (keys & 2) p.target[1] -= step;
  int dx = 0, dy = 0;
  host_.mouseDeltas(dx, dy);
  const double dt = static_cast<double>(globals.dt);
  p.target[1] = static_cast<float>(static_cast<double>(p.target[1]) - static_cast<double>(static_cast<float>(dx * controller.mouse.turnSensitivityPercent)) * dt * 0.01);
  p.target[0] = static_cast<float>(static_cast<double>(p.target[0]) - static_cast<double>(static_cast<float>(dy * controller.mouse.pitchSpeed)) * dt * 0.01);
  if (p.target[0] < -40.0f) p.target[0] = -40.0f;
  if (40.0f < p.target[0]) p.target[0] = 40.0f;
  if (70.0f < p.target[1]) p.target[1] = 70.0f;
  if (p.target[1] < -70.0f) p.target[1] = -70.0f;
  if (p.target[0] < 0.0f) p.target[0] -= -360.0f;
  if (p.target[1] < 0.0f) p.target[1] -= -360.0f;
  p.headMatrix = orientationMatrix(p.target[0], p.target[1], p.target[2]);
  persos_.pointHeadMatrix(slot);  // `SetObjectWorldMatrix(Perso+0x10, Perso+0x144)`
  host_.setCameraFlag(0x80, dx != 0 || dy != 0);
  const Perso* player = persos_.player();
  if (player != nullptr && slot == persos_.activeSceneIndex && host_.cameraMode() != 3) {
    CameraModeRequest& d = globals.cameraDescriptor;
    d.transitionDuration = 0.0f;
    d.easing = 1;
    d.field10 = -1;
    d.persoIndex = slot;
    d.persoIndex2 = slot;
    d.mode = 3;
    host_.setCameraMode(d);
  }
  p.headLook = 0;
}

// For each of the 100 slots: inactive (0) skipped; loaded outside the scene (1): scene reset only; linked to the scene (2): the
// four limb timers count down `dt`, the state picks the update, the player (or active duel) animates its voices, the player runs
// its queued messages, the world matrix is rebuilt, dead-character dialogue and free head look run, then the look at a target.
// After the loop: player state (gauge, duel, shooting). Head (steps 7 and 8): `SetCharacterHeadAim` and the angles are in
// `game/head_aim`, the `Tete` node in `PersoSystem` (`pointHeadMatrix`, `prepareHeadLook`).
void CharacterUpdater::update() {
  ORIG_ADDR(0x004681c0);  // UpdateAllCharacters
  host_.resetGridCellFlags();
  for (int slot = 0; slot < PersoSystem::kCount; ++slot) {
    Perso& p = persos_.at(slot);
    if (p.active == 0) continue;
    if (p.active == 1) {
      if (p.state == PersoState::SceneReinit) host_.sceneReinit(p);
      continue;
    }
    for (float& t : p.fireCooldowns) t -= globals.dt;

    switch (p.state) {
      case PersoState::Idle:
        break;  // FUN_00466570: a bare `ret`
      case PersoState::Active:
      case PersoState::KnockedDown:
      case PersoState::Climbing:
      case PersoState::Falling:
      case PersoState::Swimming:
        followCharacterPath(p);
        break;
      case PersoState::DuelAI: host_.duelAI(p); break;
      case PersoState::Shooting:
      case PersoState::CombatComplete: host_.playerCharacter(p); break;
      case PersoState::ScriptControlled: host_.scriptState(p); break;
      case PersoState::SceneReinit: host_.sceneReinit(p); break;
      case PersoState::GotoMovement:
      case PersoState::PathMove:  // ValidateGotoNextMovement (0x466b00)
        updateControl(p, "can't use goto next movement ! : ");
        break;
      case PersoState::ScriptPause: host_.scriptStateMachine(p); break;
      case PersoState::Cutscene: host_.cutscene(p); break;
      case PersoState::DeathHandled:
        host_.scriptStateMachine(p);
        [[fallthrough]];
      case PersoState::Dead:  // CheckCharacterControl (0x466950)
        updateControl(p, "error in control engine while dialogue ()");
        host_.scanScenarioZones(p);
        break;
      case PersoState::CameraFollow: break;  // no case in the original `switch`
    }

    const bool isPlayer = slot == persos_.activeSceneIndex;
    if ((isPlayer || slot == activeDuelPerso) && p.state != PersoState::ScriptControlled && p.state != PersoState::Dead && p.state != PersoState::SceneReinit &&
        p.state != PersoState::ScriptPause && p.state != PersoState::Cutscene && p.state != PersoState::DeathHandled) {
      host_.updateChildVoices(p);
    }

    if (isPlayer) runQueuedMessages(p);

    p.worldMatrix = orientationMatrix(p.rotX, p.yaw, p.rotZ);

    if ((p.state == PersoState::Dead || p.state == PersoState::DeathHandled) && !globals.gameplaySuspended) dialogueMenu();

    if ((p.state == PersoState::Active || p.state == PersoState::Falling) && p.headLook != 0) {
      freeHeadLook(p, slot);
    } else {
      if (p.lookAtTarget == -1) {
        setCharacterHeadAim(p, 0.0f, 0.0f, globals.dt);
        persos_.pointHeadMatrix(slot);
      }
      const Perso* player = persos_.player();
      if (player != nullptr && isPlayer && host_.cameraMode() == 3) {
        CameraModeRequest& d = globals.cameraDescriptor;
        d.transitionDuration = 0.0f;
        d.easing = 1;
        d.mode = 0x10;
        host_.setCameraMode(d);
      }
    }

    PersoSystem::HeadLookPose look;
    if (p.lookAtTarget != -1 && persos_.prepareHeadLook(slot, p.lookAtTarget, look)) {
      const HeadAimAngles aim = headAimToward(look.headRotation, look.headPosition, look.targetHeadPosition);
      setCharacterHeadAim(p, aim.angleX, aim.angleY, globals.dt);
      persos_.pointHeadMatrix(slot);
    }
    host_.renderCharacter(p);
  }
  if (Perso* player = persos_.player()) host_.afterCharacters(*player);
}

}  // namespace omikron::game
