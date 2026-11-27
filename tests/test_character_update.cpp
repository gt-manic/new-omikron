#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>

#include "game/animation_math.h"
#include "game/character_update.h"
#include "perso_fixture.h"

using namespace omikron;
using namespace omikron::game;
using namespace persotest;

namespace {

// Host that records what `UpdateAllCharacters` asks of it.
struct TrackingHost : CharacterHost {
  std::map<std::string, std::vector<int>> calls;  // call -> character indices
  PersoSystem* persos = nullptr;
  uint32_t inputs = 0;
  int mouseX = 0, mouseY = 0;
  int cameraModeValue = 0;
  std::vector<CameraModeRequest> cameraRequests;
  std::vector<std::pair<int, uint32_t>> menus;
  std::vector<std::pair<bool, bool>> cameraFlags;
  float delta[3] = {0, 0, 0};
  bool slider = false;
  std::vector<std::pair<bool, float>> sliderFrames;  // `animateSliderCamera`: (seated, time)

  int indexOf(const Perso& p) const { return persos->indexOf(p); }
  void record(const char* what, const Perso& p) { calls[what].push_back(indexOf(p)); }

  uint32_t pollInputDevices() override { return inputs; }
  void mouseDeltas(int& dx, int& dy) override {
    dx = mouseX;
    dy = mouseY;
  }
  int cameraMode() override { return cameraModeValue; }
  void setCameraMode(const CameraModeRequest& r) override {
    cameraRequests.push_back(r);
    cameraModeValue = r.mode;
  }
  void setCameraFlag(uint32_t flag, bool v) override { cameraFlags.push_back({flag == 0x80, v}); }
  void resetGridCellFlags() override { ++calls["grid"][0]; }
  void duelAI(Perso& p) override { record("duel", p); }
  void playerCharacter(Perso& p) override { record("player", p); }
  void scriptState(Perso& p) override { record("script", p); }
  void sceneReinit(Perso& p) override { record("reinit", p); }
  void scriptStateMachine(Perso& p) override { record("pause", p); }
  void cutscene(Perso& p) override { record("cutscene", p); }
  void updateChildVoices(Perso& p) override { record("voices", p); }
  void resolveCollisions(Perso& p, float d[3]) override {
    record("collide", p);
    for (int a = 0; a < 3; ++a) d[a] = delta[a];
  }
  void applyCharacterPhysics(Perso& p) override { record("physics", p); }
  void scanScenarioZones(Perso& p) override { record("scan", p); }
  void updateTextMenu(int state, uint32_t keys) override { menus.push_back({state, keys}); }
  void renderCharacter(Perso& p) override { record("render", p); }
  void afterCharacters(Perso& p) override { record("after", p); }
  bool sliderCameraExists() override { return slider; }
  void animateSliderCamera(bool seated, float time) override { sliderFrames.push_back({seated, time}); }
};

struct UpdateFixture {
  PersoWorld w;
  TrackingHost host;
  CharacterUpdater up{w.persos, host};
  UpdateFixture() {
    host.persos = &w.persos;
    host.calls["grid"] = {0};
  }
};

}  // namespace

TEST_CASE("Character update: each state picks its update, inactive slots are skipped") {
  UpdateFixture f;
  const struct {
    PersoState state;
    const char* call;
  } cases[] = {{PersoState::DuelAI, "duel"},       {PersoState::Shooting, "player"},    {PersoState::CombatComplete, "player"}, {PersoState::ScriptControlled, "script"},
               {PersoState::SceneReinit, "reinit"}, {PersoState::ScriptPause, "pause"}, {PersoState::Cutscene, "cutscene"},      {PersoState::DeathHandled, "pause"}};
  int slot = 10;
  for (const auto& c : cases) {
    Perso& p = f.w.spawn(slot++);
    p.state = c.state;
  }
  Perso& idle = f.w.spawn(30);
  idle.state = PersoState::Idle;
  Perso& detached = f.w.spawn(31);  // loaded outside the scene: only SceneReinit counts
  f.w.persos.detachFromScene(31);
  detached.state = PersoState::SceneReinit;
  Perso& detachedActive = f.w.spawn(32);
  f.w.persos.detachFromScene(32);
  detachedActive.state = PersoState::Active;
  f.up.update();
  slot = 10;
  for (const auto& c : cases) {
    INFO("state " << static_cast<int>(c.state));
    const auto& v = f.host.calls[c.call];
    CHECK(std::count(v.begin(), v.end(), slot) >= 1);
    ++slot;
  }
  CHECK(f.host.calls["reinit"].size() == 2);  // slot 14 (attached SceneReinit) and 31 (SceneReinit loaded outside the scene)
  CHECK(f.host.calls["pause"].size() == 2);   // ScriptPause and DeathHandled
  CHECK(f.host.calls["grid"][0] == 1);
  // Limb timers count down only for characters attached to the scene.
  CHECK(f.w.persos.at(10).fireCooldowns[0] == -1.0f);
  CHECK(f.w.persos.at(30).fireCooldowns[3] == -1.0f);
  CHECK(detached.fireCooldowns[0] == 0.0f);
  CHECK(detachedActive.fireCooldowns[0] == 0.0f);
  f.up.globals.dt = 0.5f;
  f.up.update();
  CHECK(f.w.persos.at(10).fireCooldowns[0] == -1.5f);
  // No player: no voices and no end of loop.
  CHECK(f.host.calls.count("voices") == 0);
  CHECK(f.host.calls.count("after") == 0);
}

