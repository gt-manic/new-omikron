#include <doctest/doctest.h>

#include <vector>

#include "game/weather.h"

using namespace omikron;
using namespace omikron::game;

// The weather state machine (`RenderWeatherSnow` @ 0x004815d0) on hand-computed cases. The oracle comparison is in
// `tests/test_game_start.cpp`.

namespace {

struct Bench {
  Weather w;
  uint32_t now = 0;
  bool covered = false;
  std::vector<int> zones;
  std::vector<uint32_t> callers;
  int next = 0;  // the value returned by rand()
  Bench() {
    w.host.elapsedTime = [this] { return now; };
    w.host.shelter = [this](const Weather::Vec3&, const Weather::Vec3&) { return covered; };
    w.host.addZone = [this](int z) { zones.push_back(z); };
    w.random.fn = [this](uint32_t caller) {
      callers.push_back(caller);
      return next;
    };
  }
  Weather::Drawing run(uint8_t flags, int player = 1) { return w.run(flags, {0, 0, 0}, {0, 0, 100}, player); }
};

}  // namespace

TEST_CASE("Weather: first pass in a rain area (state 4 from .data, zero interval)") {
  Bench b;
  b.now = 114836;
  b.next = 9526;
  b.run(0x02);
  CHECK(b.w.state() == Weather::kClear);
  CHECK(b.w.startTime() == 114836);
  CHECK(b.w.interval() == 489526);  // 480000 + rand() % 360000
  CHECK(b.w.count() == 0);          // count from 1 - inf: the 64-bit integer indefinite, low word 0
  REQUIRE(b.callers.size() == 601);
  CHECK(b.callers[0] == Weather::kRandClearInterval);
  CHECK(b.callers[1] == Weather::kRandFieldX);
  CHECK(b.callers[2] == Weather::kRandFieldY);
  CHECK(b.callers[3] == Weather::kRandFieldZ);
  CHECK(b.w.fieldX()[0] == static_cast<float>(9526 % 1000 - 500));
  CHECK(b.zones.empty());
}

TEST_CASE("Weather: clear -> ramp-up -> rain -> stop -> clear, with events 0x17 and 0x18") {
  Bench b;
  b.w.restore(Weather::kClear, 1000, 5000, 0);
  b.now = 6000;
  b.run(0x02);
  CHECK(b.w.state() == Weather::kClear);  // the deadline is strict
  b.now = 6001;
  b.run(0x02);
  CHECK(b.w.state() == Weather::kTransition);
  CHECK(b.zones == std::vector<int>{0x17});
  CHECK(b.w.interval() == 20000);
  b.now = 6001 + 10000;  // halfway through the ramp-up: 100 particles
  b.run(0x02);
  CHECK(b.w.count() == 100);
  b.next = 70000 % 32768;
  b.now = 6001 + 20001;
  b.run(0x02);
  CHECK(b.w.state() == Weather::kSnow);
  CHECK(b.w.interval() == 150000 + (70000 % 32768) % 60000);
  CHECK(b.callers.back() == Weather::kRandSnowInterval);
  b.now += 1;
  const auto d = b.run(0x02);
  CHECK(b.w.count() == 200);
  CHECK(d.streaks.size() == 200);  // rain: one streak per particle
  b.now = b.w.startTime() + static_cast<uint32_t>(b.w.interval()) + 1;
  b.run(0x02);
  CHECK(b.w.state() == Weather::kStop);
  CHECK(b.zones == std::vector<int>{0x17, 0x18});
  CHECK(b.w.interval() == 10000);
  b.now += 5000;  // halfway through the stop: 100 particles
  const size_t before = b.callers.size();
  b.run(0x02);
  CHECK(b.w.count() == 100);
  CHECK(b.callers.size() == before + 600);  // state 4 regenerates the field on every pass
}

TEST_CASE("Weather: snow (mode 2) never stops, rain moves by 64 x (0.5, 0.866, 0)") {
  Bench b;
  b.run(0x04);  // initial state 4 with the snow bit: straight back to snow
  CHECK(b.w.state() == Weather::kSnow);
  CHECK(b.callers.size() == 600);
  CHECK(b.w.fieldY()[0] == -200.0f);  // rand() = 0 : 0 % 400 - 200
  CHECK(b.w.count() == 0);  // the count is not set on return
  b.run(0x04);
  CHECK(b.w.count() == 200);
  CHECK(b.w.fieldY()[0] == -194.0f);  // + 6 per pass
  CHECK(b.w.fieldX()[0] == 200.0f);   // -200 - 17.32 < -200: wraps to +200
  b.w.restore(Weather::kSnow, 0, 1, 200);
  b.now = 100;
  b.run(0x04);
  CHECK(b.w.state() == Weather::kSnow);  // without bit 0x0A the deadline does not stop the snow
  CHECK(b.zones.empty());
}

TEST_CASE("Weather: shelter, swimming and no player") {
  Bench b;
  b.w.restore(Weather::kSnow, 0, 100000, 200);
  b.covered = true;
  b.now = 500;
  b.run(0x02);
  CHECK(b.w.state() == Weather::kStop);  // under a roof rain switches to stop (interval 200)
  CHECK(b.w.interval() == 200);
  CHECK(b.w.startTime() == 500);
  b.w.restore(Weather::kClear, 0, 100000, 0);
  b.now = 900;
  b.run(0x02);
  CHECK(b.w.state() == Weather::kClear);
  CHECK(b.w.startTime() == 900);  // clear sky: the deadline is pushed back
  b.covered = false;
  b.w.restore(Weather::kSnow, 0, 100000, 200);
  b.run(0x02, 14);  // the player is swimming
  CHECK(b.w.state() == Weather::kClear);
  CHECK(b.w.count() == 0);
  b.w.restore(Weather::kSnow, 0, 100000, 200);
  const auto d = b.run(0x02, -1);  // no player
  CHECK(b.w.state() == Weather::kClear);
  CHECK(d.streaks.empty());
}

TEST_CASE("Weather: layer bits from the area renderMode") {
  CHECK(weatherLayerFlags(0) == 0);
  CHECK(weatherLayerFlags(1) == 0x02);
  CHECK(weatherLayerFlags(2) == 0x04);
  CHECK(weatherLayerFlags(3) == 0x08);
  CHECK(weatherLayerFlags(4) == 0);
}
