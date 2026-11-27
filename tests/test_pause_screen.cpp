#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

#include "core/game_files.h"
#include "game/elapsed_clock.h"
#include "game/game_session.h"
#include "game/i2d.h"
#include "game/pause_menu.h"
#include "game/shooter.h"
#include "render/model_pages.h"
#include "render/ui_raster.h"
#include "render/world_scene.h"

// Pause (I2D screen 0x1F): what opening and resuming do besides layout (layout is checked in `test_ui_layout.cpp`, "pause-*"):
// the frozen `GetElapsedTime` clock (golden from the `GetElapsedTime` / `StartTimer` / `StopTimer` machine code,
// `tools/gen_elapsed_clock_golden.py`), the call order of `InitializePauseMenuScreen` and `RestoreGameplayAfterPause`, the key
// binding family, and the frozen game on a real session (`OMIKRON_GAME_DIR`). Escape, suspension `dt` and the exit to the start
// menu are checked against the oracle in `test_game_start.cpp`.

using namespace omikron;
using namespace omikron::game;

namespace {

constexpr uint32_t kUp = 0x4, kDown = 0x8, kOk = 0x10;

// ---- Clock ----

struct ClockStep {
  std::string op;
  uint32_t now = 0, result = 0, start = 0;
  bool running = false;
};

std::vector<ClockStep> loadClockGolden() {
  std::vector<ClockStep> steps;
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/elapsed_clock_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::stringstream ss(line);
    ClockStep s;
    std::string a, b, c, d;
    std::getline(ss, s.op, '\t');
    std::getline(ss, a, '\t');
    std::getline(ss, b, '\t');
    std::getline(ss, c, '\t');
    std::getline(ss, d, '\t');
    s.now = static_cast<uint32_t>(std::stoull(a));
    s.result = static_cast<uint32_t>(std::stoull(b));
    s.start = static_cast<uint32_t>(std::stoull(c));
    s.running = std::stoi(d) != 0;
    steps.push_back(s);
  }
  return steps;
}

// ---- Pause alone, with a host that records each call ----

struct Recorder : PauseMenu::Host {
  std::vector<std::string> calls;
  int family = 3;  // `g_dwInputConfigIndex` before the pause: combat
  void resetPlayerControl() override { calls.push_back("ResetPersoControlSlot"); }
  void setPlayerControlHidden(bool argument) override { calls.push_back(argument ? "SetPersoControlHidden(1)" : "SetPersoControlHidden(0)"); }
  void enableCinematicScene() override { calls.push_back("EnableCinematicScene"); }
  int inputConfigIndex() override { return family; }
  void applyInputBindings(int f) override {
    calls.push_back("ApplyInputBindings(" + std::to_string(f) + ")");
    family = f;
  }
  void startTimer() override { calls.push_back("StartTimer"); }
  void stopTimer() override { calls.push_back("StopTimer"); }
  void suspendAudio() override { calls.push_back("PauseAllVoices+StopStreamSound+StopMusicSound"); }
  void resumeAudio() override { calls.push_back("PlayMusicSound+PlayStreamSound+ResumeAllVoices"); }
  void sleep(uint32_t ms) override { calls.push_back("Sleep(" + std::to_string(ms) + ")"); }
  void resetInputRepeat() override { calls.push_back("ResetInputRepeat"); }
  void flushInputBuffers() override { calls.push_back("FlushInputBuffers"); }
};

struct Rig {
  CharacterGlobals globals;
  I2dScreens::Host screens;
  Recorder pause;
  I2dScreens ui{globals, screens, nullptr, &pause};
  uint32_t frameNumber = 0;
  void frame(uint32_t polled) {
    ++frameNumber;
    globals.polledInput = polled;
    ui.pollInput();
    ui.update(static_cast<uint32_t>(frameNumber * 1000 / 30));
  }
  void press(uint32_t key) {
    frame(key);
    frame(0);
  }
  uint32_t classFlags(uint32_t address) {
    ui::System& u = ui.ui();
    return u.cls(u.classAt(address)).f4c;
  }
};

}  // namespace

