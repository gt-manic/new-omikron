#include <doctest/doctest.h>

#include <cstdint>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "game/combination_locks.h"
#include "game/i2d.h"
#include "game/multiplan_screen.h"
#include "game/options_screen.h"
#include "game/pause_menu.h"
#include "game/shop_screen.h"
#include "game/sneak.h"
#include "game/terminal_screen.h"
#include "game/ui_objects.h"

// UI screen layout: the static tables of `Runtime.exe` give the INITIAL positions; the open and page-switch functions rewrite them.
// `ui_layout_golden.tsv` (tools/gen_ui_layout_golden.py) records what the original machine code writes into the elements
// (box, color, layer, copy origins, text, font, child page, object, flags) when it runs the same steps. This test replays each step
// on the port and compares EVERY field of EVERY element: those the original did not write must still hold their initial value.
// Object lists (`ApplyObjectListSelectionRender`) are not run on the machine-code side, so for the Sneak, shops and Multiplan only
// the layout is compared (not the flags or the row object index).

using namespace omikron::game;

namespace {

struct Field {
  const char* name;
  bool layout;  // true: compared in every scenario
};
constexpr Field kFields[] = {{"x", true},  {"y", true},    {"w", true},  {"h", true},  {"r", true},   {"g", true},   {"b", true},     {"layer", true},  {"litx", true},  {"lity", true},
                             {"dimx", true}, {"dimy", true}, {"id", true}, {"type", true}, {"child", false}, {"f30", false}, {"f34", false}, {"f38", false}, {"index", false}};

uint32_t fieldValue(const ui::System& system, int index, const std::string& name) {
  const ui::Element& e = system.element(index);
  if (name == "x") return static_cast<uint16_t>(e.x);
  if (name == "y") return static_cast<uint16_t>(e.y);
  if (name == "w") return static_cast<uint16_t>(e.w);
  if (name == "h") return static_cast<uint16_t>(e.h);
  if (name == "r") return e.colorR;
  if (name == "g") return e.colorG;
  if (name == "b") return e.colorB;
  if (name == "layer") return e.layer;
  if (name == "litx") return static_cast<uint16_t>(e.litX);
  if (name == "lity") return static_cast<uint16_t>(e.litY);
  if (name == "dimx") return static_cast<uint16_t>(e.dimX);
  if (name == "dimy") return static_cast<uint16_t>(e.dimY);
  if (name == "id") return e.id;
  if (name == "type") return e.type & 0xFF;
  if (name == "child") return e.child < 0 ? 0 : system.cls(e.child).address;
  if (name == "f30") return e.f30;
  if (name == "f34") return e.f34;
  if (name == "f38") return e.f38;
  return static_cast<uint32_t>(e.listIndex);  // "index"
}

// A scenario is a sequence of steps on one system.
struct Golden {
  // step (scenario:step) -> (element address, field) -> value; in file order
  std::vector<std::string> order;
  std::map<std::string, std::map<std::pair<uint32_t, std::string>, uint32_t>> steps;
};

Golden loadGolden() {
  Golden g;
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/ui_layout_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string> f;
    std::stringstream ss(line);
    std::string item;
    while (std::getline(ss, item, '\t')) f.push_back(item);
    REQUIRE(f.size() == 4);
    if (!g.steps.count(f[0])) g.order.push_back(f[0]);
    auto& step = g.steps[f[0]];
    if (f[1] != "-") step[{static_cast<uint32_t>(std::stoul(f[1], nullptr, 16)), f[2]}] = static_cast<uint32_t>(std::stoull(f[3]));
  }
  return g;
}

std::vector<std::string> stepsOf(const Golden& g, const std::string& scenario) {
  std::vector<std::string> out;
  for (const std::string& s : g.order) {
    if (s.compare(0, scenario.size() + 1, scenario + ":") == 0) out.push_back(s.substr(scenario.size() + 1));
  }
  return out;
}

