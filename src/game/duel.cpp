#include "game/duel.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include "core/orig_addr.h"
#include "game/animation_math.h"
#include "game/character_physics.h"
#include "game/collision_math.h"

namespace omikron::game {

using formats::CtlRef;
using formats::Vec3;

namespace {

float f(double v) { return static_cast<float>(v); }
constexpr double kRadToDeg = 57.29577951308232;
constexpr double kDegToRad = 0.017453292519943295;
constexpr uint32_t kNoInput = 0x40000000;

// Constant action lists of `Runtime.exe` (0x4cad0c..0x4cada8): logical input masks to queue; 0x40000000 is "no input".
const std::vector<uint32_t> kQueueNeutral = {kNoInput};            // 0x4cad30
const std::vector<uint32_t> kQueueBackFive = {2, 2, 2, 2, 2};      // 0x4cad0c
const std::vector<uint32_t> kQueueEightFive = {8, 8, 8, 8, 8};     // 0x4cad40 (count is `g_dwFightAnimationBankId`, 5)
const std::vector<uint32_t> kQueueFourFive = {4, 4, 4, 4, 4};      // 0x4cad54
const std::vector<uint32_t> kQueueHighPunch = {0x48, kNoInput};    // 0x4cad6c
const std::vector<uint32_t> kQueueLowPunch = {0x88, kNoInput};     // 0x4cad78

// Return addresses of the duel `rand()` calls: caller ids in traces.
namespace caller {
constexpr uint32_t kBankDelay = 0x46531f;                                  // SetFightAnimationBank
constexpr uint32_t kAttackWeight = 0x46517b, kAttackPick = 0x4651d0;       // SelectRandomAttackAnimation
constexpr uint32_t kReactionWeight = 0x465225, kReactionPick = 0x46527a;   // SelectRandomReactionAnimation
constexpr uint32_t kGroundDelay = 0x4650e5, kGroundPick = 0x465128;        // on the ground: second timer, group 7 item
constexpr uint32_t kRushWeight = 0x464991, kRushDelay = 0x464a2d, kRushWeights = 0x464a78;  // sub-state 0x68
constexpr uint32_t kFarCoin = 0x46491c, kFarCoin2 = 0x46492f;               // (unreachable: distance > 78.74)
constexpr uint32_t kBlockCoin = 0x46504f;                                  // sub-state 0x6C: high or low punch
constexpr uint32_t kKeepDelay = 0x464f7f, kKeepWeights = 0x464fca;         // sub-states 0x69 / 0x6B
constexpr uint32_t kExpireDelay = 0x464c18, kExpireCoin = 0x464c34, kExpireSpecial = 0x464ca1, kExpirePick = 0x464cd2;  // sub-states 8 / 9 / 0xA
}  // namespace caller

float fbits(uint32_t v) { return std::bit_cast<float>(v); }

}  // namespace

Duel::Duel(PersoSystem& persos, CharacterUpdater& updater, TagCharacters& stats, SceneSlots& slots, SceneGraph& graph, const GameFiles& files, GameRandom& random)
    : persos_(persos), updater_(updater), stats_(stats), slots_(slots), graph_(graph), files_(files), random_(random) {
  host = &defaultHost_;
}

int32_t Duel::stat(int slot, int s) {
  const auto v = stats_.getCharacterStat(slot, s);
  if (!v.ok()) {
    fail("GetCharacterStat(" + std::to_string(s) + "): " + v.error());
    return 0;
  }
  return v.value();
}

ObjectRef Duel::nodeOf(const Perso& p, int node) {
  if (node < 0) return {};
  return ObjectRef{&graph_.entryNodes(p.homeEntry), node, 0};
}

// The original animation writes local matrices into model nodes (`obj+0x38`) and the root points at the `Perso`
// orientation matrix; the engine keeps the pose apart (`SkeletonPose`) and copies it into the nodes before each update.
void Duel::syncPose(const Perso& p) { persos_.syncPose(p); }

// First move (all tables, in order) with `dwCombat & mask == value`.
CtlRef Duel::findMoveByCombat(const Perso& p, uint32_t value, uint32_t mask) const {
  ORIG_ADDR(0x0047de40);  // FindRecordByMaskedField
  const formats::CtlFile& ctl = *p.ctl;
  for (size_t t = 0; t < ctl.tables.size(); ++t) {
    for (size_t m = 0; m < ctl.tables[t].moves.size(); ++m) {
      if ((ctl.tables[t].moves[m].combat & mask) == value) return {static_cast<int>(t), static_cast<int>(m)};
    }
  }
  return {};
}

// Graph form: first move with `id & 0xFFFF == key`.
CtlRef Duel::findMoveById(const Perso& p, uint32_t key) const {
  ORIG_ADDR(0x0047dc40);  // QueryMaskedKeyEntry
  const formats::CtlFile& ctl = *p.ctl;
  for (size_t t = 0; t < ctl.tables.size(); ++t) {
    for (size_t m = 0; m < ctl.tables[t].moves.size(); ++m) {
      if ((ctl.tables[t].moves[m].id & 0xFFFF) == key) return {static_cast<int>(t), static_cast<int>(m)};
    }
  }
  return {};
}

// `SetPersoBank(slot, move, time, 0)` (0x45a510) on the fighter's driver; a missing move is skipped (the original derefs 0).
void Duel::setBank(Fighter& fighter, CtlRef move, float startTime) {
  Perso& p = persoOf(fighter);
  if (!p.control || !move.valid()) return;
  p.control->setMove(move, startTime, false);
}

void Duel::queue(Fighter& fighter, const std::vector<uint32_t>& actions, uint32_t mask) {
  Perso& p = persoOf(fighter);
  if (p.control) p.control->queueActions(actions, mask);
}

void Duel::queueProfileItem(Fighter& fighter, const formats::CtlProfileItem& item, uint32_t mask) { queue(fighter, item.actions, mask); }

// The opponent is the character whose id is the first operand, in the area of the context's scene. Both load the combat
// graph (record bank 2, `BuildPersoControlFilename(id, 2)`), then `StartPersoDuel`; the duel camera starts (mode 0xE,
// fade of the second operand's duration, negative: 0). Context state 3 is set by the VM.
Result<vm::TagWorldResult> Duel::startTagDuel(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x004035d0);  // StartTagDuel
  const int32_t persoId = static_cast<int16_t>(call.args[0]);
  const int32_t duration = static_cast<int16_t>(call.args[1]);
  const int32_t bank = static_cast<int16_t>(call.args[2]);
  const uint32_t areaId = slots_.slot(call.ctx.sceneSlot).areaId;
  const auto opponent = slots_.resolvePersoSlot(persoId, areaId);
  if (!opponent.ok()) return omikron::fail("StartTagDuel: " + opponent.error());
  const int player = persos_.activeSceneIndex;
  if (player < 0) return omikron::fail("StartTagDuel: no player");
  if (auto e = stats_.loadAnimBank(player, 2)) return *e;
  if (auto e = stats_.loadAnimBank(opponent.value(), 2)) return *e;
  startPersoDuel(opponent.value(), bank);
  CameraModeRequest& d = updater_.globals.cameraDescriptor;
  d.transitionDuration = duration < 0 ? 0.0f : static_cast<float>(duration);
  d.easing = 1;
  d.field10 = -1;
  d.mode = 0xE;
  host->startDuelCamera(d);
  return vm::TagWorldResult{};
}