TEST_CASE("Pause clock: GetElapsedTime / StartTimer / StopTimer match the original machine code") {
  ElapsedClock clock;
  int n = 0;
  for (const ClockStep& s : loadClockGolden()) {
    ++n;
    if (s.op == "get") {
      CHECK_MESSAGE(clock.get(s.now) == s.result, "step " << n << ": read at " << s.now);
    } else if (s.op == "start") {
      clock.startTimer(s.now);
    } else {
      clock.stopTimer(s.now);
    }
    CHECK_MESSAGE(clock.start() == s.start, "step " << n << ": g_dwTimerStartTime");
    CHECK_MESSAGE(clock.frozen() == s.running, "step " << n << ": g_dwTimerRunning");
  }
  CHECK(n == 23);
}

TEST_CASE("Pause clock: resumes from the frozen value; a second pause loses the first one's duration (original trap)") {
  ElapsedClock clock;
  clock.startTimer(1000);
  CHECK(clock.get(1000) == 1000);
  CHECK(clock.get(5000) == 1000);  // frozen
  clock.stopTimer(5000);
  CHECK(clock.get(5000) == 1000);  // resumes without a jump
  CHECK(clock.get(5033) == 1033);
  clock.startTimer(6000);  // `StartTimer` overwrites the start: the clock jumps by the first pause duration (4000)
  CHECK(clock.get(6000) == 6000);
}

TEST_CASE("Pause 0x1F: call order of InitializePauseMenuScreen, then RestoreGameplayAfterPause") {
  Rig r;
  REQUIRE(r.ui.open(0x1F));
  // InitializePauseMenuScreen (0x4addb0): g_nGameplaySuspended, GetInputConfigIndex, ApplyInputBindings(0), StartTimer,
  // PauseAllVoices, StopStreamSound, StopMusicSound, then (if there is a player) ResetPersoControlSlot, SetPersoControlHidden(0).
  CHECK(r.pause.calls == std::vector<std::string>{"ApplyInputBindings(0)", "StartTimer", "PauseAllVoices+StopStreamSound+StopMusicSound", "ResetPersoControlSlot", "SetPersoControlHidden(0)"});
  CHECK(r.globals.gameplaySuspended);
  r.pause.calls.clear();
  r.press(kOk);  // "Resume"
  // RestoreGameplayAfterPause (0x4adeb0): g_nGameplaySuspended = 0, ApplyInputBindings(saved), PlayMusicSound, PlayStreamSound,
  // ResumeAllVoices, StopTimer, Sleep(500), ResetInputRepeat, FlushInputBuffers, SetPersoControlHidden(1).
  CHECK(r.pause.calls == std::vector<std::string>{"ApplyInputBindings(3)", "PlayMusicSound+PlayStreamSound+ResumeAllVoices", "StopTimer", "Sleep(500)", "ResetInputRepeat", "FlushInputBuffers",
                                                  "SetPersoControlHidden(1)"});
  CHECK_FALSE(r.globals.gameplaySuspended);
  CHECK(r.pause.family == 3);  // the family from before the pause is back
}

TEST_CASE("Pause 0x1F: \"Yes\" also restores the binding family, after the cinematic scene") {
  Rig r;
  r.pause.family = 1;  // swimming
  REQUIRE(r.ui.open(0x1F));
  r.pause.calls.clear();
  r.press(kDown);
  r.press(kOk);
  r.press(kUp);
  r.press(kOk);  // Yes
  REQUIRE(r.pause.calls.size() >= 2);
  CHECK(r.pause.calls[0] == "EnableCinematicScene");
  CHECK(r.pause.calls[1] == "ApplyInputBindings(1)");
  CHECK(r.pause.family == 1);
}

