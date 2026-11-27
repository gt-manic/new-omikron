#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "game/scenario_zones.h"
#include "game/scene_polygons.h"
#include "perso_fixture.h"

using namespace omikron;
using namespace omikron::game;

namespace {

struct Corners {
  int32_t c[4][3];
};

// An axis-aligned quad: x in [x0, x1], z in [z0, z1]; vertices alternate y0 and y1 (the vertical box is [y0, y1]).
Corners box(int x0, int x1, int y0, int y1, int z0, int z1) {
  return Corners{{{x0, y0, z0}, {x1, y1, z0}, {x1, y0, z1}, {x0, y1, z1}}};
}

std::vector<uint32_t> visible(ScenePolygonGrid& grid, int row, float x, float y, float z, float radius) {
  const float p[3] = {x, y, z};
  int cursor = grid.sortAndCull(row, p, radius);
  std::vector<uint32_t> out;
  uint32_t poly, bit;
  while (grid.next(cursor, poly, bit)) out.push_back(poly);
  return out;
}

}  // namespace

// --- CheckPointInQuad ------------------------------------------------------------------------------------------------

TEST_CASE("pointInQuad: square, diamond, Y ignored") {
  const int32_t square[4][3] = {{0, 7, 0}, {10, -3, 0}, {10, 99, 10}, {0, 0, 10}};
  CHECK(pointInQuad(square, 5, 5));
  CHECK(pointInQuad(square, 0.5f, 9.5f));
  CHECK_FALSE(pointInQuad(square, 15, 5));
  CHECK_FALSE(pointInQuad(square, -1, 5));
  CHECK_FALSE(pointInQuad(square, 5, -1));
  CHECK_FALSE(pointInQuad(square, 5, 11));
  const int32_t diamond[4][3] = {{5, 0, 0}, {10, 0, 5}, {5, 0, 10}, {0, 0, 5}};
  CHECK(pointInQuad(diamond, 5, 5));
  CHECK(pointInQuad(diamond, 7, 3));       // |x - 5| + |z - 5| = 4 < 5
  CHECK_FALSE(pointInQuad(diamond, 1, 1));  // 8 > 5
  CHECK_FALSE(pointInQuad(diamond, 9, 9));
  // A different starting vertex changes nothing (same outline, rotated vertices).
  const int32_t shifted[4][3] = {{10, 0, 5}, {5, 0, 10}, {0, 0, 5}, {5, 0, 0}};
  for (float x = -1; x < 11; x += 0.75f) {
    for (float z = -1; z < 11; z += 0.75f) CHECK(pointInQuad(shifted, x, z) == pointInQuad(diamond, x, z));
  }
}

// --- Activation sector -----------------------------------------------------------------------------------------------

TEST_CASE("facingAccepts: sectors, wraparound and full circle") {
  formats::SceneZone z;
  CHECK(facingAccepts(z, 123.0f));  // zero width: every direction
  z.facingAngle = 90;
  z.facingWidth = 100;  // [40, 140]
  CHECK(facingAccepts(z, 40.0f));
  CHECK(facingAccepts(z, 140.0f));
  CHECK_FALSE(facingAccepts(z, 39.9f));
  CHECK_FALSE(facingAccepts(z, 140.1f));
  z.facingAngle = 10;
  z.facingWidth = 60;  // [-20, 40]: the sector goes below zero
  CHECK(facingAccepts(z, 5.0f));
  CHECK(facingAccepts(z, 340.0f));  // yaw >= 180: the sector becomes [340, 400]
  CHECK(facingAccepts(z, 359.0f));
  CHECK_FALSE(facingAccepts(z, 330.0f));
  CHECK_FALSE(facingAccepts(z, 100.0f));
  CHECK_FALSE(facingAccepts(z, 41.0f));
  z.facingAngle = 350;
  z.facingWidth = 60;  // [320, 380]: the sector goes past 360
  CHECK(facingAccepts(z, 330.0f));
  CHECK(facingAccepts(z, 10.0f));  // yaw < 180: it becomes 370
  CHECK(facingAccepts(z, 19.9f));
  CHECK_FALSE(facingAccepts(z, 20.5f));
  CHECK_FALSE(facingAccepts(z, 200.0f));
  z.facingAngle = 180;
  z.facingWidth = 360;  // [0, 360]
  CHECK(facingAccepts(z, 0.0f));
  CHECK(facingAccepts(z, 360.0f));
  CHECK(facingAccepts(z, 359.9f));
  CHECK_FALSE(facingAccepts(z, std::nanf("")));
}

