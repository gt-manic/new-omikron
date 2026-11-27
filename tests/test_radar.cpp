#include <doctest/doctest.h>

#include <bit>
#include <cstdlib>
#include <fstream>
#include <string>
#include <variant>
#include <vector>

#include "core/game_files.h"
#include "formats/wre.h"
#include "game/radar.h"
#include "render/ui_command_list.h"

// Shoot-screen radar: `RADAR\*.WRE` format against an independent decoder (`tools/gen_wre_golden.py`), `RenderRadarMap` against
// the original machine code (`tools/gen_radar_golden.py` -> `radar_golden.tsv`), then `LoadRadarMap` and the
// rectangles of both screens.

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

float bits(const std::string& decimal) { return std::bit_cast<float>(static_cast<uint32_t>(std::stoul(decimal))); }

void append32(std::vector<uint8_t>& out, uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

// List commands in the generator format: 'L' (two vertices x, y, color; flags; priority) and 'Q' (four corners, first
// corner color, flags, priority).
std::vector<uint8_t> encode(const render::Ui2dList& list, size_t& commands) {
  std::vector<uint8_t> events;
  commands = 0;
  for (const render::Ui2dList::Command* c : list.insertionOrder()) {
    ++commands;
    if (const auto* l = std::get_if<render::Ui2dLine>(&c->payload)) {
      events.push_back('L');
      for (const render::Ui2dVertex& v : l->v) {
        append32(events, static_cast<uint32_t>(v.x));
        append32(events, static_cast<uint32_t>(v.y));
        append32(events, v.color);
      }
      append32(events, l->flags);
      append32(events, static_cast<uint32_t>(c->priority));
    } else if (const auto* q = std::get_if<render::Ui2dQuad>(&c->payload)) {
      events.push_back('Q');
      for (const render::Ui2dVertex& v : q->v) {
        append32(events, static_cast<uint32_t>(v.x));
        append32(events, static_cast<uint32_t>(v.y));
      }
      append32(events, q->v[0].color);
      append32(events, q->flags);
      append32(events, static_cast<uint32_t>(c->priority));
    }
  }
  return events;
}

// The nine maps `LoadRadarMap` loads, in generator order.
constexpr const char* kMaps[] = {"SOUKT.WRE", "smarket1.wre", "SOUKDOCK.WRE", "HAMES.WRE", "Archiv03.wre", "Archiv05.wre", "TETRADOU.WRE", "TETRA2.WRE", "TETRA3.WRE"};

}  // namespace

TEST_CASE("Radar: installed RADAR\\*.WRE maps match an independent decoder") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/wre_golden.tsv");
  REQUIRE(in.good());
  size_t count = 0, truncated = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    CAPTURE(f[0]);
    const auto bytes = files.read("RADAR/" + f[0]);
    REQUIRE(bytes.ok());
    const auto parsed = formats::parseWre(bytes.value());
    ++count;
    if (f[1] == "coupé") {
      CHECK_FALSE(parsed.ok());
      ++truncated;
      continue;
    }
    REQUIRE(parsed.ok());
    const formats::WreFile& wre = parsed.value();
    CHECK(wre.vertices.size() == std::stoul(f[1]));
    CHECK(wre.segments.size() == std::stoul(f[2]));
    std::vector<uint8_t> canon;
    for (const auto& v : wre.vertices)
      for (float c : v) append32(canon, std::bit_cast<uint32_t>(c));
    for (const auto& s : wre.segments) {
      for (uint16_t i : s) {
        canon.push_back(static_cast<uint8_t>(i));
        canon.push_back(static_cast<uint8_t>(i >> 8));
      }
    }
    char hash[17];
    std::snprintf(hash, sizeof hash, "%016llx", static_cast<unsigned long long>(fnv(canon)));
    CHECK(std::string(hash) == f[3]);
  }
  CHECK(count == 15);
  CHECK(truncated == 4);
}