TEST_CASE("Pause 0x1F: alone, its two classes get 0x40000800; over another screen (Sneak), not") {
  {
    Rig r;
    REQUIRE(r.ui.open(0x1F));
    CHECK((r.classFlags(0x4E26C8) & 0x800) != 0);
    CHECK((r.classFlags(0x4E2730) & 0x800) != 0);
  }
  {
    Rig r;
    REQUIRE(r.ui.open(0x09));  // the Sneak: its instance and the options one (the pool counts two)
    REQUIRE(r.ui.open(0x1F));
    CHECK((r.classFlags(0x4E26C8) & 0x800) == 0);
    CHECK((r.classFlags(0x4E2730) & 0x800) == 0);
  }
}

// ---- On a real session ----

namespace {

struct Harness {
  GameFiles files;
  std::unique_ptr<GameSession> session;
  uint32_t ms = 0;
  explicit Harness(const char* dir) : files(dir) {}
  void step() {
    ms += 1000 / 30 + 1;
    session->world().elapsedMs = ms;
    session->frame(1.0f);
    session->buildUiFrame();
  }
  void press(uint32_t key) {
    session->characters().globals.polledInput = key;
    step();
    session->characters().globals.polledInput = 0;
    step();
  }
  bool start() {
    auto created = GameSession::create(files);
    if (!created.ok()) return false;
    session = std::move(created.value());
    session->enableUiDrawing(true);
    session->start();
    for (int i = 0; i < 40; ++i) step();
    if (!session->loadSlotFromStartMenu(1)) return false;
    // loading waits for the menu script to end
    for (int i = 0; i < 300 && (session->scenario().pendingScenarioId != -1 || session->persos().player() == nullptr); ++i) step();
    for (int i = 0; i < 20; ++i) step();
    return session->persos().player() != nullptr;
  }
  // What the simulation advances: the 100 characters, game time, the crowd, the camera.
  std::vector<uint8_t> signature() {
    std::vector<uint8_t> out;
    const auto add = [&](const void* p, size_t n) { out.insert(out.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); };
    for (int i = 0; i < PersoSystem::kCount; ++i) {
      const Perso& p = session->persos().at(i);
      add(&p.position, sizeof p.position);
      add(&p.yaw, sizeof p.yaw);
      const int state = static_cast<int>(p.state);
      add(&state, sizeof state);
    }
    const CharacterGlobals& g = session->characters().globals;
    add(&g.gameTimeMs, sizeof g.gameTimeMs);
    add(&g.gameClockAccum, sizeof g.gameClockAccum);
    for (const auto& slot : session->passers().slots()) {
      add(&slot.position, sizeof slot.position);
      add(&slot.visual, sizeof slot.visual);
    }
    const auto& cam = session->camera().current();
    add(&cam.field08, sizeof cam.field08);
    return out;
  }
};

}  // namespace