// Compares the system state to the original's at the given step; returns the number of mismatches.
int compare(const Golden& g, const ui::System& system, const ui::System& fresh, const std::string& scenario, const std::string& step, bool layoutOnly) {
  const auto& expected = g.steps.at(scenario + ":" + step);
  int bad = 0;
  for (int i = 0; i < ui::kElementDefCount; ++i) {
    const uint32_t address = ui::kElementDefs[i].address;
    for (const Field& f : kFields) {
      if (layoutOnly && !f.layout) continue;
      const auto it = expected.find({address, f.name});
      const uint32_t want = it != expected.end() ? it->second : fieldValue(fresh, i, f.name);
      const uint32_t got = fieldValue(system, i, f.name);
      if (want != got) {
        ++bad;
        if (bad <= 12) {
          std::ostringstream m;
          m << scenario << ":" << step << ": element 0x" << std::hex << address << " field " << f.name << ": original " << std::dec << static_cast<int32_t>(want) << ", port " << static_cast<int32_t>(got);
          MESSAGE(m.str());
        }
      }
    }
  }
  return bad;
}

constexpr uint32_t kKeyLeft = 0x1, kKeyRight = 0x2, kKeyUp = 0x4, kKeyDown = 0x8;

}  // namespace

TEST_CASE("UI layout: options (modes 0 and 1) and each page match the original machine code") {
  const Golden g = loadGolden();
  const std::map<std::string, uint32_t> pages = {{"display", 0x4DD4A0}, {"audio", 0x4DD508}, {"game", 0x4DD570}, {"controls", 0x4DD5D8}, {"redefine", 0x4DD640}, {"adventure", 0x4DD6A8}, {"swim", 0x4DD710},
                                                  {"shoot", 0x4DD778}, {"fight", 0x4DD7E0}, {"controller", 0x4DD848}, {"device", 0x4DD8B0}, {"confirm", 0x4DD3D0}, {"main", 0x4DD438}};
  const ui::System fresh;
  for (const int mode : {0, 1}) {
    const std::string scenario = "options" + std::to_string(mode);
    ui::System system;
    OptionsScreen::Host host;
    OptionsScreen options(system, host);
    options.showEngineOptions(false);  // the original's pages (engine options are tested separately)
    ui::Instance inst;
    inst.screen = 0x23;
    inst.mode = mode;
    int bad = 0;
    for (const std::string& step : stepsOf(g, scenario)) {
      if (step == "init") options.initialize(inst);
      else system.switchClass(inst, system.classAt(pages.at(step)));
      bad += compare(g, system, fresh, scenario, step, false);
    }
    CHECK_MESSAGE(bad == 0, scenario << ": " << bad << " mismatches");
  }
}

TEST_CASE("UI layout: Sneak (modes 0 and 1) and each tab match the original machine code") {
  const Golden g = loadGolden();
  const std::map<std::string, uint32_t> tabs = {{"identity", 0x4DED80}, {"slider", 0x4DEDE8}, {"inventory", 0x4DEE50}, {"memory", 0x4DEF88}, {"options", 0x4DF058}, {"quit", 0x4DF0C0},
                                               {"useon", 0x4DEEB8}, {"memorydetail", 0x4DEFF0}, {"preview", 0x4DEF20}, {"identity2", 0x4DED80}};
  const ui::System fresh;
  for (const int mode : {0, 1}) {
    const std::string scenario = "sneak" + std::to_string(mode);
    ui::System system;
    Sneak::Host host;
    Sneak sneak(system, host);
    ui::Instance inst;
    inst.screen = 9;
    int bad = 0;
    for (const std::string& step : stepsOf(g, scenario)) {
      if (step == "init") sneak.initialize(inst, mode);
      else system.switchClass(inst, system.classAt(tabs.at(step)));
      bad += compare(g, system, fresh, scenario, step, true);
    }
    CHECK_MESSAGE(bad == 0, scenario << ": " << bad << " mismatches");
  }
}

TEST_CASE("UI layout: videophone (InitializeSneakDeviceScreen mode 2) matches the original machine code") {
  const Golden g = loadGolden();
  const ui::System fresh;
  CharacterGlobals globals;
  I2dScreens::Host host;
  host.globals = &globals;
  I2dScreens screens(globals, host);
  REQUIRE(screens.open(0x00));
  CHECK(compare(g, screens.ui(), fresh, "sneak2", "init", true) == 0);
}

TEST_CASE("UI layout: shops (ten variants) match the original machine code") {
  const Golden g = loadGolden();
  const ui::System fresh;
  for (int variant = 0; variant < 10; ++variant) {
    const std::string scenario = "shop" + std::to_string(variant);
    ui::System system;
    Sneak::Host host;
    ShopScreen shop(system, host);
    ui::Instance inst;
    inst.screen = 0x14 + variant;
    inst.mode = variant;
    shop.initialize(inst);
    CHECK_MESSAGE(compare(g, system, fresh, scenario, "init", true) == 0, scenario);
  }
}

