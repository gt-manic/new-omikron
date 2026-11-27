#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "core/game_files.h"
#include "core/game_random.h"
#include "core/result.h"
#include "formats/ctl.h"
#include "game/character_update.h"
#include "game/fight_grid.h"
#include "game/perso.h"
#include "game/scene_graph.h"
#include "game/scene_slots.h"
#include "game/tag_characters.h"
#include "vm/tag_interpreter.h"

namespace omikron::game {

// Hand-to-hand combat ("duel"): `StartTagDuel` (opcode 0x3E) runs `StartPersoDuel` then `StartFightScene`; each frame
// `UpdateAllCharacters` calls `UpdateDuelAI` for both fighters (order by index), then `UpdatePersoPairCombat` (0x49b1f0).
//
// A fighter (`g_pDuelPersoA` = player, `g_pDuelPersoB` = opponent, 0x8C used bytes of a 0xA0 record) holds the `Perso`, the
// current moves of its combat `.CTL` graph, the move's combat state (byte 0 of `dwCombat`), AI state, timers and health.
// `FightGrid` tests attack node spheres against the opponent's boxes; `ResolvePersoMeleeCombat` derives damage and reactions.
//
// The duel camera gives its position and target to `CameraSystem` (`cameraRig`). The HUD lives in `game/hud`; `fight.scx`,
// screen fades and the camera mode go through `Duel::Host`.
class Duel {
 public:
  // Indexed like the original (`g_pDuelPersoA` + n x 4); moves are (table, index) refs into the character's `.CTL` graph.
  struct Fighter {
    int perso = -1;                       // [0x00] `Perso` index (-1: none)
    formats::CtlRef lastMove, olderMove;  // [0x01] [0x02] previous distinct move, copy of the old current one
    float prevTimeOld = 0, prevTime = 0;  // [0x03] [0x04] previous animation times kept by `UpdateDuelCharacter`
    formats::CtlRef move;                 // [0x05] current move of the control slot
    formats::CtlRef hitMove;              // [0x06] last move that hit (a hit counts once per move)
    float animPrev = 0, animCur = 0;      // [0x07] [0x08] previous and current animation time, read by `InitDuelCharacter`
    formats::CtlRef hurtHigh, hurtLow, hurtGround, hurtThrown;  // [0x09]..[0x0C] reaction moves: `dwCombat & 0xFFFF` 3, 4, 5, 9
    formats::CtlRef runStart, runStop;    // [0x0E] [0x0F] `dwCombat & 0xFFFF` 0x12 and 0x14
    uint32_t prevState = 0, state = 0;    // [0x10] [0x11] move combat state (byte 0 of `dwCombat`)
    uint32_t param1 = 0;                  // [0x12] byte 1 of `dwCombat`
    float param2 = 0;                     // [0x13] byte 2
    uint32_t param3 = 0;                  // [0x14] byte 3
    uint32_t flags = 0;                   // [0x15]
    const formats::CtlProfile* profile = nullptr;  // [0x16] graph combat profile
    uint32_t aiState = 0;                 // [0x17] AI sub-state
    uint32_t timer1Start = 0, timer1End = 0;  // [0x19] [0x1A]
    uint32_t timer2Start = 0, timer2End = 0;  // [0x1B] [0x1C]
    float reactionDelay = 0;              // [0x1D] bits of the received hit's float parameter
    uint32_t reserved1E = 0;              // [0x1E]
    int16_t health = 0;                   // [0x1F] health; +0x7E: `lastDamage`
    int16_t lastDamage = 0;
    uint32_t keepHealth = 0;              // [0x20] nonzero: `InitDuelCharacter` does not write health to the record
    float attack = 0;                     // [0x21] attack x 0.005 (+0x84)
    float dodge = 0;                      // [0x22] dodge x 0.005 x 0.25 (+0x88)
  };
  // `Fighter::flags` bits.
  static constexpr uint32_t kFlagWantsHit = 0x1, kFlagGuarded = 0x20, kFlagAttacking = 0x40, kFlagNoHit = 0x80, kFlagReactionDone = 0x100, kFlagStepping = 0x200, kFlagOpponentStepping = 0x400;