TEST_CASE("Pause 0x1F on a real session: Escape opens it, game and clock freeze, Resume restores everything") {
  const char* dir = std::getenv("OMIKRON_GAME_DIR");
  if (dir == nullptr) return;
  Harness h(dir);
  REQUIRE(h.start());
  GameSession& s = *h.session;
  for (int i = 0; i < 30; ++i) {  // the player walks a bit, so there is motion to freeze
    s.characters().globals.polledInput = 0x4;
    h.step();
  }
  s.characters().globals.polledInput = 0;
  s.characterHost().applyInputBindings(1);  // any family before the pause: it must come back

  // A message shown just before (expires after at least 2 s of `GetElapsedTime`).
  for (int32_t id = 0; id < 60 && !s.message().active(); ++id) {
    const int32_t args[] = {id};
    s.displayTagMessage(args);
  }
  const bool hadMessage = s.message().active();
  REQUIRE(hadMessage);  // otherwise message expiry is not exercised

  s.setEscapeKey(true);
  h.step();  // `MainLoop` opens the pause at the start of the iteration
  s.setEscapeKey(false);
  const uint32_t openedAt = h.ms;
  REQUIRE(s.characters().globals.gameplaySuspended);
  CHECK(s.i2d().slotPresent(0x1F));
  CHECK(s.characterHost().inputConfigIndex() == 0);  // the "adventure" family while in the menu
  h.step();                                          // dt = 0 from here on
  const std::vector<uint8_t> frozen = h.signature();
  const uint32_t frozenClock = s.world().elapsedTime();
  CHECK(frozenClock == openedAt);  // `StartTimer`: the clock returns the system time at opening
  CHECK(s.lastFrameDelta() == 0.0f);

  // Over ten seconds of pause with "forward" held: characters, crowd, game time and camera do not move; the clock stays frozen.
  for (int i = 0; i < 300; ++i) {
    s.characters().globals.polledInput = 0x4;
    h.step();
    CHECK(s.world().elapsedTime() == frozenClock);
  }
  CHECK(h.signature() == frozen);
  CHECK(h.ms - openedAt > 10000);

  // "Resume": the pause closes, the family and player control come back, the clock resumes from the frozen value (not elapsed time).
  s.characters().globals.polledInput = 0;
  h.step();
  ui::System& menu = s.i2d().ui();
  // held "forward" moved the menu focus: back to "Resume"
  for (int guard = 0; guard < 3 && menu.widget(menu.widgetAt(0x4E2530)).index != 1; ++guard) h.press(kUp);
  h.press(kOk);
  CHECK_FALSE(s.characters().globals.gameplaySuspended);
  CHECK_FALSE(s.i2d().slotPresent(0x1F));
  CHECK(s.characterHost().inputConfigIndex() == 1);
  CHECK_FALSE(s.world().clock.frozen());
  CHECK(s.world().elapsedTime() - frozenClock < 1000);  // a fraction of a second of play, not the ~10 s of pause
  CHECK(s.message().active());  // the message expiry (2 s) did not run during the ~10 s of pause

  // The game resumes: the player moves again.
  const auto before = s.persos().player()->position;
  for (int i = 0; i < 30; ++i) {
    s.characters().globals.polledInput = 0x4;
    h.step();
  }
  s.characters().globals.polledInput = 0;
  const auto after = s.persos().player()->position;
  CHECK((before[0] != after[0] || before[2] != after[2]));
}

TEST_CASE("Pause 0x1F on a real session: alone, the veil is the lightest (alpha 0x64), full screen, priority 12") {
  const char* dir = std::getenv("OMIKRON_GAME_DIR");
  if (dir == nullptr) return;
  Harness h(dir);
  REQUIRE(h.start());
  h.session->setEscapeKey(true);
  h.step();
  h.session->setEscapeKey(false);
  h.step();
  int veils = 0;
  for (const auto* command : h.session->uiList().ordered()) {
    const auto* quad = std::get_if<render::Ui2dQuad>(&command->payload);
    if (quad == nullptr || command->priority != 12) continue;
    ++veils;
    CHECK(quad->v[0].color == 0x64000000u);
    CHECK(quad->flags == render::kUi2dAlpha);
  }
  CHECK(veils == 1);
}

// On opening the pause the original draws the veil (two triangles, alpha 0x64), THEN the logo, THEN the three texts ("Quit game",
// "Resume game", "Pause", bottom to top): logo and texts are not under the veil. The veil leads priority 12 because the world layer
// (`QueueSceneChainLayers`) precedes the screens in the list.
TEST_CASE("Pause 0x1F on a real session: veil, then logo, then the three texts, in the original order") {
  const char* dir = std::getenv("OMIKRON_GAME_DIR");
  if (dir == nullptr) return;
  Harness h(dir);
  REQUIRE(h.start());
  h.session->setEscapeKey(true);
  h.step();
  h.session->setEscapeKey(false);
  h.step();
  std::vector<const render::Ui2dList::Command*> page;
  bool world = false;
  for (const auto* command : h.session->uiList().ordered()) {
    if (std::holds_alternative<render::Ui2dWorldLayer>(command->payload)) world = true;
    if (command->priority == 12) page.push_back(command);
  }
  CHECK(world);  // the game is active: the current area's layer is in the list
  REQUIRE(page.size() == 5);
  const auto* veil = std::get_if<render::Ui2dQuad>(&page[0]->payload);
  REQUIRE(veil != nullptr);
  CHECK(veil->v[0].color == 0x64000000u);
  CHECK(std::holds_alternative<render::Ui2dBlit>(page[1]->payload));  // the logo
  int previousTop = 1 << 30;
  for (size_t i = 2; i < 5; ++i) {
    const auto* text = std::get_if<render::Ui2dTextBlit>(&page[i]->payload);
    REQUIRE(text != nullptr);
    CHECK(text->dst.top < previousTop);  // "Quit game" (399 in the original), "Resume game" (339), "Pause" (233)
    previousTop = text->dst.top;
  }
}

