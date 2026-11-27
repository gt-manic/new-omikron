#include <doctest/doctest.h>

#include <deque>
#include <map>
#include <vector>

#include "game/hud.h"

// HUD gauges and particles. Expected values come from the original code; the oracle replays (`test_game_start.cpp`) check the
// order, caller and count of the draws frame by frame, and `test_hud_render.cpp` the diamond positions against render captures.

using namespace omikron::game;

namespace {

struct Recorder : Hud::Host {
  Hud::Screen screenState;
  uint32_t now = 0;
  std::map<std::pair<int, int>, int> stats;  // (slot, stat) -> value
  bool player = true;
  std::vector<Hud::GaugeView> gauges;
  std::vector<Hud::SwimTimerView> swimTimers;
  std::vector<Hud::PanelsView> panels;
  std::vector<Hud::ParticleView> particles;
  Hud::Screen screen() override { return screenState; }
  uint32_t elapsedTime() override { return now; }
  int stat(int slot, int s) override {
    const auto it = stats.find({slot, s});
    return it == stats.end() ? 0 : it->second;
  }
  bool hasPlayer() override { return player; }
  void drawGauge(const Hud::GaugeView& v) override { gauges.push_back(v); }
  void drawSwimTimer(const Hud::SwimTimerView& v) override { swimTimers.push_back(v); }
  void drawPanels(const Hud::PanelsView& v) override { panels.push_back(v); }
  void drawParticle(const Hud::ParticleView& v) override { particles.push_back(v); }
};

// Scripted random: serves the values in order (then 0) and records the caller of each draw.
struct Scripted {
  std::deque<int> values;
  std::vector<uint32_t> callers;
  void attach(Hud& hud) {
    hud.random.fn = [this](uint32_t caller) {
      callers.push_back(caller);
      if (values.empty()) return 0;
      const int v = values.front();
      values.pop_front();
      return v;
    };
  }
};

Hud::Screen screen960() {
  Hud::Screen s;
  s.width = 960;
  s.height = 720;
  s.viewportRight = 960;
  s.viewportHeight = 720;
  return s;
}

}  // namespace

TEST_CASE("HUD: ScaleXToScreen and ScaleYToScreen") {
  Hud::Screen s;  // 640 x 480: identity
  CHECK(s.scaleX(0x18) == 0x18);
  CHECK(s.scaleY(0x1CA) == 0x1CA);
  s = screen960();  // ratio 1.5: 22 -> 33, 458 -> 687
  CHECK(s.scaleX(0x18) == 36);
  CHECK(s.scaleX(7) == 10);  // 960 x 7 / 640 = 10.5, truncated
  CHECK(s.scaleY(0x16) == 33);
  CHECK(s.scaleY(0x1CA) == 687);
  CHECK(s.scaleY(3) == 4);
  // When swimming both scale to the viewport: (right - left) x value / width, and (height - offset) x value / height.
  s.swimming = true;
  s.viewportLeft = 100;
  s.viewportRight = 700;  // 600 wide out of 960
  s.viewportHeight = 400;
  s.viewportYOffset = 40;  // 360 high out of 720
  CHECK(s.scaleX(0x18) == (600 * 36) / 960);
  CHECK(s.scaleY(0x16) == (360 * 33) / 720);
}

TEST_CASE("HUD: InitializeHudParticles draws 35 times per array, at the gauge level") {
  Recorder host;
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  for (int i = 0; i < 35; ++i) rng.values.push_back(i);
  hud.initializeParticles(Hud::kLeft, 0x16);
  REQUIRE(rng.callers.size() == 35);
  for (const uint32_t c : rng.callers) CHECK(c == Hud::Caller::kInitLeft);
  for (int i = 0; i < 35; ++i) {
    const Hud::Particle& p = hud.particles(Hud::kLeft)[static_cast<size_t>(i)];
    CHECK(p.x == 0x18 + (i % 3 - 1));  // 640 wide: base 24, offset -1, 0 or 1
    CHECK(p.y == 0x16);
    CHECK(p.age == 0x20000000u);
  }
  rng.callers.clear();
  rng.values = {0, 1, 2};
  hud.initializeParticles(Hud::kRight, 0x16);
  REQUIRE(rng.callers.size() == 35);
  for (const uint32_t c : rng.callers) CHECK(c == Hud::Caller::kInitRight);
  CHECK(hud.particles(Hud::kRight)[0].x == 640 - 0x18 - 1);
  CHECK(hud.particles(Hud::kRight)[1].x == 640 - 0x18);
  CHECK(hud.particles(Hud::kRight)[2].x == 640 - 0x18 + 1);
}

