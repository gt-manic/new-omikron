#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

#include "core/game_files.h"
#include "game/hud_draw.h"

// HUD drawing on the 2D command list against the original machine code: `hud_draw_golden.tsv` (`tools/gen_hud_draw_golden.py`)
// runs `DrawHudGauge`, `DrawHudBar` (mode 1), `DrawHudPanels` and `LoadHudResources` (five resolutions, swimming with a reduced viewport,
// images present or not).

using namespace omikron;
using namespace omikron::game;
using namespace omikron::render;

namespace {

uint64_t fnv(const std::vector<uint8_t>& bytes) {
  uint64_t h = 0xCBF29CE484222325ULL;
  for (uint8_t b : bytes) h = (h ^ b) * 0x100000001B3ULL;
  return h;
}

uint64_t fnv(const std::string& s) { return fnv(std::vector<uint8_t>(s.begin(), s.end())); }

std::vector<std::string> split(const std::string& line) {
  std::vector<std::string> f;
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
  return f;
}

// Drawing reads the screen from `Hud::Host`: this host returns the case's screen and keeps what the HUD describes.
struct Capture : Hud::Host {
  Hud::Screen state;
  Hud::GaugeView gauge;
  Hud::SwimTimerView timer;
  Hud::Screen screen() override { return state; }
  void drawGauge(const Hud::GaugeView& v) override { gauge = v; }
  void drawSwimTimer(const Hud::SwimTimerView& v) override { timer = v; }
};

// List commands encoded as in the golden (call order, images mapped to the pointer the original's hook saw).
std::vector<uint8_t> encode(const Ui2dList& list, size_t* commands) {
  std::vector<uint8_t> events;
  const auto append32 = [&](int32_t v) {
    const auto* b = reinterpret_cast<const uint8_t*>(&v);
    events.insert(events.end(), b, b + 4);
  };
  const auto pointer = [](int image) -> int32_t {
    switch (image) {
      case hud_draw::kImageGauge1: return 0x7F000001;
      case hud_draw::kImageGauge2: return 0x7F000002;
      case hud_draw::kImageGaugeG: return 0x7F000003;
      default: return image;
    }
  };
  *commands = 0;
  for (const Ui2dList::Command* c : list.insertionOrder()) {
    if (const auto* q = std::get_if<Ui2dQuad>(&c->payload)) {
      events.push_back('Q');
      for (const Ui2dVertex& v : q->v) {
        append32(v.x);
        append32(v.y);
      }
      append32(static_cast<int32_t>(q->v[0].color));
      append32(static_cast<int32_t>(q->flags));
      append32(c->priority);
      ++*commands;
    } else if (const auto* b = std::get_if<Ui2dBlit>(&c->payload)) {
      events.push_back('B');
      for (int32_t v : {b->src.left, b->src.top, b->src.right, b->src.bottom, b->dst.left, b->dst.top, b->dst.right, b->dst.bottom}) append32(v);
      append32(pointer(b->image));
      append32(static_cast<int32_t>(b->flags));
      append32(c->priority);
      ++*commands;
    }
  }
  return events;
}

std::vector<uint8_t> encodeText(const std::vector<TextCall>& calls) {
  std::vector<uint8_t> text;
  const auto push32 = [&](int32_t v) {
    const auto* b = reinterpret_cast<const uint8_t*>(&v);
    text.insert(text.end(), b, b + 4);
  };
  for (const TextCall& c : calls) {
    if (c.text.empty()) continue;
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
  return text;
}

}  // namespace

TEST_CASE("HUD: a gauge particle is a diamond quad") {
  Ui2dList list;
  hud_draw::drawParticle({0, 30, 40, 0x8818AD8C}, list);
  REQUIRE(list.size() == 1);
  const auto* q = std::get_if<Ui2dQuad>(&list.insertionOrder()[0]->payload);
  REQUIRE(q != nullptr);
  CHECK(list.insertionOrder()[0]->priority == 5);
  CHECK(q->flags == kUi2dAlpha);
  CHECK(q->v[0].x == 28);
  CHECK(q->v[0].y == 40);
  CHECK(q->v[1].x == 30);
  CHECK(q->v[1].y == 38);
  CHECK(q->v[2].x == 32);
  CHECK(q->v[3].y == 42);
  CHECK(q->v[0].color == 0x8818AD8C);
}

TEST_CASE("HUD: panel strings split after the n-th null byte and labels keep only capitals") {
  std::vector<uint8_t> sneak;
  for (int i = 0; i < 45; ++i) {
    const std::string s = i >= 26 && i < 32 ? "Ab" + std::to_string(i) + "CD" : "t" + std::to_string(i);
    sneak.insert(sneak.end(), s.begin(), s.end());
    sneak.push_back(0);
  }
  hud_draw::Resources r;
  hud_draw::loadPanelStrings(sneak, r);
  CHECK(r.panelLabels[0] == "ACD");
  CHECK(r.panelLabels[5] == "ACD");
  CHECK(r.panelTexts[0] == "t36");
  CHECK(r.panelTexts[4] == "t40");
}

TEST_CASE("HUD: gauge and panel drawing matches the original machine code") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/hud_draw_golden.tsv");
  REQUIRE(in.good());
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  std::optional<GameFiles> files;
  std::optional<FontSet> fonts;
  hud_draw::Resources real;
  if (gameDir) {
    files.emplace(gameDir);
    auto loaded = FontSet::load(*files);
    REQUIRE(loaded.ok());
    fonts.emplace(std::move(loaded.value()));
    real = hud_draw::loadResources(*files);
  } else {
    MESSAGE("OMIKRON_GAME_DIR not set: strings and panels not replayed");
  }
  std::string line;
  size_t gauges = 0, timers = 0, panels = 0, strings = 0, commands = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line);
    if (f[0] == "S" || f[0] == "A") {
      REQUIRE(f.size() == 4);
      if (!gameDir) continue;
      const size_t i = std::stoul(f[1]);
      const std::string& got = f[0] == "S" ? real.panelLabels.at(i) : real.panelTexts.at(i);
      CHECK_MESSAGE(fnv(got) == std::stoull(f[2], nullptr, 16), f[0] << " " << f[1]);
      CHECK(got.size() == std::stoul(f[3]));
      ++strings;
      continue;
    }
    REQUIRE(f.size() == 28);
    const std::string where = "case " + f[1] + " (" + f[0] + ") " + f[2] + "x" + f[3] + (f[4] == "1" ? " swimming" : "");
    Capture host;
    host.state.width = static_cast<uint16_t>(std::stoi(f[2]));
    host.state.height = static_cast<uint16_t>(std::stoi(f[3]));
    host.state.swimming = f[4] == "1";
    host.state.viewportLeft = std::stoi(f[5]);
    host.state.viewportRight = std::stoi(f[6]);
    host.state.viewportHeight = std::stoi(f[7]);
    host.state.viewportYOffset = std::stoi(f[8]);
    hud_draw::Resources res;
    if (f[0] == "P") res = real;
    res.gaugeWidth = std::stoi(f[9]);
    res.gaugeFillWidth = std::stoi(f[10]);
    const int mask = std::stoi(f[11]);
    res.gauge = {(mask & 1) != 0, (mask & 2) != 0};
    res.gaugeImage = (mask & 4) != 0;
    const int barOffset = std::stoi(f[12]);
    const uint32_t counter = static_cast<uint32_t>(std::stoul(f[13]));
    Ui2dList list;
    std::vector<TextCall> calls;
    int expectedReturn = 0;
    Hud hud(host);
    if (f[0] == "G") {
      const int level = hud.drawGauge(std::stoi(f[14]), std::stoi(f[15]));
      Hud::GaugeView view = host.gauge;
      view.barOffset = barOffset;
      hud_draw::drawGauge(host.state, view, res, list);
      expectedReturn = level;
      ++gauges;
    } else if (f[0] == "T") {
      hud.setGaugeImageWidth(res.gaugeWidth);
      for (uint32_t k = 0; k <= counter; ++k) hud.drawBar(std::stoi(f[14]), std::stoi(f[15]), 0, Hud::kSwimTimer);
      hud_draw::drawSwimTimer(host.state, host.timer, res, list);
      expectedReturn = hud.barOffset();
      ++timers;
    } else {
      if (!gameDir) continue;
      REQUIRE(f[0] == "P");
      Hud::PanelsView view;
      for (size_t i = 0; i < 6; ++i) view.values[i] = std::stoi(f[17 + i]);
      view.stringIndex = std::stoi(f[16]);
      view.barOffset = barOffset;
      TextLayoutHost text;
      text.fonts = &*fonts;
      text.screen.width = host.state.width;
      text.screen.height = host.state.height;
      text.calls = &calls;
      hud_draw::drawPanels(host.state, view, res, list, text);
      ++panels;
    }
    size_t n = 0;
    const std::vector<uint8_t> events = encode(list, &n);
    const std::vector<uint8_t> text = encodeText(calls);
    CHECK_MESSAGE(n == std::stoull(f[24]), where << ": " << n << " commands instead of " << f[24]);
    CHECK_MESSAGE(fnv(events) == std::stoull(f[23], nullptr, 16), where << ": commands differ");
    CHECK_MESSAGE(text.size() == std::stoull(f[26]), where << ": text of " << text.size() << " bytes");
    CHECK_MESSAGE(fnv(text) == std::stoull(f[25], nullptr, 16), where << ": text calls differ");
    if (f[0] != "P") CHECK_MESSAGE(expectedReturn == std::stoi(f[27]), where << ": returned " << expectedReturn << " instead of " << f[27]);
    commands += n;
  }
  CHECK(gauges > 300);
  CHECK(timers > 100);
  MESSAGE("gauges " << gauges << ", swim bars " << timers << ", panels " << panels << ", strings " << strings << ", commands " << commands);
}