// Deviation: the gamepad Start button, as on Dreamcast.
TEST_CASE("Pause 0x1F on a real session: Start opens and closes it, and held does not reopen it") {
  const char* dir = std::getenv("OMIKRON_GAME_DIR");
  if (dir == nullptr) return;
  Harness h(dir);
  REQUIRE(h.start());
  GameSession& s = *h.session;
  s.setStartButton(true);
  for (int i = 0; i < 10; ++i) h.step();  // held: only the press counts
  CHECK(s.characters().globals.gameplaySuspended);
  CHECK(s.i2d().slotPresent(0x1F));
  s.setStartButton(false);
  h.step();
  s.setStartButton(true);
  for (int i = 0; i < 10; ++i) h.step();  // the second press resumes; held, it does not reopen the pause
  CHECK_FALSE(s.characters().globals.gameplaySuspended);
  CHECK_FALSE(s.i2d().slotPresent(0x1F));
  s.setStartButton(false);
  h.step();
  CHECK_FALSE(s.i2d().slotPresent(0x1F));
}

TEST_CASE("Right stick aiming on a real session: only when shooting, option on, game not suspended") {
  const char* dir = std::getenv("OMIKRON_GAME_DIR");
  if (dir == nullptr) return;
  Harness h(dir);
  REQUIRE(h.start());
  GameSession& s = *h.session;
  Perso* player = s.persos().player();
  REQUIRE(player != nullptr);
  REQUIRE(player->control != nullptr);
  CHECK_FALSE(s.rightStickAimActive());  // off by default
  s.engineSettings().rightStickAiming = true;
  CHECK_FALSE(s.rightStickAimActive());  // exploring: adventure bindings
  s.characterHost().applyInputBindings(2);
  player->control->setMouseLook(true);  // what shooting does (`EnablePersoControlMouseLook`)
  CHECK(s.rightStickAimActive());
  s.characters().globals.gameplaySuspended = true;
  CHECK_FALSE(s.rightStickAimActive());
  s.characters().globals.gameplaySuspended = false;
  player->control->setMouseLook(false);  // `ClearCombatTarget`: no more mouse look, the gamepad gets its bindings back
  CHECK_FALSE(s.rightStickAimActive());
  player->control->setMouseLook(true);
  s.engineSettings().rightStickAiming = false;
  CHECK_FALSE(s.rightStickAimActive());
}

TEST_CASE("Pause 0x1F on a real session: Start also resumes from the quit confirmation") {
  const char* dir = std::getenv("OMIKRON_GAME_DIR");
  if (dir == nullptr) return;
  Harness h(dir);
  REQUIRE(h.start());
  GameSession& s = *h.session;
  s.setStartButton(true);
  h.step();
  s.setStartButton(false);
  h.step();
  h.press(kDown);
  h.press(kOk);
  REQUIRE(s.i2d().slotClassAddress(0x1F) == 0x004e2730);  // the Yes / No page
  s.setStartButton(true);
  h.step();
  s.setStartButton(false);
  for (int i = 0; i < 5; ++i) h.step();
  CHECK_FALSE(s.characters().globals.gameplaySuspended);
  CHECK_FALSE(s.i2d().slotPresent(0x1F));
  CHECK(s.persos().player() != nullptr);  // the game goes on: no return to the menu
}