// `slot` -1 ends a duel. Otherwise the opponent is linked to the scene and gets an input-less control slot with its combat
// graph and a render mesh; each fighter gets a grid cell (root node) crossed with the other's, its 15 nodes registered as
// boxes of its cell; both go to DuelAI (no scene object).
void Duel::startPersoDuel(int slot, int bank) {
  ORIG_ADDR(0x0041a3b0);  // StartPersoDuel
  if (activeOpponent_ != -1) {
    resetDuelCamera();
    grid.clearEntries();
    if (Perso* player = persos_.player()) player->gridCell = -1;
    Perso& old = persos_.at(activeOpponent_);
    old.gridCell = -1;
    old.control.reset();
    old.controlHost.reset();
    old.controlSlot = -1;
    old.renderMeshId = -1;
    activeOpponent_ = -1;
    updater_.activeDuelPerso = -1;
  }
  if (slot == -1) return;
  Perso& opp = persos_.at(slot);
  Perso* player = persos_.player();
  if (!player) {
    fail("StartPersoDuel: no player");
    return;
  }
  const int playerSlot = persos_.activeSceneIndex;
  persos_.attach(slot);
  if (!opp.control && opp.ctl && !updater_.startControl(slot, opp.ctl, false)) fail("StartPersoDuel: opponent combat graph has no start move");
  opp.renderMeshId = static_cast<int16_t>(persos_.addRenderMesh());
  activeOpponent_ = slot;
  updater_.activeDuelPerso = slot;
  player->gridCell = static_cast<int16_t>(grid.allocate(nodeOf(*player, player->root)));
  opp.gridCell = static_cast<int16_t>(grid.allocate(nodeOf(opp, opp.root)));
  grid.cell(player->gridCell).sync = [this, playerSlot] { syncPose(persos_.at(playerSlot)); };
  grid.cell(opp.gridCell).sync = [this, slot] { syncPose(persos_.at(slot)); };
  grid.setKey(player->gridCell, static_cast<uint16_t>(opp.gridCell));
  grid.setKey(opp.gridCell, static_cast<uint16_t>(player->gridCell));
  // Boxes in the original's registration order (same for both): Tete, Buste, root, Avantg, Brasg, Maing, Avantd, Brasd, Maind,
  // Cuisseg, Jambeg, Piedg, Cuissed, Jambed, Piedd.
  for (Perso* p : {player, &opp}) {
    const int cell = p->gridCell;
    const auto part = [&](PersoPart k) { return nodeOf(*p, p->parts[static_cast<size_t>(k)]); };
    grid.addBox(cell, part(PartTete));
    grid.addBox(cell, part(PartBuste));
    grid.addBox(cell, nodeOf(*p, p->root));
    for (const PersoPart k : {PartAvantg, PartBrasg, PartMaing, PartAvantd, PartBrasd, PartMaind, PartCuisseg, PartJambeg, PartPiedg, PartCuissed, PartJambed, PartPiedd}) grid.addBox(cell, part(k));
  }
  for (Perso* p : {player, &opp}) {
    p->state = PersoState::DuelAI;
    persos_.resetScript(persos_.indexOf(*p));
  }
  startFightScene(playerSlot, slot);
  setFightAnimationBank(opp.controlSlot, bank);
}

float Duel::statFloat(int slot, int s) { return static_cast<float>(stat(slot, s)); }

// Both fighters are reset; the player (A) gets move priority (combat experience / 41, `FUN_0045acd0`); health, attack
// (stat 0x10 x 0.005) and dodge (stat 0x12 x 0.005 x 0.25, +0.25 for the player at difficulty 1) are read from records;
// the separation radius is the larger root node radius; reaction (`dwCombat & 0xFFFF` 3, 4, 5, 9) and run (0x12, 0x14)
// moves are found; the two turn to face each other.
void Duel::startFightScene(int playerSlot, int opponentSlot) {
  ORIG_ADDR(0x004455b0);  // StartFightScene
  if (host) host->initializeHud();  // `InitializeHudGauges` comes first, before the fighter reset
  a_ = Fighter();
  b_ = Fighter();
  a_.perso = playerSlot;
  b_.perso = opponentSlot;
  Perso& pa = persoOf(a_);
  Perso& pb = persoOf(b_);
  if (pa.control) {
    pa.control->setDuelActive(true);
    pa.control->priority = static_cast<uint16_t>(static_cast<int16_t>(static_cast<int>(static_cast<double>(stat(playerSlot, 0x13)) * static_cast<double>(0.024390242993831635f))));
  }
  if (pb.control) pb.control->setDuelActive(false);
  a_.health = static_cast<int16_t>(stat(playerSlot, 1));
  b_.health = static_cast<int16_t>(stat(opponentSlot, 1));
  const double k = static_cast<double>(0.004999999888241291f);
  a_.attack = f(static_cast<double>(stat(playerSlot, 0x10)) * k);
  b_.attack = f(static_cast<double>(stat(opponentSlot, 0x10)) * k);
  a_.dodge = f(static_cast<double>(stat(playerSlot, 0x12)) * k * 0.25);
  b_.dodge = f(static_cast<double>(stat(opponentSlot, 0x12)) * k * 0.25);
  if (difficulty == 0) a_.dodge = f(static_cast<double>(a_.dodge) - -0.5);
  if (difficulty == 1) a_.dodge = f(static_cast<double>(a_.dodge) - -0.25);
  const auto radius = [&](const Perso& p) {
    const SceneNodeTree::Geometry g = graph_.entryNodes(p.homeEntry).geometry(p.root);
    return g.source ? g.source->boundsRadius : 0.0f;
  };
  separationRadius_ = radius(pa);
  if (separationRadius_ < radius(pb)) separationRadius_ = radius(pb);
  for (Fighter* fighter : {&a_, &b_}) {
    const Perso& p = persoOf(*fighter);
    fighter->hurtHigh = findMoveByCombat(p, 3, 0xFFFF);
    fighter->hurtLow = findMoveByCombat(p, 4, 0xFFFF);
    fighter->hurtGround = findMoveByCombat(p, 5, 0xFFFF);
    fighter->hurtThrown = findMoveByCombat(p, 9, 0xFFFF);
    fighter->runStart = findMoveByCombat(p, 0x12, 0xFFFF);
    fighter->runStop = findMoveByCombat(p, 0x14, 0xFFFF);
  }
  phase() = 0;
  phaseCount_ = 2;
  finisher_ = false;
  finisherAttacker_ = finisherDefender_ = nullptr;
  samples_.clear();
  sampleIndex_ = 0;
  cameraState_ = 1;
  orbitEnabled_ = cameraOrbitOption;  // `g_bDuelCameraOrbitEnabled = g_nDifficultyLevel._2_1_` (menu option)
  orbitFrames_ = 0;
  orbitPeriod_ = 1;
  updateOrbitCamera(false, 0.0f, 0.0f, 0.0f);  // also measures their distance
  a_.flags |= 2;
  rotateTowardTarget(a_, b_, false);
  rotateTowardTarget(b_, a_, false);
  a_.flags &= ~2u;
  host->startDuelScene();
  updater_.host().applyInputBindings(3);
  if (pa.control) pa.control->resetControlSlot();  // `ApplyInputBindings`: the player's `ResetPersoControlSlot`
}

// The opponent's combat profile is the one with id `bank + 1` in its graph; AI sub-state 10; first timer: now + minimum
// delay + a draw in the range.
void Duel::setFightAnimationBank(int controlSlot, int bank) {
  ORIG_ADDR(0x004652b0);  // SetFightAnimationBank
  Fighter& fighter = persoOf(a_).controlSlot == controlSlot ? a_ : b_;
  fighter.profile = ctlOf(fighter).findProfile(static_cast<uint32_t>(bank + 1));
  actionMode_ = 0;
  fighter.aiState = 0xA;
  fighter.timer1Start = now();
  timer1Delay(fighter, caller::kBankDelay);
}

// Reads the `Perso` animation times and, unless `keepHealth`, copies the fighter's health to its record.
void Duel::initDuelCharacter(Fighter& fighter) {
  ORIG_ADDR(0x004451f0);  // InitDuelCharacter
  const Perso& p = persoOf(fighter);
  fighter.animPrev = p.anim ? p.anim->prevTime() : 0.0f;
  fighter.animCur = p.anim ? p.anim->time() : 0.0f;
  if (fighter.keepHealth == 0) {
    if (auto e = stats_.setCharacterStat(fighter.perso, 1, fighter.health)) fail("SetCharacterStat(1): " + e->message);
  }
}

// Player: `InitDuelCharacter`, the `.CTL` driver (outside duel camera phases), `UpdateDuelCharacter`, physics. Opponent: the
// same plus combat AI before the driver and its collision entry position after physics.
void Duel::updateDuelAI(Perso& p) {
  ORIG_ADDR(0x00466710);  // UpdateDuelAI
  if (updater_.globals.dt == 0.0f) return;
  if (&p == persos_.player()) {
    initDuelCharacter(a_);
    if (phase() == 0) updater_.updateControl(p, "can't use goto next movement ! : ");
    updateDuelCharacter(a_);
    if (p.controlSlot != -1 && updater_.physics) updater_.physics->applyCharacterPhysics(p);
  }
  if (persos_.indexOf(p) == activeOpponent_) {
    initDuelCharacter(b_);
    if (phase() == 0) {
      if (!disableFightAi) updateFightAiState(p.controlSlot);
      updater_.updateControl(p, "can't use goto next movement ! : ");
    }
    updateDuelCharacter(b_);
    if (p.controlSlot != -1) {
      if (updater_.physics) updater_.physics->applyCharacterPhysics(p);
      persos_.collisions.setPosition(p.collisionEntryId, p.position);
    }
  }
}

// End of `UpdateAllCharacters` (0x4689b7), with the HUD part of `DrawCharacterGauges` (0x445160) left to the caller.
// Player in DuelAI, camera phase zero: combat both ways, both turn to face each other, motion samples.
bool Duel::afterCharacters() {
  ORIG_ADDR(0x004689b7);  // UpdateAllCharacters, end
  if (phase() != 0) return false;
  if (forceCollision && forceCollision() && grid.collisionCount == 0) grid.collisionCount = 1;
  resolveMeleeCombat(a_, b_);
  resolveMeleeCombat(b_, a_);
  rotateTowardTarget(a_, b_, false);
  rotateTowardTarget(b_, a_, false);
  recordMotionSample(a_);
  recordMotionSample(b_);
  return true;
}