// The HUD in a real session, composed in software (`render/ui_raster`). `OMIKRON_HUD_CAPTURE_DIR`: where to write `hud_<slot>.bmp`
// (save slot: `OMIKRON_HUD_SLOT`, default 1).
#include "game/game_session.h"
#include "render/ui_raster.h"

TEST_CASE("HUD: a session queues its HUD on the 2D list") {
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
  const char* slotEnv = std::getenv("OMIKRON_HUD_SLOT");
  const int slot = slotEnv ? std::atoi(slotEnv) : 1;
  uint32_t ms = 0;
  const auto step = [&] {
    ms += 1000 / 30;
    session.world().elapsedMs = ms;
    session.frame(1.0f);
  };
  for (int i = 0; i < 40; ++i) step();
  REQUIRE(session.loadSlotFromStartMenu(slot));
  for (int i = 0; i < 300 && (session.scenario().pendingScenarioId != -1 || session.persos().player() == nullptr); ++i) step();  // wait for the menu script
  REQUIRE(session.persos().player() != nullptr);
  for (int i = 0; i < 20; ++i) step();
  MESSAGE("player in state " << static_cast<int>(session.persos().player()->state));
  const auto capture = [&](const char* name) {
    session.buildUiFrame();
    const Ui2dList& list = session.uiList();
    size_t quads = 0, blits = 0, particles = 0;
    for (const Ui2dList::Command* c : list.insertionOrder()) {
      if (std::holds_alternative<Ui2dQuad>(c->payload)) ++quads;
      if (std::holds_alternative<Ui2dBlit>(c->payload)) ++blits;
      if (c->priority == 5) ++particles;
    }
    MESSAGE(std::string(name) << ": " << list.size() << " commands, quads " << quads << ", blits " << blits << ", particles " << particles);
    if (const char* dir = std::getenv("OMIKRON_HUD_CAPTURE_DIR")) {
      const TextSurface& text = session.uiTextSurface();
      RasterImage image(text.width > 0 ? text.width : 640, text.height > 0 ? text.height : 480);
      for (uint32_t& px : image.pixels) px = 0xFF603020;  // blue-gray background so both black stems and bright glows show
      RasterSources sources;
      sources.text = &text;
      std::map<int, std::shared_ptr<const formats::Bitmap>> keep;
      sources.images = [&](int id) {
        keep[id] = session.screenImage(id);
        return keep[id].get();
      };
      rasterize(list, image, sources);
      CHECK(writeBmp(image, (std::string(dir) + "/hud_" + std::to_string(slot) + "_" + name + ".bmp").c_str()));
    }
    return std::make_pair(blits, particles);
  };
  session.hud().onStatChange(1, 120, 200);  // health goes to 120 of 200: the gauge animates for 3 s
  for (int i = 0; i < 20; ++i) step();
  const auto gauge = capture("gauge");
  CHECK(gauge.second > 0);  // the 35 particles
  CHECK(gauge.first >= 2);
  session.hud().onStatChange(2, 0, 0);  // another stat: the gauge and the stat panels (4 s)
  for (int i = 0; i < 20; ++i) step();
  const auto panels = capture("panels");
  CHECK(panels.first == 2 + 5);  // the two gauge blits and the five bar panels
  session.hud().drawBar(400, 1000, 0, Hud::kSwimTimer);  // the swim timer bar (the player is not swimming: no reduced viewport)
  const auto swim = capture("swim");
  CHECK(swim.first == panels.first + 2);  // the swim bar adds to what the frame queued
}

