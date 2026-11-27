#include <doctest/doctest.h>

#include <bit>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "game/character_update.h"
#include "game/md_messages.h"
#include "game/perso_moves.h"
#include "perso_fixture.h"

using namespace omikron;
using namespace omikron::game;
using namespace persotest;

namespace {

// Host that records the requests the handlers make.
struct RecordingHost : CharacterHost {
  int cameraModeValue = 0;
  std::vector<int> zones;
  bool scenarioActive = false;  // answer of `CheckScenarioActive(4)`
  int scenarioQueries = 0;
  bool nearbyHandles = false;   // a proximity branch of `MDACTION` takes the action
  std::vector<CameraModeRequest> cameraRequests;
  int bindingResets = 0;
  uint32_t inputs = 0;
  uint32_t pollInputDevices() override { return inputs; }
  int cameraMode() override { return cameraModeValue; }
  void setCameraMode(const CameraModeRequest& r) override {
    cameraRequests.push_back(r);
    cameraModeValue = r.mode;
  }
  void addZoneToScene(int z) override { zones.push_back(z); }
  bool scenarioActive4() override {
    ++scenarioQueries;
    return scenarioActive;
  }
  int nearbyQueries = 0;
  bool actionNearby(Perso&) override {
    ++nearbyQueries;
    return nearbyHandles;
  }
  void applyDefaultInputBindings() override { ++bindingResets; }
  // Nearest scene object (`FindNearestSceneObject`) and approach (`MoveCharacterTowardTarget`): answers set by the test.
  int nearestIndex = -1;
  float nearestDistance = -1.0f;
  int moveResult = 0;
  std::vector<std::pair<int, int>> moves;  // (record, mode)
  void findNearestSceneObject(Perso&, int& index, float& distance, float&, int) override {
    index = nearestIndex;
    distance = nearestDistance;
  }
  int moveTowardSceneObject(Perso&, int record, int mode) override {
    moves.emplace_back(record, mode);
    return moveResult;
  }
};

struct MdFixture {
  PersoWorld w;
  RecordingHost host;
  CharacterUpdater up{w.persos, host};
  Perso& player = w.spawn(3, {10, 0, 20}, 0);
  MdFixture() {
    w.persos.activeSceneIndex = 3;
    REQUIRE(up.startControl(3, w.ctl));
    up.controller.controlled = &player;
  }
  MdContext ctx() { return MdContext{w.persos, host, up.globals, up.controller, up.md}; }
  void run(Md id) {
    MdContext c = ctx();
    runMdHandler(id, c, player);
  }
  const formats::CtlMove& clip() { return w.ctl->move(player.control->clip()); }
};

}  // namespace

// The table is the one `Runtime.exe` holds at 0x004CB168 (66 entries, `tools/gen_md_table_golden.py`).
TEST_CASE("MD messages: the 66-message table matches Runtime.exe") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/md_table_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  size_t rows = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream ls(line);
    std::string index, name, addr;
    std::getline(ls, index, '\t');
    std::getline(ls, name, '\t');
    std::getline(ls, addr, '\t');
    const size_t i = std::stoul(index);
    REQUIRE(i < static_cast<size_t>(kMdCount));
    const MdMessageEntry& e = mdMessageTable()[i];
    INFO("entry " << i);
    CHECK(name == e.name);
    CHECK(std::stoul(addr, nullptr, 16) == e.handlerAddr);
    ++rows;
  }
  CHECK(rows == 66);
  // A few landmark entries of the enum.
  CHECK(std::string(mdMessageTable()[static_cast<size_t>(Md::Jump03)].name) == "MDJUMP03");
  CHECK(std::string(mdMessageTable()[static_cast<size_t>(Md::I2dm9)].name) == "I2DM9");
  CHECK(std::string(mdMessageTable()[static_cast<size_t>(Md::DiveBeg)].name) == "MDDIVBEG");
  CHECK(std::string(mdMessageTable()[static_cast<size_t>(Md::HeadAlt)].name) == "MDHEAD01");
}

TEST_CASE("MD messages: QueueScriptCommand is player only, ignores \"none\" and empty names") {
  MdFixture f;
  Perso& npc = f.w.spawn(5);
  MdQueue q;
  const Perso* player = &f.player;
  CHECK(q.queue(player, player, "MDWALK"));
  CHECK_FALSE(q.queue(&npc, player, "MDWALK"));  // another character starts nothing
  CHECK_FALSE(q.queue(nullptr, player, "MDWALK"));
  CHECK_FALSE(q.queue(player, nullptr, "MDWALK"));
  CHECK_FALSE(q.queue(player, player, ""));
  CHECK_FALSE(q.queue(player, player, "none"));
  CHECK(q.pending().size() == 1);
  CHECK(q.notFound().empty());  // "none" and the empty name are not errors
}