TEST_CASE("Start menu on a real session: Start validates like action 4, without opening the pause") {
  const char* dir = std::getenv("OMIKRON_GAME_DIR");
  if (dir == nullptr) return;
  uint32_t classAfter[2] = {};
  for (const bool start : {false, true}) {
    Harness h(dir);
    auto created = GameSession::create(h.files);
    REQUIRE(created.ok());
    h.session = std::move(created.value());
    h.session->start();
    for (int i = 0; i < 40; ++i) h.step();
    REQUIRE(h.session->i2d().slotPresent(0x1D));
    const uint32_t before = h.session->i2d().slotClassAddress(0x1D);
    if (start) {
      h.session->setStartButton(true);
      h.step();
      h.session->setStartButton(false);
      h.step();
    } else {
      h.press(kOk);
    }
    classAfter[start ? 1 : 0] = h.session->i2d().slotClassAddress(0x1D);
    CHECK(classAfter[start ? 1 : 0] != before);
    CHECK_FALSE(h.session->i2d().slotPresent(0x1F));
  }
  CHECK(classAfter[1] == classAfter[0]);
}

TEST_CASE("Start menu on a real session: the Start that skipped the last video does not validate until released") {
  const char* dir = std::getenv("OMIKRON_GAME_DIR");
  if (dir == nullptr) return;
  Harness h(dir);
  auto created = GameSession::create(h.files);
  REQUIRE(created.ok());
  h.session = std::move(created.value());
  h.session->setStartButton(true);  // pressed during the video, before the first frame, and held until the menu opens
  h.session->start();
  uint32_t page = 0;
  for (int i = 0; i < 40; ++i) {
    h.step();
    CHECK_FALSE(h.session->i2d().slotPresent(0x1F));
    if (page == 0) page = h.session->i2d().slotClassAddress(0x1D);
  }
  REQUIRE(page != 0);
  CHECK(h.session->i2d().slotClassAddress(0x1D) == page);
  h.session->setStartButton(false);
  h.step();
  CHECK(h.session->i2d().slotClassAddress(0x1D) == page);
  h.session->setStartButton(true);  // a new press does validate
  h.step();
  h.session->setStartButton(false);
  h.step();
  CHECK(h.session->i2d().slotClassAddress(0x1D) != page);
}

TEST_CASE("Pause 0x1F on a real session: resuming flushes inputs (`FlushInputBuffers`)") {
  const char* dir = std::getenv("OMIKRON_GAME_DIR");
  if (dir == nullptr) return;
  Harness h(dir);
  REQUIRE(h.start());
  GameSession& s = *h.session;
  s.setEscapeKey(true);
  h.step();
  s.setEscapeKey(false);
  h.step();
  const uint32_t before = s.inputFlushes();
  h.press(kOk);  // "Resume"
  REQUIRE_FALSE(s.i2d().slotPresent(0x1F));
  CHECK(s.inputFlushes() > before);
}