TEST_CASE("UI layout: Multiplan and its buttons match the original machine code") {
  const Golden g = loadGolden();
  const ui::System fresh;
  ui::System system;
  Sneak::Host host;
  MultiplanScreen multiplan(system, host);
  ui::Instance inst;
  inst.screen = 2;
  multiplan.initialize(inst);
  int bad = compare(g, system, fresh, "multiplan", "init", true);
  const uint32_t keys[] = {kKeyDown, kKeyDown, kKeyDown, kKeyUp, kKeyDown, kKeyDown};
  for (size_t i = 0; i < 6; ++i) {
    inst.keys = keys[i];
    system.call(0x004b09a0, inst, system.widgetAt(0x004e53a0));
    bad += compare(g, system, fresh, "multiplan", "key" + std::to_string(i + 1), true);
  }
  CHECK(bad == 0);
}

TEST_CASE("UI layout: main-menu family (terminal, Fsim, morgue, archives, Surv) matches the original machine code") {
  const Golden g = loadGolden();
  const ui::System fresh;
  const std::vector<std::pair<std::string, int>> screens = {{"term", 0x05}, {"fsim", 0x0B}, {"morgue", 0x13}, {"archives", 0x12}, {"surverror", 0x0F}, {"survkit", 0x10}};
  for (const auto& [label, id] : screens) {
    const std::string scenario = "terminal-" + label;
    ui::System system;
    int scriptState = -1;
    TerminalScreen terminal(system, scriptState);
    ui::Instance inst;
    inst.screen = id;
    terminal.initialize(inst, id);
    int bad = compare(g, system, fresh, scenario, "init", false);
    const uint32_t keys[] = {kKeyDown, kKeyDown, kKeyRight, kKeyUp, kKeyLeft};
    for (size_t i = 0; i < 5; ++i) {
      inst.keys = keys[i];
      system.call(0x004af300, inst, system.widgetAt(0x004e3fe0));
      bad += compare(g, system, fresh, scenario, "key" + std::to_string(i + 1), false);
    }
    system.switchClass(inst, system.classAt(0x004e4170));
    bad += compare(g, system, fresh, scenario, "detail", false);
    CHECK_MESSAGE(bad == 0, scenario << ": " << bad << " mismatches");
  }
  {  // the same screens one after another
    ui::System system;
    int scriptState = -1;
    TerminalScreen terminal(system, scriptState);
    ui::Instance inst;
    int bad = 0;
    for (const auto& [label, id] : screens) {
      inst.screen = id;
      terminal.initialize(inst, id);
      bad += compare(g, system, fresh, "terminal-chain", label, false);
    }
    CHECK_MESSAGE(bad == 0, "chain: " << bad << " mismatches");
  }
}