TEST_CASE("MD messages: QueueScriptCommand logs unknown names, holds ten, MDHEAD01 takes the first entry") {
  MdFixture f;
  MdQueue q;
  const Perso* player = &f.player;
  CHECK_FALSE(q.queue(player, player, "NOPE"));
  REQUIRE(q.notFound().size() == 1);
  CHECK(q.notFound()[0] == "NOPE");
  CHECK(q.queue(player, player, "MDHEAD01"));
  CHECK(q.pending().back() == Md::Head01);  // never Md::HeadAlt (the unreachable duplicate)
  CHECK(MdQueue::find("MDJUMP03EXTRA") == static_cast<int>(Md::Jump03));  // only the first 8 bytes count
  CHECK(MdQueue::find("MDJUMP0") == -1);
  CHECK(MdQueue::find("MDJUMP03") == static_cast<int>(Md::Jump03));
  while (q.pending().size() < 10) CHECK(q.queue(player, player, "MDSTAND"));
  CHECK_FALSE(q.queue(player, player, "MDWALK"));  // the queue is full: even a known name is refused
  CHECK(q.pending().size() == 10);
  q.clear();
  CHECK(q.queue(player, player, "MDWALK"));
}

TEST_CASE("MD messages: controller bits for run, posture, slow walk and sway") {
  MdFixture f;
  PlayerController& c = f.up.controller;
  f.run(Md::Co);
  CHECK(c.flags == 0x01);
  f.run(Md::Do);
  CHECK(c.flags == 0x21);
  f.run(Md::Tr);
  CHECK(c.flags == 0x61);
  f.run(Md::Do);  // MDDO clears 0x40 and sets 0x20
  CHECK(c.flags == 0x21);
  f.run(Md::Tr);
  f.run(Md::Up);  // MDUP clears 0x20 and 0x40
  CHECK(c.flags == 0x01);
  f.run(Md::Ra);
  f.run(Md::Dt);
  f.run(Md::Rdp);
  f.run(Md::Rdm);  // no effect
  CHECK(c.flags == 0x01);
}

TEST_CASE("MD messages: forward, backward and strafe controller inputs, locks") {
  MdFixture f;
  PlayerController& c = f.up.controller;
  c.inputAccel = 2.5f;
  c.moveSpeed = 3.0f;
  f.run(Md::Av);  // forward: a positive speed is reset to 0, the input is negative
  CHECK(c.flags == PlayerController::kMove);
  CHECK(c.moveSpeed == 0.0f);
  CHECK(c.moveInput == -2.5f);
  c.moveSpeed = -4.0f;
  f.run(Md::Ar);
  CHECK(c.moveSpeed == 0.0f);
  CHECK(c.moveInput == 2.5f);
  f.run(Md::Dg);
  CHECK((c.flags & PlayerController::kStrafe) != 0);
  CHECK(c.strafeAccel == 2.5f);
  f.run(Md::Dd);
  CHECK(c.strafeAccel == -2.5f);

  // One-frame lock (0x800), nonzero controlled character state byte, no controller: no input is taken.
  c.flags = PlayerController::kLock;
  f.run(Md::Av);
  f.run(Md::Dg);
  CHECK(c.flags == PlayerController::kLock);
  c.flags = 0;
  f.player.moveState = 2;
  f.run(Md::Av);
  CHECK(c.flags == 0);
  f.player.moveState = 0;
  c.controlled = nullptr;
  f.run(Md::Dd);
  CHECK(c.flags == 0);
  c.controlled = &f.player;

  // In aim mode (0x200), forward / backward pitch the view by ±2 degrees per frame, clamped to ±45.
  c.flags = PlayerController::kAim;
  f.up.globals.dt = 1.0f;
  f.run(Md::Av);
  CHECK(c.pitchDegrees == 2.0f);
  CHECK(c.viewAngleTarget == doctest::Approx(2.0f * 0.01745328f));
  for (int i = 0; i < 40; ++i) f.run(Md::Av);
  CHECK(c.pitchDegrees == 45.0f);
  for (int i = 0; i < 100; ++i) f.run(Md::Ar);
  CHECK(c.pitchDegrees == -45.0f);
  CHECK((c.flags & PlayerController::kMove) == 0);
}

TEST_CASE("MD messages: emulated mouse turns and pitches the view") {
  MdFixture f;
  PlayerController& c = f.up.controller;
  f.player.yaw = 100.0f;
  f.run(Md::Rd);  // dx = +50: yaw - 50 × 20 % × 0.01 × 100 = ... yaw - 10
  CHECK(f.player.yaw == doctest::Approx(90.0f));
  f.run(Md::Rg);
  CHECK(f.player.yaw == doctest::Approx(100.0f));
  c.mouse.pitchSpeed = 100;
  f.up.globals.dt = 1.0f;
  f.run(Md::Ldo);  // dy = +25, not inverted: pitch drops by 25 × 100 × 0.01 = 25
  CHECK(c.pitchDegrees == doctest::Approx(-25.0f));
  f.run(Md::Lup);
  f.run(Md::Lup);
  CHECK(c.pitchDegrees == doctest::Approx(25.0f));
  c.flags |= PlayerController::kNoPitch;
  f.run(Md::Lup);
  CHECK(c.pitchDegrees == 0.0f);  // pitch forced to 0
  f.up.globals.gameplaySuspended = true;
  const float yaw = f.player.yaw;
  f.run(Md::Rd);
  CHECK(f.player.yaw == yaw);     // game suspended: nothing
}