// Widescreen (deviation, `EngineSettings::widescreen`) on a real session at 1280 x 720: the UI sits in the centered 4:3 frame
// (160 to 1120). Every 2D command fits there, except colored primitives stretched edge to edge (black background, fades) and
// anchored commands (HUD, shoot-screen elements): left ones within 0 to 960, right ones within 320 to 1280. With
// OMIKRON_UI_CAPTURE_DIR, the UI alone (no 3D) is written to `widescreen_<screen>.bmp`.
TEST_CASE("Widescreen on a real session: HUD, pause, Sneak, Multiplan and shoot screens in the 4:3 frame or at their edge") {
  const char* dir = std::getenv("OMIKRON_GAME_DIR");
  if (dir == nullptr) return;
  struct Case {
    const char* name;
    int screen;  // -1: game only (HUD); 0x21 / 0x22: shoot screen (`Shooter::shootScreen`)
  };
  for (const Case& c : {Case{"jeu", -1}, Case{"pause", 0x1F}, Case{"sneak", 9}, Case{"multiplan", 2}, Case{"tir", 0x22}, Case{"meca", 0x21}}) {
    CAPTURE(c.name);
    Harness h(dir);
    REQUIRE(h.start());
    GameSession& s = *h.session;
    s.settings().screenWidth = 1280;
    s.settings().screenHeight = 720;
    s.engineSettings().widescreen = true;
    REQUIRE(s.logicalScreen() == std::pair<int, int>{960, 720});
    if (c.screen == 0x21 || c.screen == 0x22) s.shooter().shootScreen(c.screen);
    else if (c.screen >= 0) REQUIRE(s.i2d().open(c.screen));
    for (int i = 0; i < 10; ++i) h.step();
    size_t commands = 0, stretched = 0, outside = 0, anchored = 0, bars = 0;
    for (const render::Ui2dList::Command* cmd : s.uiList().ordered()) {
      ++commands;
      const int lo0 = cmd->anchor == render::Ui2dAnchor::Left ? 0 : cmd->anchor == render::Ui2dAnchor::Right ? 320 : 160;
      if (cmd->anchor != render::Ui2dAnchor::Frame) ++anchored;
      const auto inFrame = [&](int x) { return x >= lo0 && x <= lo0 + 960; };
      const auto vertices = [&](const auto& v) {
        int lo = 1 << 30, hi = -(1 << 30);
        for (const auto& p : v) lo = std::min(lo, p.x), hi = std::max(hi, p.x);
        if (lo <= 0 && hi >= 1280) ++stretched;
        else if ((lo == 0 && hi == 160) || (lo == 1120 && hi == 1280)) ++bars;  // black bars of the forced 4:3 (mech cockpit)
        else if (!inFrame(lo) || !inFrame(hi)) {
          ++outside;
          MESSAGE("primitive outside the frame: " << lo << " .. " << hi);
        }
      };
      const auto rect = [&](int left, int right) {
        if (!inFrame(left) || !inFrame(right)) {
          ++outside;
          MESSAGE("rectangle outside the frame: " << left << " .. " << right);
        }
      };
      if (const auto* q = std::get_if<render::Ui2dQuad>(&cmd->payload)) vertices(q->v);
      else if (const auto* t = std::get_if<render::Ui2dTriangle>(&cmd->payload)) vertices(t->v);
      else if (const auto* l = std::get_if<render::Ui2dLine>(&cmd->payload)) vertices(l->v);
      else if (const auto* b = std::get_if<render::Ui2dBlit>(&cmd->payload)) rect(b->dst.left, b->dst.right);
      else if (const auto* tb = std::get_if<render::Ui2dTextBlit>(&cmd->payload)) rect(tb->dst.left, tb->dst.right);
      else if (const auto* sl = std::get_if<render::Ui2dSceneLayer>(&cmd->payload)) rect(sl->rect.left, sl->rect.left + sl->rect.right);
      else if (const auto* n = std::get_if<render::Ui2dNoise>(&cmd->payload)) rect(n->rect.left, n->rect.left + n->rect.right);
    }
    MESSAGE(std::string(c.name) << ": " << commands << " commands, " << stretched << " stretched edge to edge, " << anchored << " anchored");
    CHECK(commands > 0);
    CHECK(outside == 0);
    if (c.screen == 0x22) CHECK(anchored > 0);
    if (c.screen == 0x21) CHECK(anchored == 0);  // the mech HUD stays on its cockpit, in the 4:3 frame
    CHECK(bars == (c.screen == 0x21 ? 2u : 0u));  // and the mech shoot image is shown in 4:3, as in the original
    if (const char* capture = std::getenv("OMIKRON_UI_CAPTURE_DIR")) {
      render::RasterImage image(1280, 720);
      render::RasterSources sources;
      sources.text = &s.uiTextSurface();
      std::vector<std::shared_ptr<const formats::Bitmap>> keep;
      sources.images = [&](int id) {
        keep.push_back(s.screenImage(id));
        return keep.back().get();
      };
      render::rasterize(s.uiList(), image, sources);
      render::writeBmp(image, (std::string(capture) + "/widescreen_" + c.name + ".bmp").c_str());
    }
  }
}

