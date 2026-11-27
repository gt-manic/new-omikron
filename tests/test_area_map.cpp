#include <doctest/doctest.h>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <variant>
#include <vector>

#include "core/game_files.h"
#include "game/area_map.h"
#include "game/ui_hooks.h"
#include "game/ui_objects.h"
#include "render/ui_command_list.h"

// The slider map (the Sneak background image page, class 0x004df190): `DrawAreaLocationOverlay`, `DrawCameraConeIndicator`
// and `BlitUiElementSurface` against the original machine code, then the tables read from the executable.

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

std::string unhex(const std::string& s) {
  std::string out;
  for (size_t i = 0; i + 1 < s.size(); i += 2) out.push_back(static_cast<char>(std::stoi(s.substr(i, 2), nullptr, 16)));
  return out;
}

float bitsToFloat(const std::string& decimal) { return std::bit_cast<float>(static_cast<uint32_t>(std::stoul(decimal))); }

void append32(std::vector<uint8_t>& out, int32_t v) {
  const auto* b = reinterpret_cast<const uint8_t*>(&v);
  out.insert(out.end(), b, b + 4);
}

// List commands in the generator's format: 'P' (triangle: six coordinates, first vertex color, the other two if Gouraud,
// flags, priority) and 'B' (blit).
std::vector<uint8_t> encode(const render::Ui2dList& list, size_t& commands) {
  std::vector<uint8_t> events;
  commands = 0;
  for (const render::Ui2dList::Command* c : list.insertionOrder()) {
    if (const auto* t = std::get_if<render::Ui2dTriangle>(&c->payload)) {
      ++commands;
      events.push_back('P');
      for (int k = 0; k < 3; ++k) {
        append32(events, t->v[static_cast<size_t>(k)].x);
        append32(events, t->v[static_cast<size_t>(k)].y);
      }
      const bool gouraud = (t->flags & render::kUi2dGouraud) != 0;
      append32(events, static_cast<int32_t>(t->v[0].color));
      append32(events, gouraud ? static_cast<int32_t>(t->v[1].color) : 0);
      append32(events, gouraud ? static_cast<int32_t>(t->v[2].color) : 0);
      append32(events, static_cast<int32_t>(t->flags));
      append32(events, c->priority);
    } else if (const auto* b = std::get_if<render::Ui2dBlit>(&c->payload)) {
      ++commands;
      events.push_back('B');
      for (int32_t v : {b->src.left, b->src.top, b->src.right, b->src.bottom, b->dst.left, b->dst.top, b->dst.right, b->dst.bottom}) append32(events, v);
      append32(events, b->image);
      append32(events, static_cast<int32_t>(b->flags));
      append32(events, c->priority);
    }
  }
  return events;
}

std::vector<uint8_t> encodeText(const std::vector<TextCall>& calls) {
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
  return text;
}

}  // namespace