namespace {
constexpr double kDegrees = 0.017453292519943295;
constexpr uint32_t kCameraSeedCaller = 0x4462a9;  // return address of the `SeedRandomDuelCamera` `rand()`
}  // namespace

// The camera orbits the fighters' midpoint at their axis angle plus `angle`, at a radius growing with their distance; every
// `orbitPeriod_` calls (distance recomputed) it moves there, smoothed (`smooth`) toward the previous values. Without the
// orbit option the angle is -70, the height 59.05512 lower and the target zero.
void Duel::updateOrbitCamera(bool smooth, float angle, float pitch, float targetHeight) {
  ORIG_ADDR(0x00446000);  // UpdateOrbitCamera
  const Perso& pa = persoOf(a_);
  const Perso& pb = persoOf(b_);
  const float oldZ = rig_.position[2], oldX = rig_.position[0], oldTargetZ = rig_.targetZ, oldPivotX = rig_.pivotX;
  if (!orbitEnabled_) {
    pitch = f(static_cast<double>(pitch) - 59.05512f);
    angle = -70.0f;
    targetHeight = 0.0f;
  }
  ++orbitFrames_;
  if (orbitFrames_ % orbitPeriod_ != 0) return;
  computeGlobalDistance();
  const float radius = f((static_cast<double>(distance_) - -157.48032f) * 0.65161264f);
  rig_.pivotX = f((static_cast<double>(pb.position[0]) + pa.position[0]) * 0.5);
  rig_.targetZ = f((static_cast<double>(pb.position[2]) + pa.position[2]) * 0.5);
  const double axis = std::atan2(static_cast<double>(pb.position[2]) - pa.position[2], static_cast<double>(pb.position[0]) - pa.position[0]);
  const double degrees = (axis * 57.29577951308232 - -90.0) + angle;
  const double radians = degrees * kDegrees;
  double x = static_cast<double>(rig_.pivotX) - std::cos(radians) * radius;
  rig_.position[2] = f(static_cast<double>(rig_.targetZ) - std::sin(static_cast<double>(f(radians))) * radius);
  if (smooth) {
    x = x * smoothPosition_ + static_cast<double>(oldX) * (1.0 - smoothPosition_);
    rig_.position[2] = f(static_cast<double>(rig_.position[2]) * smoothPosition_ + oldZ * (1.0 - smoothPosition_));
    rig_.pivotX = f(static_cast<double>(rig_.pivotX) * smoothTarget_ + oldPivotX * (1.0 - smoothTarget_));
    rig_.targetZ = f(static_cast<double>(rig_.targetZ) * smoothTarget_ + oldTargetZ * (1.0 - smoothTarget_));
  }
  rig_.position[0] = f(x);
  const double height = (5.9055123f - (static_cast<double>(pb.position[1]) + pa.position[1]) * -0.5) - -9.84252f;
  rig_.position[1] = f(pitch + height);
  rig_.targetY = f(targetHeight + height);
  orbitAngle_ = f(degrees);
  orbitRadius_ = radius;
}

// Places the camera at `radius` from the fighters' midpoint at `angle`; once (`seeded_`).
bool Duel::setOrbitCamera(float radius, float angle, float pitch, float targetHeight, bool setTarget) {
  ORIG_ADDR(0x00445c20);  // SetOrbitCamera
  if (seeded_) return false;
  const Perso& pa = persoOf(a_);
  const Perso& pb = persoOf(b_);
  const double radians = static_cast<double>(angle) * kDegrees;
  const double cosine = std::cos(radians), sine = std::sin(static_cast<double>(f(radians)));
  const float y = f((static_cast<double>(pb.position[1]) + pa.position[1]) * 0.5);
  const float x = f((static_cast<double>(pb.position[0]) + pa.position[0]) * 0.5);
  const float z = f((static_cast<double>(pb.position[2]) + pa.position[2]) * 0.5);
  rig_.position[0] = f(static_cast<double>(x) - cosine * radius);
  rig_.position[1] = f(static_cast<double>(y) + pitch);
  rig_.position[2] = f(static_cast<double>(z) - sine * radius);
  if (setTarget) {
    rig_.targetY = f(static_cast<double>(y) + targetHeight);
    rig_.pivotX = x;
    rig_.targetZ = z;
  }
  orbitAngle_ = angle;
  orbitRadius_ = radius;
  seeded_ = true;
  return true;
}

// The camera turns around the fighters (angle += `angleStep` x dt) at the radius of their distance.
void Duel::initDuelCamera(float angleStep, float height, float targetHeight) {
  ORIG_ADDR(0x00445d30);  // InitDuelCamera
  const Perso& pa = persoOf(a_);
  const Perso& pb = persoOf(b_);
  computeGlobalDistance();
  orbitRadius_ = f((static_cast<double>(distance_) - -157.48032f) * 0.65161264f);
  const double mid = (static_cast<double>(pb.position[0]) + pa.position[0]) * 0.5;
  rig_.targetZ = f((static_cast<double>(pb.position[2]) + pa.position[2]) * 0.5);
  const double angle = static_cast<double>(angleStep) * updater_.globals.dt + orbitAngle_;
  orbitAngle_ = f(angle);
  const double radians = angle * kDegrees;
  rig_.position[0] = f(mid - std::cos(radians) * orbitRadius_);
  rig_.position[1] = f(static_cast<double>(pb.position[1]) + height);
  rig_.position[2] = f(static_cast<double>(rig_.targetZ) - std::sin(static_cast<double>(f(radians))) * orbitRadius_);
  rig_.pivotX = f(mid);
  rig_.targetY = f((static_cast<double>(pb.position[1]) + pa.position[1]) * 0.5 + targetHeight);
}

// After a fall the camera rejoins the orbit by linear interpolation over `interpDuration_` frames; true while not past it.
bool Duel::interpolateDuelCamera() {
  ORIG_ADDR(0x00445e30);  // InterpolateDuelCamera
  const CameraRig old = rig_;
  updateOrbitCamera(true, -70.0f, fbits(0xc21d7af6), 0.0f);
  const float d = interpDuration_;
  const float stepX = f((static_cast<double>(rig_.position[0]) - old.position[0]) / d);
  const float stepY = f((static_cast<double>(rig_.position[1]) - old.position[1]) / d);
  const float stepZ = f((static_cast<double>(rig_.position[2]) - old.position[2]) / d);
  const float stepPivot = f((static_cast<double>(rig_.pivotX) - old.pivotX) / d);
  const float stepTargetY = f((static_cast<double>(rig_.targetY) - old.targetY) / d);
  const float stepTargetZ = f((static_cast<double>(rig_.targetZ) - old.targetZ) / d);
  if (!seeded_) {
    interpElapsed_ = 0.0f;
    seeded_ = true;
  }
  rig_.position[0] = f(static_cast<double>(stepX) * interpElapsed_ + old.position[0]);
  rig_.position[1] = f(static_cast<double>(stepY) * interpElapsed_ + old.position[1]);
  rig_.position[2] = f(static_cast<double>(stepZ) * interpElapsed_ + old.position[2]);
  rig_.pivotX = f(static_cast<double>(stepPivot) * interpElapsed_ + old.pivotX);
  rig_.targetY = f(static_cast<double>(stepTargetY) * interpElapsed_ + old.targetY);
  rig_.targetZ = f(static_cast<double>(stepTargetZ) * interpElapsed_ + old.targetZ);
  interpElapsed_ = f(static_cast<double>(interpElapsed_) + updater_.globals.dt);
  return interpElapsed_ <= interpDuration_;
}