TEST_CASE("MD messages: controller jump and aim mode") {
  MdFixture f;
  PlayerController& c = f.up.controller;
  c.jumpPower = 7.5f;
  f.up.md.positionInterpolating = 1;
  f.run(Md::Jp);
  CHECK(f.up.md.positionInterpolating == 0);
  CHECK(c.flags == (PlayerController::kJump | PlayerController::kLock));
  CHECK(c.jumping == 1.0f);
  CHECK(c.jumpValue == 7.5f);
  c.jumpValue = 0;
  f.run(Md::Jp);  // already jumping: nothing
  CHECK(c.jumpValue == 0.0f);

  c.flags = 0;
  c.pitchDegrees = 12.0f;
  f.run(Md::HeadAlt);  // the duplicate: SetPlayerTargetMode(1)
  CHECK(c.flags == PlayerController::kAim);
  CHECK(c.pitchDegrees == 0.0f);
  f.run(Md::Head02);
  CHECK(c.flags == 0);
}

TEST_CASE("MD messages: head, mouse, camera categories, rotation and dive flags, shooting") {
  MdFixture f;
  CHECK(f.up.md.mouseLook);
  f.run(Md::Head00);
  CHECK_FALSE(f.up.md.mouseLook);
  CHECK(f.player.headLook == 1);
  f.run(Md::Head01);
  CHECK(f.up.md.mouseLook);
  CHECK(f.player.headLook == 0);
  f.run(Md::CamFgt);
  CHECK(f.player.cameraCategory == 2);
  f.run(Md::CamSht);
  CHECK(f.player.cameraCategory == 1);
  f.run(Md::CamAdv);
  CHECK(f.player.cameraCategory == 0);
  f.run(Md::Rot000);
  CHECK(f.player.flags == 1);
  f.run(Md::DiveBeg);
  CHECK(f.player.flags == 3);
  f.run(Md::Shoot0);
  CHECK_FALSE(f.up.md.shootAnimUpdate);  // only in the Shooting state
  f.player.state = PersoState::Shooting;
  f.run(Md::Shoot0);
  CHECK(f.up.md.shootAnimUpdate);
}

TEST_CASE("MD messages: emulated I2D menu keys") {
  MdFixture f;
  const struct {
    Md id;
    uint32_t bit;
  } keys[] = {{Md::I2dmU, 4},   {Md::I2dmD, 8},   {Md::I2dmL, 1},    {Md::I2dmR, 2},     {Md::I2dm0, 0x10},  {Md::I2dm1, 0x20},  {Md::I2dm2, 0x40},
              {Md::I2dm3, 0x80}, {Md::I2dm4, 0x100}, {Md::I2dm5, 0x200}, {Md::I2dm6, 0x400}, {Md::I2dm7, 0x800}, {Md::I2dm8, 0x1000}, {Md::I2dm9, 0x2000}};
  uint32_t all = 0;
  for (const auto& k : keys) {
    f.up.globals.dialogueInputOverride = 0;
    f.run(k.id);
    CHECK(f.up.globals.dialogueInputOverride == k.bit);
    all |= k.bit;
  }
  for (const auto& k : keys) f.run(k.id);
  CHECK(f.up.globals.dialogueInputOverride == all);
}

TEST_CASE("MD messages: state changes for dive, swim and back to adventure") {
  MdFixture f;
  f.player.state = PersoState::Falling;
  f.run(Md::DiveEnd);
  CHECK(f.player.state == PersoState::Swimming);
  REQUIRE(f.host.zones.size() == 1);
  CHECK(f.host.zones[0] == 0x16);

  // MDSW2SD: Active state; if the camera is not in mode 0, back to mode 0 over 50 frames around the player.
  f.host.cameraModeValue = 5;
  f.run(Md::Sw2Sd);
  CHECK(f.player.state == PersoState::Active);
  REQUIRE(f.host.cameraRequests.size() == 1);
  CHECK(f.host.cameraRequests[0].mode == 0);
  CHECK(f.host.cameraRequests[0].transitionDuration == 50.0f);
  CHECK(f.host.cameraRequests[0].persoIndex == 3);
  f.player.state = PersoState::Swimming;
  f.run(Md::Sw2Sd);  // camera already in mode 0: only the state
  CHECK(f.player.state == PersoState::Active);
  CHECK(f.host.cameraRequests.size() == 1);

  f.player.rotX = 33.0f;
  f.player.state = PersoState::Swimming;
  f.run(Md::RstAvnt);
  CHECK(f.player.state == PersoState::Active);
  CHECK(f.player.rotX == 0.0f);
  CHECK(f.host.bindingResets == 1);
  f.player.rotX = 12.0f;
  f.run(Md::RstNage);
  CHECK(f.player.state == PersoState::Swimming);
  CHECK(f.player.rotX == 0.0f);
}