TEST_CASE("HUD: InitializeHudParticles at 960 wide") {
  Recorder host;
  host.screenState = screen960();
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  rng.values = {0, 1, 2};
  hud.initializeParticles(Hud::kLeft, 0x16);
  // base = 960 x 24 / 640 = 36; offset = (r % 3 - 1) x 960 / 640 = -1.5 -> -1 (truncated toward zero), 0, 1
  CHECK(hud.particles(Hud::kLeft)[0].x == 36 - 1);
  CHECK(hud.particles(Hud::kLeft)[1].x == 36);
  CHECK(hud.particles(Hud::kLeft)[2].x == 36 + 1);
  rng.values = {0};
  hud.initializeParticles(Hud::kRight, 0x16);
  CHECK(hud.particles(Hud::kRight)[0].x == 960 - 36 - 1);
}

TEST_CASE("HUD: when swimming the particle base and offset scale to the viewport") {
  Recorder host;
  host.screenState = screen960();
  host.screenState.swimming = true;
  host.screenState.viewportLeft = 160;
  host.screenState.viewportRight = 800;  // 640 wide out of 960
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  rng.values = {2, 0};
  hud.initializeParticles(Hud::kLeft, 0x16);
  // base = (640 x 36) / 960 = 24; offset = ((2 % 3 - 1) x 960 / 640 = 1) -> (640 x 1) / 960 = 0; then -1 (r = 0) -> (640 x -1) / 960 = 0
  CHECK(hud.particles(Hud::kLeft)[0].x == 24);
  CHECK(hud.particles(Hud::kLeft)[1].x == 24);
  rng.values = {1};
  hud.initializeParticles(Hud::kRight, 0x16);
  CHECK(hud.particles(Hud::kRight)[0].x == 960 - 24);  // the width is not scaled, only the base
  // same for recycling
  for (auto& p : hud.particles(Hud::kLeft)) p = {500, 500, 0x20000000};
  hud.particles(Hud::kLeft)[0].x = 2;
  rng.values = {0, 0, 2};
  hud.updateParticles(321, Hud::kLeft);
  CHECK(hud.particles(Hud::kLeft)[0].x == 24);
  CHECK(hud.particles(Hud::kLeft)[0].y == 321);
}

TEST_CASE("HUD: UpdateHudParticles moves, draws diamonds and recycles") {
  Recorder host;
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  for (auto& p : hud.particles(Hud::kLeft)) p = {100, 200, 0x20000000};
  // First two particles: x - r % 3, y - (r & 3); the others get no scripted value (0) and do not move.
  rng.values = {5, 7, 4, 3};  // 5 % 3 = 2 -> x - 2 ; 7 & 3 = 3 -> y - 3 ; 4 % 3 = 1 -> x - 1 ; 3 & 3 = 3 -> y - 3
  hud.updateParticles(300, Hud::kLeft);
  CHECK(hud.particles(Hud::kLeft)[0].x == 98);
  CHECK(hud.particles(Hud::kLeft)[0].y == 197);
  CHECK(hud.particles(Hud::kLeft)[0].age == 0x24000000u);
  CHECK(hud.particles(Hud::kLeft)[1].x == 99);
  CHECK(hud.particles(Hud::kLeft)[1].y == 197);
  REQUIRE(host.particles.size() == 35);
  CHECK(host.particles[0].x == 98);
  CHECK(host.particles[0].y == 197);
  CHECK(host.particles[0].color == (Hud::kSideColor[0] | 0x24000000u));  // alpha is the age
  CHECK(rng.callers.size() == 70);
  for (size_t i = 0; i < rng.callers.size(); ++i) CHECK(rng.callers[i] == (i % 2 == 0 ? Hud::Caller::kMoveX : Hud::Caller::kMoveY));
}

TEST_CASE("HUD: UpdateHudParticles drifts the right side rightward with the second color") {
  Recorder host;
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  for (auto& p : hud.particles(Hud::kRight)) p = {500, 200, 0x20000000};
  rng.values = {2, 0};  // x + 2
  hud.updateParticles(300, Hud::kRight);
  CHECK(hud.particles(Hud::kRight)[0].x == 502);
  CHECK(host.particles[0].side == Hud::kRight);
  CHECK(host.particles[0].color == (Hud::kSideColor[1] | 0x24000000u));
}

