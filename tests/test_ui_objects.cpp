#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/ui_draw.h"
#include "game/ui_object_text.h"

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

std::string unhex(const std::string& s) {
  std::string out;
  if (s == "-") return out;
  for (size_t i = 0; i + 1 < s.size(); i += 2) out.push_back(static_cast<char>(std::stoi(s.substr(i, 2), nullptr, 16)));
  return out;
}

// A case's object list: current list, ammo, entries "name (hex):type:flags:quantity:value".
struct Case {
  int list = -1;
  std::vector<int> ammo;
  std::vector<ObjectEntry> entries;
  std::vector<std::pair<int, std::string>> destinations;
  std::vector<int> enabled;
  ObjectTextSource source() const {
    ObjectTextSource s;
    s.list = list;
    s.count = static_cast<int>(entries.size());
    s.entry = [this](int i) { return entries[static_cast<size_t>(i)]; };
    s.ammo = [this](int type) { return ammo[static_cast<size_t>(type)]; };
    s.visibleName = [this](int rank) -> std::optional<std::string> {
      for (const auto& [address, name] : destinations) {
        if (std::find(enabled.begin(), enabled.end(), address) == enabled.end()) continue;
        if (rank-- == 0) return name;
      }
      return std::nullopt;
    };
    return s;
  }
};

Case parseList(const std::string& list, const std::string& ammo, const std::string& entries) {
  Case c;
  c.list = std::stoi(list);
  for (const std::string& a : split(ammo, ',')) c.ammo.push_back(std::stoi(a));
  if (entries != "-") {
    for (const std::string& e : split(entries, ';')) {
      const std::vector<std::string> g = split(e, ':');
      ObjectEntry entry;
      entry.shortDescription = unhex(g[0]);
      entry.type = static_cast<int16_t>(std::stoi(g[1]));
      entry.flags = static_cast<int16_t>(std::stoi(g[2]));
      entry.quantity = static_cast<int16_t>(std::stoi(g[3]));
      entry.value = static_cast<int16_t>(std::stoi(g[4]));
      c.entries.push_back(entry);
    }
  }
  return c;
}

// Applies the case's page state (c:class:current widget; i:widget:index; t:widget:total; e:element:+0x3c).
void applyPokes(System& ui, const std::string& pokes) {
  for (const std::string& poke : split(pokes, ',')) {
    const std::vector<std::string> g = split(poke, ':');
    const uint32_t address = static_cast<uint32_t>(std::stoul(g[1], nullptr, 16));
    const int value = std::stoi(g[2]);
    if (g[0] == "c") ui.cls(ui.classAt(address)).current = value;
    else if (g[0] == "i") ui.widget(ui.widgetAt(address)).index = value;
    else if (g[0] == "t") ui.widget(ui.widgetAt(address)).total = value;
    else if (g[0] == "e") ui.element(ui.elementAt(address)).listIndex = value;
  }
}

}  // namespace

// Object name providers (`GetObjectName`, `CopyObjectDisplayName`, Sneak, shop and Multiplan titles): the original machine code on
// 1,060 cases against the port.
TEST_CASE("UI objects: object name providers match the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  std::map<std::string, TextObject> texts;
  for (const char* name : {"Sneak", "Buy", "Multip"}) {
    const auto bytes = files.read(std::string("IAM/") + name);
    REQUIRE(bytes.ok());
    texts[name] = TextObject{bytes.value()};
  }
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/ui_objects_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  std::map<std::string, size_t> counts, nonEmpty;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    const std::string& kind = f[0];
    const std::string where = kind + " " + f[1];
    std::string text;
    if (kind == "getname") {
      REQUIRE(f.size() == 8);
      const Case c = parseList(f[3], f[4], f[5]);
      const ObjectTextSource source = c.source();
      text.assign(0x40, 'X');  // the original's marked buffer
      getObjectName(source, std::stoi(f[2]), text);
      if (const size_t end = text.find('\0'); end != std::string::npos) text.resize(end);
    } else if (kind == "typecode") {
      REQUIRE(f.size() == 8);
      const Case c = parseList(f[3], f[4], f[5]);
      const ObjectTextSource source = c.source();
      CHECK_MESSAGE(getObjectTypeCode(source, std::stoi(f[2])) == std::stoi(f[6]), where << ": type code");
      ++counts[kind];
      continue;
    } else if (kind == "display") {
      REQUIRE(f.size() == 11);
      Case c = parseList(f[4], f[5], f[6]);
      if (f[7] != "-") {
        for (const std::string& d : split(f[7], ';')) {
          const std::vector<std::string> g = split(d, ':');
          c.destinations.emplace_back(std::stoi(g[0]), unhex(g[1]));
        }
      }
      if (f[8] != "-") {
        for (const std::string& a : split(f[8], ',')) c.enabled.push_back(std::stoi(a));
      }
      const ObjectTextSource source = c.source();
      text.assign(0x40, 'X');
      copyObjectDisplayName(source, std::stoi(f[2]), static_cast<uint32_t>(std::stoul(f[3])), text);
      if (const size_t end = text.find('\0'); end != std::string::npos) text.resize(end);
    } else {
      REQUIRE(f.size() == 12);
      const Case c = parseList(f[6], f[7], f[8]);
      const ObjectTextSource source = c.source();
      System ui;
      applyPokes(ui, f[9]);
      const int seed = std::stoi(f[4]);
      ObjectTextScreen screen;
      screen.ui = &ui;
      screen.cls = ui.classAt(static_cast<uint32_t>(std::stoul(f[3])));
      screen.mode = std::stoi(f[2]);
      screen.text = &texts[kind == "sneak" ? "Sneak" : kind.rfind("shop", 0) == 0 ? "Buy" : "Multip"];
      screen.message = unhex(f[5]);
      screen.messageArmed = !screen.message.empty();
      screen.source = &source;
      screen.characterStat = [seed](int stat) { return seed + stat * 37 - 100; };
      auto view = [&](uint32_t address) { return elementView(ui, ui.elementAt(address)); };
      if (kind == "sneak") text = formatUiElementDisplayText(screen);
      else if (kind == "shoptitle") text = formatShopTitleText(screen);
      else if (kind == "shopvalue") text = formatSelectedObjectValue(screen, view(0x4E3888));
      else if (kind == "shopname") text = displaySelectedObjectName(screen);
      else if (kind == "multiplantitle") text = formatMultiplanTitleText(screen);
      else if (kind == "multiplanname") text = copySelectedObjectName(screen);
      else FAIL("unknown kind: " << kind);
    }
    const size_t n = f.size();
    CHECK_MESSAGE(fnv(text) == std::stoull(f[n - 2], nullptr, 16), where << ": text differs");
    CHECK_MESSAGE(text.size() == std::stoul(f[n - 1]), where << ": length " << text.size());
    ++counts[kind];
    if (!text.empty()) ++nonEmpty[kind];
  }
  CHECK(counts["getname"] == 160);
  CHECK(counts["typecode"] == 120);
  CHECK(counts["display"] == 160);
  CHECK(counts["sneak"] == 240);
  CHECK(counts["shoptitle"] == 80);
  CHECK(counts["shopvalue"] == 100);
  CHECK(counts["shopname"] == 60);
  CHECK(counts["multiplantitle"] == 80);
  CHECK(counts["multiplanname"] == 60);
  CHECK(nonEmpty["getname"] > 100);
  CHECK(nonEmpty["sneak"] > 150);
}
