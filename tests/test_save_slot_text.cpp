#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/save_slot_text.h"
#include "game/ui_text.h"

using namespace omikron;
using namespace omikron::game;
using namespace omikron::game::ui;

namespace {

uint64_t fnv1a(const std::string& s) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (unsigned char c : s) h = (h ^ c) * 0x100000001B3ull;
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

TEST_CASE("Saves: date and time use the Omikron calendar") {
  CHECK(formatSaveDate(0) == "1 Aqed 7216");
  CHECK(formatSaveDate(52) == "12 Nadim 7216");
  CHECK(formatSaveDate(41 * 13) == "1 Aqed 7217");
  CHECK(formatSaveTime(2630634, 3600000) == "15:05:05");
  CHECK(formatSaveTime(0, 3600000) == "0:00:00");
}

// The machine code of `FormatSaveSlotListText` run on 600 synthetic slot tables, against the port.
TEST_CASE("Corpus: save list text matches the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  std::map<int, TextObject> objects;
  for (const auto& [screen, name] : std::map<int, std::string>{{0x1D, "Menu"}, {0x1E, "Save"}, {5, "Term"}}) {
    const auto bytes = files.read("IAM/" + name);
    REQUIRE_MESSAGE(bytes.ok(), name);
    objects[screen] = TextObject{bytes.value()};
  }
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/save_text_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  size_t cases = 0, quoted = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    REQUIRE(f.size() == 12);
    SlotListView view;
    view.screen = std::stoi(f[1], nullptr, 16);
    view.overwritePage = f[2] == "1";
    view.selected = std::stoi(f[3]);
    view.sameCount = std::stoi(f[4]);
    view.unitsPerHour = std::stoi(f[5]);
    view.currentName = f[6];
    view.typedName = f[7];
    view.padding = static_cast<char>(std::stoi(f[8]));
    std::vector<SaveSlotDetails> slots;
    if (!f[11].empty()) {
      for (const std::string& s : split(f[11], ';')) {
        const std::vector<std::string> p = split(s, '|');
        SaveSlotDetails d;
        d.date = std::stoi(p[0]);
        d.time = std::stoi(p[1]);
        d.label = p[2];
        slots.push_back(d);
      }
    }
    const TextObject* object = &objects[view.screen];
    view.textLine = [object](int index) { return textLineByIndex(object, index, -1); };
    view.nthSlot = [&slots](const std::string&, int n) -> const SaveSlotDetails* { return n >= 0 && n < static_cast<int>(slots.size()) ? &slots[static_cast<size_t>(n)] : nullptr; };
    const std::string text = formatSaveSlotListText(view);
    CHECK_MESSAGE(fnv1a(text) == std::stoull(f[9], nullptr, 16), "case " << f[0] << ": " << text);
    CHECK(text.size() == std::stoul(f[10]));
    ++cases;
    quoted += text.size() > 4;
  }
  CHECK(cases == 600);
  CHECK(quoted > 300);
}
