#include <doctest/doctest.h>

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "core/game_random.h"
#include "game/game_session.h"
#include "render/ui_command_list.h"
#include "render/ui_raster.h"
#include "render/screen_fade_noise.h"
#include "render/screen_noise.h"

using namespace omikron;
using namespace omikron::render;

namespace {

uint64_t fnv(const std::vector<uint8_t>& data) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (uint8_t b : data) h = (h ^ b) * 0x100000001B3ull;
  return h;
}

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == sep) {
      out.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  out.push_back(cur);
  return out;
}

std::vector<uint16_t> initialSurface(uint32_t seed, int count) {  // same sequence as `tools/gen_fade_noise_golden.py`
  std::vector<uint16_t> out;
  out.reserve(static_cast<size_t>(count));
  uint32_t s = seed;
  for (int i = 0; i < count; ++i) {
    s = s * 1664525u + 1013904223u;
    out.push_back(static_cast<uint16_t>((s >> 16) & 0xFFFF));
  }
  return out;
}

// Applies the effect to a 16-bit surface (5-6-5 -> 8 bits -> effect -> 5-6-5 is lossless).
void applyTo565(const ShiftEffect& effect, std::vector<uint16_t>& surface, int width, int height) {
  std::vector<uint32_t> rgba(surface.size());
  for (size_t i = 0; i < surface.size(); ++i) rgba[i] = expand565(surface[i]);
  applyShift(effect, rgba, width, height);
  for (size_t i = 0; i < surface.size(); ++i) surface[i] = quantize565(rgba[i]);
}

std::string hex(uint64_t v) {
  char buf[17];
  std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
  return buf;
}

}  // namespace

// Executed machine code of `StartScreenFadeNoise` and `ApplyScreenFadeNoise` (`tools/gen_fade_noise_golden.py`): 24 scenarios
// (eight screen sizes, six start times, two near the 32-bit sign limit) of 18 steps: a call before start, start, 13 calls over
// the 2 s and beyond, a second start, two frames at the same time. Each step checks both globals, the count and hash of
// `rand()` callers (in order) and the surface hash: same draws, same pixels, including the one-bit dword shifts carried
// from pixel to pixel.
TEST_CASE("Fade noise: scenarios match the ApplyScreenFadeNoise machine code") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/fade_noise_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  ScreenFadeNoise noise;
  MsvcrtRandom rng;
  std::vector<uint16_t> surface;
  int width = 0, height = 0, scenario = 0;
  size_t steps = 0, touched = 0, chained = 0, maxSegments = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    if (f[0] == "S") {
      scenario = std::stoi(f[1]);
      rng.seed(static_cast<uint32_t>(std::stoul(f[2])));
      width = std::stoi(f[3]);
      height = std::stoi(f[4]);
      noise = ScreenFadeNoise{};
      surface = initialSurface(static_cast<uint32_t>(scenario), width * height);
      continue;
    }
    INFO("scenario " << scenario << " step " << f[1] << " time " << f[2]);
    const uint32_t now = static_cast<uint32_t>(std::stoull(f[2]));
    std::vector<uint32_t> callers;
    if (f[1] == "départ") {
      noise.start(now);
    } else {
      const auto effect = noise.apply(now, width, height, [&](uint32_t caller) {
        callers.push_back(caller);
        return rng.next();
      });
      if (effect) {
        applyTo565(*effect, surface, width, height);
        touched += effect->entries.size();
        for (const auto& e : effect->entries) {
          maxSegments = std::max<size_t>(maxSegments, e.count);
          if (e.count > 1) ++chained;
        }
      }
    }
    std::vector<uint8_t> packed;
    for (uint32_t c : callers)
      for (int b = 0; b < 4; ++b) packed.push_back(static_cast<uint8_t>(c >> (8 * b)));
    std::vector<uint8_t> bytes;
    for (uint16_t v : surface) {
      bytes.push_back(static_cast<uint8_t>(v));
      bytes.push_back(static_cast<uint8_t>(v >> 8));
    }
    const std::vector<std::string> st = split(f[3], ',');
    CHECK(static_cast<int>(noise.active()) == std::stoi(st[0]));
    CHECK(static_cast<int32_t>(noise.startTime()) == static_cast<int32_t>(std::stoll(st[1])));
    CHECK(static_cast<int>(callers.size()) == std::stoi(f[4]));
    CHECK(hex(fnv(packed)) == f[5]);
    CHECK(hex(fnv(bytes)) == f[6]);
    ++steps;
  }
  CHECK(steps == 24u * 18u);
  CHECK(touched > 100000);  // hundreds of thousands of pixels touched
  CHECK(chained > 10000);   // many of which receive their neighbour's carry
  INFO("max segments per pixel: " << maxSegments);
  CHECK(maxSegments <= 4);  // GPU draw limit (`UiRenderer`, four color floats)
}