TEST_CASE("HUD: UpdateHudParticles recycle conditions and their extra draw") {
  struct Case {
    Hud::Particle p;
    bool recycled;
    const char* why;
  };
  const Case cases[] = {
      {{3, 100, 0x20000000}, false, "x = 3 stays"},
      {{2, 100, 0x20000000}, true, "x <= 2"},
      {{638, 100, 0x20000000}, true, "x >= width - 2"},
      {{637, 100, 0x20000000}, false, "x < width - 2"},
      {{100, 3, 0x20000000}, false, "y = 3 stays"},
      {{100, 2, 0x20000000}, true, "y <= 2"},
      {{100, 100, 0xF0000000u - 0x04000000u}, false, "age 0xF0000000 stays (unsigned compare)"},
      {{100, 100, 0xF0000000u - 0x03FFFFFFu}, true, "age > 0xF0000000"},
  };
  for (const Case& c : cases) {
    Recorder host;
    Hud hud(host);
    Scripted rng;
    rng.attach(hud);
    for (auto& p : hud.particles(Hud::kLeft)) p = {100, 100, 0x20000000};
    hud.particles(Hud::kLeft)[0] = c.p;
    rng.values = {0, 0};  // no movement: particle 0 stays at (x, y), age + 0x04000000
    hud.updateParticles(250, Hud::kLeft);
    // 70 draws, plus 1 if particle 0 is recycled
    CAPTURE(c.why);
    CHECK(rng.callers.size() == (c.recycled ? 71u : 70u));
    if (c.recycled) {
      CHECK(rng.callers[2] == Hud::Caller::kRespawn);  // right after the particle's two draws
      CHECK(hud.particles(Hud::kLeft)[0].y == 250);    // at the gauge level
      CHECK(hud.particles(Hud::kLeft)[0].age == 0x20000000u);
      CHECK(host.particles.size() == 34);  // the recycled particle is not drawn that frame
    } else {
      CHECK(host.particles.size() == 35);
    }
  }
}

TEST_CASE("HUD: UpdateHudParticles does nothing at level 0x1CA") {
  Recorder host;
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  hud.updateParticles(0x1CA, Hud::kLeft);
  CHECK(rng.callers.empty());
  CHECK(host.particles.empty());
}

TEST_CASE("HUD: recycling puts the particle back at the level, at its side's base") {
  Recorder host;
  host.screenState = screen960();
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  for (auto& p : hud.particles(Hud::kRight)) p = {500, 500, 0x20000000};
  hud.particles(Hud::kRight)[0].x = 958;  // >= 960 - 2: recycled
  rng.values = {0, 0, 2};                 // no movement, then offset 2 % 3 - 1 = +1
  hud.updateParticles(321, Hud::kRight);
  CHECK(hud.particles(Hud::kRight)[0].y == 321);
  CHECK(hud.particles(Hud::kRight)[0].x == (960 - 36) + 1);
}

TEST_CASE("HUD: DrawHudGauge returns the level, from 22 (full) to 458 (empty)") {
  Recorder host;
  Hud hud(host);
  CHECK(hud.drawGauge(100, Hud::kLeft) == 0x16);
  CHECK(hud.drawGauge(0, Hud::kLeft) == 0x1CA);  // the level that stops `UpdateHudParticles`
  CHECK(hud.drawGauge(50, Hud::kLeft) == (436 * 50) / 100 + 0x16);
  host.screenState = screen960();
  CHECK(hud.drawGauge(100, Hud::kRight) == 33);
  CHECK(hud.drawGauge(0, Hud::kRight) == 687);
  CHECK(hud.drawGauge(35, Hud::kRight) == ((687 - 33) * 65) / 100 + 33);
  REQUIRE(host.gauges.size() == 6);
  CHECK(host.gauges.back().side == Hud::kRight);
  CHECK(host.gauges.back().percent == 35);
}

TEST_CASE("HUD: DrawHudBar clamps the value, computes the percentage and advances the offset") {
  Recorder host;
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  hud.setGaugeImageWidth(103);  // the offset wraps modulo 100
  hud.drawBar(150, 200, Hud::kLeft, Hud::kGauge);
  CHECK(host.gauges.back().percent == 75);
  hud.drawBar(300, 200, Hud::kLeft, Hud::kGauge);  // clamped to 200
  CHECK(host.gauges.back().percent == 100);
  hud.drawBar(-5, 200, Hud::kLeft, Hud::kGauge);  // clamped to 0
  CHECK(host.gauges.back().percent == 0);
  CHECK(hud.barCounter() == 3);
  CHECK(hud.barOffset() == 3);
  for (int i = 0; i < 100; ++i) hud.drawBar(100, 200, Hud::kLeft, Hud::kGauge);
  CHECK(hud.barOffset() == 103 % 100);
}