TEST_CASE("UI layout: combination locks (Xachen, Den, Gandhar) match the original machine code") {
  const Golden g = loadGolden();
  const ui::System fresh;
  {
    ui::System system;
    int scriptState = -1;
    CombinationLocks locks(system, scriptState);
    ui::Instance inst;
    inst.screen = 0x0E;
    locks.initialize(inst, 0x0E);
    int bad = compare(g, system, fresh, "xachen", "init", false);
    const uint32_t selectors[] = {0x4E4380, 0x4E43C8, 0x4E4410, 0x4E4458}, dials[] = {0x4E44D0, 0x4E4518, 0x4E4560, 0x4E45A8};
    const int target[] = {0xA, 0xE, 7, 9};
    system.call(0x004af9d0, inst, system.elementAt(selectors[0]));
    bad += compare(g, system, fresh, "xachen", "rotate0", false);
    for (int k = 0; k < 4; ++k) {
      for (int guard = 0; guard < 20 && system.element(system.elementAt(dials[k])).listIndex != target[k]; ++guard) system.call(0x004af9d0, inst, system.elementAt(selectors[k]));
      bad += compare(g, system, fresh, "xachen", "dial" + std::to_string(k), false);
    }
    CHECK_MESSAGE(bad == 0, "Xachen: " << bad << " mismatches");
  }
  {
    ui::System system;
    int scriptState = -1;
    CombinationLocks locks(system, scriptState);
    ui::Instance inst;
    inst.screen = 0x0D;
    locks.initialize(inst, 0x0D);
    int bad = compare(g, system, fresh, "den", "init", false);
    const std::vector<std::pair<uint32_t, int>> plan = {{kKeyDown, 7}, {kKeyRight, 1}, {kKeyDown, 2}, {kKeyRight, 1}, {kKeyDown, 1}, {kKeyRight, 1}, {kKeyDown, 3}};
    int step = 0;
    for (const auto& [key, times] : plan) {
      for (int n = 0; n < times; ++n) {
        inst.keys = key;
        system.call(0x004afbe0, inst, system.widgetAt(0x004e4970));
        bad += compare(g, system, fresh, "den", "key" + std::to_string(++step), false);
      }
    }
    inst.keys = kKeyUp;
    system.call(0x004afbe0, inst, system.widgetAt(0x004e4970));
    bad += compare(g, system, fresh, "den", "up", false);
    CHECK_MESSAGE(bad == 0, "Den: " << bad << " mismatches");
  }
  {
    ui::System system;
    int scriptState = -1;
    CombinationLocks locks(system, scriptState);
    ui::Instance inst;
    inst.screen = 0x0C;
    locks.initialize(inst, 0x0C);
    int bad = compare(g, system, fresh, "gandhar", "init", false);
    const std::vector<std::pair<int, int>> cells = {{0, 5}, {1, 3}, {4, 2}, {5, 4}};
    int row = 0, col = 0, step = 0;
    const auto move = [&](uint32_t key) {
      inst.keys = key;
      system.call(0x004afe90, inst, system.widgetAt(0x004e4c98));
      bad += compare(g, system, fresh, "gandhar", "move" + std::to_string(++step), false);
    };
    for (const auto& [r, c] : cells) {
      while (col < c) {
        ++col;
        move(kKeyRight);
      }
      while (col > c) {
        --col;
        move(kKeyLeft);
      }
      while (row < r) {
        ++row;
        move(kKeyDown);
      }
      system.call(0x004aff90, inst, system.elementAt(0x004e4b18));
      bad += compare(g, system, fresh, "gandhar", "place" + std::to_string(++step), false);
    }
    CHECK_MESSAGE(bad == 0, "Gandhar: " << bad << " mismatches");
  }
}

// Pause: `InitializePauseMenuScreen` run in the emulator, alone in the pool (`CountActiveObjects` < 2: both classes get
// 0x40000800) then over another screen, and its two pages. The golden also holds the +0x48 / +0x4C flags of both classes
// (rows under the class address) and the focus index of both widgets.
TEST_CASE("UI layout: pause menu (alone, then over another screen) and its two pages match the original machine code") {
  const Golden g = loadGolden();
  const ui::System fresh;
  for (const auto& [label, active] : std::vector<std::pair<std::string, int>>{{"alone", 1}, {"over", 2}}) {
    const std::string scenario = "pause-" + label;
    ui::System system;
    PauseMenu::Host host;
    bool suspended = false;
    PauseMenu pause(system, host, suspended);
    ui::Instance inst;
    inst.screen = 0x1F;
    int bad = 0;
    for (const std::string& step : stepsOf(g, scenario)) {
      if (step == "init") pause.initialize(inst, active);
      else system.switchClass(inst, system.classAt(step == "confirm" ? 0x4E2730 : 0x4E26C8));
      bad += compare(g, system, fresh, scenario, step, false);
      const auto& expected = g.steps.at(scenario + ":" + step);
      for (const uint32_t cls : {0x4E26C8u, 0x4E2730u}) {
        CHECK_MESSAGE(expected.at({cls, "f48"}) == system.cls(system.classAt(cls)).f48, scenario << ":" << step << ": class +0x48 flags " << std::hex << cls);
        CHECK_MESSAGE(expected.at({cls, "f4c"}) == system.cls(system.classAt(cls)).f4c, scenario << ":" << step << ": class +0x4C flags " << std::hex << cls);
      }
      for (const uint32_t widget : {0x4E2530u, 0x4E2638u})
        CHECK_MESSAGE(expected.at({widget, "windex"}) == static_cast<uint32_t>(system.widget(system.widgetAt(widget)).index), scenario << ":" << step << ": widget focus index " << std::hex << widget);
    }
    CHECK_MESSAGE(bad == 0, scenario << ": " << bad << " mismatches");
    CHECK(suspended);
  }
}
