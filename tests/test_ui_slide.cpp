#include <doctest/doctest.h>

#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "game/ui_objects.h"

using namespace omikron::game::ui;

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

float floatFromBits(const std::string& hex) {
  const uint32_t bits = static_cast<uint32_t>(std::stoul(hex, nullptr, 16));
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}

std::string bitsOf(float f) {
  uint32_t bits;
  std::memcpy(&bits, &f, 4);
  char buffer[16];
  std::snprintf(buffer, sizeof buffer, "%08x", bits);
  return buffer;
}

// Page state as the generator writes it: x, y, start, delta, duration, progress (float bits), flags +0x48 and +0x4C.
std::string pageState(const Class& c) {
  std::ostringstream out;
  out << c.x << ',' << c.y << ',' << c.startX << ',' << c.startY << ',' << c.deltaX << ',' << c.deltaY << ',' << bitsOf(c.duration) << ',' << bitsOf(c.progress) << ',' << std::hex << c.f48 << ',' << c.f4c;
  return out.str();
}

void load(Class& c, const std::string& s) {
  const std::vector<std::string> v = split(s, ',');
  REQUIRE(v.size() == 10);
  c.x = static_cast<int16_t>(std::stoi(v[0]));
  c.y = static_cast<int16_t>(std::stoi(v[1]));
  c.startX = static_cast<int16_t>(std::stoi(v[2]));
  c.startY = static_cast<int16_t>(std::stoi(v[3]));
  c.deltaX = static_cast<int16_t>(std::stoi(v[4]));
  c.deltaY = static_cast<int16_t>(std::stoi(v[5]));
  c.duration = floatFromBits(v[6]);
  c.progress = floatFromBits(v[7]);
  c.f48 = static_cast<uint32_t>(std::stoul(v[8], nullptr, 16));
  c.f4c = static_cast<uint32_t>(std::stoul(v[9], nullptr, 16));
}

}  // namespace

// Machine code of `StartDirectionalSlide` / `StartObjectMoveTween` and the start of `RenderUiElementSubtree`
// (tools/gen_ui_slide_golden.py) over 400 scenarios of slides and drawn frames.
TEST_CASE("UI: page slide animation matches the original machine code") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/ui_slide_golden.tsv");
  REQUIRE(in.good());
  size_t scenarios = 0, slides = 0, steps = 0, moving = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    REQUIRE(f.size() == 5);
    System ui;
    const int first = ui.classAt(0x4DD438), second = ui.classAt(0x4CF420);
    REQUIRE(first >= 0);
    REQUIRE(second >= 0);
    const bool both = f[1] == "1";
    const std::vector<std::string> initial = split(f[2], ';');
    load(ui.cls(first), initial[0]);
    load(ui.cls(second), initial[1]);
    const std::vector<std::string> ops = split(f[3], '|'), states = split(f[4], '|');
    REQUIRE(ops.size() == states.size());
    for (size_t i = 0; i < ops.size(); ++i) {
      if (ops[i] == "R") {
        ui.stepPage(first);  // `RenderUiElementSubtree`: current page, then (two pages) the other
        if (both) ui.stepPage(second);
        ++steps;
      } else {
        const std::vector<std::string> a = split(ops[i], ':');
        const int cls = ui.classAt(static_cast<uint32_t>(std::stoul(a[1], nullptr, 16)));
        ui.startDirectionalSlide(cls, std::stoi(a[2]), floatFromBits(a[3]), static_cast<uint32_t>(std::stoul(a[4], nullptr, 16)));
        ++slides;
      }
      const std::string got = pageState(ui.cls(first)) + ";" + pageState(ui.cls(second));
      CHECK_MESSAGE(got == states[i], "scenario " << f[0] << ", operation " << i << " (" << ops[i] << ")");
      if ((ui.cls(first).f4c & 0x8000) != 0) ++moving;
    }
    ++scenarios;
  }
  CHECK(scenarios >= 400);
  CHECK(slides > 400);
  CHECK(steps > 800);
  CHECK(moving > 200);
}