TEST_CASE("HUD: DrawHudBar mode 1 (swim timer) draws no gauge or particles and no random") {
  Recorder host;
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  hud.drawBar(500, 1000, Hud::kLeft, Hud::kSwimTimer);
  CHECK(rng.callers.empty());
  CHECK(host.gauges.empty());
  REQUIRE(host.swimTimers.size() == 1);
  CHECK(host.swimTimers[0].percent == 50);
  CHECK(hud.barCounter() == 1);  // the counter still advances
}

TEST_CASE("HUD: DrawHudBar mode 2 shows the panels for 4 s after InitializeHudGauges (signed compare)") {
  Recorder host;
  host.stats = {{{-1, 0x10}, 11}, {{-1, 0x13}, 100}, {{-1, 0x11}, 33}, {{-1, 3}, 44}, {{-1, 0x12}, 55}, {{-1, 2}, 66}};
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  host.now = 1000;
  hud.initializeGauges();
  CHECK(rng.callers.size() == 70);
  CHECK(hud.displayStart() == 1000);
  CHECK(hud.panelValues() == std::array<int, 6>{11, 100 / 41, 33, 44, 55, 66});  // the second is the text index, stat 0x13 / 0x29
  host.now = 1000 + 3999;
  hud.drawBar(100, 200, Hud::kLeft, Hud::kStats);
  CHECK(host.panels.size() == 1);
  host.now = 1000 + 4000;
  hud.drawBar(100, 200, Hud::kLeft, Hud::kStats);
  CHECK(host.panels.size() == 1);  // no more panels, gauge only
  CHECK(host.gauges.size() == 2);
  host.now = 1000 + 4000;
  hud.drawBar(100, 200, Hud::kLeft, Hud::kGauge);  // mode 0 never shows them
  CHECK(host.panels.size() == 1);
}

TEST_CASE("HUD: InitializeHudGauges without a player reads no stat but still draws") {
  Recorder host;
  host.player = false;
  host.stats = {{{-1, 0x10}, 99}};
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  hud.initializeGauges();
  CHECK(rng.callers.size() == 70);
  CHECK(hud.panelValues()[0] == 0);
}

TEST_CASE("HUD: UpdateHudGaugesOnStatChange sets the gauge for health, the panels for other stats") {
  Recorder host;
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  host.now = 5000;
  hud.onStatChange(1, 80, 100);
  CHECK(hud.gaugeMode() == 0);
  CHECK(hud.gaugeTarget() == 80);
  CHECK(hud.gaugeDisplay() == 100);
  CHECK(hud.animationStart() == 5000);
  CHECK(rng.callers.size() == 70);  // `InitializeHudGauges`
  hud.onStatChange(3, 60, 90);
  CHECK(hud.gaugeMode() == 2);
  CHECK(hud.gaugeTarget() == 80);  // unchanged
  CHECK(hud.gaugeDisplay() == 100);
}

TEST_CASE("HUD: Active-state gauge before, during and after the 3 s") {
  Recorder host;
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  host.now = 10000;
  hud.updateActiveGauge();  // no animation
  CHECK(host.gauges.empty());
  hud.onStatChange(1, 0, 200);  // from 200 to 0
  rng.callers.clear();
  host.gauges.clear();
  // t = 0: the interpolation equals the displayed value (0 x ...), the gauge is full
  hud.updateActiveGauge();
  REQUIRE(host.gauges.size() == 1);
  CHECK(host.gauges[0].percent == 100);
  CHECK(hud.gaugeDisplay() == 200);
  // t = 1000 ms: 200 + (0 - 200) x 1000 / (2500 - 1000) = 200 - 133 = 67 (truncated)
  host.now = 11000;
  hud.updateActiveGauge();
  CHECK(hud.gaugeDisplay() == 200 + (-200 * 1000) / 1500);
  // the displayed value is the next frame's base: a recurrence, not a line
  const int before = hud.gaugeDisplay();
  host.now = 11033;
  hud.updateActiveGauge();
  CHECK(hud.gaugeDisplay() == before + ((0 - before) * 1033) / (2500 - 1033));
  // 2500 ms: the target; the displayed value is no longer touched
  const int frozen = hud.gaugeDisplay();
  host.now = 12500;
  hud.updateActiveGauge();
  CHECK(host.gauges.back().percent == 0);
  CHECK(hud.gaugeDisplay() == frozen);
  CHECK(hud.animationStart() == 10000);
  // 3000 ms: end
  host.gauges.clear();
  host.now = 13000;
  hud.updateActiveGauge();
  CHECK(host.gauges.empty());
  CHECK(hud.animationStart() == 0);
}