TEST_CASE("Character update: player voices, end of loop by state, world matrix rebuilt") {
  UpdateFixture f;
  Perso& player = f.w.spawn(3);
  Perso& npc = f.w.spawn(4);
  f.w.persos.activeSceneIndex = 3;
  player.state = PersoState::Swimming;
  npc.state = PersoState::DuelAI;
  player.rotX = 10, player.yaw = 90, player.rotZ = 5;
  f.up.update();
  CHECK(player.worldMatrix == orientationMatrix(10, 90, 5));
  CHECK(npc.worldMatrix == orientationMatrix(0, 0, 0));
  // Voices: the player (outside script, death, pause... states) but not the NPC.
  REQUIRE(f.host.calls["voices"].size() == 1);
  CHECK(f.host.calls["voices"][0] == 3);
  CHECK(f.host.calls["after"] == std::vector<int>{3});
  f.host.calls.clear();
  f.host.calls["grid"] = {0};
  for (PersoState s : {PersoState::ScriptControlled, PersoState::Dead, PersoState::SceneReinit, PersoState::ScriptPause, PersoState::Cutscene, PersoState::DeathHandled}) {
    player.state = s;
    f.up.update();
  }
  CHECK(f.host.calls.count("voices") == 0);
  // The active duel character also gets voices.
  f.up.activeDuelPerso = 4;
  npc.state = PersoState::Active;
  player.state = PersoState::Idle;
  f.up.update();
  CHECK(f.host.calls["voices"] == std::vector<int>{3, 4});
}

TEST_CASE("Character update: FollowCharacterPath runs the driver, collision offsets, physics, and skips excluded states") {
  UpdateFixture f;
  Perso& p = f.w.spawn(2, {100, 0, 200}, 0);
  f.w.persos.activeSceneIndex = 2;
  REQUIRE(f.up.startControl(2, f.w.ctl));
  p.state = PersoState::Active;
  f.host.delta[0] = 1, f.host.delta[1] = 2, f.host.delta[2] = 3;
  SceneNodeTree& tree = f.w.graph.entryNodes(0);
  const formats::Vec3 node0 = tree.position(p.root);
  f.up.update();
  CHECK(p.position == formats::Vec3{101, 2, 203});  // standing does not move: only the collision offset
  CHECK(tree.position(p.root) == formats::Vec3{node0[0] + 1, node0[1] + 2, node0[2] + 3});
  CHECK(f.host.calls["collide"].size() == 1);
  CHECK(f.host.calls["physics"].size() == 1);
  CHECK(f.host.calls["scan"].size() == 1);
  // A dead character: its position does not move; physics still runs.
  f.host.calls.clear();
  f.host.calls["grid"] = {0};
  p.state = PersoState::Dead;
  const auto pos = p.position;
  f.up.update();
  CHECK(p.position == pos);
  CHECK(f.host.calls["collide"].empty());  // Dead goes through CheckCharacterControl, not FollowCharacterPath
  CHECK(f.host.calls["scan"].size() == 1);
  // PathMove: the driver runs (ValidateGotoNextMovement), without collisions or physics.
  f.host.calls.clear();
  f.host.calls["grid"] = {0};
  p.state = PersoState::PathMove;
  f.up.update();
  CHECK(f.host.calls["collide"].empty());
  CHECK(f.host.calls["physics"].empty());
  // CameraFollow is not in the original `switch`; a previous CameraFollow state also excludes collisions.
  p.state = PersoState::Active;
  p.prevState = PersoState::CameraFollow;
  f.up.update();
  CHECK(f.host.calls["collide"].empty());
  // Knocked down, climbing, falling, swimming go through FollowCharacterPath.
  p.prevState = PersoState::Idle;
  for (PersoState s : {PersoState::KnockedDown, PersoState::Climbing, PersoState::Falling, PersoState::Swimming}) {
    f.host.calls["collide"].clear();
    p.state = s;
    f.up.update();
    CHECK(f.host.calls["collide"].size() == 1);
  }
}