TEST_CASE("MD messages: MDSTAND, MDRUN, MDWALK, MDSTOPR, MDSTOPW start stop animations from the repeat count") {
  MdFixture f;
  const auto atTable = [&](uint32_t id) { return f.clip().id == id * 16 + 1; };
  // MDRUN / MDWALK store the current move's repeat count (here idle, never repeated).
  f.run(Md::Run);
  f.run(Md::Walk);
  CHECK(f.up.md.runTimer == 0);
  CHECK(f.up.md.walkTimer == 0);
  f.up.md.runTimer = 31;
  f.up.md.walkTimer = 1;
  f.run(Md::StopW);  // running for more than 30, walking for less than 3: table 0xa6
  CHECK(atTable(0xa6));
  CHECK(f.up.md.runTimer == 0);
  CHECK(f.up.md.walkTimer == 0);

  f.up.md.runTimer = 31;
  f.run(Md::StopR);  // table 0xa4
  CHECK(atTable(0xa4));
  CHECK(f.up.md.runTimer == 0);
  f.up.md.runTimer = 30;
  f.run(Md::StopW);  // 30 is not > 30
  CHECK(atTable(0xa4));
  f.up.md.runTimer = 40;
  f.up.md.walkTimer = 3;
  f.run(Md::StopW);  // walking for 3: no walk stop
  CHECK(atTable(0xa4));
  CHECK(f.up.md.walkTimer == 0);

  // MDSTAND: player standing (Active), control enabled: after more than 10 idle repeats, animation 0x2b, then 0x2c on the next message.
  f.player.state = PersoState::Active;
  f.up.md.runTimer = 5;
  f.run(Md::Stand);
  CHECK(f.up.md.idleAnimation == 0);  // idle not repeated yet
  CHECK(f.up.md.runTimer == 0);
  CHECK(f.up.md.walkTimer == 0);
  CHECK(f.player.control->startTable(0));  // Stand
  for (int i = 0; i < 130 && f.player.control->repeatCount() <= 10; ++i) REQUIRE(f.player.control->update());
  REQUIRE(f.player.control->repeatCount() > 10);
  f.run(Md::Stand);
  CHECK(f.up.md.idleCount > 10);
  CHECK(f.up.md.idleAnimation == 0x2b);
  CHECK(atTable(0x2b));
  f.run(Md::Stand);  // the started move has not repeated yet: same table, not the next while its count stays <= 10
  CHECK(f.up.md.idleAnimation == 0x2b);
  f.player.control->resetControlSlot();
  f.player.control->flags |= CharacterControl::kDisabled;  // control disabled: nothing starts
  f.up.md.idleAnimation = 0;
  f.run(Md::Stand);
  CHECK(f.up.md.idleAnimation == 0);
}

TEST_CASE("MD messages: MDNOTAKE picks the pose from the height class, except when shooting") {
  MdFixture f;
  const auto atTable = [&](uint32_t id) { return f.clip().id == id * 16 + 1; };
  for (const auto& [klass, table] : {std::pair{0, 0x8cu}, {1, 6u}, {2, 7u}, {3, 9u}}) {
    f.up.md.putHeightClass = klass;
    f.run(Md::NoTake);
    CHECK(atTable(table));
  }
  // Class -1 (no target object): the original passes the Perso as the table; the queue is reset, the move does not change.
  f.up.md.putHeightClass = -1;
  const auto before = f.player.control->clip();
  f.run(Md::NoTake);
  CHECK(f.player.control->clip() == before);
  CHECK(f.player.control->queue().size() == 1);
  // Shooting state: nothing.
  f.player.state = PersoState::Shooting;
  f.up.md.putHeightClass = 1;
  f.run(Md::NoTake);
  CHECK(f.player.control->clip() == before);
}