// When a fighter is stunned (state 0xB) the camera starts from a random angle (180 to 269 degrees more) and turns for the
// duration of its move.
void Duel::seedRandomDuelCamera(float height) {
  ORIG_ADDR(0x00446240);  // SeedRandomDuelCamera
  const Perso& pa = persoOf(a_);
  const Perso& pb = persoOf(b_);
  if (!seeded_) {
    const Perso& knocked = a_.state == 0xB ? pa : pb;
    // `GetPersoControlAnimationLength` (0x45acf0): slot +0x08 read as int
    const float length = knocked.control ? knocked.control->length() : 0.0f;
    const uint32_t draw = static_cast<uint32_t>(rand(kCameraSeedCaller));
    const float turn = f(static_cast<double>(static_cast<float>(draw % 0x5a)) - -180.0);
    seedRate_ = f(static_cast<double>(turn) / static_cast<float>(static_cast<uint32_t>(length)));
    orbitAngle_ = f(static_cast<double>(turn) + orbitAngle_);
    seeded_ = true;
  }
  const double mid = (static_cast<double>(pa.position[0]) + pb.position[0]) * 0.5;
  rig_.targetZ = f((static_cast<double>(pa.position[2]) + pb.position[2]) * 0.5);
  const double angle = static_cast<double>(seedRate_) * updater_.globals.dt + orbitAngle_;
  orbitAngle_ = f(angle);
  const double radians = angle * kDegrees;
  rig_.position[0] = f(mid - std::cos(radians) * (static_cast<double>(orbitRadius_) - -39.37008f));
  rig_.targetY = f((static_cast<double>(pa.position[1]) + pb.position[1]) * 0.5 - -9.84252f);
  rig_.position[2] = f(static_cast<double>(rig_.targetZ) - std::sin(static_cast<double>(f(radians))) * (static_cast<double>(orbitRadius_) - -39.37008f));
  rig_.pivotX = f(mid);
  rig_.position[1] = f(static_cast<double>(height) + rig_.targetY);
}

// While the falling fighter's move has bit 0 of `dwCombat` byte 3 (stunned moves), the phase is zero and its previous
// animation time reached byte 2, its health is written to its record and `keepHealth` cleared; the camera sways (sine of
// 7.874016, 80 degrees per frame) for at most twenty frames (`fallBudget_` loses 0.3937 per frame).
void Duel::updateDuelCameraFall(Fighter& falling) {
  ORIG_ADDR(0x004463c0);  // UpdateDuelCameraFall
  if (falling.animPrev < falling.param2) return;
  if (!(fallTimer_ <= 20.0f)) return;
  if (auto e = stats_.setCharacterStat(falling.perso, 1, falling.health)) fail("SetCharacterStat(1): " + e->message);
  falling.keepHealth = 0;
  if (fallTimer_ == 0.0f) {
    fallBudget_ = 7.874016f;
    fallY_ = rig_.position[1];
    fallTargetY_ = rig_.targetY;
    fallAngle_ = 0.0f;
  }
  fallBudget_ = f(static_cast<double>(fallBudget_) - 0.3937008);
  if (!(fallBudget_ < 0.0f)) {
    const double angle = static_cast<double>(updater_.globals.dt) * 80.0 + fallAngle_;
    fallAngle_ = f(angle);
    fallTimer_ = f(static_cast<double>(fallTimer_) + updater_.globals.dt);
    const float sway = f(std::sin(angle * kDegrees) * 7.874016f);
    rig_.position[1] = f(static_cast<double>(fallY_) - sway);
    rig_.targetY = f(static_cast<double>(fallTargetY_) - sway);
  }
}

// The first two lines are the original's guards: only one fighter side-stepping (flag 0x200) suspends the camera. State 1
// orbits, 2 (a fighter stunned) random rotation, 4 interpolated return, 7 duel camera phases, 8 slow orbit. The line of
// sight to the target is traced and the camera moves 9.84252 toward it, then after an obstacle its height is brought back
// (at most 59.05512, or 98.4252 with the orbit).
void Duel::updateCameraRig() {
  ORIG_ADDR(0x00446500);  // UpdateDuelCameraRig
  const int previousState = cameraState_;
  cameraTarget_ = 0;
  orbitPeriod_ = 1;
  smoothPosition_ = 0.5f;
  smoothTarget_ = fbits(0x3dcccccd);
  const bool aStep = (a_.flags & 0x200) != 0, bStep = (b_.flags & 0x200) != 0;
  if (aStep != bStep) return;
  if (cameraState_ != 4) cameraState_ = 1;
  if (a_.state == 0xB || b_.state == 0xB) cameraState_ = 2;
  Fighter* falling = nullptr;
  if (a_.param3 & 1) falling = &a_;
  cameraTarget_ = (a_.param3 & 1) != 0 ? 1 : 0;
  if (b_.param3 & 1) {
    falling = &b_;
    cameraTarget_ = 1;
  }
  if (previousState == 2 && cameraState_ == 1) {
    flip_ ^= 1;
    interpDuration_ = fbits(0x41200000);
    cameraState_ = 4;
    seeded_ = false;
  }
  if (phase() != 0) cameraState_ = 7;
  switch (cameraState_) {
    case 1:
      seeded_ = false;
      updateOrbitCamera(true, 0.0f, fbits(0xc11d7af6), fbits(0xc15c78f2));
      break;
    case 2:
      seedRandomDuelCamera(pitch_);
      break;
    case 3:
      pitch_ = 19.68504f;
      initDuelCamera(fbits(0x40600000), fbits(0x419d7af6), 0.0f);
      break;
    case 4:
      if (!interpolateDuelCamera()) cameraState_ = 1;
      break;
    case 7:
      if (phase() != prevPhase_) updateOrbitCamera(false, 0.0f, pitch_, 0.0f);
      if (phase() == 1) {
        if (prevPhase_ == 1) {
          orbitAngle_ = f(static_cast<double>(updater_.globals.dt) * 3.0 + orbitAngle_);
        } else {
          orbitAngle_ = f(static_cast<double>(orbitAngle_) - 45.0);
          orbitRadius_ = 118.11024f;
          pitch_ = 19.68504f;
        }
      }
      if (phase() == 2 && prevPhase_ != 2) {
        orbitAngle_ = f(static_cast<double>(orbitAngle_) - -135.0);
        orbitRadius_ = 157.48032f;
        pitch_ = -59.05512f;
      }
      prevPhase_ = phase() != phaseCount_ ? phase() : 0;
      seeded_ = false;
      setOrbitCamera(orbitRadius_, orbitAngle_, pitch_, 0.0f, true);
      break;
    case 8:
      smoothPosition_ = fbits(0x3c23d70a);
      orbitPeriod_ = 3;
      updateOrbitCamera(true, 0.0f, 0.0f, 0.0f);
      break;
    default:
      updateOrbitCamera(false, 0.0f, 0.0f, 0.0f);
      break;
  }
  // Line of sight from target to camera; an obstacle brings the camera to its first point.
  const Perso& pa = persoOf(a_);
  const Perso& pb = persoOf(b_);
  formats::Vec3 eye = rig_.position;
  const formats::Vec3 look = {rig_.pivotX, rig_.targetY, rig_.targetZ};
  formats::Vec3 hit = eye;
  const bool blocked = traceSegment && traceSegment(look, eye, hit);
  float x = rig_.position[0];
  float z = rig_.position[2];
  if (blocked) {
    z = hit[2];
    x = hit[0];
  }
  const float mx = f((static_cast<double>(pb.position[0]) + pa.position[0]) * 0.5 - x);
  const float my = f((static_cast<double>(pb.position[1]) + pa.position[1]) * 0.5 - rig_.position[1]);
  const float mz = f((static_cast<double>(pb.position[2]) + pa.position[2]) * 0.5 - z);
  float length = f(std::sqrt(static_cast<double>(mz) * mz + static_cast<double>(my) * my + static_cast<double>(mx) * mx));
  const float dirX = f((static_cast<double>(rig_.pivotX) - x) / length);
  const float dirZ = f((static_cast<double>(rig_.targetZ) - z) / length);
  rig_.position[0] = f(static_cast<double>(dirX) * 9.84252f + x);
  rig_.position[2] = f(static_cast<double>(dirZ) * 9.84252f + z);
  float y = rig_.position[1];
  if (blocked) {
    const float ex = f((static_cast<double>(pb.position[0]) + pa.position[0]) * 0.5 - rig_.position[0]);
    const float ey = f((static_cast<double>(pb.position[1]) + pa.position[1]) * 0.5 - rig_.position[1]);
    const float ez = f((static_cast<double>(pb.position[2]) + pa.position[2]) * 0.5 - rig_.position[2]);
    const float d = f(std::sqrt(static_cast<double>(ez) * ez + static_cast<double>(ey) * ey + static_cast<double>(ex) * ex));
    if (d < 118.11024f) y = f(static_cast<double>(rig_.position[1]) - std::sqrt(13950.028 - static_cast<double>(d) * d));
    if (!orbitEnabled_) {
      if (59.05512f < static_cast<double>(rig_.position[1]) - y) y = f(static_cast<double>(rig_.position[1]) - 59.05512f);
    } else if (98.4252f < static_cast<double>(rig_.position[1]) - y) {
      y = f(static_cast<double>(rig_.position[1]) - 98.4252f);
    }
  }
  rig_.position[1] = y;
  if ((cameraTarget_ & 1) != 0 && phase() == 0 && falling != nullptr) {
    updateDuelCameraFall(*falling);
    return;
  }
  fallTimer_ = 0.0f;
}

