#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "game/screen_fade.h"

using namespace omikron;
using namespace omikron::game;

namespace {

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

uint32_t bits(float f) {
  uint32_t u;
  std::memcpy(&u, &f, 4);
  return u;
}

float fromBits(uint32_t u) {
  float f;
  std::memcpy(&f, &u, 4);
  return f;
}

std::string stateText(const ScreenFade& f) {
  char buf[128];
  std::snprintf(buf, sizeof buf, "%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x", static_cast<uint32_t>(f.type()), f.color(), bits(f.duration()), bits(f.elapsed()), bits(f.delay()), static_cast<uint32_t>(f.mode()),
                bits(f.modeElapsed()), bits(f.modeDuration()));
  return buf;
}

// A quad as text, as in `tools/gen_screen_fade_golden.py`: priority:mode:x.y of the four vertices:colors (one when flat shaded).
std::string quadText(const ScreenFade::Overlay& o) {
  std::string xs, colors;
  for (int i = 0; i < 4; ++i) {
    if (i) {
      xs += '.';
    }
    xs += std::to_string(o.quad.v[static_cast<size_t>(i)].x) + "." + std::to_string(o.quad.v[static_cast<size_t>(i)].y);
  }
  for (int i = 0; i < ((o.quad.flags & 8) ? 4 : 1); ++i) {
    char c[16];
    std::snprintf(c, sizeof c, "%08x", o.quad.v[static_cast<size_t>(i)].color);
    colors += (i ? "." : "") + std::string(c);
  }
  return std::to_string(o.priority) + ":" + std::to_string(o.quad.flags) + ":" + xs + ":" + colors;
}

std::string framesText(const std::vector<ScreenFade::Overlay>& overlays) {
  std::string out;
  for (size_t i = 0; i < overlays.size(); ++i) out += (i ? ";" : "") + quadText(overlays[i]);
  return out;
}

}  // namespace

// The original machine code, executed (`tools/gen_screen_fade_golden.py`): 90 scenarios of color fades, flashes, bars, resets and
// mid-course triggers, six resolutions, with and without subtractive blending. Per operation: whether it armed (1 or 0), then after
// each frame the eight globals (bit for bit) and the queued quads (priority, mode, vertices, colors).
TEST_CASE("Screen fade: scenarios match the RenderScreenFadeOverlays machine code") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/screen_fade_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  size_t scenarios = 0, images = 0, quads = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    REQUIRE(f.size() > 5);
    const int width = std::stoi(f[1]), height = std::stoi(f[2]);
    const bool subtractive = f[3] == "1";
    ScreenFade fade;
    for (size_t k = 4; k < f.size(); ++k) {
      const size_t eq = f[k].find('=');
      REQUIRE(eq != std::string::npos);
      const std::string op = f[k].substr(0, eq), expected = f[k].substr(eq + 1);
      const std::vector<std::string> p = split(op, ':');
      INFO("scenario " << f[0] << " operation " << (k - 3) << ": " << op);
      if (p[0] == "C") {
        const bool armed = fade.startColorFade(std::stoi(p[1]), static_cast<uint32_t>(std::stoul(p[2], nullptr, 16)), std::stoi(p[3]), std::stoi(p[4]));
        CHECK(std::string(armed ? "1" : "0") == expected);
      } else if (p[0] == "M") {
        fade.setMode(std::stoi(p[1]));
      } else if (p[0] == "Z") {
        fade.reset();
      } else {
        const std::vector<ScreenFade::Overlay> out = fade.render(fromBits(static_cast<uint32_t>(std::stoul(p[1], nullptr, 16))), width, height, subtractive);
        const std::string got = stateText(fade) + "|" + framesText(out);
        CHECK(got == expected);
        ++images;
        quads += out.size();
      }
    }
    ++scenarios;
  }
  CHECK(scenarios == 90);
  CHECK(images > 2000);
  CHECK(quads > 1000);
}