// Scripted jump: `MDJUMP0A` (start), `MDJUMP01` (velocity), `MDJUMP02` (realign), `MDJUMP03` (landing). Expected values from the
// original: takeoff `flVelY` = -90.03 then constant horizontal speed of 7.03 per frame (98.43 / 14).
TEST_CASE("MD messages: scripted jump velocity, pass-through node blend and fall classification") {
  MdFixture f;
  f.player.gravity = std::bit_cast<float>(uint32_t{0x414dc637});  // the LoadPersoModel value
  // The player is in the jump move (table 0x65, move 0): the move's +0x0C word is 14.
  REQUIRE(f.player.control->startTable(static_cast<int>(f.w.ctl->tables.size()) - 1));
  REQUIRE(f.clip().id == 0x101);
  f.player.position = {5, 7, 9};
  f.run(Md::Jump0A);
  CHECK(f.up.md.positionInterpolating == 1);
  CHECK(f.up.md.jumpStart == formats::Vec3{5, 7, 9});
  CHECK(f.up.md.interpFrameCount == 14);
  // The linked pass-through node blend is set to 14 / 2 = 7 frames (the file says 6).
  const formats::CtlRef pass = f.player.control->link(f.player.control->clip());
  REQUIRE((f.w.ctl->move(pass).flags & cf::Pass) != 0);
  CHECK(f.w.ctl->move(pass).blend == 6);
  CHECK(f.player.control->blendFrames(pass) == 7);
  // Velocity: yaw 0 -> the character faces -Z; (0, 0, -98.43) / 14; the vertical part cancels gravity over 7 frames.
  CHECK(std::fabs(f.up.md.jumpVel[0]) < 1e-5f);
  CHECK(f.up.md.jumpVel[2] == doctest::Approx(-98.42519f / 14.0f));
  CHECK(f.up.md.jumpVel[1] == doctest::Approx(-12.8603f * 7.0f / 30.0f).epsilon(1e-4));
  f.run(Md::Jump01);
  CHECK(std::fabs(f.player.velocity[0]) < 1e-5f);
  CHECK(f.player.velocity[1] == doctest::Approx(-12.8603f * 7.0f).epsilon(1e-4));  // -90.02
  CHECK(f.player.velocity[2] == doctest::Approx(-7.03f).epsilon(1e-3));

  f.player.control->setInterpolationFrames(1);
  f.run(Md::Jump02);
  CHECK(f.player.control->blendFrames(pass) == 7);

  // Variant B: 3.5 m.
  f.run(Md::Jump0B);
  CHECK(f.up.md.jumpVel[2] == doctest::Approx(-137.79527f / 14.0f));

  // Yaw 90°: forward (0, 0, -1) becomes (sin, 0, -cos) = (1, 0, 0).
  f.player.yaw = 90.0f;
  f.player.worldMatrix = orientationMatrix(0, 90, 0);
  f.run(Md::Jump0A);
  CHECK(f.up.md.jumpVel[0] == doctest::Approx(98.42519f / 14.0f).epsilon(1e-4));
  CHECK(std::fabs(f.up.md.jumpVel[2]) < 1e-4f);

  // Landing: fall height (capsuleTop - boundMax) classified into the move state byte.
  const struct {
    float fall;
    int moveState;
  } cases[] = {{9.0f, 2}, {59.0f, 2}, {59.06f, 1}, {118.0f, 1}, {118.12f, 3}, {196.8f, 3}, {196.86f, 4}, {500.0f, 4}};
  f.player.boundMax = 10.0f;
  for (const auto& c : cases) {
    f.up.md.positionInterpolating = 1;
    f.player.moveState = 0;
    f.player.capsuleTop = 10.0f + c.fall;
    f.player.state = PersoState::Active;
    REQUIRE(f.player.control->startTable(static_cast<int>(f.w.ctl->tables.size()) - 1));
    f.run(Md::Jump03);
    INFO("fall " << c.fall);
    CHECK(f.up.md.positionInterpolating == 0);
    CHECK(f.player.moveState == c.moveState);
  }
  // Soft fall (< 1.5 m): immediate return, no landing animation or camera; beyond, table 2 animation (landing)
  // and camera 0x12 if the pivot is free.
  f.host.cameraRequests.clear();
  f.player.capsuleTop = 10.0f + 9.0f;
  f.run(Md::Jump03);
  CHECK(f.host.cameraRequests.empty());
  f.player.capsuleTop = 10.0f + 100.0f;
  f.run(Md::Jump03);
  CHECK(f.clip().id == 0x2 * 16 + 1);  // landing animation (table 2)
  REQUIRE(f.host.cameraRequests.size() == 1);
  CHECK(f.host.cameraRequests[0].mode == 0x12);
  CHECK(f.host.cameraRequests[0].transitionDuration == 60.0f);
  CHECK(f.host.cameraRequests[0].updateSource == 0);
  // In the shooting state, the landing animation does not start (nor StartCameraMode).
  f.host.cameraRequests.clear();
  f.player.state = PersoState::Shooting;
  f.player.capsuleTop = 10.0f + 100.0f;
  f.run(Md::Jump03);
  CHECK(f.host.cameraRequests.empty());
}

TEST_CASE("MD messages: StartCameraMode (MDRAISE0) and object pickup camera") {
  MdFixture f;
  f.run(Md::Raise0);  // mode 0 requested only if the camera is in mode 0x13
  CHECK(f.host.cameraRequests.empty());
  f.host.cameraModeValue = 0x13;
  f.run(Md::Raise0);
  REQUIRE(f.host.cameraRequests.size() == 1);
  CHECK(f.host.cameraRequests[0].mode == 0);
  CHECK(f.host.cameraRequests[0].transitionDuration == 90.0f);
  CHECK(f.host.cameraRequests[0].updateSource == 1);
  CHECK(f.host.cameraRequests[0].persoIndex == 3);
  CHECK(f.host.cameraRequests[0].persoIndex2 == 3);
  CHECK(f.host.cameraRequests[0].easing == 1);
  CHECK(f.host.cameraRequests[0].field10 == -1);

  // MDLETOBJ: back to "hold" mode (0x10) over 30 frames if the camera is in mode 1.
  f.host.cameraRequests.clear();
  f.host.cameraModeValue = 1;
  f.run(Md::LetObj);
  REQUIRE(f.host.cameraRequests.size() == 1);
  CHECK(f.host.cameraRequests[0].mode == 0x10);
  CHECK(f.host.cameraRequests[0].transitionDuration == 30.0f);
  f.host.cameraRequests.clear();
  f.run(Md::LetObj);  // the camera is now in mode 0x10
  CHECK(f.host.cameraRequests.empty());

  // MDGETOBJ: camera mode 1 around the player, over 30 frames.
  f.run(Md::GetObj);
  REQUIRE(f.host.cameraRequests.size() == 1);
  CHECK(f.host.cameraRequests[0].mode == 1);
  CHECK(f.host.cameraRequests[0].persoIndex == 3);
  CHECK(f.host.cameraRequests[0].transitionDuration == 30.0f);
}