// Rebuilds the cell's "attack" list from the body-part mask of the current hit.
void Duel::rebuildCellContents(Fighter& fighter, uint32_t mask) {
  ORIG_ADDR(0x0049a830);  // RebuildCollisionCellContents
  Perso& p = persoOf(fighter);
  const int cell = p.gridCell;
  grid.clearObjects(cell);
  if (mask == 0) return;
  grid.clearObjects(cell);
  static constexpr struct {
    uint32_t bit;
    PersoPart part;
  } kOrder[] = {{0x1000, PartTete}, {0x20, PartPiedg}, {0x10, PartJambeg}, {8, PartCuisseg}, {2, PartBrasg},  {4, PartAvantg},  {1, PartMaing},
                {0x800, PartPiedd}, {0x400, PartJambed}, {0x200, PartCuissed}, {0x80, PartBrasd}, {0x100, PartAvantd}, {0x40, PartMaind}};
  for (const auto& e : kOrder) {
    if (mask & e.bit) grid.addObject(cell, nodeOf(p, p.parts[static_cast<size_t>(e.part)]));
  }
}

void Duel::computeGlobalDistance() {
  ORIG_ADDR(0x0049a4f0);  // ComputeGlobalDistance
  const Perso& pa = persoOf(a_);
  const Perso& pb = persoOf(b_);
  const double dx = static_cast<double>(pb.position[0]) - pa.position[0];
  const double dy = static_cast<double>(pb.position[1]) - pa.position[1];
  const double dz = static_cast<double>(pb.position[2]) - pa.position[2];
  distance_ = f(std::sqrt(dz * dz + dy * dy + dx * dx));
}

// No effect in walk or attack states, while side-stepping or guarded, unless flag 2 forces it; the heading faces the target
// plus 180 degrees (blended 25 % / 75 % with `blend`).
void Duel::rotateTowardTarget(Fighter& fighter, Fighter& target, bool blend) {
  ORIG_ADDR(0x0049a550);  // RotatePersoTowardTarget
  const uint32_t fl = fighter.flags;
  const uint32_t s = fighter.state;
  const bool free = (s != 1 && s != 2 && s != 0x15 && s != 6 && s != 7 && s != 9 && target.state != 9 && s != 0xb && s != 0xc) && (fl & 0x400) == 0 && (fl & 0x20) == 0 && (fighter.param3 & 0x20) == 0;
  if (!((fl & 2) != 0 || free)) return;
  Perso& p = persoOf(fighter);
  const Perso& t = persoOf(target);
  double angle = std::atan2(static_cast<double>(p.position[0]) - t.position[0], static_cast<double>(t.position[2]) - p.position[2]) * kRadToDeg - -180.0;
  if (blend) angle = static_cast<double>(p.yaw) * 0.25 - angle * -0.75;
  p.yaw = f(angle);
}

// One sample per frame: position, angles, current move and previous time of both fighters; only the last 60 are kept.
void Duel::recordMotionSample(Fighter& fighter) {
  ORIG_ADDR(0x0049b220);  // RecordCharacterMotionSample
  const bool isB = &fighter == &b_;
  if (!isB) {
    if (samples_.size() >= 60) samples_.erase(samples_.begin());
    samples_.emplace_back();
  }
  MotionSample& s = samples_.back();
  const Perso& p = persoOf(fighter);
  const size_t k = isB ? 1 : 0;
  s.position[k] = p.position;
  s.rotation[k] = {p.rotX, p.yaw, p.rotZ};
  s.move[k] = fighter.move;
  s.prevTime[k] = fighter.prevTime;
  if (isB) s.dt = updater_.globals.dt;
}

// Each call reads the CURRENT sample index; on the first sample the player's call advances it (the opponent then reads the
// next one), afterwards only the opponent's call does. The fighter's position and angles come from the sample (model node
// untouched); its driver resumes the recorded move at its previous time.
void Duel::applyMotionSample(Fighter& fighter) {
  ORIG_ADDR(0x0049b2e0);  // ApplyCharacterMotionSample
  const size_t idx = sampleIndex_;
  const size_t k = &fighter == &b_ ? 1 : 0;
  if (idx >= samples_.size()) return;
  const MotionSample& s = samples_[idx];
  Perso& p = persoOf(fighter);
  p.position = s.position[k];
  p.rotX = s.rotation[k][0];
  p.yaw = s.rotation[k][1];
  p.rotZ = s.rotation[k][2];
  setBank(fighter, s.move[k], s.prevTime[k]);
  if (p.control) p.control->setPrevTime(idx == 0 ? 0.0f : samples_[idx - 1].prevTime[k]);  // previous sample's time
  if (idx == 0) {
    sampleCounter_ = 0;
    host->presentation("ResetSpriteSystem");
    ++sampleIndex_;
  }
  if (k == 1) {
    ++sampleCounter_;
    ++sampleIndex_;
  }
}

// Player and opponent states depend on who won the final throw (none: player Active, opponent Idle; player won: the same;
// opponent won: both Idle).
void Duel::resetDuelCamera() {
  ORIG_ADDR(0x00445ac0);  // ResetDuelCamera
  phase() = 0;
  const int playerSlot = a_.perso, opponentSlot = b_.perso;
  Perso& pa = persos_.at(playerSlot);
  Perso& pb = persos_.at(opponentSlot);
  if (pa.control) pa.control->setHiddenArgument(true);
  if (pa.control) pa.control->priority = 0;
  if (pb.control) pb.control->priority = 0;
  if (pa.control) pa.control->setDuelActive(false);
  if (pb.control) pb.control->setDuelActive(false);
  pa.lookAtTarget = pb.lookAtTarget = -1;
  host->presentation("LoadScptDataScene(aventure.scx)");
  host->presentation("ResetSpriteSystem");
  if (!finisherAttacker_ || finisherAttacker_ == &a_) {
    pa.state = PersoState::Active;
    pb.state = PersoState::Idle;
  } else {
    pa.state = PersoState::Idle;
    pb.state = PersoState::Idle;
  }
  if (pa.control) pa.control->setInputEnabled(true);
  if (scenarioLoadPersoAnimBank) scenarioLoadPersoAnimBank();
  a_ = Fighter();
  b_ = Fighter();
  finisher_ = false;
  finisherAttacker_ = finisherDefender_ = nullptr;
  updater_.host().applyInputBindings(0);
  if (Perso* player = persos_.player(); player && player->control) player->control->resetControlSlot();  // `ApplyInputBindings(0)`
}

// Player-in-DuelAI branch. Unlike `StartPersoDuel(-1)`: no `ResetDuelCamera` (states stay DuelAI, no `LoadPersoAnimBank`),
// player grid cell and opponent render mesh untouched. The camera phase drops, the grid is cleared, the player's driver is
// masked and given back its inputs, the fighters (0x23 words at 0x906f60 / 0x907000; not the final throw pointers) are
// reset and the opponent's control slot released. `ResetHudGaugeState` is empty.
// Deviation: the original keeps the slot index in the character (`+0x18c`); we set -1, since the driver is gone (the
// character is unloaded right after by `SwapActiveScene`).
void Duel::abortForSceneReload() {
  ORIG_ADDR(0x004193e0);  // ResetEngineAndReloadAdventureScene, DuelAI branch
  phase() = 0;
  grid.clearEntries();
  updater_.host().applyInputBindings(0);
  if (Perso* player = persos_.player(); player && player->control) player->control->resetControlSlot();  // `ApplyInputBindings(0)`
  if (host) {
    host->presentation("LoadScptDataScene(aventure.scx)");
    host->presentation("ResetSpriteSystem");
  }
  if (a_.perso >= 0) {
    Perso& pa = persos_.at(a_.perso);
    if (pa.control) pa.control->setHiddenArgument(true);
    if (pa.control) pa.control->setInputEnabled(true);
  }
  a_ = Fighter();
  b_ = Fighter();
  if (activeOpponent_ != -1) {
    Perso& old = persos_.at(activeOpponent_);
    old.control.reset();  // `ReleasePersoControlSlot`
    old.controlHost.reset();
    old.controlSlot = -1;
  }
  activeOpponent_ = -1;
  updater_.activeDuelPerso = -1;
}

// A player holding an object loses it (inventory: behind `CharacterHost`); the fight scene ends: player back to Active, its
// graph restarts from its start table, the shooter controller is dropped and the capsule probe regains its size. A nonzero
// operand also unloads the 2D map and glyphs (UI: not ported). The shooting part is `Shooter::endFightScene`.
Result<vm::TagWorldResult> Duel::endTagFight(const vm::TagWorldCall& call) {
  ORIG_ADDR(0x00403f10);  // EndTagFight
  endFightScene(static_cast<int16_t>(call.args[0]));
  return vm::TagWorldResult{};
}