// By hand (`RenderScreenFadeOverlays`, 640 x 480): a 10-unit fade to black, alpha = ftol(time x 255 / 10), subtractive (2) because
// the color is black; the quad covers the screen; past the duration the time stays at the duration and the quad stays queued.
TEST_CASE("Screen fade: a black fade is subtractive, grows in gray and holds at the end") {
  ScreenFade fade;
  CHECK(fade.beginColorFade(0, 10, 0));
  uint32_t last = 0;
  for (int i = 0; i < 14; ++i) {
    const auto out = fade.render(1.0f, 640, 480);
    REQUIRE(out.size() == 1);
    CHECK(out[0].priority == 9);
    CHECK(out[0].quad.flags == render::kUi2dSubtractive);
    CHECK(out[0].quad.v[2].x == 640);
    CHECK(out[0].quad.v[2].y == 480);
    const uint32_t a = std::min<uint32_t>(255, static_cast<uint32_t>(i * 255 / 10));  // time before the frame: 0, 1, ... 10, then held
    CHECK(out[0].quad.v[0].color == a * 0x010101u);
    last = out[0].quad.v[0].color;
  }
  CHECK(last == 0xFFFFFFu);
  CHECK(fade.type() == 1);  // a fade keeps its last state; it does not clear
  CHECK(fade.elapsed() == 10.0f);
}

// A 15-unit white (additive) flash starts full (255 - 0) then decays; past the duration it clears and nothing more is queued.
// A flash does not replace an armed fade, but it replaces a type 1 fade; a fade replaces nothing.
TEST_CASE("Screen fade: a white flash decays then clears; StartScreenColorFadeOverlay refusals") {
  ScreenFade fade;
  CHECK(fade.startFlash(0xFFFFFF, 15, 0));
  auto out = fade.render(1.0f, 640, 480);
  REQUIRE(out.size() == 1);
  CHECK(out[0].quad.flags == render::kUi2dAdditive);
  CHECK(out[0].quad.v[0].color == 0xFFFFFFu);
  int images = 1;
  while (fade.type() != 0) {
    out = fade.render(1.0f, 640, 480);
    ++images;
    REQUIRE(images < 40);
  }
  CHECK(images == 16);  // time 0 to 15: 16 frames, the last (time 15, alpha 0) clears the flash
  CHECK(out.size() == 1);
  CHECK(out[0].quad.v[0].color == 0u);
  CHECK(fade.render(1.0f, 640, 480).empty());

  CHECK(fade.beginColorFade(0xFF0000, 5, 0));
  CHECK_FALSE(fade.beginColorFade(0, 5, 0));  // a fade does not replace a fade
  CHECK(fade.startFlash(0xFF0000, 5, 0));     // a flash replaces a fade
  CHECK_FALSE(fade.beginColorFade(0, 5, 0));
  CHECK_FALSE(fade.startFlash(0, 5, 0));      // and a flash is not replaced
}

// Any other color is alpha blended: the kept background share is 0x80 | ((255 - a) >> 1), never under half (bit 8 of ~a becomes
// bit 31); the delay holds back the first quad.
TEST_CASE("Screen fade: an ordinary color is alpha blended and the delay holds back the frame") {
  ScreenFade fade;
  CHECK(fade.beginColorFade(0x336699, 10, 2));
  CHECK(fade.render(1.0f, 640, 480).empty());  // delay 2 -> 1
  CHECK(fade.render(1.0f, 640, 480).empty());  // 1 -> 0
  const auto first = fade.render(1.0f, 640, 480);
  REQUIRE(first.size() == 1);
  CHECK(first[0].quad.flags == render::kUi2dAlpha);
  CHECK(first[0].quad.v[0].color == 0xFF336699u);  // a = 0: the whole background is kept
  const auto second = fade.render(5.0f, 640, 480);
  REQUIRE(second.size() == 1);
  CHECK(second[0].quad.v[0].color == (0x336699u | ((0x80u | ((255u - 25u) >> 1)) << 24)));  // time 1: a = ftol(25,5) = 25
  const auto third = fade.render(1.0f, 640, 480);
  REQUIRE(third.size() == 1);
  CHECK((third[0].quad.v[0].color >> 24) == (0x80u | ((255u - 153u) >> 1)));  // time 6: a = 153
}