TEST_CASE("HUD: Active-state gauge at the last interpolation millisecond (2499 ms)") {
  Recorder host;
  Hud hud(host);
  host.now = 20000;
  hud.onStatChange(1, 0, 100);
  // t = 2499: the divisor is 1, the displayed value is multiplied by 2499 then clamped by `DrawHudBar` (overshoot)
  host.now = 20000 + 2499;
  hud.updateActiveGauge();
  CHECK(hud.gaugeDisplay() == 100 + (0 - 100) * 2499 / 1);
  CHECK(host.gauges.back().percent == 0);
}

TEST_CASE("HUD: Active-state gauge before its start time shows the displayed value") {
  Recorder host;
  Hud hud(host);
  host.now = 10000;
  hud.onStatChange(1, 0, 150);
  host.now = 9000;  // the clock goes back (signed compare)
  hud.updateActiveGauge();
  REQUIRE(host.gauges.size() == 1);
  CHECK(host.gauges[0].percent == 75);
}

TEST_CASE("HUD: DrawCharacterGauges draws A left in mode 2, then B right in mode 0, health read as short") {
  Recorder host;
  host.stats = {{{3, 1}, 150}, {{7, 1}, 0x10000 + 100}};  // B's health is 100 once truncated to 16 bits
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  host.now = 0;
  hud.initializeGauges();
  rng.callers.clear();
  hud.drawCharacterGauges(3, 7);
  REQUIRE(host.gauges.size() == 2);
  CHECK(host.gauges[0].side == Hud::kLeft);
  CHECK(host.gauges[0].percent == 75);
  CHECK(host.gauges[1].side == Hud::kRight);
  CHECK(host.gauges[1].percent == 50);
  CHECK(host.panels.size() == 1);  // A's mode 2, within 4 s of `InitializeHudGauges`
  CHECK(rng.callers.size() == 140);
}

TEST_CASE("HUD: RenderShootHealthGauge draws shoot health in mode 0 on the left") {
  Recorder host;
  Hud hud(host);
  Scripted rng;
  rng.attach(hud);
  hud.initializeParticles(Hud::kLeft, 0x16);  // live particles, otherwise all would be recycled (y = 0) and draw once more
  rng.callers.clear();
  hud.setShootHealth(50);
  CHECK(hud.drawMinimapBar(true) == 0);
  CHECK(hud.drawMinimapBar(false) == 1);  // radar off or no map: the element is hidden
  REQUIRE(host.gauges.size() == 2);
  CHECK(host.gauges[0].percent == 25);
  CHECK(host.gauges[0].side == Hud::kLeft);
  CHECK(host.panels.empty());
  CHECK(rng.callers.size() == 140);
}

TEST_CASE("HUD: ComputeShootHealthBarBounds clamps negative health to 0 and scales the bar to 0x1B2") {
  Recorder host;
  Hud hud(host);
  hud.setShootHealth(100);
  Hud::BarBounds b = hud.computeBarBounds();
  CHECK(b.fill == 0x1B2);
  CHECK(b.rest == 0x1C6 - 0x1B2);
  hud.setShootHealth(50);
  b = hud.computeBarBounds();
  CHECK(b.fill == 0x1B2 / 2);
  CHECK(b.rest == 0x1C6 - 0x1B2 / 2);
  hud.setShootHealth(-20);
  b = hud.computeBarBounds();
  CHECK(hud.shootHealth() == 0);  // the global itself is corrected
  CHECK(b.fill == 0);
  CHECK(b.rest == 0x1C6);
  hud.setShootHealth(33);
  CHECK(hud.computeBarBounds().fill == (33 * 0x1B2) / 100);
}

TEST_CASE("HUD: rings counter and record counter text") {
  CHECK(Hud::ringsCounterText(12) == "{C}12");
  CHECK(Hud::ringsCounterText(0) == "{C}0");
  CHECK(Hud::recordCounterText(7) == "7");
  CHECK(Hud::recordCounterText(-1).empty());
}