// --- Sort-and-cull grid ----------------------------------------------------------------------------------------------

TEST_CASE("ScenePolygonGrid: one row, visibility by position, list order") {
  ScenePolygonGrid grid(16, 1);
  grid.verticalMargin = 0;
  int16_t row = -1;
  REQUIRE(grid.registerOwner(7, row));
  CHECK(row == 0);
  int16_t other = -1;
  CHECK_FALSE(grid.registerOwner(8, other));  // a single row
  REQUIRE(grid.addPolygon(1, box(0, 10, 0, 10, 0, 10).c, 0));
  REQUIRE(grid.addPolygon(2, box(20, 30, 0, 10, 0, 10).c, 1));
  REQUIRE(grid.addPolygon(3, box(5, 25, 0, 10, 0, 10).c, 0));
  CHECK(grid.polygonCount() == 3);

  CHECK(visible(grid, 0, 15, 5, 5, 0.5f) == std::vector<uint32_t>{3});
  // Entering polygon 1 puts its cell at the head of the list.
  CHECK(visible(grid, 0, 7, 5, 5, 0.5f) == std::vector<uint32_t>{1, 3});
  CHECK(visible(grid, 0, 7, 5, 5, 0.5f) == std::vector<uint32_t>{1, 3});  // no movement: nothing changes
  // 25.0: polygon 3 (edge at 25) still touches the box [24.5, 25.5]; polygon 2 enters at the head; polygon 1 leaves.
  CHECK(visible(grid, 0, 25, 5, 5, 0.5f) == std::vector<uint32_t>{2, 3});
  CHECK(visible(grid, 0, 100, 5, 5, 0.5f).empty());
  CHECK(visible(grid, 0, 15, 100, 5, 0.5f).empty());  // too high
  CHECK(visible(grid, 0, 15, 5, 5, 0.5f) == std::vector<uint32_t>{3});

  // Removing a polygon rebuilds the cursors: the order restarts from the sorted lists.
  REQUIRE(grid.removePolygon(3));
  CHECK_FALSE(grid.removePolygon(3));
  CHECK(visible(grid, 0, 25, 5, 5, 0.5f) == std::vector<uint32_t>{2});
  grid.removeAll();
  CHECK(grid.polygonCount() == 0);
  CHECK(visible(grid, 0, 25, 5, 5, 0.5f).empty());

  // Releasing the row: no more culling, and the row can be taken again.
  CHECK(grid.resetCulling(0));
  CHECK_FALSE(grid.resetCulling(0));
  CHECK_FALSE(grid.resetCulling(-1));
  CHECK_FALSE(grid.resetCulling(1));
  CHECK(grid.registerOwner(9, other));
  CHECK(other == 0);
}

TEST_CASE("ScenePolygonGrid: vertical margin and Y bounds") {
  ScenePolygonGrid grid(8, 1);
  int16_t row = -1;
  REQUIRE(grid.registerOwner(1, row));
  grid.verticalMargin = 4;
  REQUIRE(grid.addPolygon(1, box(0, 10, 100, 120, 0, 10).c, 0));  // Y box: [96, 120]
  CHECK(visible(grid, 0, 5, 97, 5, 0.25f) == std::vector<uint32_t>{1});
  CHECK(visible(grid, 0, 5, 95, 5, 0.25f).empty());
  CHECK(visible(grid, 0, 5, 119.5f, 5, 0.25f) == std::vector<uint32_t>{1});
  CHECK(visible(grid, 0, 5, 121, 5, 0.25f).empty());
  CHECK(ScenePolygonGrid().verticalMargin == doctest::Approx(19.673f).epsilon(1e-4));  // 0x419D7AF6
}