void Duel::endFightScene(int unloadMap) {
  ORIG_ADDR(0x00422730);  // EndFightScene
  (void)unloadMap;
  if (endShooting) endShooting();
  if (host) host->presentation("LoadScptDataScene(aventure.scx)");
  if (Perso* player = persos_.player()) {
    player->state = PersoState::Active;
    if (player->control && player->ctl) player->control->startTable(player->ctl->firstTable());
    if (player->objectRecord != -1) updater_.host().detachObjectRecord(*player, 1);
  }
  updater_.controller.controlled = nullptr;  // `ClearCombatTarget`
  if (updater_.physics) updater_.physics->constants.probeScale = 1.0f;
  updater_.host().dispatchObjectTick();  // `HandleObjectTickEvent`: releases the shoot screen 0x22 (`ReleaseShootHumanScreen`, 0x42e5a0)
  updater_.host().applyInputBindings(0);
}

// Reads the driver's current move and its combat state (`dwCombat` bytes), rebuilds the cell's attack list from the hit's
// body-part mask, the "special table" flag (0x20), the look target, the side-step flags (0x200 / 0x400) and the forced
// moves (run, getting up).
void Duel::updateDuelCharacter(Fighter& fighter) {
  ORIG_ADDR(0x004452a0);  // UpdateDuelCharacter
  if (updater_.globals.dt == 0.0f) return;
  Fighter& opponent = other(fighter);
  Perso& p = persoOf(fighter);
  if (phase() != 0) {
    // Finisher replay phases: recorded motion samples are replayed twice (`phaseCount_` phases); the last one ends the duel.
    if (sampleIndex_ < static_cast<size_t>(static_cast<uint32_t>(samples_.size()) - 2u) || &fighter != &b_) {
      applyMotionSample(fighter);
      return;
    }
    host->presentation("ResetSpriteSystem");
    ++phase();
    sampleIndex_ = 0;
    if (static_cast<uint32_t>(phaseCount_) < static_cast<uint32_t>(phase())) {
      host->setScreenFadeMode(0);
      startPersoDuel(-1, 1);
    }
    return;
  }
  fighter.prevTimeOld = fighter.prevTime;
  const float animPrev = p.anim ? p.anim->prevTime() : 0.0f;
  fighter.olderMove = fighter.move;
  fighter.prevTime = animPrev;
  const CtlRef current = p.control ? p.control->clip() : CtlRef{};
  if (!(current == fighter.hitMove)) fighter.hitMove = {};
  if (!(current == fighter.move)) {
    fighter.lastMove = fighter.move;
    fighter.olderMove = fighter.move;
    fighter.move = current;
  }
  const formats::CtlFile& ctl = ctlOf(fighter);
  const formats::CtlMove* move = fighter.move.valid() ? &ctl.move(fighter.move) : nullptr;
  const uint32_t mask = move && (move->flags & formats::ctl_flag::Hit) ? move->hit.words[2] : 0;
  rebuildCellContents(fighter, mask);
  const bool special = fighter.move.valid() && (ctl.tables[static_cast<size_t>(fighter.move.table)].flags & 2) != 0;
  fighter.flags = special ? (fighter.flags | 0x20) : (fighter.flags & ~0x20u);
  const uint32_t before = fighter.state;
  p.lookAtTarget = (before == 1 || before == 2 || before == 0xD || before == 8) ? opponent.perso : -1;
  const uint32_t combat = move ? move->combat : 0;
  fighter.prevState = fighter.state;
  fighter.state = combat & 0xFF;
  fighter.param3 = combat >> 24;
  fighter.param2 = static_cast<float>((combat >> 16) & 0xFF);
  fighter.param1 = (combat >> 8) & 0xFF;
  if (finisher_ && &fighter == finisherDefender_) {
    if (p.control) p.control->setHiddenArgument(true);
    if (Perso& op = persoOf(opponent); op.control) op.control->setHiddenArgument(true);
    if ((fighter.state == 7 || fighter.state == 6) && phase() == 0) {
      host->presentation("ResetSpriteSystem");
      ++phase();
      host->setScreenFadeMode(1);
    }
  }
  if (fighter.state == 0xD) {
    computeGlobalDistance();
    if (118.11024f < distance_) setBank(fighter, fighter.runStart, 1.0f);
  }
  if (fighter.state == 0x13) {
    computeGlobalDistance();
    if (distance_ <= 59.05512f) setBank(fighter, fighter.runStop, 1.0f);
  }
  if (fighter.state == 0x11) {
    if ((fighter.flags & 0x200) == 0) {
      fighter.flags |= 0x200;
      opponent.flags |= 0x400;
    } else {
      opponent.flags |= 0x400;
    }
  } else if ((fighter.flags & 0x200) != 0) {
    opponent.flags &= ~0x400u;
    fighter.flags &= ~0x200u;
  }
  if (fighter.state == 0x15 && fighter.prevState == 0xC) {
    // Getting up: the move whose id is the current move's, at the current frame.
    const CtlRef again = fighter.move.valid() ? findMoveById(p, ctl.move(fighter.move).id & 0xFFFF) : CtlRef{};
    setBank(fighter, again, fighter.animCur);
  }
}

// A 0-99 draw picks group 4, 5 or 6 of the profile by cumulative weight (first whose sum is >= the draw), a second draw
// picks an item from the group's list, whose actions are queued.
void Duel::selectRandomAttackAnimation(Fighter& fighter) {
  ORIG_ADDR(0x00465160);  // SelectRandomAttackAnimation
  const formats::CtlProfile& pr = *fighter.profile;
  int group = 0;
  const uint32_t r = static_cast<uint32_t>(rand(caller::kAttackWeight)) % 100;
  const uint32_t w4 = pr.groups[4].weight & 0xFF, w5 = pr.groups[5].weight & 0xFF, w6 = pr.groups[6].weight & 0xFF;
  if (r <= w6 + w5 + w4) group = 6;
  if (r <= w5 + w4) group = 5;
  if (r <= w4) group = 4;
  const auto& items = pr.groups[static_cast<size_t>(group)].items;
  if (!items.empty()) {
    const uint32_t pick = static_cast<uint32_t>(rand(caller::kAttackPick)) % static_cast<uint32_t>(items.size());
    queueProfileItem(fighter, items[pick], actionMode_);
  }
}

// Like the attack, with groups 1, 2 and 3 (group 0 stays picked if no weight suffices: it is empty).
void Duel::selectRandomReactionAnimation(Fighter& fighter) {
  ORIG_ADDR(0x00465210);  // SelectRandomReactionAnimation
  const formats::CtlProfile& pr = *fighter.profile;
  int group = 0;
  const uint32_t r = static_cast<uint32_t>(rand(caller::kReactionWeight)) % 100;
  const uint32_t w1 = pr.groups[1].weight & 0xFF, w2 = pr.groups[2].weight & 0xFF, w3 = pr.groups[3].weight & 0xFF;
  if (r <= w3 + w2 + w1) group = 3;
  if (r <= w2 + w1) group = 2;
  if (r <= w1) group = 1;
  const auto& items = pr.groups[static_cast<size_t>(group)].items;
  if (!items.empty()) {
    const uint32_t pick = static_cast<uint32_t>(rand(caller::kReactionPick)) % static_cast<uint32_t>(items.size());
    queueProfileItem(fighter, items[pick], actionMode_);
  }
}


// AI delays: `start + minimum + rand % (maximum - minimum)` (zero if equal); min / max are the profile shorts +4 / +6
// (first timer) and +8 / +10 (second).
void Duel::timer1Delay(Fighter& fighter, uint32_t callerAddr) {
  const formats::CtlProfile& pr = *fighter.profile;
  const uint32_t range = static_cast<uint32_t>(pr.delays[1]) - pr.delays[0];
  const uint32_t r = range == 0 ? 0 : static_cast<uint32_t>(rand(callerAddr)) % range;
  fighter.timer1End = pr.delays[0] + r + fighter.timer1Start;
}

void Duel::timer2Delay(Fighter& fighter, uint32_t callerAddr) {
  const formats::CtlProfile& pr = *fighter.profile;
  const uint32_t range = static_cast<uint32_t>(pr.delays[3]) - pr.delays[2];
  const uint32_t r = range == 0 ? 0 : static_cast<uint32_t>(rand(callerAddr)) % range;
  fighter.timer2End = pr.delays[2] + r + fighter.timer2Start;
}

// A 0-99 draw against the cumulative weights of profile groups 8, 9, 10: sub-state 8, 9 or 0xA (unchanged past their sum).
// True for sub-state 8 (the original then returns).
void Duel::drawWeights(Fighter& fighter, uint32_t callerAddr) {
  const formats::CtlProfile& pr = *fighter.profile;
  const uint32_t r = static_cast<uint32_t>(rand(callerAddr)) % 100;
  const uint32_t w8 = pr.groups[8].weight & 0xFF, w9 = pr.groups[9].weight & 0xFF, w10 = pr.groups[10].weight & 0xFF;
  if (r <= w10 + w9 + w8) fighter.aiState = 0xA;
  if (r <= w9 + w8) fighter.aiState = 9;
  if (r <= w8) fighter.aiState = 8;
}

