#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

#include "core/game_files.h"
#include "game/ui_draw.h"

using namespace omikron;
using namespace omikron::game;
using namespace omikron::game::ui;
using namespace omikron::render;

namespace {

UiElementView element(uint32_t f34, uint32_t f30 = 0) {
  UiElementView e;
  e.display = {10, 20, 100, 30, 200, 100, 50, 6, 0, nullptr, -1, 0xFF, 5, 6, 7, 8};
  e.f30 = f30;
  e.f34 = f34;
  return e;
}

UiDrawEnv environment(Ui2dList& list, int width = 640, int height = 480) {
  UiDrawEnv env;
  env.text.screen.width = width;
  env.text.screen.height = height;
  env.list = &list;
  return env;
}

}  // namespace

TEST_CASE("UI draw: ClampRectToScreen clips the rectangle and shifts the source") {
  TextScreen s;
  s.width = 1280;
  s.height = 960;
  Ui2dRect src{0, 0, 100, 50}, dst{-20, -10, 120, 60};
  CHECK(clampRectToScreen(src, dst, s));
  CHECK(dst.left == 0);
  CHECK(dst.top == 0);
  CHECK(src.left == 40);   // ratio 1280 / 640 = 2: -2 x 20 removed from the source
  CHECK(src.top == 0 - 2 * -10);
  Ui2dRect src2{0, 0, 100, 50}, dst2{1200, 900, 1400, 1000};
  CHECK(clampRectToScreen(src2, dst2, s));
  CHECK(dst2.right == 1280);
  CHECK(src2.right == 100 - 2 * (1400 - 1280));
  Ui2dRect src3{0, 0, 10, 10}, dst3{1281, 0, 1300, 10};  // fully to the right: rejected
  CHECK_FALSE(clampRectToScreen(src3, dst3, s));
}

TEST_CASE("UI draw: colored quad priority is layer - 2, blending follows capabilities") {
  Ui2dList list;
  UiDrawEnv env = environment(list);
  drawColoredQuad(element(0x40000010), {0, 0}, env);
  REQUIRE(list.size() == 1);
  const auto* q = std::get_if<Ui2dQuad>(&list.insertionOrder()[0]->payload);
  REQUIRE(q != nullptr);
  CHECK(list.insertionOrder()[0]->priority == 4);
  CHECK(q->flags == kUi2dAlpha);
  CHECK((q->v[0].color >> 24) == 200);
  CHECK(q->v[0].x == 10);
  CHECK(q->v[2].x == 110);
  CHECK(q->v[2].y == 50);
  env.alphaSupported = false;
  list.clear();
  drawColoredQuad(element(0x40000010), {0, 0}, env);
  CHECK(std::get<Ui2dQuad>(list.insertionOrder()[0]->payload).flags == 0);  // without alpha blending: outline
  list.clear();
  drawColoredQuad(element(0x40000020), {0, 0}, env);
  CHECK(std::get<Ui2dQuad>(list.insertionOrder()[0]->payload).flags == kUi2dAdditive);
  list.clear();
  drawColoredQuad(element(0x40000040), {0, 0}, env);
  CHECK(std::get<Ui2dQuad>(list.insertionOrder()[0]->payload).flags == kUi2dSubtractive);
  list.clear();
  drawColoredQuad(element(0x42000010), {0, 0}, env);  // 0x42000000: bright red
  CHECK((std::get<Ui2dQuad>(list.insertionOrder()[0]->payload).v[0].color & 0xFFFFFF) == 0xFF3232);
}

TEST_CASE("UI draw: four-strip frame") {
  Ui2dList list;
  UiDrawEnv env = environment(list, 1280, 720);
  drawBilinearQuad(100, 50, 200, 80, 0x00112233, 6, env);
  REQUIRE(list.size() == 4);
  const int t = 2;  // ScaleWidthToScreen(1) at 1280
  const auto cmds = list.insertionOrder();
  const Ui2dQuad& top = std::get<Ui2dQuad>(cmds[0]->payload);
  CHECK(top.v[0].x == 100 - t);
  CHECK(top.v[0].y == 50 - t);
  CHECK(top.v[2].x == 100 + 200 + t);
  CHECK(top.v[2].y == 50);
  CHECK(top.flags == kUi2dAlpha);
  CHECK(cmds[0]->priority == 6);
}