// Hand-built: unarmed, nothing; armed, active from the start time (n = 6: dword step is `rand() % 12`); off after 2000 ms,
// never before.
TEST_CASE("Fade noise: arming, 2 s duration and switch-off") {
  ScreenFadeNoise noise;
  int draws = 0;
  const auto rand = [&](uint32_t) {
    ++draws;
    return 1;
  };
  CHECK(noise.apply(100, 64, 48, rand) == nullptr);
  CHECK(draws == 0);
  noise.start(100);
  CHECK(noise.active());
  CHECK(noise.apply(100, 64, 48, rand) != nullptr);
  CHECK(draws > 0);
  CHECK(noise.apply(2100, 64, 48, rand) != nullptr);  // 2000 ms: still inside the window
  CHECK(noise.active());
  CHECK(noise.apply(2101, 64, 48, rand) == nullptr);
  CHECK_FALSE(noise.active());
  CHECK(noise.apply(2102, 64, 48, rand) == nullptr);
}

// Hand-built, two-pixel surface (n = 6, step is `rand() % 12`): a zero step shifts the same dword again. Three shifts of dword
// (pixels 0, 1), a step of 5 leaving the band, a zero band skip (next band starts one pixel further) shifting dword (1, 2)
// once (pixel 2 does not exist). Pixel 0 is shifted by 3; pixel 1 by 3 + 1, with pixel 0's three high bits carried in at the
// bottom after the first three shifts.
TEST_CASE("Fade noise: first pixel carry enters the second") {
  ScreenFadeNoise noise;
  noise.start(0);
  const int draws[] = {0, 0, 5, 0};
  size_t next = 0;
  const auto effect = noise.apply(0, 2, 1, [&](uint32_t) { return next < 4 ? draws[next++] : 11; });
  REQUIRE(effect != nullptr);
  std::vector<uint16_t> surface = {0xE001, 0x1234};
  applyTo565(*effect, surface, 2, 1);
  CHECK(surface[0] == 0x0008);  // 0xE001 << 3
  CHECK(surface[1] == 0x234E);  // ((0x1234 << 3) | 7) << 1
}

// Software compositor: the list carries the world noise (`Ui2dList::worldShift`), `rasterize` applies it to the image BEFORE
// the commands; `clear` drops it.
TEST_CASE("Fade noise: software compositor applies it before the list commands") {
  const int width = 64, height = 48;
  ScreenFadeNoise noise;
  noise.start(0);
  MsvcrtRandom rng;
  rng.seed(99);
  const auto effect = noise.apply(500, width, height, [&](uint32_t) { return rng.next(); });
  REQUIRE(effect != nullptr);
  REQUIRE_FALSE(effect->entries.empty());
  RasterImage image(width, height);
  uint32_t s = 7;
  for (uint32_t& p : image.pixels) {
    s = s * 1664525u + 1013904223u;
    p = expand565(static_cast<uint16_t>(s >> 16));
  }
  RasterImage expected = image;
  applyShift(*effect, expected.pixels, width, height);
  CHECK(expected.pixels != image.pixels);
  Ui2dList list;
  list.worldShift = effect;
  RasterSources sources;
  RasterImage composed = image;
  rasterize(list, composed, sources);
  CHECK(composed.pixels == expected.pixels);
  list.clear();
  CHECK(list.worldShift == nullptr);
  RasterImage untouched = image;
  rasterize(list, untouched, sources);
  CHECK(untouched.pixels == image.pixels);
}

// Session wiring (needs game data): with the mech shoot screen (0x21) open, shoot event 3 (player hit) is consumed at frame end
// and arms the world noise, which goes off 2 s later; event 1 is logged without arming; the human screen (0x22) consumes nothing.
TEST_CASE("Fade noise: mech screen consumes the shoot event and arms the noise") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: session wiring skipped");
    return;
  }
  const GameFiles files(gameDir);
  auto created = game::GameSession::create(files);
  REQUIRE(created.ok());
  game::GameSession& g = *created.value();
  g.start();
  uint8_t& state = g.shooter().combatActionState();
  g.shooter().shootScreen(0x22);  // human screen: the event stays
  state = 3;
  g.world().elapsedMs = 1000;
  g.frame(1.0f);
  CHECK(state == 3);
  CHECK_FALSE(g.screenFadeNoise().active());
  g.shooter().shootScreen(0x21);
  CHECK(g.combatLog().head() == 0);
  g.world().elapsedMs = 1033;
  g.frame(1.0f);
  CHECK(state == 0);  // consumed
  CHECK(g.combatLog().head() == 1);
  CHECK(g.combatLog().entries()[0] == 3);
  CHECK(g.screenFadeNoise().active());
  CHECK(g.screenFadeNoise().startTime() == 1033);
  REQUIRE(g.worldShift() != nullptr);  // `ApplyScreenFadeNoise` runs in the same frame
  CHECK_FALSE(g.worldShift()->entries.empty());
  state = 1;
  g.world().elapsedMs = 2000;
  g.frame(1.0f);
  CHECK(g.combatLog().head() == 2);
  CHECK(g.screenFadeNoise().startTime() == 1033);  // 1 arms nothing
  CHECK(g.worldShift() != nullptr);
  g.world().elapsedMs = 3034;  // 2001 ms after start
  g.frame(1.0f);
  CHECK_FALSE(g.screenFadeNoise().active());
  CHECK(g.worldShift() == nullptr);
}