// Restart the first timer, neutral action, new sub-state from the weights: shared body of sub-states 0x68, 0x69, 0x6B.
void Duel::resetTimer1(Fighter& fighter, uint32_t delayCaller, uint32_t weightCaller) {
  fighter.timer1Start = now();
  timer1Delay(fighter, delayCaller);
  queue(fighter, kQueueNeutral, actionMode_);
  drawWeights(fighter, weightCaller);
}

// Opponent AI (the fighter whose driver is `controlSlot`). On the ground a second timer triggers a group 7 sequence;
// standing, by sub-state (0x68 approach, 0x69 / 0x6B wait, 0x6C guard, 8 / 9 / 0xA attack, dodge or react) it queues
// logical input actions drawn from the combat profile. Does nothing while a throw is in progress.
// The original's ambiguous "[0x17] == 2" compare is the AI sub-state.
void Duel::updateFightAiState(int controlSlot) {
  ORIG_ADDR(0x00464830);  // UpdateFightAIState
  if (finisher_) return;
  Fighter& me = persoOf(a_).controlSlot == controlSlot ? a_ : b_;
  Fighter& op = other(me);
  const formats::CtlProfile& pr = *me.profile;
  const uint32_t state = me.state;
  if (state == 6 || state == 0x15) {
    if (me.timer2Start == 0) {
      me.timer2Start = now();
      timer2Delay(me, caller::kGroundDelay);
      return;
    }
    if (me.timer2End < now()) {
      me.timer2Start = 0;
      me.timer2End = 0;
      const auto& items = pr.groups[7].items;
      if (!items.empty()) {
        const uint32_t pick = static_cast<uint32_t>(rand(caller::kGroundPick)) % static_cast<uint32_t>(items.size());
        queueProfileItem(me, items[pick], 0);
      }
      me.aiState = 0x6B;
    }
    return;
  }
  actionMode_ &= ~2u;
  if (!(distance_ <= 78.74016f || state == 0x13)) {
    me.aiState = 0x68;
    queue(me, kQueueNeutral, actionMode_);
    actionMode_ = 2;  // distance past 78.74: the original's following fallback is unreachable
    queue(me, kQueueBackFive, actionMode_);
    return;
  }
  const uint32_t sub = me.aiState;
  if (sub == 0x68) {
    resetTimer1(me, caller::kRushDelay, caller::kRushWeights);
    return;
  }
  if (op.state == 6 && (state == 1 || state == 2)) {
    me.aiState = 0x6C;
    actionMode_ = 8;
    queue(me, kQueueNeutral, 8);
    if (static_cast<uint32_t>(rand(caller::kBlockCoin)) % 100 < 0x32) {
      queue(me, kQueueHighPunch, actionMode_);
    } else {
      queue(me, kQueueLowPunch, actionMode_);
    }
    return;
  }
  if (sub == 0x6C) {
    if (state == 2) {
      queue(me, kQueueNeutral, actionMode_);
      me.aiState = 0x69;
      selectRandomAttackAnimation(me);
      return;
    }
    queue(me, kQueueEightFive, actionMode_);
    return;
  }
  if ((sub == 0x69 || sub == 0x6B) && (state == 1 || state == 2 || state == 0xF)) {
    resetTimer1(me, caller::kKeepDelay, caller::kKeepWeights);
    return;
  }
  if (sub != 0xA && sub != 8 && sub != 9) return;
  const uint32_t t = now();
  if ((me.flags & 0x100) != 0 && (me.state == 1 || me.aiState == 2) && (op.state == 1 || op.aiState == 2)) {
    me.flags &= 0xFFFFFE3F;
    me.aiState = 0x69;
    if (me.state == 1) selectRandomReactionAnimation(me); else selectRandomAttackAnimation(me);
  }
  if (me.timer1End < t) {
    me.flags &= ~1u;
    me.aiState = 0x69;
    me.timer1Start = t;
    timer1Delay(me, caller::kExpireDelay);
    if ((pr.groups[0].weight & 0xFF) < static_cast<uint32_t>(rand(caller::kExpireCoin)) % 100) {
      if (actionMode_ == 0) me.aiState = 0x6C;
      actionMode_ = 8;
    } else {
      actionMode_ = 0;
    }
    if (distance_ < 59.05512f && actionMode_ == 0 && op.state != 6 && op.state != 0x15) {
      if (static_cast<uint32_t>(rand(caller::kExpireSpecial)) % 100 < (pr.groups[11].weight & 0xFF)) {
        const auto& items = pr.groups[11].items;
        if (items.empty()) return;
        const uint32_t pick = static_cast<uint32_t>(rand(caller::kExpirePick)) % static_cast<uint32_t>(items.size());
        queueProfileItem(me, items[pick], actionMode_);
        return;
      }
    }
    if (actionMode_ == 0) selectRandomReactionAnimation(me); else selectRandomAttackAnimation(me);
    return;
  }
  if (me.aiState == 9 && distance_ <= 59.05512f && (me.flags & 0x100) == 0) {
    me.flags |= 0x100;
    const formats::CtlFile& ctl = ctlOf(me);
    uint32_t myMode = me.move.valid() ? ctl.move(me.move).mode : 0;
    queue(me, kQueueNeutral, 0);
    me.flags |= 0x40;
    const uint32_t st2 = op.state;
    const uint32_t hi = myMode & 2, lo = myMode & 1, theirKick = op.param3 & 8;
    uint32_t highAttack = 0, lowAttack = 0;
    if (op.move.valid()) {
      const formats::CtlMove& om = ctlOf(op).move(op.move);
      if (om.flags & formats::ctl_flag::Hit) {
        highAttack = om.hit.words[0] & 4;
        lowAttack = om.hit.words[0] & 2;
      }
    }
    if (highAttack != 0) {
      if (hi != 0) return;
      if (st2 == 0x10 || st2 == 0x20) {
        if (theirKick != 0 && lo != 0) queue(me, kQueueEightFive, 0);
        if (theirKick == 0 && lo != 0) me.flags |= 0x40;
      }
    }
    if (lowAttack != 0) {
      if (st2 == 0x10) me.flags |= 0x40;
      if (st2 == 0x20) {
        if (theirKick != 0 && lo != 0) queue(me, kQueueFourFive, 0);
        if (theirKick != 0 && hi != 0) me.flags |= 0x40;
        if (theirKick == 0 && lo != 0) me.flags |= 0x40;
        if (theirKick == 0 && hi != 0) me.flags |= 0x40;
      }
    }
  }
}

// Ordinary hit damage (`FILD [hit + 4]`: hit code, doubled if the DEFENDER is the player): base x (attack + 1) minus the
// defender's dodge times that product; 1 if not positive; truncated.
int Duel::heavyDamage(const Fighter& attacker, const Fighter& defender, int base) {
  double v = base;
  if (defender.perso == persos_.activeSceneIndex) v += v;  // `CMP [defender], g_pPlayerPerso`: hits taken by the player are doubled
  const double t = v * (static_cast<double>(attacker.attack) - -1.0);
  double r = t - static_cast<double>(defender.dodge) * t;
  if (!(r > 0.0)) r = 1.0;
  return static_cast<int>(r);
}

// Hits without computation (guard, opponent down...): 2 if the defender is the player, else 1.
int Duel::lightDamage(const Fighter& defender) { return defender.perso == persos_.activeSceneIndex ? 2 : 1; }

void Duel::applyDamage(Fighter& defender, int damage) {
  defender.health = static_cast<int16_t>(defender.health - static_cast<int16_t>(damage));
  defender.lastDamage = static_cast<int16_t>(damage);
}

// `g_pDuelPersoAPtr = attacker, g_pDuelPersoBPtr = defender`, both drivers unmasked and stripped of inputs: the defender
// has no health left, the final throw starts.
void Duel::startFinisher(Fighter& attacker, Fighter& defender) {
  finisherAttacker_ = &attacker;
  finisherDefender_ = &defender;
  finisher_ = true;
  controlOf(attacker).setHiddenArgument(false);
  controlOf(defender).setHiddenArgument(false);
  controlOf(attacker).setInputEnabled(false);
  controlOf(defender).setInputEnabled(false);
}