TEST_CASE("ScenePolygonGrid: a full grid rejects one more polygon") {
  ScenePolygonGrid grid(3, 1);
  for (uint32_t i = 1; i <= 3; ++i) CHECK(grid.addPolygon(i, box(0, 1, 0, 1, 0, 1).c, 0));
  CHECK_FALSE(grid.addPolygon(4, box(0, 1, 0, 1, 0, 1).c, 0));
  CHECK(grid.removePolygon(2));
  CHECK(grid.addPolygon(4, box(0, 1, 0, 1, 0, 1).c, 0));
}

// Brute force: a column is visible if its box (margin included) overlaps the row's. Row coordinates are half-integers plus a
// quarter, so there are no ties.
TEST_CASE("ScenePolygonGrid: the incremental sweep matches brute force") {
  uint32_t seed = 12345;
  auto rnd = [&](uint32_t n) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % n;
  };
  ScenePolygonGrid grid(64, 1);
  grid.verticalMargin = 0.5f;
  int16_t row = -1;
  REQUIRE(grid.registerOwner(1, row));
  struct Entry {
    uint32_t id;
    int lo[3], hi[3];
  };
  std::vector<Entry> entries;
  uint32_t nextId = 1;
  float pos[3] = {50.5f, 20.5f, 50.5f};
  size_t checks = 0, nonEmpty = 0, several = 0;
  for (int step = 0; step < 4000; ++step) {
    const uint32_t action = rnd(20);
    if (action <= 1 && entries.size() < 40) {
      Entry e;
      e.id = nextId++;
      for (int a = 0; a < 3; ++a) {
        e.lo[a] = static_cast<int>(rnd(100));
        e.hi[a] = e.lo[a] + 1 + static_cast<int>(rnd(110));
      }
      const Corners c = box(e.lo[0], e.hi[0], e.lo[1], e.hi[1], e.lo[2], e.hi[2]);
      REQUIRE(grid.addPolygon(e.id, c.c, e.id & 1));
      entries.push_back(e);
    } else if (action == 2 && !entries.empty()) {
      const size_t k = rnd(static_cast<uint32_t>(entries.size()));
      REQUIRE(grid.removePolygon(entries[k].id));
      entries.erase(entries.begin() + static_cast<long>(k));
    } else if (action == 3) {
      for (float& p : pos) p = static_cast<float>(rnd(140)) + 0.5f;  // jump
    } else {
      const int a = static_cast<int>(rnd(3));
      pos[a] += static_cast<float>(static_cast<int>(rnd(7)) - 3);  // step
      if (pos[a] < 0.5f) pos[a] = 0.5f;
    }
    const std::vector<uint32_t> got = visible(grid, 0, pos[0], pos[1], pos[2], 0.25f);
    std::set<uint32_t> expected;
    for (const Entry& e : entries) {
      bool overlap = true;
      for (int a = 0; a < 3; ++a) {
        const double lo = a == 1 ? e.lo[a] - 0.5 : e.lo[a];
        overlap = overlap && lo < pos[a] + 0.25 && e.hi[a] > pos[a] - 0.25;
      }
      if (overlap) expected.insert(e.id);
    }
    CHECK(std::set<uint32_t>(got.begin(), got.end()) == expected);
    CHECK(got.size() == expected.size());  // no duplicate: the list is sound
    ++checks;
    nonEmpty += !expected.empty();
    several += expected.size() >= 2;
  }
  CHECK(checks == 4000);
  CHECK(nonEmpty > 1500);  // the walk really crosses polygons, often several at once (where list order matters)
  CHECK(several > 500);
}

// --- Scenario blocks -------------------------------------------------------------------------------------------------