  // What the duel asks of systems outside it.
  class Host {
   public:
    virtual ~Host() = default;
    // `SetCameraMode(0xE, &CameraModeDescriptor_00930800)`: the duel camera.
    virtual void startDuelCamera(const CameraModeRequest&) {}
    // `LoadScptDataScene("fight.scx")`, `ResetSpriteSystem`, `ApplyInputBindings(3)` on entering the duel.
    virtual void startDuelScene() {}
    // `InitializeHudGauges` (0x448fa0), first thing in `StartFightScene`: gauge particles draw 70 times from `rand()`.
    virtual void initializeHud() {}
    // `SetScreenFadeMode(fadeOut)` (0x41e1b0, curtain bars): 0 reopens when the adventure resumes, 1 closes after the last hit.
    virtual void setScreenFadeMode(int /*fadeOut*/) {}
    // `ResetSpriteSystem`, `ResetDuelCamera` & co: no effect on the simulation.
    virtual void presentation(const char* /*what*/) {}
  };

  using RandomFn = std::function<int(uint32_t caller)>;
  using ClockFn = std::function<uint32_t()>;

  Duel(PersoSystem& persos, CharacterUpdater& updater, TagCharacters& stats, SceneSlots& slots, SceneGraph& graph, const GameFiles& files, GameRandom& random);

  // Random (main-thread stream by default) and clock (`GetElapsedTime`, ms): a replay can replace them.
  // Assisted replay (diagnostics): true forces a grid collision this frame (the port's geometry sometimes misses a hit).
  std::function<bool()> forceCollision;
  RandomFn randomFn;
  // Scenario command `LoadPersoAnimBank` (end of duel): wire to `ScenarioEngine::loadPersoAnimBank`.
  std::function<void()> scenarioLoadPersoAnimBank;
  ClockFn clockFn;
  Host* host = nullptr;
  FightGrid grid;

  // Opcode 0x3E.
  Result<vm::TagWorldResult> startTagDuel(const vm::TagWorldCall& call);

  // --- Original functions (exposed for tests) ---
  // `StartPersoDuel(slot, bank)`: `slot` -1 ends the duel.
  void startPersoDuel(int slot, int bank);
  // `StartFightScene(A, B)`
  void startFightScene(int playerSlot, int opponentSlot);
  // `SetFightAnimationBank(controlSlot, _, bank)`
  void setFightAnimationBank(int controlSlot, int bank);
  // `UpdateDuelAI(perso)`
  void updateDuelAI(Perso& p);
  // End of `UpdateAllCharacters` when the player is in DuelAI. True when it ran (camera phase zero): the caller then draws
  // the gauges (`Hud::drawCharacterGauges`) for `fighterA()` and `fighterB()`.
  bool afterCharacters();
  // `UpdateObjectAnimation` grid hooks (character cell).
  void gridBegin(int cell) { grid.applyChildren(cell); }
  void gridStepDone(int cell) { grid.collide(cell); }
  // `UpdateDuelCameraRig`, called by `UpdateCameraObject` in mode 0xE: orbits the two fighters with a line-of-sight trace.
  // When a fighter's move has bit 0 of `dwCombat` byte 3 (fall), `UpdateDuelCameraFall` (0x4463c0) copies its health to
  // its record, clears `keepHealth`, and the camera sways.
  void updateCameraRig();
  // Rig output: position (`g_flDuelCameraX/Y/Z`), pivot X and target Y, Z.
  struct CameraRig {
    formats::Vec3 position = {0, 0, 0};
    float pivotX = 0, targetY = 0, targetZ = 0;
  };
  const CameraRig& cameraRig() const { return rig_; }
  // `IntersectSegmentObjects` for the rig's line-of-sight trace: first point where the segment hits geometry.
  std::function<bool(const formats::Vec3& from, const formats::Vec3& to, formats::Vec3& hit)> traceSegment;
  // `ResetDuelCamera` (0x445ac0, from `StartPersoDuel(-1)`): ends camera phases, sets player and opponent states from the
  // outcome, runs `LoadPersoAnimBank` (resumes the duel's tag context, reloads the player's exploration graph), resets fighters.
  void resetDuelCamera();
  // DuelAI branch of `ResetEngineAndReloadAdventureScene` (0x4193e0, loading during a duel): clears grid, fighters, opponent slot.
  void abortForSceneReload();
  // Opcode 0x51 `EndTagFight` (0x403f10) and the player part of `EndFightScene` (0x422730): Active, start graph, no shooter.
  Result<vm::TagWorldResult> endTagFight(const vm::TagWorldCall& call);
  void endFightScene(int unloadMap);
  // FPS part of `EndFightScene` (Shooting opponents, fight table, projectiles, effects): wired to `Shooter::endFightScene`.
  std::function<void()> endShooting;
  // `SeparateOverlappingPersos(p)` (0x49a610), from `ApplyCharacterPhysics` for a DuelAI character.
  void separateOverlappingPersos(Perso& p);