// Bars (640 x 480: 64 lines): closing darkens the edges (inner a, outer 2a capped), after 60 units both bars are full and stay so;
// reopening reverses the motion and state 0 returns after the duration, drawing nothing on the frame that notices it.
TEST_CASE("Screen fade: 64-line bars close then reopen") {
  ScreenFade fade;
  fade.setMode(0);  // reopening bars that are not closed does nothing
  CHECK(fade.mode() == 0);
  CHECK(fade.render(1.0f, 640, 480).empty());
  fade.setMode(1);
  auto out = fade.render(15.0f, 640, 480);  // time 0
  REQUIRE(out.size() == 2);
  CHECK(out[0].quad.flags == (render::kUi2dGouraud | render::kUi2dSubtractive));
  CHECK(out[0].quad.v[0].y == 416);  // the bottom bar: 480 - 64
  CHECK(out[0].quad.v[2].y == 480);
  CHECK(out[1].quad.v[0].y == 64);   // the top bar
  CHECK(out[1].quad.v[2].y == 0);
  CHECK(out[0].quad.v[0].color == 0u);
  CHECK(out[0].quad.v[2].color == 0u);
  out = fade.render(15.0f, 640, 480);  // time 15: a = ftol(15 x 255 / 60) = 63
  CHECK(out[0].quad.v[0].color == 63u * 0x010101u);
  CHECK(out[0].quad.v[1].color == 63u * 0x010101u);
  CHECK(out[0].quad.v[2].color == 126u * 0x010101u);
  CHECK(out[0].quad.v[3].color == 126u * 0x010101u);
  out = fade.render(30.0f, 640, 480);  // time 30: a = 127 -> 254
  CHECK(out[0].quad.v[2].color == 254u * 0x010101u);
  out = fade.render(1.0f, 640, 480);   // time 60: a = 255, outer capped
  CHECK(out[0].quad.v[0].color == 255u * 0x010101u);
  CHECK(out[0].quad.v[2].color == 255u * 0x010101u);
  out = fade.render(1.0f, 640, 480);   // time 61 > 60: full, for good
  CHECK(out[0].quad.v[0].color == 0xFFFFFFu);
  CHECK(out[1].quad.v[2].color == 0xFFFFFFu);
  CHECK(fade.mode() == 3);
  fade.setMode(0);
  CHECK(fade.mode() == 4);
  out = fade.render(30.0f, 640, 480);  // time 0: outer ~0 = 255, inner 127
  CHECK(out[0].quad.v[0].color == 127u * 0x010101u);
  CHECK(out[0].quad.v[2].color == 255u * 0x010101u);
  out = fade.render(31.0f, 640, 480);  // time 30: a = 127, ~a = 128 outer, 64 inner
  CHECK(out[0].quad.v[0].color == 64u * 0x010101u);
  CHECK(out[0].quad.v[2].color == 128u * 0x010101u);
  out = fade.render(1.0f, 640, 480);   // time 61 > 60: state 4 ends without drawing
  CHECK(out.empty());
  CHECK(fade.mode() == 0);
}

// Without subtractive blending the bars are solid black (mode 8, four zero colors); `reset` clears only the type and the state.
TEST_CASE("Screen fade: bars without subtractive blending, and reset") {
  ScreenFade fade;
  fade.setMode(1);
  const auto out = fade.render(1.0f, 640, 480, false);
  REQUIRE(out.size() == 2);
  for (const auto& o : out) {
    CHECK(o.quad.flags == render::kUi2dGouraud);
    for (const auto& v : o.quad.v) CHECK(v.color == 0u);
  }
  CHECK(fade.beginColorFade(0xABCDEF, 9, 3));
  fade.reset();
  CHECK(fade.type() == 0);
  CHECK(fade.mode() == 0);
  CHECK(fade.color() == 0xABCDEFu);
  CHECK(fade.duration() == 9.0f);
  CHECK(fade.render(1.0f, 640, 480, false).empty());
}
