#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

#include "core/game_files.h"
#include "game/key_names.h"
#include "game/ui_hooks.h"

using namespace omikron;
using namespace omikron::game;
using namespace omikron::game::ui;
using omikron::render::Ui2dList;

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

// The generator's `MapVirtualKeyA(code, 1)` (`virtual_key` in tools/gen_ui_options_golden.py).
int syntheticVirtualKey(uint32_t code) { return code % 7 != 0 ? static_cast<int>((code * 5 + 3) & 0xFF) : 0; }

}  // namespace

// `GetKeyNameFromScanCode`: table lookup; a character label is replaced by the virtual key, then by the keyboard layout.
TEST_CASE("Key names: the original table") {
  KeyNameHost host;
  host.virtualKey = syntheticVirtualKey;
  CHECK(keyNameFromScanCode(1, 1, host) == "Esc");
  CHECK(keyNameFromScanCode(1, 0x1C, host) == "Return");
  CHECK(keyNameFromScanCode(3, 12, host) == "Mouse Bt0");
  CHECK(keyNameFromScanCode(2, 48, host) == "JoyPad Bt0");
  CHECK(keyNameFromScanCode(1, 12345, host).empty());
  CHECK(keyNameFromScanCode(2, 12, host) == "JoyPad RX");
  CHECK(keyNameFromScanCode(2, 0x3A, host) == "JoyPad LT");  // addition: the triggers (game/joystick), outside the table
  CHECK(keyNameFromScanCode(2, 0x3B, host) == "JoyPad RT");
  CHECK(keyNameFromScanCode(1, 0x3A, host) != "JoyPad LT");
  CHECK(keyNameFromScanCode(3, 0, host).empty());  // family 3 has no code 0 (the mouse starts at 12)
  host.layout = 9;
  CHECK(keyNameFromScanCode(1, 0x0C, host) == "-");  // layout 9 lists this code
  CHECK(keyNameFromScanCode(1, 0x10, host) == std::string(1, static_cast<char>(syntheticVirtualKey(0x10))));  // otherwise the virtual key
  host.layout = 0xC;
  CHECK(keyNameFromScanCode(1, 0x0C, host) == ")");
  CHECK(keyNameFromScanCode(1, 0x1D, host) == "Left Control");  // a long label is kept
  KeyNameHost plain;  // `usVirtualKey`: letters and digits of a US layout
  CHECK(keyNameFromScanCode(1, 0x10, plain) == "Q");
  CHECK(keyNameFromScanCode(1, 0x02, plain) == "1");
  CHECK(keyNameFromScanCode(1, 0x39, plain) == "Space");
}