TEST_CASE("ScenarioBlocks: creation, refresh, single use") {
  ScenarioBlocks blocks;
  formats::SceneZone a, b, once;
  a.tag = 5;
  b.tag = 6;
  once.tag = 0x8007;  // bit 15: the tag compares as a signed short
  CHECK(blocks.activate(a, 0));
  CHECK(blocks.activeCount == 1);
  CHECK(blocks.slots[0].tag == 5);
  CHECK(blocks.slots[0].state == 1);
  CHECK(blocks.slots[0].zone == &a);
  CHECK(blocks.slots[0].sceneSlot == 0);
  CHECK(blocks.activate(b, 1));
  CHECK(blocks.slots[1].tag == 6);
  CHECK(blocks.slots[1].sceneSlot == 1);
  CHECK(blocks.activate(a, 0));  // already there in state 1: nothing changes
  CHECK(blocks.activeCount == 2);
  CHECK(blocks.slots[0].state == 1);
  blocks.slots[0].state = 3;  // the zone is active: a refresh moves it to state 2 (action possible)
  CHECK(blocks.activate(a, 0));
  CHECK(blocks.slots[0].state == 2);
  blocks.slots[1].state = 5;  // single use consumed: 5 -> 4
  CHECK(blocks.activate(b, 1));
  CHECK(blocks.slots[1].state == 4);
  CHECK(blocks.activate(once, 0));
  CHECK(blocks.slots[2].tag == static_cast<int16_t>(0x8007));
  // All 16 slots taken: the next creation is refused.
  std::vector<formats::SceneZone> zones(20);
  for (size_t i = 0; i < zones.size(); ++i) zones[i].tag = static_cast<uint16_t>(100 + i);
  for (size_t i = 0; i < 13; ++i) CHECK(blocks.activate(zones[i], 0));
  CHECK(blocks.activeCount == 16);
  CHECK_FALSE(blocks.activate(zones[13], 0));
  CHECK(blocks.overflows == 1);
}

// --- ScanScenarioZones -----------------------------------------------------------------------------------------------

namespace {

formats::ScenarioState makeState() { return persotest::makeScenarioState(); }

struct ZoneSource : SceneSource {
  std::map<uint32_t, formats::Area> areas;
  std::map<int32_t, formats::Scene> scenes;
  Result<std::shared_ptr<formats::Area>> area(uint32_t id) override {
    const auto it = areas.find(id);
    if (it == areas.end()) return fail("unknown area");
    return std::make_shared<formats::Area>(it->second);
  }
  Result<std::shared_ptr<formats::Scene>> scene(int32_t id) override {
    const auto it = scenes.find(id);
    if (it == scenes.end()) return fail("unknown scene");
    return std::make_shared<formats::Scene>(it->second);
  }
};

formats::SceneZone zoneBox(uint16_t tag, int x0, int x1, int z0, int z1, int16_t angle = 0, int16_t width = 0) {
  formats::SceneZone z;
  z.tag = tag;
  const Corners c = box(x0, x1, 0, 100, z0, z1);
  std::memcpy(z.corners, c.c, sizeof z.corners);
  z.facingAngle = angle;
  z.facingWidth = width;
  z.reserved = -1;
  return z;
}

struct ZoneFixture {
  ZoneSource source;
  World world{makeState()};
  vm::TagVm vm{world};
  SceneSlots scenes{source, world.scenario(), vm};
  ScenarioZones zones;
  Perso perso;
  std::vector<std::string> log;

  ZoneFixture() {
    formats::Area area;
    area.record = {0, 0, 0, 0, 0x02, 0x03};
    area.entryScript = 4;
    area.zones = {zoneBox(5, 0, 100, 0, 100), zoneBox(6, 50, 150, 0, 100, 90, 60), zoneBox(9, 1000, 1100, 0, 100)};
    source.areas[10] = area;
    formats::Scene linked;
    linked.record = {0, 0, 0, 0, 0x02, 0x03};
    linked.entryScript = 4;
    linked.zones = {zoneBox(7, 0, 100, 200, 300)};
    source.scenes[3] = linked;
    world.scenario().setAreaScene(10, 3);
    world.attachScenes(&scenes);
    REQUIRE_FALSE(scenes.loadArea(10, 0).has_value());
    zones.setObserver([this](int command, const ZoneRef& ref, int slot) {
      log.push_back(std::to_string(command) + ":" + std::to_string(ref.zone->tag) + "@" + std::to_string(slot));
    });
    perso.polygonRow = -1;
  }
  bool rebuild() {
    return zones.rebuild(scenes, [](int16_t tag) { return tag != 9; });  // zone 9 is inactive
  }
  void put(float x, float y, float z, float yaw) {
    perso.position = {x, y, z};
    perso.yaw = yaw;
  }
};

}  // namespace