TEST_CASE("Radar: RenderRadarMap matches the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  std::vector<formats::WreFile> maps;
  for (const char* name : kMaps) {
    const auto bytes = files.read(std::string("RADAR/") + name);
    REQUIRE(bytes.ok());
    auto parsed = formats::parseWre(bytes.value());
    REQUIRE(parsed.ok());
    maps.push_back(std::move(parsed.value()));
  }
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/radar_golden.tsv");
  REQUIRE(in.good());
  size_t cases = 0, withLines = 0, withPlayer = 0, withMarkers = 0, withDimMarkers = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    CAPTURE(f[0]);
    formats::WreFile map = maps.at(std::stoul(f[1]));
    if (f[2] != "*") {
      std::vector<std::array<uint16_t, 2>> chosen;
      for (const std::string& i : split(f[2], ',')) chosen.push_back(map.segments.at(std::stoul(i)));
      map.segments = std::move(chosen);
    }
    bool enabled = f[3] == "1";
    Radar radar(enabled);
    radar.setMap(std::move(map));
    radar.setState(bits(f[4]), bits(f[5]), {std::stoi(f[6]), std::stoi(f[7]), std::stoi(f[8]), std::stoi(f[9])});
    Radar::View view;
    view.player = {bits(f[10]), bits(f[11]), bits(f[12])};
    view.yaw = bits(f[13]);
    view.scaleX = bits(f[14]);
    view.scaleY = bits(f[15]);
    view.viewportWidth = static_cast<uint16_t>(std::stoi(f[16]));
    view.viewportHeight = static_cast<uint16_t>(std::stoi(f[17]));
    const int playerSlot = std::stoi(f[18]);
    for (size_t i = 0; i < Radar::kSlots; ++i) radar.marks()[i] = static_cast<uint32_t>(f[19][i] - '0');
    std::array<Radar::Contact, Radar::kSlots> contacts{};
    const std::vector<std::string> persos = split(f[20], ';');
    REQUIRE(persos.size() == Radar::kSlots);
    for (size_t i = 0; i < Radar::kSlots; ++i) {
      const std::vector<std::string> p = split(persos[i], ',');
      contacts[i].sceneState = static_cast<uint8_t>(std::stoi(p[0]));
      contacts[i].state = std::stoi(p[1]);
      contacts[i].position = {bits(p[2]), bits(p[3]), bits(p[4])};
      contacts[i].player = static_cast<int>(i) == playerSlot;
      if (contacts[i].sceneState == 2 && !contacts[i].player && contacts[i].state == 0 && radar.marks()[i] != 0) ++withDimMarkers;
    }
    render::Ui2dList list;
    radar.render(view, contacts, list);
    size_t commands = 0;
    const std::vector<uint8_t> events = encode(list, commands);
    char hash[17];
    std::snprintf(hash, sizeof hash, "%016llx", static_cast<unsigned long long>(fnv(events)));
    CHECK(std::string(hash) == f[21]);
    CHECK(commands == std::stoul(f[22]));
    std::vector<uint8_t> marks;
    for (uint32_t m : radar.marks()) append32(marks, m);
    std::snprintf(hash, sizeof hash, "%016llx", static_cast<unsigned long long>(fnv(marks)));
    CHECK(std::string(hash) == f[23]);
    ++cases;
    bool lines = false, player = false, markers = false;
    for (const render::Ui2dList::Command* c : list.insertionOrder()) {
      if (std::holds_alternative<render::Ui2dLine>(c->payload)) lines = true;
      if (c->priority == 6 && std::holds_alternative<render::Ui2dQuad>(c->payload)) player = true;
      if (c->priority == 5 && std::holds_alternative<render::Ui2dQuad>(c->payload)) markers = true;
    }
    withLines += lines;
    withPlayer += player;
    withMarkers += markers;
  }
  CHECK(cases >= 200);
  // Coverage: segments, the player and characters drawn.
  CHECK(withLines > cases / 2);
  CHECK(withPlayer > cases / 4);
  CHECK(withMarkers > cases / 4);
  CHECK(withDimMarkers > 0);
}

TEST_CASE("Radar: LoadRadarMap loads only the nine known areas and always turns the radar off") {
  bool enabled = true;
  Radar radar(enabled);
  std::vector<std::string> reads;
  const auto read = [&](const std::string& path) -> Result<std::vector<uint8_t>> {
    reads.push_back(path);
    std::vector<uint8_t> bytes(8 + 12 * 2 + 4, 0);
    bytes[0] = 2;
    bytes[4] = 1;
    bytes[8 + 24 + 2] = 1;  // segment (0, 1)
    return bytes;
  };
  radar.marks()[7] = 1;
  radar.load("BAR56.MPT", read);  // an installed map, but not in the list
  CHECK_FALSE(enabled);
  CHECK(radar.map() == nullptr);
  CHECK(reads.empty());
  CHECK(radar.marks()[7] == 1);  // marks are cleared only when a map loads
  enabled = true;
  radar.load("soukt.mpt", read);  // comparison is case-sensitive
  CHECK_FALSE(enabled);
  CHECK(reads.empty());
  radar.load("HAMES.MPT", read);
  REQUIRE(reads.size() == 1);
  CHECK(reads[0] == "RADAR/HAMES.WRE");
  REQUIRE(radar.map() != nullptr);
  CHECK(radar.map()->segments.size() == 1);
  CHECK(radar.scale() == doctest::Approx(452.75592f));
  CHECK(radar.marks()[7] == 0);
  CHECK(radar.hidden());  // off
  enabled = true;
  CHECK_FALSE(radar.hidden());
  radar.free();
  CHECK(radar.hidden());
}

