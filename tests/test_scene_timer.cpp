#include <doctest/doctest.h>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/ui_hooks.h"
#include "game/ui_objects.h"
#include "render/ui_command_list.h"

// `DrawSceneTimerPage` (0x4adad0), the best-times table of I2D screen 0x24 (tag opcode 0x8E), against the original machine code
// (`tools/gen_scene_timer_golden.py`, with the real `IAM\HScore` string table).

using namespace omikron;
using namespace omikron::game;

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

std::vector<uint8_t> fromHex(const std::string& hex) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i + 1 < hex.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoi(hex.substr(i, 2), nullptr, 16)));
  return out;
}

void append32(std::vector<uint8_t>& out, int32_t v) {
  const auto* b = reinterpret_cast<const uint8_t*>(&v);
  out.insert(out.end(), b, b + 4);
}

}  // namespace

TEST_CASE("Scene timer: DrawSceneTimerPage matches the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto loaded = FontSet::load(files);
  REQUIRE(loaded.ok());
  const auto bytes = files.read("IAM/HScore");
  REQUIRE(bytes.ok());
  const ui::TextObject object{bytes.value()};
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/scene_timer_golden.tsv");
  REQUIRE(in.good());
  size_t cases = 0, withMessage = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    REQUIRE(f.size() == 14);
    const std::string where = "case " + f[0];
    ui::System system;
    const int index = system.elementAt(0x4E2280);
    REQUIRE(index >= 0);
    render::Ui2dList list;
    ui::UiDrawEnv env;
    env.list = &list;
    env.text.fonts = &loaded.value();
    env.text.screen.width = std::stoi(f[1]);
    env.text.screen.height = std::stoi(f[2]);
    std::vector<TextCall> calls;
    env.text.calls = &calls;
    env.text.textObject = &object;
    const int pageIndex = std::stoi(f[3]);
    const ui::PagePosition page = {static_cast<int16_t>(std::stoi(f[4])), static_cast<int16_t>(std::stoi(f[5]))};
    ui::UiElementView view = ui::elementView(system, index);
    view.display.x = static_cast<int16_t>(std::stoi(f[6]));
    view.display.y = static_cast<int16_t>(std::stoi(f[7]));
    view.display.w = static_cast<int16_t>(std::stoi(f[8]));
    view.display.h = static_cast<int16_t>(std::stoi(f[9]));
    GameSettings settings;
    const std::vector<uint8_t> table = fromHex(f[10]);
    REQUIRE(table.size() == 5 * GameSettings::kBestTimeSize);
    for (size_t i = 0; i < 5; ++i) {
      GameSettings::BestTime& entry = settings.bestTimes[static_cast<size_t>(pageIndex)][i];
      std::memcpy(entry.name.data(), table.data() + i * GameSettings::kBestTimeSize, 32);
      std::memcpy(&entry.time, table.data() + i * GameSettings::kBestTimeSize + 0x20, 4);
    }
    ui::UiHookState h;
    h.ui = &system;
    h.instanceMode = pageIndex;
    h.settings = &settings;
    h.textLine = [&object](int n) { return ui::textLineByIndex(&object, n, -1); };
    if (f[11] != "-") {
      const std::vector<uint8_t> message = fromHex(f[11]);
      h.messageActive = true;
      h.messageText.assign(message.begin(), message.end());
      ++withMessage;
    }
    REQUIRE(ui::runPreDrawHook(0x004adad0, view, page, env, h));
    std::vector<uint8_t> text;
    for (const TextCall& c : calls) {
      if (c.text.empty()) continue;
      append32(text, c.x);
      append32(text, c.y);
      text.push_back(c.r);
      text.push_back(c.g);
      text.push_back(c.b);
      text.push_back(0);
      append32(text, c.font);
      append32(text, static_cast<int32_t>(c.priority));
      text.insert(text.end(), c.text.begin(), c.text.end());
      text.push_back(0);
    }
    CHECK_MESSAGE(text.size() == std::stoul(f[13]), where << ": text of " << text.size() << " bytes");
    CHECK_MESSAGE(fnv(text) == std::stoull(f[12], nullptr, 16), where << ": text calls differ");
    ++cases;
  }
  CHECK(cases == 240);
  CHECK(withMessage > 100);
}