TEST_CASE("ScenarioZones: polygons come from the slots' active zones, area then linked scene") {
  ZoneFixture f;
  REQUIRE(f.rebuild());
  REQUIRE(f.zones.zones().size() == 3);  // 5, 6, 7 ; pas 9
  CHECK(f.zones.zones()[0].zone->tag == 5);
  CHECK(f.zones.zones()[0].linked == false);
  CHECK(f.zones.zones()[1].zone->tag == 6);
  CHECK(f.zones.zones()[2].zone->tag == 7);
  CHECK(f.zones.zones()[2].linked == true);
  CHECK(f.zones.grid().polygonCount() == 3);
  // The tag is read with bit 15 masked by the scenario state; the fixture's zone 9 is disabled by the predicate.
  f.scenes.release(0);
  REQUIRE(f.rebuild());
  CHECK(f.zones.zones().empty());
}

TEST_CASE("ScenarioZones: scan, quad flag, scenario commands") {
  ZoneFixture f;
  REQUIRE(f.rebuild());
  int16_t row = -1;
  REQUIRE(f.zones.grid().registerOwner(1, row));
  f.perso.polygonRow = row;

  // In zone 5 only (x < 50): activated without sector; command 8 (camera) then 7 (activation).
  f.put(25, 10, 25, 200);
  f.zones.scan(f.perso, 1.0f);
  CHECK(f.log == std::vector<std::string>{"8:5@0", "7:5@0"});
  CHECK(f.perso.quadActivated == 1);
  CHECK(f.zones.blocks.activeCount == 1);
  CHECK(f.zones.blocks.slots[0].tag == 5);

  // In 5 and 6 with the yaw inside zone 6's sector [60, 120]: both activate.
  f.log.clear();
  f.put(75, 10, 25, 90);
  f.zones.scan(f.perso, 1.0f);
  REQUIRE(f.log.size() == 4);
  std::set<std::string> commands(f.log.begin(), f.log.end());
  CHECK(commands == std::set<std::string>{"8:5@0", "7:5@0", "8:6@0", "7:6@0"});
  CHECK(f.perso.quadActivated == 1);
  CHECK(f.zones.blocks.activeCount == 2);

  // Same spot, yaw outside zone 6's sector: it contains the player (command 8) but does not activate.
  f.log.clear();
  f.put(75, 10, 25, 200);
  f.zones.scan(f.perso, 1.0f);
  CHECK(std::count(f.log.begin(), f.log.end(), "8:6@0") == 1);
  CHECK(std::count(f.log.begin(), f.log.end(), "7:6@0") == 0);
  CHECK(std::count(f.log.begin(), f.log.end(), "7:5@0") == 1);

  // Outside every zone: the flag clears; too high as well (vertical box [-19.7, 100]).
  f.log.clear();
  f.put(500, 10, 25, 90);
  f.zones.scan(f.perso, 1.0f);
  CHECK(f.log.empty());
  CHECK(f.perso.quadActivated == 0);
  f.put(25, 500, 25, 90);
  f.perso.quadActivated = 1;
  f.zones.scan(f.perso, 1.0f);
  CHECK(f.log.empty());
  CHECK(f.perso.quadActivated == 0);

  // Linked scene zone: the scene slot bit is slot 0's.
  f.log.clear();
  f.put(50, 10, 250, 0);
  f.zones.scan(f.perso, 1.0f);
  CHECK(f.log == std::vector<std::string>{"8:7@0", "7:7@0"});

  // Demo mode: commands do nothing (observed, not run) but the flag is set.
  struct DemoHost : ScenarioZones::Host {
    bool demoMode() override { return true; }
  } demo;
  ScenarioZones demoZones(&demo);
  REQUIRE(demoZones.rebuild(f.scenes, [](int16_t) { return true; }));
  int16_t demoRow = -1;
  REQUIRE(demoZones.grid().registerOwner(1, demoRow));
  f.perso.polygonRow = demoRow;
  f.put(25, 10, 25, 0);
  demoZones.scan(f.perso, 1.0f);
  CHECK(f.perso.quadActivated == 1);
  CHECK(demoZones.blocks.activeCount == 0);
}

