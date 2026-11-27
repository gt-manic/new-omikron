#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "game/game_loop.h"
#include "game/perso_moves.h"
#include "perso_fixture.h"

using namespace omikron;
using namespace omikron::game;
using namespace persotest;

namespace {

// Character host: records the order of the frame steps and the scenario events requested.
struct LoopCharacters : GameCharacterHost {
  std::vector<std::string>* order = nullptr;
  std::vector<int> zones;
  int grids = 0;
  void resetGridCellFlags() override {  // first step of `UpdateAllCharacters`
    ++grids;
    if (order) order->push_back("characters");
  }
  void addZoneToScene(int z) override {
    zones.push_back(z);
    GameCharacterHost::addZoneToScene(z);
  }
};

struct LoopHost : GameLoop::Host {
  std::vector<std::string>* order = nullptr;
  bool demo = false, follow = false;
  std::vector<Perso*> fired;
  bool demoMode() override { return demo; }
  bool cameraFollowEnabled() override { return follow; }
  void updateCameraSystem() override { order->push_back("camera"); }
  void updateProjectiles() override { order->push_back("projectiles"); }
  void updatePersoList() override { order->push_back("persoList"); }
  void addFireProjectile(Perso* p) override {
    fired.push_back(p);
    order->push_back("fire");
  }
  void updateObjectTimers() override { order->push_back("timers"); }
  void updateCameraAudioSwitch() override { order->push_back("cameraAudio"); }
  void endOfFrame() override { order->push_back("end"); }
};

struct LoopFixture {
  PersoWorld w;
  std::vector<std::string> order;
  LoopCharacters chars;
  LoopHost host;
  CharacterUpdater up{w.persos, chars};
  ScenarioZones zones;
  Perso& player = w.spawn(3, {10, 0, 20}, 0);
  GameLoop loop;

  LoopFixture() : loop(GameParts{w.world, w.vm, w.scenes, w.graph, w.persos, w.transition, zones, up, chars}, &host) {
    w.persos.activeSceneIndex = 3;
    REQUIRE(up.startControl(3, w.ctl));
    up.controller.controlled = &player;
    chars.order = &order;
    host.order = &order;
    player.state = PersoState::Active;
  }
};

}  // namespace

TEST_CASE("Game loop: steps run in RenderGameFrame order") {
  LoopFixture f;
  f.loop.scenario().mode = 0;  // `UpdateScenarMode(1)` turns mode 0 into 1: proof the scenario engine ran
  f.loop.frame(1.0f);
  CHECK(f.loop.scenario().mode == 1);
  CHECK(f.order == std::vector<std::string>{"projectiles", "persoList", "characters", "timers", "cameraAudio", "end"});
  CHECK(f.up.globals.dt == 1.0f);
  CHECK(f.loop.frames() == 1);
  CHECK(f.loop.errors().empty());

  // The pending shot fires after the characters, once.
  f.order.clear();
  f.loop.pendingFireProjectile() = true;
  f.loop.frame(0.5f);
  CHECK(f.order == std::vector<std::string>{"projectiles", "persoList", "characters", "fire", "timers", "cameraAudio", "end"});
  CHECK(f.host.fired == std::vector<Perso*>{&f.player});
  CHECK_FALSE(f.loop.pendingFireProjectile());
  CHECK(f.up.globals.dt == 0.5f);
}

TEST_CASE("Game loop: demo mode skips the scenario engine, camera follow (slider) replaces the characters") {
  LoopFixture f;
  f.loop.scenario().mode = 0;
  f.host.demo = true;
  f.loop.frame(1.0f);
  CHECK(f.loop.scenario().mode == 0);  // `RunScenarMode(1)` is not called
  CHECK(f.chars.demo);
  CHECK(f.order.size() == 6);          // the characters still run

  // Camera follow: `UpdateCameraSystem` replaces `UpdateAllCharacters`, unless no time passes.
  f.host.demo = false;
  f.host.follow = true;
  f.order.clear();
  f.loop.frame(1.0f);
  CHECK(f.order == std::vector<std::string>{"projectiles", "persoList", "camera", "timers", "cameraAudio", "end"});
  f.order.clear();
  f.loop.frame(0.0f);
  CHECK(f.order == std::vector<std::string>{"projectiles", "persoList", "timers", "cameraAudio", "end"});
}