// Widescreen: the player that the lift script parks outside the 4:3 frame (Jenna's building lobby, area 210, camera 4104,
// address 620) is not drawn; everywhere else it is.
TEST_CASE("Widescreen: the player parked outside the 4:3 frame during the lobby lift is not drawn") {
  const char* dir = std::getenv("OMIKRON_GAME_DIR");
  if (dir == nullptr) return;
  Harness h(dir);
  REQUIRE(h.start());
  GameSession& s = *h.session;
  for (int i = 0; i < 300 && !s.asyncFiles().complete(); ++i) h.step();
  s.settings().screenWidth = 1280;
  s.settings().screenHeight = 720;
  s.engineSettings().widescreen = true;
  s.loadAreaForTest(210);
  for (int i = 0; i < 10; ++i) h.step();
  REQUIRE(s.graph().chain().front() == 210);
  const auto run = [&](std::vector<uint8_t> code) {  // one opcode in the execute pass
    code.push_back(0x03);
    vm::TagContext* ctx = s.vm().createContext(0, code, 0);
    REQUIRE(ctx != nullptr);
    ctx->state = vm::kTagStateRunning;
    ctx->cursor = 0;
    ctx->mode = 2;
    s.vm().activeScriptDepth = 1;
    REQUIRE(s.vm().step(*ctx, vm::TagPass::Execute).ok());
    s.vm().freeContext(ctx);
  };
  const auto word = [](std::vector<uint8_t>& code, int v) {
    code.push_back(static_cast<uint8_t>(v & 0xFF));
    code.push_back(static_cast<uint8_t>(v >> 8));
  };
  const auto camera = [&](int tag) {  // `SetTagCameraEntity(tag, 0, 2)`
    std::vector<uint8_t> code = {0x5F};
    for (int v : {tag, 0, 2}) word(code, v);
    run(code);
  };
  const auto address = [&](int id) {  // `GotoTagSceneAddress(id)`
    std::vector<uint8_t> code = {0x49};
    word(code, id);
    run(code);
  };
  run({0x68});  // controls are disabled, as in the script
  address(623);  // in front of the lift: inside the frame
  camera(4104);
  h.step();
  CHECK_FALSE(s.playerOutsideOriginalFrame());
  address(620);
  h.step();
  CHECK(s.playerOutsideOriginalFrame());

  // Rendering: the same wide view, with and without the exception.
  GameSceneSource source(h.files);
  const auto area = source.area(210);
  REQUIRE(area.ok());
  render::ModelPages pages(h.files);
  const auto draw = [&] {
    s.persos().prepareRender();
    const CameraSystem::Published& cam = s.camera().published();
    render::SceneView view;
    for (size_t k = 0; k < 3; ++k) {
      view.cameraPosition[k] = cam.position[k];
      view.cameraTarget[k] = cam.target[k];
    }
    view.roll = cam.roll;
    view.fov = cam.fov;
    view.viewportWidth = 1280;
    view.viewportHeight = 720;
    view.widescreen = true;
    render::DrawListSettings dls;
    dls.screenWidth = 1280;
    const render::WorldEntryFrame w = render::buildWorldEntryFrame(s, s.graph().activeEntry(), *area.value(), view, dls, render::EnvironmentAnimation{}, [&](const formats::ThreeDoModel& m) { return pages.materials(m); });
    REQUIRE(w.ok);
    return w.stats.objectsVisible;
  };
  const auto hiddenCount = draw();
  CHECK_FALSE(s.persos().player()->rootProjected);
  s.engineSettings().widescreen = false;  // the view stays wide: the player is visible without the exception
  CHECK_FALSE(s.playerOutsideOriginalFrame());
  CHECK(draw() == hiddenCount + 1);
  CHECK(s.persos().player()->rootProjected);
  s.engineSettings().widescreen = true;

  // Another lobby camera: the rule does not apply.
  camera(4103);
  h.step();
  CHECK_FALSE(s.playerOutsideOriginalFrame());
  // A 4:3 window: nothing to hide.
  camera(4104);
  s.settings().screenWidth = 640;
  s.settings().screenHeight = 480;
  h.step();
  CHECK_FALSE(s.playerOutsideOriginalFrame());
}