TEST_CASE("Slider map: map and surface blit against the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game-data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto loaded = FontSet::load(files);
  REQUIRE(loaded.ok());
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/area_map_golden.tsv");
  REQUIRE(in.good());
  size_t maps = 0, blits = 0, withTriangles = 0, withMarkers = 0, withText = 0, withBlit = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    const std::string where = "case " + f[1] + " " + f[0];
    ui::System system;
    render::Ui2dList list;
    ui::UiDrawEnv env;
    env.list = &list;
    env.text.fonts = &loaded.value();
    std::vector<TextCall> calls;
    env.text.calls = &calls;
    ui::UiHookState h;
    h.ui = &system;
    uint64_t expectedEvents, expectedText = 0;
    size_t expectedCount, expectedTextSize = 0;
    ui::PagePosition page;
    ui::UiElementView view;
    uint32_t hook;
    if (f[0] == "map") {
      REQUIRE(f.size() == 20);
      const int index = system.elementAt(0x4DECC0);
      REQUIRE(index >= 0);
      env.text.screen.width = std::stoi(f[8]);
      env.text.screen.height = std::stoi(f[9]);
      env.timer2 = static_cast<uint8_t>(std::stoi(f[10]));
      system.element(index).listIndex = std::stoi(f[2]);
      view = ui::elementView(system, index);
      view.display.x = static_cast<int16_t>(std::stoi(f[3]));
      view.display.y = static_cast<int16_t>(std::stoi(f[4]));
      view.display.w = static_cast<int16_t>(std::stoi(f[5]));
      view.display.h = static_cast<int16_t>(std::stoi(f[6]));
      view.display.layer = static_cast<uint8_t>(std::stoi(f[7]));
      const float px = bitsToFloat(f[11]), pz = bitsToFloat(f[12]), yaw = bitsToFloat(f[13]);
      h.playerPose = [=](float& x, float& z, float& cap) {
        x = px;
        z = pz;
        cap = yaw;
        return true;
      };
      const std::string playerName = f[14] == "0" ? "KAY'L" : f[14] == "1" ? "Ahriman" : "A long long character name that wraps in the box";
      h.characterStatText = [playerName](int stat) { return stat == 6 ? playerName : std::string(); };
      struct Destination {
        std::string name;
        bool hasPosition = false;
        int x = 0, z = 0;
      };
      std::vector<Destination> destinations;
      if (f[15] != "-") {
        for (const std::string& d : split(f[15], ';')) {
          const std::vector<std::string> parts = split(d, ':');
          Destination dest;
          dest.name = unhex(parts[0]);
          if (parts[1] != "-") {
            const std::vector<std::string> xz = split(parts[1], ',');
            dest.hasPosition = true;
            dest.x = std::stoi(xz[0]);
            dest.z = std::stoi(xz[1]);
          }
          destinations.push_back(dest);
        }
      }
      h.destinationCount = [&destinations] { return static_cast<int>(destinations.size()); };
      h.destinationName = [&destinations](int rank) { return destinations[static_cast<size_t>(rank)].name; };
      h.destinationPosition = [&destinations](int rank, std::array<float, 3>& position) {
        const Destination& d = destinations[static_cast<size_t>(rank)];
        position = {static_cast<float>(d.x), 0.f, static_cast<float>(d.z)};
        return d.hasPosition;
      };
      expectedEvents = std::stoull(f[16], nullptr, 16);
      expectedCount = std::stoul(f[17]);
      expectedText = std::stoull(f[18], nullptr, 16);
      expectedTextSize = std::stoul(f[19]);
      hook = 0x0049e6f0;
      REQUIRE(ui::runPreDrawHook(hook, view, page, env, h));
      ++maps;
    } else {
      REQUIRE(f[0] == "blit");
      REQUIRE(f.size() == 16);
      const int index = system.elementAt(0x4DEC78);
      REQUIRE(index >= 0);
      env.text.screen.width = std::stoi(f[7]);
      env.text.screen.height = std::stoi(f[8]);
      page = {static_cast<int16_t>(std::stoi(f[9])), static_cast<int16_t>(std::stoi(f[10]))};
      // Surface id: the value the original reads from the element.
      system.element(index).listIndex = std::stoi(f[11]) != 0 ? 0x7EF00000 : 0;
      view = ui::elementView(system, index);
      view.display.x = static_cast<int16_t>(std::stoi(f[2]));
      view.display.y = static_cast<int16_t>(std::stoi(f[3]));
      view.display.w = static_cast<int16_t>(std::stoi(f[4]));
      view.display.h = static_cast<int16_t>(std::stoi(f[5]));
      view.display.layer = static_cast<uint8_t>(std::stoi(f[6]));
      const int width = std::stoi(f[12]), height = std::stoi(f[13]);
      h.imageSize = [=](int) { return std::pair<int, int>{width, height}; };
      expectedEvents = std::stoull(f[14], nullptr, 16);
      expectedCount = std::stoul(f[15]);
      hook = 0x00477ca0;
      REQUIRE(ui::runPreDrawHook(hook, view, page, env, h));
      ++blits;
    }
    size_t commands = 0;
    const std::vector<uint8_t> events = encode(list, commands);
    if (const char* dump = std::getenv("OMIKRON_MAP_DUMP"); dump != nullptr && f[0] == "map" && f[1] == dump) {
      for (const render::Ui2dList::Command* c : list.insertionOrder()) {
        if (const auto* t = std::get_if<render::Ui2dTriangle>(&c->payload))
          std::printf("triangle %d %d %d %d %d %d %u %u %u %u %d\n", t->v[0].x, t->v[0].y, t->v[1].x, t->v[1].y, t->v[2].x, t->v[2].y, t->v[0].color, t->v[1].color, t->v[2].color, t->flags, c->priority);
      }
      for (const TextCall& c : calls) std::printf("text (%d, %d, %d,%d,%d, %d, %d, %s)\n",
                                                    c.x, c.y, c.r, c.g, c.b, c.font, static_cast<int>(c.priority), c.text.c_str());
    }
    CHECK_MESSAGE(fnv(events) == expectedEvents, where << ": commands differ");
    CHECK_MESSAGE(commands == expectedCount, where << ": " << commands << " commands");
    if (f[0] == "map") {
      const std::vector<uint8_t> text = encodeText(calls);
      CHECK_MESSAGE(text.size() == expectedTextSize, where << ": text of " << text.size() << " bytes");
      CHECK_MESSAGE(fnv(text) == expectedText, where << ": text calls differ");
      withTriangles += commands > 0 ? 1 : 0;
      withMarkers += commands > 1 ? 1 : 0;
      withText += text.empty() ? 0 : 1;
    } else {
      withBlit += commands > 0 ? 1 : 0;
    }
  }
  CHECK(maps == 500);
  CHECK(blits == 120);
  CHECK(withTriangles > 300);  // the map draws at least the cone
  CHECK(withMarkers > 200);    // and destinations
  CHECK(withText > 300);
  CHECK(withBlit > 30);
}

TEST_CASE("Slider map: tables read from the executable") {
  CHECK(ui::kMapZoneCount == 4);
  CHECK(ui::kMapPlaceCount == 15);
  CHECK(std::string(ui::kMapZones[0].name) == "ANEKBAH");
  CHECK(std::string(ui::kMapZones[1].name) == "QALISAR");
  CHECK(std::string(ui::kMapZones[2].name) == "JAUNPUR");
  CHECK(std::string(ui::kMapZones[3].name) == "LAHOREH");
  for (int i = 0; i < ui::kMapZoneCount; ++i) CHECK(ui::kMapZones[i].id == i);
  CHECK(ui::kMapZones[0].scaleX == doctest::Approx(26062.9922f));
  CHECK(ui::kMapZones[0].scaleZ < 0);  // the map Z axis is flipped
  CHECK(std::string(ui::kMapPlaces[0].name) == "Bookstore Sector 9");
  CHECK(ui::kMapPlaces[0].x == doctest::Approx(14842.5195f));
  CHECK(ui::kMapPlaces[0].z == doctest::Approx(13582.6768f));
  // the five languages describe the same three places
  for (int i = 0; i < 12; ++i) {
    CHECK(ui::kMapPlaces[i].x == ui::kMapPlaces[i % 3].x);
    CHECK(ui::kMapPlaces[i].z == ui::kMapPlaces[i % 3].z);
  }
  CHECK(std::string(ui::kMapPlaces[6].name) == "Buchgesch\344ft Sektor 9");
}