TEST_CASE("Game loop: player action request") {
  LoopFixture f;
  CharacterGlobals& g = f.up.globals;
  // No request: nothing.
  REQUIRE(g.persoActionRequest == 0);
  f.loop.frame(1.0f);
  CHECK(g.persoActionRequest == 0);
  CHECK(g.persoBankMovePending);

  // Request -1 without a script move: `TriggerPersoBankMoveCommand` is two-step (the first call clears the pending move,
  // the second sets the request to 0).
  g.persoActionRequest = -1;
  f.loop.frame(1.0f);
  CHECK_FALSE(g.persoBankMovePending);
  CHECK(g.persoActionRequest == -1);
  f.loop.frame(1.0f);
  CHECK(g.persoBankMovePending);
  CHECK(g.persoActionRequest == 0);

  // With a script move pending (`StartPersoAnimationTrack`: request = table played, slot = waiting context): nothing while
  // the player plays the requested table; once it leaves it, the context resumes (`TransitionScene`) and the request drops.
  const int table = f.player.control->clip().table + 1;
  g.persoActionRequest = table;
  g.i2dBitmapSlot = 7;
  f.loop.frame(1.0f);
  CHECK(g.i2dBitmapSlot == 7);
  CHECK(g.persoActionRequest == table);
  f.player.control->startTable(f.player.control->clip().table + 1);
  f.loop.frame(1.0f);
  CHECK(g.i2dBitmapSlot == -1);
  CHECK(g.persoActionRequest == 0);
  CHECK(f.loop.errors().empty());
}

TEST_CASE("Game loop: character requests reach the scenario engine") {
  LoopFixture f;
  ScenarioEngine& engine = f.loop.scenario();

  // `CheckScenarioActive(4)`: true only while zone blocks are active; the action is then left pending for the engine.
  CHECK_FALSE(f.chars.scenarioActive4());
  CHECK_FALSE(engine.actionPending);
  f.zones.blocks.activeCount = 1;
  CHECK(f.chars.scenarioActive4());
  CHECK(engine.actionPending);

  // `TryStartPersoMove` stops there (the zone script answers next frame); with no active zone, table 0x2D starts with
  // event 0x1A.
  const auto before = f.player.control->clip();
  engine.actionPending = false;
  CHECK_FALSE(tryStartPersoMove(f.w.persos, f.chars, f.up.globals, f.player));
  CHECK(f.chars.zones.empty());
  CHECK(f.player.control->clip() == before);
  f.zones.blocks.activeCount = 0;
  engine.actionPending = false;
  CHECK(tryStartPersoMove(f.w.persos, f.chars, f.up.globals, f.player));
  CHECK(f.chars.zones == std::vector<int>{0x1a});
  CHECK(f.w.ctl->move(f.player.control->clip()).id == 0x2d * 16 + 1);
  CHECK(f.chars.wiringErrors().empty());

  // In demo mode `ExecuteScenarCommand` does nothing: the scenario engine answers no.
  f.zones.blocks.activeCount = 1;
  f.host.demo = true;
  f.loop.frame(1.0f);
  CHECK_FALSE(f.chars.scenarioActive4());
}

TEST_CASE("Game loop: observers are unhooked with the loop") {
  PersoWorld w;
  LoopCharacters chars;
  CharacterUpdater up(w.persos, chars);
  ScenarioZones zones;
  {
    GameLoop loop(GameParts{w.world, w.vm, w.scenes, w.graph, w.persos, w.transition, zones, up, chars});
    CHECK(w.graph.transitionScene != nullptr);
    CHECK(w.persos.polygons == &zones.grid());
    CHECK(chars.scenarioActive4() == false);
  }
  CHECK(w.graph.transitionScene == nullptr);
  CHECK(w.graph.onZonesChanged == nullptr);
  CHECK_FALSE(chars.scenarioActive4());  // no engine left: no
}

namespace {
// A tag context waiting on an I2D screen: the script only stops.
vm::TagContext* waitingContext(LoopFixture& f) {
  static const std::vector<uint8_t> code = {0x03, 0x00, 0x00, 0x00};
  return f.w.vm.createContext(0, code, 0);
}
}  // namespace