TEST_CASE("Radar: mech and human shoot-screen rectangles") {
  bool enabled = false;
  Radar radar(enabled);
  radar.setupHumanScreen(1280, 720);
  CHECK_FALSE(enabled);  // the human screen does not turn it on
  CHECK(radar.clip().left == 0x1C2 * 2);
  CHECK(radar.clip().top == 12);
  CHECK(radar.clip().right == 0x1C2 * 2 + 0xB4 * 2);
  CHECK(radar.clip().bottom == 12 + 270);
  CHECK(radar.distance() == doctest::Approx(354.33072f));
  radar.setupMecaScreen(800, 600);
  CHECK(enabled);
  CHECK(radar.clip().left == 570);
  CHECK(radar.clip().top == 10);
  CHECK(radar.clip().right == 570 + 217);
  CHECK(radar.clip().bottom == 10 + 163);
  CHECK(radar.distance() == doctest::Approx(275.59055f));
  CHECK(radar.element().width == 0xAE);
}

// Diagnostic: `OMIKRON_RADAR_CAPTURE=<file.bmp>` writes the 0x22 screen radar (640 x 480) on `smarket1.wre`, player at the
// map center, two characters shooting, software-composed.
#include "render/projection.h"
#include "render/ui_raster.h"

TEST_CASE("Radar: diagnostic capture") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  const char* out = std::getenv("OMIKRON_RADAR_CAPTURE");
  if (!gameDir || !out) return;
  const GameFiles files(gameDir);
  bool enabled = true;
  Radar radar(enabled);
  radar.load("SMARKET1.MPT", [&](const std::string& p) { return files.read(p); });
  REQUIRE(radar.map() != nullptr);
  enabled = true;
  radar.setupHumanScreen(640, 480);
  std::array<double, 3> sum{};
  for (const auto& v : radar.map()->vertices)
    for (size_t k = 0; k < 3; ++k) sum[k] += v[k];
  const double n = static_cast<double>(radar.map()->vertices.size());
  Radar::View view;
  view.player = {static_cast<float>(sum[0] / n), static_cast<float>(-sum[1] / n), static_cast<float>(sum[2] / n)};
  view.yaw = 30.0f;
  render::SceneView scene;
  scene.fov = 80.0f;
  scene.viewportWidth = 640;
  scene.viewportHeight = 480;
  const render::Projection projection = render::setupCameraProjection(scene);
  view.scaleX = projection.scaleX;
  view.scaleY = projection.scaleY;
  std::array<Radar::Contact, Radar::kSlots> contacts{};
  for (int i = 0; i < 2; ++i) {
    contacts[static_cast<size_t>(i)].sceneState = 2;
    contacts[static_cast<size_t>(i)].state = 3;
    contacts[static_cast<size_t>(i)].position = {view.player[0] + 200.0f * (i ? 1.0f : -0.5f), view.player[1] - 80.0f * i, view.player[2] + 150.0f};
  }
  render::Ui2dList list;
  radar.render(view, contacts, list);
  render::RasterImage image(640, 480);
  render::rasterize(list, image, {});
  CHECK(render::writeBmp(image, out));
}

// "Coordinates" of mech shoot screen 0x21: `FormatColorCommandString` (0x42e6c0) against the original machine code
// (`tools/gen_meca_text_golden.py` -> `meca_text_golden.tsv`).
#include "game/hud.h"

TEST_CASE("Mech shoot screen: FormatColorCommandString matches the original machine code") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/meca_text_golden.tsv");
  REQUIRE(in.good());
  size_t cases = 0, negative = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    CAPTURE(f[0]);
    CHECK(Hud::mecaCoordinateText(f[1] == "1", bits(f[2]), bits(f[3])) == f[4]);
    if (f[4].find('-') != std::string::npos) ++negative;
    ++cases;
  }
  CHECK(cases == 400);
  CHECK(negative > 50);  // remainder keeps the dividend's sign
}