TEST_CASE("Character update: the driver moves the character and runs MD messages in the same frame") {
  UpdateFixture f;
  Perso& p = f.w.spawn(2, {0, 0, 0}, 0);
  f.w.persos.activeSceneIndex = 2;
  REQUIRE(f.up.startControl(2, f.w.ctl));
  p.state = PersoState::Active;
  // Nothing moves without input.
  f.up.update();
  CHECK(p.position == formats::Vec3{0, 0, 0});
  // Input 2 (bit 2) starts "Walk": MDWALK message, 3 per frame along -Z (heading 0).
  f.host.inputs = 0x04;
  f.up.update();
  CHECK(p.control->clip().index == 1);
  CHECK(f.up.mdQueue.pending().empty());  // the queue is emptied at the end of the pass
  CHECK(f.up.md.walkTimer == 0);          // MDWALK stored the repeat count (zero on the first round)
  for (int i = 0; i < 4; ++i) f.up.update();
  CHECK(p.position[2] == doctest::Approx(-15.0f).epsilon(0.05));
  CHECK(std::fabs(p.position[0]) < 1e-3f);
  // Turning the character 90 degrees: the world matrix is rebuilt only at the end of the frame, so the next frame's root
  // motion still uses the old heading, then the new one.
  const float z = p.position[2];
  p.yaw = 90.0f;
  f.up.update();
  CHECK(p.position[2] == doctest::Approx(z - 3.0f));
  CHECK(std::fabs(p.position[0]) < 1e-3f);
  f.up.update();
  CHECK(p.position[0] == doctest::Approx(3.0f));  // heading 90: forward (0, 0, -1) becomes (1, 0, 0)
  CHECK(p.position[2] == doctest::Approx(z - 3.0f));

  // Only the player runs its messages: the NPC starts "Walk" (and its MDWALK message) and nothing is queued.
  Perso& npc = f.w.spawn(4);
  REQUIRE(f.up.startControl(4, f.w.ctl));
  npc.state = PersoState::Active;
  p.state = PersoState::Idle;  // the player's driver does not run
  f.up.md.walkTimer = 99;
  f.up.update();
  CHECK(npc.control->clip().index == 1);
  CHECK(f.up.md.walkTimer == 99);
  CHECK(f.up.mdQueue.pending().empty());
}

TEST_CASE("Character update: a message started by a handler runs in the same pass") {
  UpdateFixture f;
  // The move of table 0xa6 emits MDROT000: MDSTOPW starts that table, then MDROT000 runs on the next loop round.
  auto ctl = std::make_shared<formats::CtlFile>(makeGraph());
  for (auto& t : ctl->tables) {
    if (t.id == 0xa6) {
      t.moves[0].flags |= cf::Message;
      t.moves[0].message = "MDROT000";
    }
  }
  f.w.ctl = ctl;
  Perso& p = f.w.spawn(2);
  f.w.persos.activeSceneIndex = 2;
  REQUIRE(f.up.startControl(2, f.w.ctl));
  p.state = PersoState::Active;
  f.up.md.runTimer = 40;
  f.up.md.walkTimer = 1;
  p.flags = 0;
  CHECK(f.up.mdQueue.queue(&p, &p, "MDSTOPW"));  // already queued (by the driver during the frame)
  f.up.update();
  CHECK((p.flags & 1) == 1);  // MDROT000, queued by the move MDSTOPW started, has run
  CHECK(p.control->clip().table == static_cast<int>(f.w.ctl->findTable(0xa6) - f.w.ctl->tables.data()));
  CHECK(f.up.mdQueue.pending().empty());
  // The next frame clears bit 0 before running messages (no message this time).
  f.up.update();
  CHECK((p.flags & 1) == 0);
}