TEST_CASE("I2D screen: the player is paused, resuming writes the pending variable") {
  LoopFixture f;
  CharacterGlobals& g = f.up.globals;
  vm::TagContext* ctx = waitingContext(f);
  REQUIRE(ctx != nullptr);
  REQUIRE(f.w.world.scenario().getScenarioVariable(3).ok());
  const int32_t before = f.w.world.scenario().getScenarioVariable(3).value();

  // `ShowTagI2DBitmap(screen 0x11, list -1, variable 3)`: the screen keeps the variable and the context slot, the player is
  // paused (previous state kept).
  vm::TagWorldCall call{0x46, *ctx, f.w.vm, {0x11, -1, 3}, 3};
  REQUIRE(f.w.world.world(call).ok());
  CHECK(f.loop.scenario().pendingScenarioVariable == 3);
  CHECK(g.i2dBitmapSlot == ctx->poolSlot);
  CHECK(g.scriptStateValue == -1);
  CHECK(f.player.state == PersoState::ScriptPause);
  CHECK(f.player.prevState == PersoState::Active);
  CHECK(g.gamePauseState == 2);
  CHECK_FALSE(g.gameActive);

  // Paused, the player reads no input: ScriptPause goes through `UpdateScriptStateMachine` (which scans zones) and changes
  // nothing.
  f.loop.frame(1.0f);
  CHECK(f.player.state == PersoState::ScriptPause);
  CHECK(g.gamePauseState == 2);

  // Closing the screen (`ResumePausedGameplayInput` -> `ResumeGame`): the player resumes, the variable gets the screen's
  // value and the context restarts.
  ctx->state = vm::kTagStateBitmap;
  g.scriptStateValue = 5;
  f.loop.resumeGame();
  CHECK(f.player.state == PersoState::Active);
  CHECK(g.gamePauseState == 0);
  CHECK(g.gameActive);
  CHECK(g.i2dBitmapSlot == -1);
  CHECK(f.loop.scenario().pendingScenarioVariable == -1);
  CHECK(f.w.world.scenario().getScenarioVariable(3).value() == 5);
  CHECK(f.w.world.scenario().getScenarioVariable(3).value() != before);
  CHECK(ctx->state == vm::kTagStateRunning);
}

TEST_CASE("I2D screen: pause and shoot screens do not pause the player, PathMove is restored") {
  LoopFixture f;
  vm::TagContext* ctx = waitingContext(f);
  REQUIRE(ctx != nullptr);
  for (int screen : {0x1F, 0x21, 0x22}) {
    vm::TagWorldCall call{0x46, *ctx, f.w.vm, {screen, -1, 3}, 3};
    REQUIRE(f.w.world.world(call).ok());
    CHECK(f.player.state == PersoState::Active);
    CHECK(f.up.globals.gamePauseState == 0);
  }
  // A player that was following a path returns to it after the pause.
  f.player.state = PersoState::PathMove;
  vm::TagWorldCall call{0x46, *ctx, f.w.vm, {0x11, -1, 3}, 3};
  REQUIRE(f.w.world.world(call).ok());
  CHECK(f.player.prevState == PersoState::PathMove);
  f.loop.resumeGame();
  CHECK(f.player.state == PersoState::PathMove);
}

TEST_CASE("Slider: screen 7 hides the player model (subtree bit 0x40), restoring rendering clears it") {
  LoopFixture f;
  SceneNodeTree& nodes = f.w.graph.entryNodes(f.player.homeEntry);
  REQUIRE(f.player.root >= 0);
  const auto all = [&](bool set) {
    bool ok = true;
    int count = 0;
    nodes.walkSubtree(f.player.root, [&](int n) {
      ++count;
      ok = ok && (((nodes.node(n).flags & 0x40u) != 0) == set);
    });
    return ok && count == 2;
  };
  REQUIRE(all(false));
  // `EnterSliderInterfaceMode`: `SuppressObjectRendering(Perso+0x08, 8)` then screen 7 (player paused).
  f.chars.openSliderScreen(f.player);
  CHECK(all(true));
  CHECK(f.player.state == PersoState::ScriptPause);
  // `SeatPlayerInSlider` / `CallSliderToPosition`: `RestoreObjectRendering(Perso+0x08, 8)`.
  f.w.persos.setModelRenderSuppressed(3, false);
  CHECK(all(false));
}