// `TryStartPersoMove` (0x467950); no trace event tells these branches apart.
TEST_CASE("TryStartPersoMove: action zones, held object, shooting, table 0x2D and event 0x1A") {
  MdFixture f;
  const auto atTable = [&](uint32_t id) { return f.clip().id == id * 16 + 1; };
  const auto before = f.player.control->clip();
  CharacterGlobals& g = f.up.globals;
  g.persoActionRequest = 0;

  // Action zones are active: the scenario takes the action, nothing else moves (returns 0).
  f.host.scenarioActive = true;
  f.player.state = PersoState::Active;
  CHECK_FALSE(tryStartPersoMove(f.w.persos, f.host, g, f.player));
  CHECK(f.host.scenarioQueries == 1);
  CHECK(f.host.zones.empty());
  CHECK(f.player.control->clip() == before);
  CHECK(g.persoActionRequest == 0);
  f.host.scenarioActive = false;

  // No zone: an Active character plays table 0x2D, then event 0x1A is requested.
  CHECK(tryStartPersoMove(f.w.persos, f.host, g, f.player));
  CHECK(atTable(0x2d));
  CHECK(f.host.zones == std::vector<int>{0x1a});
  CHECK(g.persoActionRequest == 0);

  // Outside the Active state (here Climbing): the table is not even looked up, nothing is requested.
  f.player.control->resetControlSlot();
  f.player.control->startTable(0);
  f.host.zones.clear();
  const auto other = f.player.control->clip();
  f.player.state = PersoState::Climbing;
  CHECK(tryStartPersoMove(f.w.persos, f.host, g, f.player));
  CHECK(f.player.control->clip() == other);
  CHECK(f.host.zones.empty());

  // Table 0x2D missing from the graph: no move and no event.
  f.player.state = PersoState::Active;
  auto reduced = std::make_shared<formats::CtlFile>(*f.w.ctl);
  std::erase_if(reduced->tables, [](const formats::CtlTable& t) { return t.id == 0x2d; });
  f.player.ctl = reduced;
  CHECK(tryStartPersoMove(f.w.persos, f.host, g, f.player));
  CHECK(f.host.zones.empty());
  f.player.ctl = f.w.ctl;

  // Player holding an object: the action request is set to -1 (the `TriggerPersoBankMoveCommand` gesture follows), no move or event.
  f.player.objectRecord = 4;
  f.player.control->startTable(0);
  const auto holding = f.player.control->clip();
  CHECK(tryStartPersoMove(f.w.persos, f.host, g, f.player));
  CHECK(g.persoActionRequest == -1);
  CHECK(f.player.control->clip() == holding);
  CHECK(f.host.zones.empty());

  // ... except when shooting: nothing at all.
  g.persoActionRequest = 0;
  f.player.state = PersoState::Shooting;
  CHECK(tryStartPersoMove(f.w.persos, f.host, g, f.player));
  CHECK(g.persoActionRequest == 0);
  CHECK(f.host.zones.empty());

  // Another character holding an object is not the player: it plays table 0x2D like the others.
  Perso& other_perso = f.w.spawn(5, {0, 0, 0}, 0);
  CHECK(f.up.startControl(5, f.w.ctl));
  other_perso.state = PersoState::Active;
  other_perso.objectRecord = 2;
  g.persoActionRequest = 0;
  CHECK(tryStartPersoMove(f.w.persos, f.host, g, other_perso));
  CHECK(g.persoActionRequest == 0);
  CHECK(f.w.ctl->move(other_perso.control->clip()).id == 0x2d * 16 + 1);
  CHECK(f.host.zones == std::vector<int>{0x1a});
}

// ExecuteMdAdjustStepCommand (0x46b2d0): the nearest-object branch of `MDACTION`, at threshold 47.244095, in mode 1, no gesture
// when the player holds an object.
TEST_CASE("MD messages: MDADJSTP adjusts the step toward the nearest object") {
  MdFixture f;
  f.player.state = PersoState::Active;
  f.up.md.scaleMovement = 7;
  f.up.md.putHeightClass = 5;
  // No object: nothing changes.
  f.run(Md::AdjStp);
  CHECK(f.host.moves.empty());
  CHECK(f.up.md.putHeightClass == 5);
  // Too far (MDADJSTP threshold, shorter than MDACTION's): the object is kept, no approach.
  f.host.nearestIndex = 4;
  f.host.nearestDistance = 50.0f;
  f.run(Md::AdjStp);
  CHECK(f.up.md.nearestObjectId == 4);
  CHECK(f.host.moves.empty());
  CHECK(f.up.md.scaleMovement == 7);
  // In reach: approach in mode 1; low grab (2) -> class 3, the record is kept, the step factor drops.
  f.host.nearestDistance = 47.0f;
  f.host.moveResult = 2;
  f.run(Md::AdjStp);
  REQUIRE(f.host.moves.size() == 1);
  CHECK(f.host.moves[0] == std::pair<int, int>{4, 1});
  CHECK(f.up.md.putHeightClass == 3);
  CHECK(f.up.md.nearestRecord == 4);
  CHECK(f.up.md.scaleMovement == 0);
  // Approach fails: class is 0 (not -1 as for MDACTION), the kept record does not change.
  f.host.nearestIndex = 6;
  f.host.moveResult = 0;
  f.up.md.scaleMovement = 7;
  f.run(Md::AdjStp);
  CHECK(f.up.md.putHeightClass == 0);
  CHECK(f.up.md.nearestRecord == 4);
  CHECK(f.up.md.scaleMovement == 0);
  // The player holds an object: class -1, no approach, the step factor stays.
  f.player.objectRecord = 2;
  f.up.md.scaleMovement = 7;
  f.run(Md::AdjStp);
  CHECK(f.host.moves.size() == 2);
  CHECK(f.up.md.putHeightClass == -1);
  CHECK(f.up.md.scaleMovement == 7);
  // Shooting: nothing, not even the kept object.
  f.player.objectRecord = -1;
  f.player.state = PersoState::Shooting;
  f.host.nearestIndex = 9;
  f.run(Md::AdjStp);
  CHECK(f.up.md.nearestObjectId == 6);
  CHECK(f.host.unsupported().empty());
}