TEST_CASE("ScenarioZones: a character without a polygon row tests nothing") {
  ZoneFixture f;
  REQUIRE(f.rebuild());
  f.put(25, 10, 25, 0);
  f.perso.quadActivated = 1;
  f.perso.polygonRow = -1;
  f.zones.scan(f.perso, 1.0f);
  CHECK(f.perso.quadActivated == 0);
  CHECK(f.zones.scansWithoutRow() == 1);
  CHECK(f.log.empty());
}

TEST_CASE("ScenarioZones: a block whose zone is gone is freed with its context") {
  ZoneFixture f;
  REQUIRE(f.rebuild());
  vm::TagContext* ctx = f.vm.createContext(0, std::span<const uint8_t>(), 0);
  REQUIRE(ctx);
  ctx->tagId = 5;
  vm::TagContext* gone = f.vm.createContext(0, std::span<const uint8_t>(), 0);
  REQUIRE(gone);
  gone->tagId = 999;  // no zone with this tag
  ScenarioBlocks::Slot& s = f.zones.blocks.slots[3];
  s.context = gone;
  s.tag = 999;
  s.state = 3;
  f.zones.blocks.activeCount = 1;
  const size_t before = f.vm.contextCount();
  f.zones.purgeContexts(f.scenes, f.vm);
  CHECK(f.vm.contextCount() == before - 1);
  CHECK(s.context == nullptr);
  CHECK(s.tag == -1);
  CHECK(s.state == 0);
  CHECK(f.zones.blocks.activeCount == 0);
  CHECK(f.vm.contextCount() > 0);  // zone 5's context stays
}

TEST_CASE("PersoSystem: the active player owns the polygon row, with the model root node radius") {
  persotest::PersoWorld w;
  auto big = std::make_shared<formats::ThreeDoModel>(persotest::rigModel());
  big->nodes[0].boundsRadius = 12.5f;  // root node local bounding sphere radius (+0x58 of the file node)
  big->nodes[1].boundsRadius = 99.0f;
  w.models.models["RIG.3DO"] = big;
  ScenePolygonGrid grid(16, 1);
  w.persos.polygons = &grid;
  Perso& a = w.spawn(1);
  Perso& b = w.spawn(2);
  CHECK(a.polygonRow == -1);
  w.persos.activate(1);
  CHECK(a.polygonRow == 0);
  CHECK(b.polygonRow == -1);
  CHECK(w.persos.polygonRadius(1) == doctest::Approx(12.5f));
  // Switching player frees the old one's row and registers the new one on it.
  w.persos.activate(2);
  CHECK(a.polygonRow == -1);
  CHECK(b.polygonRow == 0);
  w.persos.activate(-1);
  CHECK(b.polygonRow == -1);
}

// Corpus: an area's zone count (with its linked scene) fits the grid's 256 columns. Two slots are loaded at once, but only ACTIVE
// zones (scenario state bits) go in: the two largest areas with every zone active exceed 256, which the game never does.
TEST_CASE("Corpus: an area's zones fit the polygon grid") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  GameSceneSource source(files);
  size_t areas = 0, biggest = 0, second = 0, biggestArea = 0;
  for (uint32_t a = 0; a < 259; ++a) {
    auto area = source.area(a);
    if (!area.ok()) continue;
    ++areas;
    const size_t zones = area.value()->zones.size();
    if (zones > biggest) {
      second = biggest;
      biggest = zones;
      biggestArea = a;
    } else if (zones > second) {
      second = zones;
    }
  }
  MESSAGE("areas: " << areas << ", zones in the largest: " << biggest << " (area " << biggestArea << "), in the next: " << second);
  CHECK(areas > 200);
  CHECK(biggest <= 256);
}