TEST_CASE("UI draw: clipped blit draws nothing without an image, its origin follows the lit state") {
  Ui2dList list;
  UiDrawEnv env = environment(list);
  UiElementView e = element(0x40000108);  // 0x100: the blit; 0x08: always lit
  drawClippedQuad(e, {0, 0}, env);
  CHECK(list.size() == 0);  // the screen has no image
  env.image = 7;
  drawClippedQuad(e, {0, 0}, env);
  REQUIRE(list.size() == 1);
  const Ui2dBlit& lit = std::get<Ui2dBlit>(list.insertionOrder()[0]->payload);
  CHECK(lit.src.left == 5);
  CHECK(lit.src.top == 6);
  CHECK(lit.src.right == 105);
  CHECK(lit.dst.left == 10);
  CHECK(lit.image == 7);
  CHECK(lit.flags == 1);
  list.clear();
  drawClippedQuad(element(0x40000100), {0, 0}, env);  // unlit: the other origin
  CHECK(std::get<Ui2dBlit>(list.insertionOrder()[0]->payload).src.left == 7);
}

// `ui_draw_golden.tsv` (`tools/gen_ui_draw_golden.py`): the machine code of `DrawUiElement` on every UI element,
// with variants of flags, screen, timers, image and capabilities.
TEST_CASE("UI draw corpus: UI element drawing matches the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto loaded = FontSet::load(files);
  REQUIRE(loaded.ok());
  const FontSet& fonts = loaded.value();

  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/ui_draw_golden.tsv");
  REQUIRE(in.good());
  std::map<std::string, TextObject> categories;
  std::string line;
  size_t cases = 0, withCommands = 0, quads = 0, blits = 0;
  const auto fnv = [](const std::vector<uint8_t>& bytes) {
    uint64_t h = 0xCBF29CE484222325ULL;
    for (uint8_t b : bytes) h = (h ^ b) * 0x100000001B3ULL;
    return h;
  };
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string> f;
    {
      std::string cur;
      for (char c : line) {
        if (c == '\t') {
          f.push_back(cur);
          cur.clear();
        } else {
          cur.push_back(c);
        }
      }
      f.push_back(cur);
    }
    REQUIRE(f.size() == 19);
    const int id = std::stoi(f[0]);
    const size_t index = static_cast<size_t>(std::stoul(f[1]));
    REQUIRE(index < static_cast<size_t>(kElementDefCount));

    UiElementView e;
    e.display = kElementDisplay[index];
    e.f30 = static_cast<uint32_t>(std::stoul(f[2]));
    e.f34 = static_cast<uint32_t>(std::stoul(f[3]));
    e.f38 = static_cast<uint32_t>(std::stoul(f[4]));
    e.textIndex = static_cast<int16_t>(kElementDefs[index].id & 0xFFFF);
    e.textProvider = kElementDefs[index].text;

    Ui2dList list;
    UiDrawEnv env;
    env.list = &list;
    env.text.fonts = &fonts;
    env.text.screen.width = std::stoi(f[5]);
    env.text.screen.height = std::stoi(f[6]);
    env.text.timer1 = f[7] == "1";
    env.timer2 = static_cast<uint8_t>(std::stoi(f[8]));
    env.image = std::stoi(f[9]);
    const int caps = std::stoi(f[10]);
    env.additiveSupported = (caps & 1) != 0;
    env.alphaSupported = (caps & 2) != 0;
    env.subtractiveSupported = (caps & 4) != 0;
    const std::string& category = f[11];
    if (!categories.count(category)) {
      const auto bytes = files.read("IAM/" + category);
      REQUIRE_MESSAGE(bytes.ok(), category);
      categories[category] = TextObject{bytes.value()};
    }
    env.text.textObject = &categories[category];
    std::vector<TextCall> calls;
    env.text.calls = &calls;
    for (int k = 0; k < kElementDefCount; ++k) {
      const uint32_t provider = kElementDefs[k].text;
      if (provider == 0 || provider == 0x00476860 || env.text.providers.count(provider)) continue;
      env.text.providers[provider] = [provider](const UiElementView& view) {
        std::ostringstream text;
        text << "P" << std::hex << provider << std::dec << "." << view.textIndex;
        std::string out = text.str();
        if (view.textIndex & 1) out += " the quick brown fox jumps over the lazy dog and keeps running across the wide open field until the sun goes down";
        return out;
      };
    }
    const PagePosition page = {static_cast<int16_t>(std::stoi(f[12])), static_cast<int16_t>(std::stoi(f[13]))};
    drawUiElement(e, page, env);

    std::vector<uint8_t> events;
    const auto append = [&](const void* p, size_t n) {
      const auto* b = static_cast<const uint8_t*>(p);
      events.insert(events.end(), b, b + n);
    };
    const auto append32 = [&](int32_t v) { append(&v, 4); };
    size_t commands = 0;
    for (const Ui2dList::Command* c : list.insertionOrder()) {
      if (const auto* q = std::get_if<Ui2dQuad>(&c->payload)) {
        events.push_back('Q');
        for (int k : {0, 1, 2, 3}) {
          append32(q->v[static_cast<size_t>(k)].x);
          append32(q->v[static_cast<size_t>(k)].y);
        }
        append32(static_cast<int32_t>(q->v[0].color));
        append32(static_cast<int32_t>(q->flags));
        append32(c->priority);
        ++commands;
        ++quads;
      } else if (const auto* b = std::get_if<Ui2dBlit>(&c->payload)) {
        events.push_back('B');
        for (int32_t v : {b->src.left, b->src.top, b->src.right, b->src.bottom, b->dst.left, b->dst.top, b->dst.right, b->dst.bottom}) append32(v);
        append32(b->image);
        append32(static_cast<int32_t>(b->flags));
        append32(c->priority);
        ++commands;
        ++blits;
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
    // Arrows and the indicator are ported (their polygons: `tests/test_ui_hooks.cpp`): the generator counts their calls, here the
    // flags that request them; sparks are not wired in this test.
    const int unported = (env.unported.count("UpdateParticleElement") ? 1 : 0) | (e.flags(0x403c0000u) != 0 ? 2 : 0) | (e.flags(0x40000400u) != 0 ? 4 : 0);
    const std::string where = "case " + std::to_string(id) + " element " + std::to_string(index) + " screen " + f[5] + "x" + f[6];
    CHECK_MESSAGE(commands == std::stoull(f[15]), where << ": " << commands << " commands instead of " << f[15]);
    CHECK_MESSAGE(fnv(events) == std::stoull(f[14], nullptr, 16), where << ": commands differ");
    CHECK_MESSAGE(text.size() == std::stoull(f[17]), where << ": text of " << text.size() << " bytes");
    CHECK_MESSAGE(fnv(text) == std::stoull(f[16], nullptr, 16), where << ": text calls differ");
    CHECK_MESSAGE(unported == std::stoi(f[18]), where << ": unported elements");
    ++cases;
    if (commands > 0) ++withCommands;
  }
  CHECK(cases > 3000);
  MESSAGE("cases " << cases << ", with commands " << withCommands << " (quads " << quads << ", blits " << blits << ")");
}

// `ui_page_golden.tsv` (`tools/gen_ui_page_golden.py`): the machine code of `DrawUiNumber` and `SetUiViewport` on
// every page, with class flag variants.
TEST_CASE("UI draw corpus: page background and veil match the original machine code") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/ui_page_golden.tsv");
  REQUIRE(in.good());
  System ui;
  std::string line;
  size_t cases = 0, tiled = 0, whole = 0, veils = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string> f;
    std::stringstream ss(line);
    std::string item;
    while (std::getline(ss, item, '\t')) f.push_back(item);
    REQUIRE(f.size() == 10);
    const int id = std::stoi(f[0]);
    const int cls = std::stoi(f[1]);
    ui.cls(cls).f4c = static_cast<uint32_t>(std::stoul(f[2]));
    Ui2dList list;
    UiDrawEnv env;
    env.list = &list;
    env.text.screen.width = std::stoi(f[3]);
    env.text.screen.height = std::stoi(f[4]);
    env.image = std::stoi(f[5]);
    drawPageBackground(ui, cls, env);
    drawPageViewport(ui, cls, std::stoi(f[6]), env);

    std::vector<uint8_t> events;
    const auto append32 = [&](int32_t v) {
      const auto* b = reinterpret_cast<const uint8_t*>(&v);
      events.insert(events.end(), b, b + 4);
    };
    size_t commands = 0;
    for (const Ui2dList::Command* c : list.insertionOrder()) {
      ++commands;
      if (const auto* q = std::get_if<Ui2dQuad>(&c->payload)) {
        events.push_back('Q');
        for (const Ui2dVertex& v : q->v) {
          append32(v.x);
          append32(v.y);
        }
        append32(static_cast<int32_t>(q->v[0].color));
        append32(static_cast<int32_t>(q->flags));
        append32(c->priority);
        if (q->v[0].color != 0) ++veils;
      } else if (const auto* b = std::get_if<Ui2dBlit>(&c->payload)) {
        events.push_back('B');
        for (int32_t v : {b->src.left, b->src.top, b->src.right, b->src.bottom, b->dst.left, b->dst.top, b->dst.right, b->dst.bottom}) append32(v);
        append32(b->image);
        append32(static_cast<int32_t>(b->flags));
        append32(c->priority);
        if (b->src.right - b->src.left == 640) ++whole;
        else ++tiled;
      }
    }
    uint64_t h = 0xCBF29CE484222325ULL;
    for (uint8_t b : events) h = (h ^ b) * 0x100000001B3ULL;
    const std::string where = "case " + std::to_string(id) + " class " + f[1] + " flags " + f[2];
    CHECK_MESSAGE(commands == std::stoull(f[8]), where << ": " << commands << " commands instead of " << f[8]);
    CHECK_MESSAGE(h == std::stoull(f[7], nullptr, 16), where << ": commands differ");
    CHECK_MESSAGE((env.gameActive ? 1 : 0) == std::stoi(f[9]), where << ": g_bGameActive");
    ++cases;
  }
  CHECK(cases == 416);  // 52 pages x 8 variants
  CHECK(tiled > 500);
  CHECK(whole > 10);
  CHECK(veils > 10);
}