TEST_CASE("Character update: bNeedsUpdate takes the heading from the root node and restarts the start table") {
  UpdateFixture f;
  Perso& p = f.w.spawn(2, {0, 0, 0}, 0);
  f.w.persos.activeSceneIndex = 2;
  REQUIRE(f.up.startControl(2, f.w.ctl));
  p.state = PersoState::Active;
  f.host.inputs = 0x04;
  f.up.update();
  REQUIRE(p.control->clip().index == 1);  // walk
  f.host.inputs = 0;
  // The animation leaves the root node at a 90-degree heading (node local matrix in the original, animation pose copied
  // into the nodes here) and the script requests the resync.
  SceneNodeTree& tree = f.w.graph.entryNodes(0);
  p.anim->pose().setLocalMatrix(static_cast<size_t>(p.root - tree.sceneBase(p.scene)), orientationMatrix(0, 90, 0));
  p.yaw = 0;
  p.needsUpdate = 1;
  f.up.update();
  CHECK(p.needsUpdate == 0);
  CHECK(p.yaw == doctest::Approx(90.0f).epsilon(1e-5));
  CHECK(p.control->clip().table == 0);  // start table
  CHECK(p.control->clip().index == 0);  // start move: "Stand"
  // A dead character goes through CheckCharacterControl: the flag is not handled (the table 400 branch of FollowCharacterPath
  // only applies to a character dying in the same frame).
  p.state = PersoState::Dead;
  p.needsUpdate = 2;
  f.up.update();
  CHECK(p.needsUpdate == 2);
}

TEST_CASE("Character update: a dead character's dialogue menu follows the menu state") {
  UpdateFixture f;
  Perso& p = f.w.spawn(2);
  f.w.persos.activeSceneIndex = 2;
  REQUIRE(f.up.startControl(2, f.w.ctl));
  p.state = PersoState::Dead;
  f.up.globals.polledInput = 0xFF;
  f.up.globals.dialogueInputOverride = 0x30;
  const struct {
    int menuState;
    int menu;
    uint32_t keys;
  } cases[] = {{0, 0, 0}, {1, 1, 0}, {2, 2, 0xC | 0x30}, {7, 2, 0xC | 0x30}, {8, 2, 0xC | 0x30}, {3, 3, 0}, {4, 4, 0x30}, {5, 5, 0x30}, {6, 6, 0}};
  for (const auto& c : cases) {
    f.host.menus.clear();
    f.up.globals.dialogueMenuState = c.menuState;
    f.up.update();
    INFO("menu state " << c.menuState);
    REQUIRE(f.host.menus.size() == 1);
    CHECK(f.host.menus[0].first == c.menu);
    CHECK(f.host.menus[0].second == c.keys);
  }
  f.host.menus.clear();
  f.up.globals.dialogueMenuState = 9;  // outside the table: no call
  f.up.update();
  CHECK(f.host.menus.empty());
  f.up.globals.dialogueMenuState = 2;
  f.up.globals.gameplaySuspended = true;
  f.up.update();
  CHECK(f.host.menus.empty());
  f.up.globals.gameplaySuspended = false;
  p.state = PersoState::Active;  // only dead characters drive the menu
  f.up.update();
  CHECK(f.host.menus.empty());
}

TEST_CASE("Character update: free head look from keys and mouse, with limits and player camera") {
  UpdateFixture f;
  Perso& p = f.w.spawn(2);
  f.w.persos.activeSceneIndex = 2;
  REQUIRE(f.up.startControl(2, f.w.ctl));
  p.state = PersoState::Active;
  p.headLook = 1;
  f.up.globals.polledInput = 0x08;  // bit 8: target X + 6 deg/s
  f.up.update();
  CHECK(p.target[0] == doctest::Approx(6.0f));
  CHECK(p.target[1] == 0.0f);
  CHECK(p.headLook == 0);  // reset every frame: MDHEAD00 sets it again
  CHECK(p.headMatrix == orientationMatrix(6, 0, 0));
  REQUIRE(f.host.cameraRequests.size() == 1);
  CHECK(f.host.cameraRequests[0].mode == 3);
  CHECK(f.host.cameraRequests[0].persoIndex == 2);
  CHECK(f.host.cameraRequests[0].transitionDuration == 0.0f);
  REQUIRE_FALSE(f.host.cameraFlags.empty());
  CHECK(f.host.cameraFlags.back() == std::pair{true, false});  // no mouse: motion false

  // Camera already in mode 3: no new request. Keys 4 (X -) and 1 (Y +), mouse at 10 / -5 with sensitivity 20 and speed 15.
  p.headLook = 1;
  f.up.globals.polledInput = 0x05;
  f.host.mouseX = 10, f.host.mouseY = -5;
  f.up.update();
  CHECK(f.host.cameraRequests.size() == 1);
  CHECK(f.host.cameraFlags.back() == std::pair{true, true});
  // X = 6 - 6 - (-5 x 15) x 0.01 = 0.75; Y = 0 + 6 - (10 x 20) x 0.01 = 4
  CHECK(p.target[0] == doctest::Approx(0.75f).epsilon(1e-5));
  CHECK(p.target[1] == doctest::Approx(4.0f).epsilon(1e-5));

  // Limits: X at +-40, Y at +-70; negative values are wrapped into [0, 360) (+360).
  p.headLook = 1;
  f.up.globals.polledInput = 0;
  f.host.mouseX = 0, f.host.mouseY = 100000;  // X - 15 x 100000 x 0.01: very negative -> -40
  f.up.update();
  CHECK(p.target[0] == doctest::Approx(320.0f));
  p.headLook = 1;
  f.host.mouseY = 0, f.host.mouseX = -100000;  // Y + 20 x 100000 x 0.01 -> +70
  f.up.update();
  CHECK(p.target[1] == doctest::Approx(70.0f));
  // An angle >= 180 is first wrapped into (-180, 180): 320 -> -40.
  p.headLook = 1;
  f.host.mouseX = 0;
  f.up.update();
  CHECK(p.target[0] == doctest::Approx(320.0f));

  // Without free look: the head returns toward zero (`SetCharacterHeadAim(., 0, 0)`, no look target) and, if the camera is in
  // mode 3, back to the "keep" mode. X: 320 -> -40, + (0 - (-40)) x 0.125 = -35 -> 325; Y: 70 + (0 - 70) x 0.125 = 61.25.
  f.host.cameraRequests.clear();
  f.host.cameraModeValue = 3;
  f.up.update();
  CHECK(p.target[0] == 325.0f);
  CHECK(p.target[1] == 61.25f);
  CHECK(p.headMatrix == orientationMatrix(325.0f, 61.25f, 0.0f));
  REQUIRE(f.host.cameraRequests.size() == 1);
  CHECK(f.host.cameraRequests[0].mode == 0x10);
  // A look target: the head is not returned toward zero; with no head node (the test model has none) and no target
  // character, nothing moves.
  p.lookAtTarget = 5;
  f.up.update();
  CHECK(p.target[0] == 325.0f);
  CHECK(p.target[1] == 61.25f);
}