// The machine code of `RenderUiElementText` (tools/gen_ui_options_golden.py) on 1500 option cell states, against the port.
TEST_CASE("Corpus: options screen cell text matches the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto loaded = FontSet::load(files);
  REQUIRE(loaded.ok());
  const auto bytes = files.read("IAM/Options");
  REQUIRE(bytes.ok());
  const TextObject object{bytes.value()};
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/ui_options_golden.tsv");
  REQUIRE(in.good());
  std::map<int, size_t> categories, withCommands, withText;
  size_t rows = 0, withModes = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    REQUIRE(f.size() == 29);
    System ui;
    const uint32_t slot = static_cast<uint32_t>(std::stoul(f[1], nullptr, 16));
    const int index = ui.elementAt(slot);
    REQUIRE(index >= 0);
    UiElementView e;
    e.display = kElementDisplay[index];
    e.address = slot;
    e.display.x = static_cast<int16_t>(std::stoi(f[7]));
    e.display.y = static_cast<int16_t>(std::stoi(f[8]));
    e.display.w = static_cast<int16_t>(std::stoi(f[9]));
    e.display.h = static_cast<int16_t>(std::stoi(f[10]));
    e.display.layer = static_cast<uint8_t>(std::stoi(f[11]));
    e.display.font = static_cast<uint8_t>(std::stoi(f[12]));
    e.display.colorR = static_cast<uint8_t>(std::stoi(f[13]));
    e.display.colorG = static_cast<uint8_t>(std::stoi(f[14]));
    e.display.colorB = static_cast<uint8_t>(std::stoi(f[15]));
    e.f30 = static_cast<uint32_t>(std::stoul(f[16]));
    e.f34 = static_cast<uint32_t>(std::stoul(f[17]));
    e.f38 = static_cast<uint32_t>(std::stoul(f[18]));
    e.listIndex = std::stoi(f[19]);

    Ui2dList list;
    UiDrawEnv env;
    env.list = &list;
    env.text.fonts = &loaded.value();
    env.text.screen.width = std::stoi(f[2]);
    env.text.screen.height = std::stoi(f[3]);
    env.text.timer1 = f[4] == "1";
    env.text.textObject = &object;
    std::vector<TextCall> calls;
    env.text.calls = &calls;
    const PagePosition page = {static_cast<int16_t>(std::stoi(f[5])), static_cast<int16_t>(std::stoi(f[6]))};

    std::vector<int32_t> words;
    for (const std::string& w : split(f[24], ',')) words.push_back(static_cast<int32_t>(std::stoul(w, nullptr, 16)));
    REQUIRE(words.size() == 35);
    std::vector<std::string> modes;
    const bool hasModes = f[23] != "-";
    if (hasModes) modes = split(f[23], ';');
    KeyNameHost host;
    host.layout = std::stoi(f[21]);
    host.virtualKey = syntheticVirtualKey;

    UiHookState h;
    h.optionWord = [&](int, int word) { return word >= 0 && word < 35 ? words[static_cast<size_t>(word)] : 0; };
    h.optionDeviceMode = std::stoi(f[20]);
    h.keyName = [&](int kind, uint32_t code) { return keyNameFromScanCode(kind, code, host); };
    h.displayModes = [&](int) { return hasModes ? &modes : nullptr; };
    REQUIRE(runPreDrawHook(0x00493380, e, page, env, h));

    std::vector<uint8_t> events;
    const auto append32 = [&](int32_t v) {
      const auto* b = reinterpret_cast<const uint8_t*>(&v);
      events.insert(events.end(), b, b + 4);
    };
    size_t commands = 0;
    for (const Ui2dList::Command* c : list.insertionOrder()) {
      const auto* q = std::get_if<render::Ui2dQuad>(&c->payload);  // text is checked via the text calls; quads are slider bars
      if (q == nullptr) continue;
      ++commands;
      events.push_back('Q');
      for (int k : {0, 1, 2, 3}) {
        append32(q->v[static_cast<size_t>(k)].x);
        append32(q->v[static_cast<size_t>(k)].y);
      }
      for (int k : {0, 1, 2, 3}) append32(static_cast<int32_t>(q->v[static_cast<size_t>(k)].color));
      append32(static_cast<int32_t>(q->flags));
      append32(c->priority);
    }
    std::vector<uint8_t> text;
    for (const TextCall& c : calls) {
      if (c.text.empty()) continue;
      const auto push32 = [&](int32_t v) {
        const auto* b = reinterpret_cast<const uint8_t*>(&v);
        text.insert(text.end(), b, b + 4);
      };
      push32(c.x);
      push32(c.y);
      text.push_back(c.r);
      text.push_back(c.g);
      text.push_back(c.b);
      text.push_back(0);
      push32(c.font);
      push32(static_cast<int32_t>(c.priority));
      text.insert(text.end(), c.text.begin(), c.text.end());
      text.push_back(0);
    }
    const std::string where = "case " + f[0] + " (option " + f[19] + ", category " + std::to_string(words[0]) + ")";
    CHECK_MESSAGE(fnv(events) == std::stoull(f[25], nullptr, 16), where << ": commands differ");
    CHECK_MESSAGE(commands == std::stoull(f[26]), where << ": " << commands << " command(s)");
    CHECK_MESSAGE(text.size() == std::stoull(f[28]), where << ": text of " << text.size() << " bytes");
    CHECK_MESSAGE(fnv(text) == std::stoull(f[27], nullptr, 16), where << ": text calls differ");
    ++rows;
    ++categories[words[0]];
    if (commands > 0) ++withCommands[words[0]];
    if (!text.empty()) ++withText[words[0]];
    if (hasModes) ++withModes;
  }
  CHECK(rows >= 1500);
  for (int category : {0, 1, 2, 3, 4, 5, 6, 7}) CHECK_MESSAGE(categories[category] > 20, "category " << category);
  CHECK(withCommands[1] > 50);  // the slider bars
  for (int category : {0, 2, 3, 5, 6}) CHECK_MESSAGE(withText[category] > 40, "category " << category);
  CHECK(withModes > 20);
}