// The start menu drawn by the engine: the 2D list of the software-composited frame (`render/ui_raster`).
// `OMIKRON_UI_CAPTURE_DIR`: where to write the capture (`start_menu.bmp`).
#include "game/game_session.h"
#include "render/ui_raster.h"

TEST_CASE("UI draw corpus: the start menu produces a 2D list") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  auto created = GameSession::create(files);
  REQUIRE(created.ok());
  GameSession& session = *created.value();
  session.enableUiDrawing(true);
  session.start();
  for (int i = 1; i <= 40; ++i) {
    session.world().elapsedMs = static_cast<uint32_t>(i * 1000 / 30);
    session.frame(1.0f);
  }
  REQUIRE(session.i2d().slotPresent(0x1D));
  session.buildUiFrame();
  const Ui2dList& list = session.uiList();
  CHECK(list.size() > 0);
  std::string unported;
  for (const auto& [name, count] : session.uiUnported()) unported += name + "=" + std::to_string(count) + " ";
  MESSAGE("commands " << list.size() << "; unported: " << unported);
  if (const char* dir = std::getenv("OMIKRON_UI_CAPTURE_DIR")) {
    const TextSurface& text = session.uiTextSurface();
    RasterImage image(text.width > 0 ? text.width : 640, text.height > 0 ? text.height : 480);
    RasterSources sources;
    sources.text = &text;
    std::map<int, std::shared_ptr<const formats::Bitmap>> keep;
    sources.images = [&](int id) {
      keep[id] = session.screenImage(id);
      return keep[id].get();
    };
    rasterize(list, image, sources);
    CHECK(writeBmp(image, (std::string(dir) + "/start_menu.bmp").c_str()));
  }
}