TEST_CASE("Character update: ApplyPersoTranslation and AddObjectRotation stop during a duel or when time is frozen") {
  UpdateFixture f;
  Perso& p = f.w.spawn(2, {0, 0, 0}, 0);
  f.w.persos.activeSceneIndex = 2;
  // Move with a one-shot translation and a one-shot 30-degree rotation on entry.
  auto ctl = std::make_shared<formats::CtlFile>(makeGraph());
  formats::CtlMove& walk = ctl->tables[0].moves[1];
  walk.flags |= cf::TranslationOnce | cf::RotationOnce;
  walk.hasTranslation = true;
  walk.translation = {0, 0, {0, 0, -10}};
  walk.hasRotation = true;
  walk.rotation = {0, 0, {0, 30, 0}};
  f.w.ctl = ctl;
  REQUIRE(f.up.startControl(2, f.w.ctl));
  p.state = PersoState::Active;
  f.up.globals.duelCameraPhase = 1;
  f.host.inputs = 0x04;
  f.up.update();
  // The move is reached, but neither the entry rotation nor translation applies: the duel phase ignores them.
  CHECK(p.control->clip().index == 1);
  CHECK(p.yaw == 0.0f);
  CHECK(p.position[2] > -4.0f);  // only the first walk step
}

TEST_CASE("Character update: UpdateObjectAnimation slider instance follows the player animation in GotoMovement and PathMove") {
  UpdateFixture f;
  Perso& p = f.w.spawn(2, {0, 0, 0}, 0);
  f.w.persos.activeSceneIndex = 2;
  REQUIRE(f.up.startControl(2, f.w.ctl));
  // Without a slider, nothing.
  p.state = PersoState::GotoMovement;
  f.up.update();
  CHECK(f.host.sliderFrames.empty());
  // Boarding: the boarding bank, at the frame's clamped time (the previous time after advancing).
  f.host.slider = true;
  f.up.update();
  REQUIRE(f.host.sliderFrames.size() == 1);
  CHECK(!f.host.sliderFrames.back().first);
  CHECK(f.host.sliderFrames.back().second == p.anim->prevTime());
  CHECK(f.host.sliderFrames.back().second >= 1.0f);
  // CameraFollow: not in this branch of the original.
  p.state = PersoState::CameraFollow;
  f.up.update();
  CHECK(f.host.sliderFrames.size() == 1);
  // Seated: the seated slider bank.
  p.state = PersoState::PathMove;
  f.up.update();
  REQUIRE(f.host.sliderFrames.size() == 2);
  CHECK(f.host.sliderFrames.back().first);
  CHECK(f.host.sliderFrames.back().second == p.anim->prevTime());
}