TEST_CASE("MD messages: MDACTION falls through to TryStartPersoMove when nothing is nearby") {
  MdFixture f;
  f.player.state = PersoState::Active;
  f.host.nearbyHandles = true;
  f.run(Md::Action);
  CHECK(f.host.scenarioQueries == 0);  // a proximity branch took the action
  f.host.nearbyHandles = false;
  f.run(Md::Action);
  CHECK(f.host.scenarioQueries == 1);
  CHECK(f.clip().id == 0x2d * 16 + 1);
  CHECK(f.host.zones == std::vector<int>{0x1a});
  // Swimming queries the scenario and starts nothing else.
  f.player.state = PersoState::Swimming;
  f.host.zones.clear();
  f.run(Md::Action);
  CHECK(f.host.scenarioQueries == 2);
  CHECK(f.host.zones.empty());
}

TEST_CASE("MD messages: interaction and slider state guards are ported, the rest goes through the host") {
  MdFixture f;
  // MDACTION: no effect in ScriptControlled / KnockedDown; falling climbs; swimming queries the scenario;
  // the rest looks for a nearby object.
  for (PersoState s : {PersoState::ScriptControlled, PersoState::KnockedDown}) {
    f.player.state = s;
    f.run(Md::Action);
  }
  CHECK(f.host.unsupported().empty());
  f.player.state = PersoState::Falling;
  f.run(Md::Action);
  CHECK(f.host.unsupported().count("TryClimbLedge") == 1);
  f.player.state = PersoState::Swimming;
  f.run(Md::Action);
  CHECK(f.host.scenarioQueries == 1);
  f.up.md.scaleMovement = 7;
  f.player.state = PersoState::Active;
  f.run(Md::Action);
  CHECK(f.up.md.scaleMovement == 0);
  CHECK(f.host.nearbyQueries == 1);
  CHECK(f.host.scenarioQueries == 2);  // nothing nearby: `TryStartPersoMove` queries the scenario

  // MDSLIDIN: refused outside GotoMovement (error message); accepted, it goes to CameraFollow. MDSLIDOU: PathMove -> Active.
  f.player.state = PersoState::Active;
  f.run(Md::SlidIn);
  CHECK(f.player.state == PersoState::Active);
  REQUIRE(f.host.errors().size() == 1);
  f.player.state = PersoState::GotoMovement;
  f.run(Md::SlidIn);  // the base host refuses entry (no slider instance)
  CHECK(f.host.unsupported().count("EnterSliderInterfaceMode") == 1);
  CHECK(f.player.state == PersoState::GotoMovement);
  f.player.state = PersoState::Active;
  f.run(Md::SlidOu);
  CHECK(f.host.errors().size() == 2);
  f.player.state = PersoState::PathMove;
  f.run(Md::SlidOu);
  CHECK(f.player.state == PersoState::Active);
  CHECK(f.host.unsupported().count("ExitSliderInterfaceMode") == 1);
}

// --- Oracle: for each `md` event (kind 19) in the traces, the handler applied to the state before gives the state after ---

#include <cstdlib>
#include <filesystem>
#include <set>

#include "trace_replay.h"

namespace {

// Messages whose effect on control bits and player state is fully ported here. Excluded: those acting through a system the base host
// does nothing for (Sneak or slider screen, nearby object search, climbing, inventory, scenario objects).
bool ownedByHandlers(Md id) {
  switch (id) {
    case Md::Sneak0:
    case Md::Action:
    case Md::GetObj:
    case Md::PutSnk:
    case Md::SlidIn:
    case Md::AdjStp:
    case Md::Gun:
      return false;
    default:
      return true;
  }
}

}  // namespace