// `att` hits `def` if its current move has hit data, the grid saw a collision this frame, the animation frame is in the
// hit window and it has not already hit with this move. Blocked or not from the classes (high / low) and the defender's
// guards; damage, the reaction played (`hit[5]` or `hit[6]`) and the end of the fight (final throw) follow.
void Duel::resolveMeleeCombat(Fighter& att, Fighter& def) {
  ORIG_ADDR(0x0049a960);  // ResolvePersoMeleeCombat
  if (def.flags & 0x80) return;
  if (att.param3 != 8 && (def.flags & 0x200)) return;
  if (grid.collisionCount != 0) grid.collisionCount = 1;
  if (finisher_) return;
  if (att.move == att.hitMove) return;
  if (def.aiState == 8) def.flags |= 1;
  if (att.state == 0xB || att.state == 0xC) return;
  if (!att.move.valid()) return;
  const formats::CtlFile& actl = ctlOf(att);
  const formats::CtlMove& amove = actl.move(att.move);
  if (!(amove.flags & formats::ctl_flag::Hit)) return;
  const std::array<uint32_t, 10>& hit = amove.hit.words;
  if (hit[5] == 0 && hit[6] == 0) return;
  if (grid.collisionCount == 0) return;
  const uint32_t aMode = amove.mode;
  const uint32_t dMode = def.move.valid() ? ctlOf(def).move(def.move).mode : 0;
  const uint32_t dLow = dMode & 2;
  const uint32_t highAttack = hit[0] & 4, lowAttack = hit[0] & 2;
  if (highAttack != 0 && def.state == 3) return;
  if (lowAttack != 0 && def.state == 4) return;
  const double fStart = static_cast<double>(fbits(hit[3])), fEnd = static_cast<double>(fbits(hit[4]));
  if (static_cast<double>(att.animCur) < fStart - 1.0) return;
  if (fEnd - -1.0 < static_cast<double>(att.animPrev)) return;
  if (static_cast<double>(att.animPrev) < fStart - 1.0 && static_cast<double>(att.animCur) < fEnd - -1.0) return;
  att.hitMove = att.move;
  const uint32_t ds = def.state;
  const bool high = ds == 1, low = ds == 2, ground = ds == 6 || ds == 0x15, guard = ds == 8;
  Perso& pa = persoOf(att);
  Perso& pd = persoOf(def);
  (void)dLow;
  if (att.state == 10) {
    // Throw: the defender must be guarding, down or advancing while guarding.
    if (!guard && !high && ds != 0xD && !ground) return;
    const CtlRef m1 = findMoveById(pa, hit[5] & 0xFFFF);
    if (!m1.valid()) return;
    const formats::CtlMove& move1 = actl.move(m1);
    const CtlRef m2 = findMoveById(pa, move1.hit.words[5] & 0xFFFF);
    const Vec3 local = {fbits(move1.hit.words[7]), fbits(move1.hit.words[8]), fbits(move1.hit.words[9])};
    const Mat3 rot = orientationMatrix(pd.rotX, pd.yaw, pd.rotZ);
    const Vec3 off = collision::transformVector(local, rot);
    const float nx = f(static_cast<double>(pd.position[0]) + off[0]);
    const float nz = f(static_cast<double>(pd.position[2]) + off[2]);
    const float dy = f((static_cast<double>(pd.position[1]) + off[1]) - pa.position[1]);
    persos_.offsetNode(att.perso, {f(static_cast<double>(nx) - pa.position[0]), dy, f(static_cast<double>(nz) - pa.position[2])});
    pa.position[0] = nx;
    pa.position[2] = nz;
    def.flags |= 2;
    rotateTowardTarget(att, def, false);
    def.flags &= ~2u;
    setBank(att, m1, 1.0f);
    setBank(def, m2, 1.0f);
    att.state = 0xB;
    def.state = 0xC;
    applyDamage(def, heavyDamage(att, def, static_cast<int>(move1.hit.words[1])));
    if (m2.valid() && (ctlOf(def).move(m2).combat & 0x10000000)) def.keepHealth = 1;
    if (0 < def.health) return;
    startFinisher(att, def);
    def.health = 0;
    return;
  }
  if (def.flags & 0x40) {
    setBank(def, lowAttack == 0 ? def.hurtHigh : def.hurtLow, 1.0f);
    applyDamage(def, lightDamage(def));
    if (0 < def.health) return;
    startFinisher(att, def);
    setBank(def, def.hurtGround, 1.0f);
    def.health = 0;
    return;
  }
  bool lands = true;
  if (highAttack == 0) {
    if (lowAttack != 0 && ((dLow != 0 && guard) || low)) lands = false;
  } else if (lowAttack == 0) {
    if (dLow != 0 || guard || high) lands = false;
    if (ground) lands = false;
  } else if (guard) {
    lands = false;
  }
  if (lands) {
    if ((dMode & 1) != 0 && hit[5] == 0xFFFFFFFFu) lands = false;
    if ((dMode & 2) != 0 && hit[6] == 0xFFFFFFFFu) lands = false;
  }
  CtlRef reaction;
  if ((def.flags & 1) != 0 || lands) {
    applyDamage(def, heavyDamage(att, def, static_cast<int>(hit[1])));
    if (!ground) {
      if (dMode & 1) reaction = findMoveById(pd, hit[5] & 0xFFFF);
      if (dMode & 2) reaction = findMoveById(pd, hit[6] & 0xFFFF);
    } else {
      reaction = def.hurtThrown;
    }
    if (reaction.valid() && (ctlOf(def).move(reaction).combat & 0x10000000)) def.keepHealth = 1;
    if (0 < def.health) {
      setBank(def, reaction, 1.0f);
      if (att.param3 & 0x40) {
        def.reactionDelay = att.param2;
        def.reserved1E = 0;
      }
      return;
    }
    startFinisher(att, def);
    if (ground) {
      setBank(def, def.hurtThrown, 1.0f);
    } else if (def.keepHealth != 0) {
      setBank(def, reaction, 1.0f);
    } else {
      setBank(def, def.hurtGround, 1.0f);
    }
    def.health = 0;
  } else {
    CtlRef block;
    if (!((aMode & 1) == 0 || (!high && ((dMode & 1) == 0 || !guard)))) {
      block = def.hurtHigh;
      setBank(def, block, 1.0f);
    } else if ((aMode & 2) != 0 && (low || ((dMode & 2) != 0 && guard))) {
      block = def.hurtLow;
      setBank(def, block, 1.0f);
    }
    applyDamage(def, lightDamage(def));
    if (0 < def.health) {
      if (att.param3 & 0x40) {
        def.reactionDelay = att.param2;
        def.reserved1E = 0;
      }
      return;
    }
    startFinisher(att, def);
    setBank(def, def.hurtGround, 1.0f);
    def.health = 0;
  }
  if (att.param3 & 0x40) {
    def.reactionDelay = att.param2;
    def.reserved1E = 0;
  }
}

// Outside throw states (0xB, 0xC) and flag 0x20, if the fighters are closer than the separation radius, each is pushed by
// its share: the push is resolved by the OTHER character's collision (opposite move) then added to its position.
void Duel::separateOverlappingPersos(Perso& p) {
  ORIG_ADDR(0x0049a610);  // SeparateOverlappingPersos
  Fighter& me = persos_.indexOf(p) == a_.perso ? a_ : b_;
  if (me.state == 0xB || me.state == 0xC || (me.flags & 0x20) != 0) return;
  Perso& pa = persoOf(a_);
  Perso& pb = persoOf(b_);
  const double dx = static_cast<double>(pb.position[0]) - pa.position[0];
  const double dy = static_cast<double>(pb.position[1]) - pa.position[1];
  const double dz = static_cast<double>(pb.position[2]) - pa.position[2];
  distance_ = f(std::sqrt(dz * dz + dy * dy + dx * dx));
  if (!(distance_ < separationRadius_)) return;
  const float ratio = f((static_cast<double>(separationRadius_) - distance_) / distance_);
  const Vec3 push = {f((static_cast<double>(pa.position[0]) - pb.position[0]) * ratio), f((static_cast<double>(pa.position[1]) - pb.position[1]) * ratio), f((static_cast<double>(pa.position[2]) - pb.position[2]) * ratio)};
  if (!updater_.physics) return;
  Vec3 out = {0, 0, 0};
  if (&p == persos_.player()) {
    updater_.physics->resolveCharacterCollision(persoOf(b_), {-push[0], -push[1], -push[2]}, out, 1, 1, nullptr);
    p.position = {f(static_cast<double>(out[0]) + p.position[0]), f(static_cast<double>(out[1]) + p.position[1]), f(static_cast<double>(out[2]) + p.position[2])};
    persos_.offsetNode(persos_.indexOf(p), out);
  }
  if (persos_.indexOf(p) == activeOpponent_) {
    updater_.physics->resolveCharacterCollision(persoOf(a_), push, out, 1, 1, nullptr);
    Perso& o = persoOf(b_);
    o.position = {f(static_cast<double>(out[0]) + o.position[0]), f(static_cast<double>(out[1]) + o.position[1]), f(static_cast<double>(out[2]) + o.position[2])};
    persos_.offsetNode(activeOpponent_, out);
  }
}

}  // namespace omikron::game
