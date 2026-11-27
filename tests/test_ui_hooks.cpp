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
#include "game/save_slot_text.h"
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

}  // namespace

// Start menu hooks (`DrawUiListEntries`, `DrawUiListHighlight`, `DrawSaveSlotEntryText`, `DrawUiSaveThumbnail`): the port
// against the original machine code on 1,800 states (tools/gen_ui_hooks_golden.py).
TEST_CASE("Corpus: save list hooks match the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto loaded = FontSet::load(files);
  REQUIRE(loaded.ok());
  std::map<int, TextObject> objects;
  for (const auto& [screen, name] : std::map<int, std::string>{{0x1D, "Menu"}, {0x1E, "Save"}}) {
    const auto bytes = files.read("IAM/" + name);
    REQUIRE_MESSAGE(bytes.ok(), name);
    objects[screen] = TextObject{bytes.value()};
  }
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/ui_hooks_golden.tsv");
  REQUIRE(in.good());
  std::map<std::string, size_t> perHook, withCommands;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    REQUIRE(f.size() == 29);
    const std::string hook = f[1].substr(0, f[1].find(':'));
    const uint32_t hookElement = static_cast<uint32_t>(std::stoul(f[1].substr(f[1].find(':') + 1), nullptr, 16));
    const int screen = std::stoi(f[2], nullptr, 16);
    System ui;
    const std::map<std::string, uint32_t> addresses = {{"entries", 0x4CEB70}, {"highlight", 0x4CEB00}, {"entry_text", 0x4CE840}, {"thumbnail", 0x4CEAB8}};
    const int index = ui.elementAt(hook == "arrows" || hook == "indicator" ? hookElement : addresses.at(hook));
    REQUIRE(index >= 0);
    UiElementView e;
    e.display = kElementDisplay[index];
    e.f30 = static_cast<uint32_t>(std::stoul(f[20]));
    e.f34 = static_cast<uint32_t>(std::stoul(f[21]));
    e.f38 = static_cast<uint32_t>(std::stoul(f[22]));
    ui.element(ui.elementAt(0x4CEBB8)).f34 = 0x400C0000;
    ui.element(ui.elementAt(0x4CEBB8)).f38 = 0;

    Ui2dList list;
    UiDrawEnv env;
    env.list = &list;
    env.text.fonts = &loaded.value();
    env.text.screen.width = std::stoi(f[3]);
    env.text.screen.height = std::stoi(f[4]);
    env.text.timer1 = f[5] == "1";
    env.timer2 = static_cast<uint8_t>(std::stoi(f[6]));
    env.text.textObject = &objects[screen];
    std::vector<TextCall> calls;
    env.text.calls = &calls;
    const PagePosition page = {static_cast<int16_t>(std::stoi(f[7])), static_cast<int16_t>(std::stoi(f[8]))};

    UiHookState h;
    h.ui = &ui;
    h.screen = screen;
    h.selected = std::stoi(f[9]);
    h.window = std::stoi(f[10]);
    h.uniqueNames = std::stoi(f[11]);
    h.maxIndex = std::stoi(f[12]);
    h.cursor = std::stoi(f[13]);
    h.typedName = f[14];
    h.buttonsFocused = f[19] == "1";
    h.thumbnailImage = 7;
    const TextObject* object = &objects[screen];
    h.textLine = [object](int lineIndex) { return textLineByIndex(object, lineIndex, -1); };
    std::vector<SaveSlotDetails> slots;
    if (!f[24].empty()) {
      for (const std::string& s : split(f[24], ';')) {
        const std::vector<std::string> p = split(s, '|');
        slots.push_back({std::stoi(p[0]), std::stoi(p[1]), p[2]});
      }
    }
    SlotListView view;
    view.screen = screen;
    view.selected = h.selected;
    view.sameCount = std::stoi(f[16]);
    view.currentName = f[15];
    view.unitsPerHour = std::stoi(f[17]);
    view.textLine = h.textLine;
    view.nthSlot = [&slots](const std::string&, int n) -> const SaveSlotDetails* { return n >= 0 && n < static_cast<int>(slots.size()) ? &slots[static_cast<size_t>(n)] : nullptr; };
    h.entryText = [&](int entry) {
      SlotListView v = view;
      v.selected = entry;
      return formatUiListEntryText(v);
    };
    if (hook == "arrows") {
      drawUiDirectionArrows(e, page, env);
    } else if (hook == "indicator") {
      drawUiArrowIndicator(e, page, env);
    } else {
      REQUIRE(runPreDrawHook(hook == "entries" ? 0x0047b180 : hook == "highlight" ? 0x0047b470 : hook == "entry_text" ? 0x0047a510 : 0x00477e00, e, page, env, h));
    }

    std::vector<uint8_t> events;
    const auto append32 = [&](int32_t v) {
      const auto* b = reinterpret_cast<const uint8_t*>(&v);
      events.insert(events.end(), b, b + 4);
    };
    size_t commands = 0;
    for (const Ui2dList::Command* c : list.insertionOrder()) {
      ++commands;
      if (const auto* q = std::get_if<render::Ui2dQuad>(&c->payload)) {
        events.push_back('Q');
        for (int k : {0, 1, 2, 3}) {
          append32(q->v[static_cast<size_t>(k)].x);
          append32(q->v[static_cast<size_t>(k)].y);
        }
        append32(static_cast<int32_t>(q->v[0].color));
        append32(static_cast<int32_t>(q->flags));
        append32(c->priority);
      } else if (const auto* t = std::get_if<render::Ui2dTriangle>(&c->payload)) {
        events.push_back('P');
        for (int k : {0, 1, 2}) {
          append32(t->v[static_cast<size_t>(k)].x);
          append32(t->v[static_cast<size_t>(k)].y);
        }
        append32(static_cast<int32_t>(t->v[0].color));
        append32(static_cast<int32_t>(t->flags));
        append32(c->priority);
      } else if (const auto* b = std::get_if<render::Ui2dBlit>(&c->payload)) {
        events.push_back('T');  // the thumbnail: the only blit among the hooks
        for (int32_t v : {b->dst.left, b->dst.top, b->dst.right, b->dst.bottom}) append32(v);
        append32(c->priority);
      }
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
    const std::string where = "case " + f[0] + " " + hook;
    CHECK_MESSAGE(fnv(events) == std::stoull(f[25], nullptr, 16), where << ": commands differ");
    CHECK_MESSAGE(text.size() == std::stoull(f[28]), where << ": text of " << text.size() << " bytes");
    CHECK_MESSAGE(fnv(text) == std::stoull(f[27], nullptr, 16), where << ": text calls differ");
    if (hook != "arrows" && hook != "indicator") CHECK_MESSAGE((ui.element(ui.elementAt(0x4CEBB8)).f34 & 0x40000001u) == static_cast<uint32_t>(std::stoul(f[23])), where << ": arrow flags");
    ++perHook[hook];
    if (commands > 0) ++withCommands[hook];
  }
  for (const auto& [hook, count] : perHook) CHECK_MESSAGE(count == 300, hook);
  CHECK(withCommands["arrows"] > 100);
  CHECK(withCommands["indicator"] > 50);
  CHECK(withCommands["entries"] > 100);
  CHECK(withCommands["highlight"] > 200);
  CHECK(withCommands["thumbnail"] > 10);
}