TEST_CASE("Oracle: MD handlers give the state observed after the handler in every trace") {
  const char* tracesDir = std::getenv("OMIKRON_ORACLE_TRACES");
  if (!tracesDir) {
    MESSAGE("OMIKRON_ORACLE_TRACES not set: md events skipped");
    return;
  }
  MdFixture f;
  std::map<int, size_t> compared, mismatched;
  std::vector<std::string> samples;
  size_t files = 0, guessedMoveState = 0, sampledMoveState = 0;
  for (const auto& e : std::filesystem::recursive_directory_iterator(tracesDir)) {
    if (!e.is_regular_file() || e.path().extension() != ".bin" || e.path().filename().string().rfind("oracle_trace_", 0) != 0) continue;
    // Two hidden states guard `MDAV`/`MDAR`/`MDDG`/`MDDD`/`MDJP` without being in the `md` record: the controlled
    // character's +0x518 byte (set to 2 in the air by `ApplyCharacterGravity`, e.g. jumping while shooting) and the
    // jump timer 0x006579f8. The byte comes from the `Perso` sim region (pointer 0x930724): the value at the end of
    // frame N (the sim record follows frame N's `md` in the file) is what the handlers see.
    std::map<uint32_t, int> moveStateAt;
    {
      std::string header;
      int region = -2, current = -1;
      replay::forEachRecord(e.path().string(), &header, [&](const replay::Rec& r) {
        if (region == -2) region = replay::findRegion(header, "Perso");
        if (region < 0) return;
        if (r.kind == 27 && static_cast<int>(r.w[0]) == region && r.w[1] == 0x510) current = static_cast<int>(r.w[4] & 0xff);
        if (current >= 0) moveStateAt[r.frame] = current;
      });
    }
    // The timer: 1.0 at jump start, decreased by dt in `UpdatePlayerController` on every frame whose input bits lack 0x10.
    f.up.controller.jumping = 0.0f;
    uint32_t knownFlags = 0;
    float dt = 1.0f;
    bool any = false;
    replay::forEachRecord(e.path().string(), nullptr, [&](const replay::Rec& r) {
      if (r.kind == 1) {
        if ((knownFlags & PlayerController::kJump) == 0) f.up.controller.jumping = std::max(0.0f, f.up.controller.jumping - dt);
        dt = std::bit_cast<float>(r.w[0]);
        return;
      }
      if (r.kind != 19 || r.w[0] >= static_cast<uint32_t>(kMdCount)) return;
      knownFlags = r.w[2];
      const Md id = static_cast<Md>(r.w[0]);
      if (!ownedByHandlers(id)) return;
      any = true;
      f.up.controller.flags = r.w[1];
      f.player.state = static_cast<PersoState>(r.w[3]);
      const auto ms = moveStateAt.find(r.frame);
      f.player.moveState = 0;
      if (ms != moveStateAt.end()) {
        f.player.moveState = static_cast<uint8_t>(ms->second);
        if (ms->second != 0) ++sampledMoveState;
      } else {
        // Trace without the region: a visible refusal (bit absent before and after, no 0x800 lock) can only come
        // from byte +0x518, set here unchecked.
        uint32_t bit = 0;
        if (id == Md::Av || id == Md::Ar) bit = PlayerController::kMove;
        if (id == Md::Dg || id == Md::Dd) bit = PlayerController::kStrafe;
        if (bit != 0 && (r.w[1] & (bit | PlayerController::kLock)) == 0 && r.w[2] == r.w[1]) {
          f.player.moveState = 2;
          ++guessedMoveState;
        }
      }
      f.player.flags = 0;
      f.host.cameraModeValue = 0;
      f.run(id);
      ++compared[static_cast<int>(id)];
      if (f.up.controller.flags != r.w[2] || static_cast<uint32_t>(f.player.state) != r.w[4]) {
        if (++mismatched[static_cast<int>(id)] == 1 && samples.size() < 12) {
          char buf[200];
          std::snprintf(buf, sizeof buf, "%s: flags %#x -> expected %#x got %#x, state %u -> expected %u got %d", mdMessageTable()[r.w[0]].name, r.w[1], r.w[2],
                        f.up.controller.flags, r.w[3], r.w[4], static_cast<int>(f.player.state));
          samples.push_back(buf);
        }
      }
    });
    if (any) ++files;
  }
  if (files == 0) {
    MESSAGE("no trace with md events: skipped");
    return;
  }
  size_t total = 0, bad = 0;
  for (const auto& [id, n] : compared) total += n;
  for (const auto& [id, n] : mismatched) bad += n;
  std::string kinds;
  for (const auto& [id, n] : compared) kinds += std::string(" ") + mdMessageTable()[static_cast<size_t>(id)].name + "×" + std::to_string(n);
  MESSAGE(total << " md events from " << files << " traces compared (" << bad << " mismatches):" << kinds);
  MESSAGE("nonzero +0x518 byte read from the Perso sim region: " << sampledMoveState << " times; set from the observed refusal (traces without the region): "
          << guessedMoveState << " times");
  for (const std::string& s : samples) MESSAGE("  mismatch: " << s);
  CHECK(bad == 0);
  CHECK(total > 10000);
  // Every message that changes control bits or state is exercised.
  for (Md id : {Md::Av, Md::Ar, Md::Dg, Md::Dd, Md::Shoot0, Md::DiveEnd, Md::Sw2Sd, Md::SlidOu, Md::Rot000, Md::DiveBeg}) CHECK(compared[static_cast<int>(id)] > 0);
}