TEST_CASE("HUD: the TURNCD loading logo is the first list command while the neighbour area loads") {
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
  const auto image = session.screenImage(GameSession::kTurnCdImage);
  REQUIRE(image != nullptr);
  CHECK(image->width == 98);
  CHECK(image->height == 32);
  const auto [w, h] = session.screenResolution();

  session.transitions().turnCdOverlay = true;
  session.buildUiFrame();
  const auto queued = session.uiList().insertionOrder();
  REQUIRE_FALSE(queued.empty());
  const auto* blit = std::get_if<Ui2dBlit>(&queued.front()->payload);
  REQUIRE(blit != nullptr);
  CHECK(queued.front()->priority == 15);
  CHECK(queued.front()->anchor == Ui2dAnchor::Right);
  CHECK(blit->image == GameSession::kTurnCdImage);
  CHECK(blit->flags == 1);
  CHECK(blit->src.left == 0);
  CHECK(blit->src.top == 0);
  CHECK(blit->src.right == 98);
  CHECK(blit->src.bottom == 32);
  CHECK(blit->dst.left == w - 8 - 98);
  CHECK(blit->dst.top == h - 8 - 32);
  CHECK(blit->dst.right == w - 8);
  CHECK(blit->dst.bottom == h - 8);

  const auto noLogo = [&] {
    session.buildUiFrame();
    for (const Ui2dList::Command* c : session.uiList().insertionOrder()) {
      if (const auto* b = std::get_if<Ui2dBlit>(&c->payload)) CHECK(b->image != GameSession::kTurnCdImage);
    }
  };
  session.engineSettings().loadingLogo = false;  // with the Loading Logo option off, loading shows nothing
  noLogo();
  session.engineSettings().loadingLogo = true;
  session.transitions().turnCdOverlay = false;
  noLogo();
}