  Fighter& fighterA() { return a_; }
  Fighter& fighterB() { return b_; }
  const Fighter& fighterA() const { return a_; }
  const Fighter& fighterB() const { return b_; }
  bool active() const { return activeOpponent_ != -1; }
  int activeOpponent() const { return activeOpponent_; }
  int cameraPhase() const { return updater_.globals.duelCameraPhase; }
  float distance() const { return distance_; }
  int cameraState() const { return cameraState_; }
  uint32_t fightActionMode() const { return actionMode_; }
  const std::vector<std::string>& errors() const { return errors_; }
  // `BYTE_0091031f` (config "disable_fight_ai"): the opponent AI does not run.
  bool disableFightAi = false;
  // `DAT_0090e1a6`: fight difficulty (default 1); at 0 or 1 the player's dodge rises by 0.5 or 0.25.
  int difficulty = 1;
  // Duel camera orbit option (`g_nDifficultyLevel._2_1_`, 0x90e1aa): 1 by default (`InitializeSaveDefaults`).
  bool cameraOrbitOption = true;

  // One motion sample per frame (`RecordCharacterMotionSample`, 0x49b220), the last 60: replayed by the finisher sequence.
  struct MotionSample {
    Vec3 position[2] = {};
    Vec3 rotation[2] = {};
    formats::CtlRef move[2];
    float prevTime[2] = {0, 0};
    float dt = 0;
  };
  const std::vector<MotionSample>& motionSamples() const { return samples_; }

 private:
  Fighter& fighterOf(const Perso& p) { return persos_.indexOf(p) == a_.perso ? a_ : b_; }
  Fighter& other(const Fighter& f) { return &f == &a_ ? b_ : a_; }
  Perso& persoOf(const Fighter& f) { return persos_.at(f.perso); }
  const formats::CtlFile& ctlOf(const Fighter& f) { return *persoOf(f).ctl; }
  CharacterControl& controlOf(const Fighter& f) { return *persoOf(f).control; }
  int& phase() { return updater_.globals.duelCameraPhase; }  // `g_nDuelCameraPhase`
  int rand(uint32_t caller) { return randomFn ? randomFn(caller) : random_.rand(caller); }
  uint32_t now() { return clockFn ? clockFn() : 0; }

  void syncPose(const Perso& p);
  void initDuelCharacter(Fighter& f);
  void updateDuelCharacter(Fighter& f);
  void updateFightAiState(int controlSlot);
  void selectRandomAttackAnimation(Fighter& f);
  void selectRandomReactionAnimation(Fighter& f);
  void queueProfileItem(Fighter& f, const formats::CtlProfileItem& item, uint32_t mask);
  void queue(Fighter& f, const std::vector<uint32_t>& actions, uint32_t mask);
  void timer1Delay(Fighter& f, uint32_t callerAddr);
  void timer2Delay(Fighter& f, uint32_t callerAddr);
  void drawWeights(Fighter& f, uint32_t callerAddr);
  void resetTimer1(Fighter& f, uint32_t delayCaller, uint32_t weightCaller);
  void startFinisher(Fighter& attacker, Fighter& defender);
  int heavyDamage(const Fighter& attacker, const Fighter& defender, int base);
  int lightDamage(const Fighter& defender);
  void applyDamage(Fighter& defender, int damage);
  void resolveMeleeCombat(Fighter& attacker, Fighter& defender);
  void rebuildCellContents(Fighter& f, uint32_t mask);
  void computeGlobalDistance();
  // Duel camera.
  void updateOrbitCamera(bool smooth, float angle, float pitch, float targetHeight);
  bool setOrbitCamera(float radius, float angle, float pitch, float targetHeight, bool setTarget);
  void initDuelCamera(float angleStep, float height, float targetHeight);
  bool interpolateDuelCamera();
  void seedRandomDuelCamera(float height);
  void updateDuelCameraFall(Fighter& falling);
  void rotateTowardTarget(Fighter& f, Fighter& target, bool blend);
  void recordMotionSample(Fighter& f);
  void applyMotionSample(Fighter& f);
  void setBank(Fighter& f, formats::CtlRef move, float startTime);
  formats::CtlRef findMoveByCombat(const Perso& p, uint32_t value, uint32_t mask) const;
  formats::CtlRef findMoveById(const Perso& p, uint32_t key) const;
  float statFloat(int slot, int stat);
  int32_t stat(int slot, int stat);
  ObjectRef nodeOf(const Perso& p, int node);
  void fail(std::string message) { errors_.push_back(std::move(message)); }