// The start menu load page (down, validate): the save list from `IAM\GAMES` (name, then "label - date - time").
// `OMIKRON_UI_CAPTURE_DIR`: `load_game.bmp`.
TEST_CASE("UI draw corpus: the start menu save page shows the name and the save") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  auto created = GameSession::create(files);
  REQUIRE(created.ok());
  GameSession& session = *created.value();
  session.enableUiDrawing(true);
  session.start();
  uint32_t ms = 0;
  const auto frame = [&](uint32_t keys) {
    ms += 1000 / 30 + 1;
    session.world().elapsedMs = ms;
    session.characters().globals.polledInput = keys;
    session.frame(1.0f);
  };
  for (int i = 0; i < 40; ++i) frame(0);
  REQUIRE(session.i2d().slotPresent(0x1D));
  const auto press = [&](uint32_t key) {
    frame(key);
    frame(0);
  };
  press(0x8);   // down: Load
  press(0x10);  // validate
  for (int i = 0; i < 10; ++i) frame(0);
  CHECK(session.i2d().startMenu().nameCount() >= 1);
  session.buildUiFrame();
  if (const char* dir = std::getenv("OMIKRON_UI_CAPTURE_DIR")) {
    const TextSurface& text = session.uiTextSurface();
    RasterImage image(text.width > 0 ? text.width : 640, text.height > 0 ? text.height : 480);
    RasterSources sources;
    sources.text = &text;
    std::map<int, std::shared_ptr<const formats::Bitmap>> keep;
    sources.images = [&](int id) {
      keep[id] = session.screenImage(id);
      return keep[id].get();
    };
    const auto cloud = session.cloudBitmap();
    sources.cloud = cloud.get();
    rasterize(session.uiList(), image, sources);
    CHECK(writeBmp(image, (std::string(dir) + "/load_game.bmp").c_str()));
  }
  press(0x8);  // down: the name's first save (thumbnail, highlight)
  for (int i = 0; i < 10; ++i) frame(0);
  session.buildUiFrame();
  CHECK(session.i2d().startMenu().selected() == 0);
  if (const char* dir = std::getenv("OMIKRON_UI_CAPTURE_DIR")) {
    const TextSurface& text = session.uiTextSurface();
    RasterImage image(text.width > 0 ? text.width : 640, text.height > 0 ? text.height : 480);
    RasterSources sources;
    sources.text = &text;
    std::map<int, std::shared_ptr<const formats::Bitmap>> keep;
    sources.images = [&](int id) {
      keep[id] = session.screenImage(id);
      return keep[id].get();
    };
    const auto cloud = session.cloudBitmap();
    sources.cloud = cloud.get();
    rasterize(session.uiList(), image, sources);
    CHECK(writeBmp(image, (std::string(dir) + "/load_game_selected.bmp").c_str()));
  }
}

