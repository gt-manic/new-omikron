#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/ui_providers.h"
#include "game/ui_text.h"

using namespace omikron;
using namespace omikron::game::ui;

namespace {

uint64_t fnv(const std::string& s) {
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

// Sneak clock and stat 4 text providers: the original machine code on 700 cases (tools/gen_ui_providers_golden.py) against the port.
TEST_CASE("Corpus: clock and stat text providers match the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto bytes = files.read("IAM/Sneak");
  REQUIRE(bytes.ok());
  const TextObject object{bytes.value()};
  int element = -1;
  for (int k = 0; k < kElementDefCount; ++k) {
    if (kElementDefs[k].address == 0x4E3840) element = k;
  }
  REQUIRE(element >= 0);

  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/ui_providers_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  size_t clocks = 0, stats = 0, helps = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    std::string text;
    uint64_t expectedHash;
    size_t expectedSize;
    if (f[0] == "clock") {
      REQUIRE(f.size() == 7);
      text = formatSneakClockText(static_cast<uint32_t>(std::stoul(f[2])), static_cast<uint32_t>(std::stoul(f[3])), std::stoi(f[4]));
      expectedHash = std::stoull(f[5], nullptr, 16);
      expectedSize = std::stoul(f[6]);
      ++clocks;
    } else if (f[0] == "help") {
      REQUIRE(f.size() == 10);
      CHECK_MESSAGE(menuEntryHelpLine(std::stoi(f[2]), f[3] == "1", f[4] == "1", f[5] == "1", std::stoi(f[6])) == std::stoi(f[7]), "help " << f[1]);
      ++helps;
      continue;
    } else {
      REQUIRE(f.size() == 8);
      UiElementView e;
      e.display = kElementDisplay[element];
      e.f30 = static_cast<uint32_t>(std::stoul(f[3]));
      e.f34 = static_cast<uint32_t>(std::stoul(f[4]));
      e.f38 = static_cast<uint32_t>(std::stoul(f[5]));
      e.textIndex = static_cast<int16_t>(kElementDefs[element].id & 0xFFFF);
      text = formatCharacterStatText(copyUiElementDisplayText(&object, e), std::stoi(f[2]));
      expectedHash = std::stoull(f[6], nullptr, 16);
      expectedSize = std::stoul(f[7]);
      ++stats;
    }
    CHECK_MESSAGE(fnv(text) == expectedHash, f[0] << " " << f[1] << ": " << text);
    CHECK(text.size() == expectedSize);
  }
  CHECK(clocks == 200);
  CHECK(stats == 100);
  CHECK(helps == 400);
}
