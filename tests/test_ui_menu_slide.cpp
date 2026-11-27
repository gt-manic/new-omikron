#include <doctest/doctest.h>

#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "game/i2d.h"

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

std::string describe(const std::vector<ui::System::SlideCall>& log, bool optionsRoot) {
  std::string out;
  for (const auto& call : log) {
    const bool menuPage = call.cls >= 0x4CF218 && call.cls <= 0x4CF488;
    if (!menuPage && !(optionsRoot && call.cls == 0x4DD438)) continue;  // start menu pages (options root also slides on screen 0x23 open)
    uint32_t bits;
    std::memcpy(&bits, &call.duration, 4);
    char buffer[64];
    std::snprintf(buffer, sizeof buffer, "%x:%d:%08x:%08x", call.cls, call.direction, bits, call.flags);
    if (!out.empty()) out += ';';
    out += buffer;
  }
  return out;
}

}  // namespace

// Page slides of the start menu and save screen: the original machine code of each enter / exit handler against the port's callbacks.
TEST_CASE("UI menu slide: start menu page slides match the original machine code") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/ui_menu_slide_golden.tsv");
  REQUIRE(in.good());
  const std::map<uint32_t, uint32_t> pageOf = {{0x479F60, 0x4CF218}, {0x479FB0, 0x4CF218}, {0x47A050, 0x4CF280}, {0x47A1E0, 0x4CF280}, {0x47A6D0, 0x4CF2E8}, {0x47AB30, 0x4CF2E8}, {0x47B710, 0x4CF350},
                                               {0x47B790, 0x4CF350}, {0x47B850, 0x4CF3B8}, {0x47B900, 0x4CF3B8}, {0x47BB40, 0x4CF420}, {0x47BB90, 0x4CF420}, {0x47BBB0, 0x4CF488}, {0x47BBF0, 0x4CF488}};
  size_t rows = 0, withSlides = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    REQUIRE(f.size() == 4);
    CharacterGlobals globals;
    I2dScreens::Host host;
    StartMenu::Host start;
    OptionsScreen::Host options;
    I2dScreens screens{globals, host, &start, nullptr, &options};
    std::vector<ui::System::SlideCall> log;
    screens.ui().slideLog = &log;
    std::string got;
    if (f[0] == "init") {
      REQUIRE(screens.open(0x1D));
      got = describe(log, false);
    } else {
      const uint32_t function = static_cast<uint32_t>(std::stoul(f[0], nullptr, 16));
      ui::Instance inst;
      inst.screen = std::stoi(f[1], nullptr, 16);
      const uint32_t next = static_cast<uint32_t>(std::stoul(f[2], nullptr, 16));
      const int cls = screens.ui().classAt(pageOf.at(function));
      REQUIRE(cls >= 0);
      inst.cls = cls;
      inst.nextCls = next != 0 ? screens.ui().classAt(next) : -1;
      screens.ui().call(function, inst, cls);
      got = describe(log, true);
    }
    CHECK_MESSAGE(got == f[3], "function " << f[0] << ", screen " << f[1] << ", next " << f[2]);
    ++rows;
    if (!f[3].empty()) ++withSlides;
  }
  CHECK(rows >= 79);
  CHECK(withSlides > 30);
}