// Start menu pages, one capture each (`OMIKRON_UI_CAPTURE_DIR`): new game, save list, buttons of the chosen save.
TEST_CASE("UI draw corpus: start menu page captures") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  const char* dir = std::getenv("OMIKRON_UI_CAPTURE_DIR");
  if (!gameDir || !dir) {
    MESSAGE("OMIKRON_GAME_DIR or OMIKRON_UI_CAPTURE_DIR not set: captures skipped");
    return;
  }
  const GameFiles files(gameDir);
  auto created = GameSession::create(files);
  REQUIRE(created.ok());
  GameSession& session = *created.value();
  session.enableUiDrawing(true);
  session.start();
  uint32_t frameNo = 0;
  const auto step = [&](uint32_t mask) {
    session.characterHost().inputs.assign(16, mask);
    session.characters().globals.polledInput = mask;
    session.world().elapsedMs = static_cast<uint32_t>(++frameNo * 1000 / 30);
    session.frame(1.0f);
  };
  const auto press = [&](uint32_t key) {
    step(key);
    step(0);
    step(0);
  };
  const auto capture = [&](const char* name) {
    for (int i = 0; i < 10; ++i) step(0);
    session.buildUiFrame();
    const TextSurface& text = session.uiTextSurface();
    RasterImage image(text.width, text.height);
    RasterSources sources;
    sources.text = &text;
    std::map<int, std::shared_ptr<const formats::Bitmap>> keep;
    sources.images = [&](int id) {
      keep[id] = session.screenImage(id);
      return keep[id].get();
    };
    rasterize(session.uiList(), image, sources);
    CHECK(writeBmp(image, (std::string(dir) + "/" + name + ".bmp").c_str()));
  };
  for (int i = 0; i < 40; ++i) step(0);
  REQUIRE(session.i2d().slotPresent(0x1D));
  press(0x8);   // "Load Game"
  press(0x10);
  capture("menu_load_game");
  press(0x8);   // the name's first save
  capture("menu_load_game2");
  press(0x10);  // focus moves to the buttons
  capture("menu_load_buttons");
}