  PersoSystem& persos_;
  CharacterUpdater& updater_;
  TagCharacters& stats_;
  SceneSlots& slots_;
  SceneGraph& graph_;
  const GameFiles& files_;
  GameRandom& random_;
  Host defaultHost_;

  Fighter a_, b_;
  int activeOpponent_ = -1;  // `g_nActiveDuelPersoIndex`
  bool finisher_ = false;    // `g_pDuelPersoBPtr != 0`: a throw is in progress
  const Fighter* finisherAttacker_ = nullptr;
  const Fighter* finisherDefender_ = nullptr;
  int phaseCount_ = 2;       // `g_dwDuelCameraPhaseCount`
  int cameraState_ = 0;      // `g_nDuelCameraState`
  uint32_t actionMode_ = 0;  // `g_dwFightActionMode`
  float distance_ = 0;       // `_DAT_00906f44`
  float separationRadius_ = 0;  // `_DAT_00906f2c`
  uint32_t orbitFrames_ = 0, orbitPeriod_ = 1;  // `g_dwOrbitCameraFrameCount`, `g_dwOrbitCameraFramePeriod`
  float fallTimer_ = 0;         // `_DAT_00530c28`: fall camera elapsed frames, capped by `fallBudget_`
  float fallBudget_ = 0;        // `_DAT_00530c78`
  CameraRig rig_;               // `g_flDuelCameraX/Y/Z`, `g_flDuelCameraPivotX`, `g_flDuelCameraTargetY/Z` (0x907094..0x9070a8)
  bool orbitEnabled_ = false;   // `g_bDuelCameraOrbitEnabled` (0x906f20, byte 2 of the difficulty level)
  int cameraTarget_ = 0;        // `g_dwDuelCameraTarget` (0x907090): 1 when a fighter falls
  float smoothPosition_ = 0.5f, smoothTarget_ = 0.1f;  // `_DAT_00530c60`, `_DAT_00530c6c`: `UpdateOrbitCamera` position and pivot smoothing
  float interpDuration_ = 0;    // `_DAT_00530c64`
  float interpElapsed_ = 0;     // `_DAT_00530c7c`
  int flip_ = 0;                // `DAT_00530c90`
  bool seeded_ = false;         // `g_bDuelCameraSeeded` (0x530c80)
  float orbitAngle_ = 0, orbitRadius_ = 0, pitch_ = 0;  // `g_flDuelCameraOrbitAngle`, `g_flDuelOrbitRadius`, `g_flDuelCameraPitch`
  float seedRate_ = 0;          // `_DAT_00530c84`
  int prevPhase_ = 0;           // `g_nPrevDuelCameraPhase` (0x530c24)
  float fallY_ = 0, fallTargetY_ = 0, fallAngle_ = 0;  // `_DAT_00530c88`, `_DAT_00530c8c`, `_DAT_00530c68`
  std::vector<MotionSample> samples_;
  size_t sampleIndex_ = 0;     // `g_dwDuelMotionSampleIndex`
  uint32_t sampleCounter_ = 0;  // `g_dwMotionSampleCounter`
  std::vector<std::string> errors_;
};

}  // namespace omikron::game
