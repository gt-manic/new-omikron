#include <doctest/doctest.h>

#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

#include "render/screen_noise.h"
#include "render/ui_command_list.h"
#include "render/ui_raster.h"

using namespace omikron::render;

namespace {

// A quad whose first vertex carries `tag` (to identify the command).
Ui2dQuad tagged(int tag) {
  Ui2dQuad q;
  q.v[0].x = tag;
  return q;
}

std::string order(const Ui2dList& list) {
  std::string out;
  for (const Ui2dList::Command* c : list.ordered()) {
    if (!out.empty()) out += ' ';
    out += std::to_string(std::get<Ui2dQuad>(c->payload).v[0].x);
  }
  return out;
}

}  // namespace

TEST_CASE("2D list: priorities run in ascending order") {
  Ui2dList list;
  CHECK(list.queueQuad(tagged(1), 9));
  CHECK(list.queueQuad(tagged(2), 2));
  CHECK(list.queueQuad(tagged(3), 11));
  CHECK(list.queueQuad(tagged(4), 5));
  CHECK(order(list) == "2 4 1 3");
}

TEST_CASE("2D list: equal priorities do not keep insertion order (InsertRenderCommand @ 0x004284b0)") {
  Ui2dList list;
  // A priority-0 scene heads the list, then priority-5 nodes: the first is recorded as its priority's head, the next ones
  // chain right after it.
  list.queueQuad(tagged(0), 0);
  list.queueQuad(tagged(1), 5);
  list.queueQuad(tagged(2), 5);
  list.queueQuad(tagged(3), 5);
  list.queueQuad(tagged(4), 5);
  CHECK(order(list) == "0 1 4 3 2");
}

TEST_CASE("2D list: the very first node is not recorded as its priority's head") {
  Ui2dList list;
  list.queueQuad(tagged(1), 3);  // first node: `heads[3]` stays empty
  list.queueQuad(tagged(2), 3);  // goes BEFORE the first
  list.queueQuad(tagged(3), 3);  // right after the second
  list.queueQuad(tagged(4), 3);
  CHECK(order(list) == "2 4 3 1");
}

TEST_CASE("2D list: a later lower priority goes in front, a higher one behind") {
  Ui2dList list;
  list.queueQuad(tagged(1), 6);
  list.queueQuad(tagged(2), 6);
  list.queueQuad(tagged(3), 2);
  list.queueQuad(tagged(4), 14);
  list.queueQuad(tagged(5), 2);
  CHECK(order(list) == "3 5 2 1 4");
}

TEST_CASE("2D list: rejections (priority, pools) and reset") {
  Ui2dList list;
  CHECK_FALSE(list.queueQuad(tagged(1), 16));
  CHECK_FALSE(list.queueQuad(tagged(1), -1));
  for (size_t i = 0; i < Ui2dList::kMaxQuads; ++i) CHECK(list.queueQuad(tagged(1), 4));
  CHECK_FALSE(list.queueQuad(tagged(1), 4));  // the quad pool (100) is full
  CHECK(list.queueTriangle({}, 4));           // the triangle pool is not
  list.clear();
  CHECK(list.size() == 0);
  CHECK(list.queueQuad(tagged(7), 1));
  CHECK(order(list) == "7");
}

TEST_CASE("2D list: blits require non-empty rectangles") {
  Ui2dList list;
  Ui2dTextBlit blit;
  blit.src = {10, 10, 20, 20};
  blit.dst = {10, 10, 20, 20};
  CHECK(list.queueTextBlit(blit, 11));
  blit.src = {10, 10, 10, 20};  // zero width
  CHECK_FALSE(list.queueTextBlit(blit, 11));
  blit.src = {10, 10, 20, 20};
  blit.dst = {20, 10, 20, 20};  // destination `left >= right`
  CHECK_FALSE(list.queueTextBlit(blit, 11));
  Ui2dBlit image;
  image.src = {0, 0, 8, 8};
  image.dst = {0, 0, 8, 8};
  CHECK(list.queueBlit(image, 5));
  CHECK(list.size() == 2);
}

TEST_CASE("2D list: orderedFrom skips nodes inserted before the read head (Flush2DRenderList quirk)") {
  Ui2dList list;
  list.queueQuad(tagged(1), 9);  // the list holds only this node when the flush reads the head
  const int head = list.head();
  list.queueQuad(tagged(2), 3);  // fades: priority below the read head, inserted before it
  list.queueQuad(tagged(3), 12);
  CHECK(order(list) == "2 1 3");
  std::string seen;
  for (const Ui2dList::Command* c : list.orderedFrom(head)) seen += std::to_string(std::get<Ui2dQuad>(c->payload).v[0].x);
  CHECK(seen == "13");
}

// The world layer (`QueueSceneChainLayers`) is the first node while the game is active. `InsertRenderCommand` does not record
// the first node, so without it the first UI node loses its place at the head of its priority (the pause veil would draw
// over the logo and texts).
TEST_CASE("2D list: a leading world layer keeps the first UI node at the head of its priority") {
  const auto quads = [](const Ui2dList& list) {
    std::string out;
    for (const Ui2dList::Command* c : list.ordered()) {
      const auto* q = std::get_if<Ui2dQuad>(&c->payload);
      if (q == nullptr) continue;
      if (!out.empty()) out += ' ';
      out += std::to_string(q->v[0].x);
    }
    return out;
  };
  Ui2dList bare;
  for (int tag = 1; tag <= 4; ++tag) bare.queueQuad(tagged(tag), 12);
  CHECK(quads(bare) == "2 4 3 1");  // the first node is not recorded: the second goes in front of it

  Ui2dList world;
  CHECK(world.queueWorldLayer(0));
  CHECK(world.queueWorldLayer(1));
  for (int tag = 1; tag <= 4; ++tag) world.queueQuad(tagged(tag), 12);
  CHECK(quads(world) == "1 4 3 2");  // the first is recorded: it stays first, the next ones follow in reverse order
  CHECK(world.size() == 6);
}

TEST_CASE("2D list: the world layer counts against the 16 scene layer pool") {
  Ui2dList list;
  for (size_t k = 0; k < Ui2dList::kMaxSceneLayers; ++k) CHECK(list.queueWorldLayer(1));
  CHECK_FALSE(list.queueWorldLayer(1));
  Ui2dSceneLayer layer;
  layer.scene = 1;
  CHECK_FALSE(list.queueSceneLayer(layer, 5));
  CHECK_FALSE(list.queueWorldLayer(16));
  CHECK_FALSE(list.queueWorldLayer(-1));
}

// `ui_list_golden.tsv` (`tools/gen_ui_list_golden.py`): the `InsertRenderCommand` machine code run on 60 insertion
// sequences; the port gives the same execution order.
TEST_CASE("2D list: matches the InsertRenderCommand machine code order on 60 sequences") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/ui_list_golden.tsv");
  REQUIRE(in.good());
  const auto split = [](const std::string& s) {
    std::vector<int> out;
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ',')) out.push_back(std::stoi(item));
    return out;
  };
  std::string line;
  size_t rows = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::stringstream ss(line);
    std::string id, prios, expected;
    std::getline(ss, id, '\t');
    std::getline(ss, prios, '\t');
    std::getline(ss, expected, '\t');
    Ui2dList list;
    const std::vector<int> priorities = split(prios);
    for (size_t i = 0; i < priorities.size(); ++i) REQUIRE(list.queueQuad(tagged(static_cast<int>(i)), priorities[i]));
    std::string got;
    for (const Ui2dList::Command* c : list.ordered()) {
      if (!got.empty()) got += ',';
      got += std::to_string(std::get<Ui2dQuad>(c->payload).v[0].x);
    }
    CHECK_MESSAGE(got == expected, "sequence " << id);
    ++rows;
  }
  CHECK(rows == 60);
}

// Screen noise: each command gets its effect in list execution order (the `rand()` draw order), not queue order, with the
// commands' rectangles. The software compositor edits the image in place of the command; a command without effect draws nothing.
TEST_CASE("2D list: noise effects follow execution order and the software compositor applies them") {
  Ui2dList list;
  REQUIRE(list.queueNoise({20, 0, 30, 10}, 7));  // queued first, run later (the validity test compares x with the "width" 30)
  REQUIRE(list.queueNoise({0, 0, 10, 10}, 3));
  CHECK(list.noiseRects().size() == 2);
  CHECK(list.noiseRects()[0].left == 0);   // execution order: priority 3 first
  CHECK(list.noiseRects()[1].left == 20);
  std::vector<int> lefts;
  list.generateNoise([&](const Ui2dRect& r) {
    lefts.push_back(r.left);
    auto effect = std::make_shared<NoiseEffect>();
    effect->pitch = 32;
    effect->entries.push_back({r.left + 2, -1, noiseGrey565(0x80), 0});  // a grey dot at (x + 2, 0)
    return effect;
  });
  CHECK(lefts == std::vector<int>{0, 20});
  RasterImage image(32, 4);
  rasterize(list, image, {});
  CHECK(image.pixels[2] == expand565(noiseGrey565(0x80)));
  CHECK(image.pixels[22] == expand565(noiseGrey565(0x80)));
  CHECK(image.pixels[3] == 0xFF000000u);
  Ui2dList quiet;
  quiet.queueNoise({0, 0, 10, 10}, 3);  // no effect: nothing is drawn
  RasterImage untouched(32, 4);
  rasterize(quiet, untouched, {});
  CHECK(untouched.pixels == RasterImage(32, 4).pixels);
}

// Widescreen (deviation, `EngineSettings::widescreen`): a list built in the 4:3 frame (960 x 720) centred on a 1280 x 720 screen
// (offset 160).
TEST_CASE("2D list: placeInFrame centres the 4:3 frame and stretches what spans it edge to edge") {
  Ui2dList list;
  REQUIRE(list.queueWorldLayer(1));
  Ui2dQuad backdrop;  // a page's black backdrop (`drawPageBackground`): the whole frame
  backdrop.v[0] = {0, 0, 0};
  backdrop.v[1] = {960, 0, 0};
  backdrop.v[2] = {960, 720, 0};
  backdrop.v[3] = {0, 720, 0};
  REQUIRE(list.queueQuad(backdrop, 0));
  Ui2dQuad panel;  // a UI panel inside it
  panel.v[0] = {10, 20, 0};
  panel.v[1] = {300, 20, 0};
  panel.v[2] = {300, 40, 0};
  panel.v[3] = {10, 40, 0};
  REQUIRE(list.queueQuad(panel, 2));
  Ui2dBlit blit;
  blit.src = {0, 0, 640, 480};
  blit.dst = {0, 0, 960, 720};
  blit.image = 1;
  REQUIRE(list.queueBlit(blit, 3));  // a 640 x 480 background image: shifted, never stretched
  Ui2dTextBlit text;
  text.src = text.dst = {100, 200, 300, 230};
  REQUIRE(list.queueTextBlit(text, 4));
  Ui2dSceneLayer layer;
  layer.rect = {50, 60, 200, 100};
  layer.scene = 7;
  REQUIRE(list.queueSceneLayer(layer, 5));
  REQUIRE(list.queueNoise({30, 40, 100, 20}, 6));
  Ui2dLine line;
  line.v[0] = {0, 5, 0};
  line.v[1] = {960, 5, 0};
  REQUIRE(list.queueLine(line, 7));
  Ui2dBlit snow;
  snow.dst = {500, 10, 504, 14};
  list.worldOverlay.emplace_back(snow);  // weather: in full-screen space

  list.placeInFrame(160, 960);
  for (const Ui2dList::Command* c : list.ordered()) {
    if (const auto* q = std::get_if<Ui2dQuad>(&c->payload); q && c->priority == 0) {
      CHECK(q->v[0].x == 0);
      CHECK(q->v[1].x == 1280);
      CHECK(q->v[2].x == 1280);
      CHECK(q->v[3].x == 0);
    } else if (q) {
      CHECK(q->v[0].x == 170);
      CHECK(q->v[1].x == 460);
    } else if (const auto* b = std::get_if<Ui2dBlit>(&c->payload)) {
      CHECK(b->dst.left == 160);
      CHECK(b->dst.right == 1120);
    } else if (const auto* t = std::get_if<Ui2dTextBlit>(&c->payload)) {
      CHECK(t->dst.left == 260);
      CHECK(t->dst.right == 460);
      CHECK(t->src.left == 100);  // the text surface stays in frame space
    } else if (const auto* l = std::get_if<Ui2dSceneLayer>(&c->payload)) {
      CHECK(l->rect.left == 210);
      CHECK(l->rect.right == 200);  // the width
    } else if (const auto* n = std::get_if<Ui2dNoise>(&c->payload)) {
      CHECK(n->rect.left == 190);
      CHECK(n->rect.right == 100);
    } else if (const auto* ln = std::get_if<Ui2dLine>(&c->payload)) {
      CHECK(ln->v[0].x == 160);  // a line is never stretched
      CHECK(ln->v[1].x == 1120);
    }
  }
  CHECK(std::get<Ui2dBlit>(list.worldOverlay[0]).dst.left == 500);
  list.placeInFrame(0, 960);  // no offset: nothing moves
  CHECK(std::get<Ui2dBlit>(list.worldOverlay[0]).dst.left == 500);
}

// Widescreen: anchored commands (HUD, shoot screen) stick to their side's screen edge instead of following the 4:3 frame;
// `clear` restores the frame anchor.
TEST_CASE("2D list: placeInFrame sticks anchored commands to the screen edges") {
  Ui2dList list;
  Ui2dQuad full;  // spans the frame but anchored left: not shifted, never stretched
  full.v[0] = {0, 0, 0};
  full.v[1] = {960, 0, 0};
  full.v[2] = {960, 720, 0};
  full.v[3] = {0, 720, 0};
  list.setAnchor(Ui2dAnchor::Left);
  REQUIRE(list.queueQuad(full, 2));
  Ui2dTextBlit text;
  text.src = text.dst = {100, 200, 300, 230};
  REQUIRE(list.queueTextBlit(text, 4));
  list.setAnchor(Ui2dAnchor::Right);
  Ui2dBlit gauge;
  gauge.src = {0, 0, 3, 100};
  gauge.dst = {920, 30, 924, 680};
  gauge.image = 1;
  REQUIRE(list.queueBlit(gauge, 3));
  Ui2dSceneLayer layer;
  layer.rect = {700, 10, 200, 200};
  layer.scene = 7;
  REQUIRE(list.queueSceneLayer(layer, 5));
  list.setAnchor(Ui2dAnchor::Frame);
  Ui2dQuad centre;
  centre.v[0] = {470, 350, 0};
  centre.v[1] = {490, 350, 0};
  centre.v[2] = {490, 370, 0};
  centre.v[3] = {470, 370, 0};
  REQUIRE(list.queueQuad(centre, 6));

  list.placeInFrame(160, 960);
  for (const Ui2dList::Command* c : list.insertionOrder()) {
    if (const auto* q = std::get_if<Ui2dQuad>(&c->payload); q && c->priority == 2) {
      CHECK(c->anchor == Ui2dAnchor::Left);
      CHECK(q->v[0].x == 0);
      CHECK(q->v[1].x == 960);
    } else if (q) {
      CHECK(q->v[0].x == 630);
    } else if (const auto* t = std::get_if<Ui2dTextBlit>(&c->payload)) {
      CHECK(t->dst.left == 100);
      CHECK(t->src.left == 100);
    } else if (const auto* b = std::get_if<Ui2dBlit>(&c->payload)) {
      CHECK(b->dst.left == 1240);
      CHECK(b->dst.right == 1244);
    } else if (const auto* l = std::get_if<Ui2dSceneLayer>(&c->payload)) {
      CHECK(l->rect.left == 1020);
    }
  }
  list.setAnchor(Ui2dAnchor::Right);
  list.clear();
  CHECK(list.anchor() == Ui2dAnchor::Frame);
}

// Widescreen: what follows the 4:3 frame is clipped at its edges, as at the original's screen edge. Otherwise the save page,
// slid out to the right (offset 640) but still drawn, leaves its preview frame in the start menu's right bar.
TEST_CASE("2D list: placeInFrame clips what leaves the 4:3 frame") {
  Ui2dList list;
  Ui2dLine outside;  // a preview frame line, page off screen
  outside.v[0] = {660, 300, 0xFFAAAAAA};
  outside.v[1] = {900, 300, 0xFFAAAAAA};
  REQUIRE(list.queueLine(outside, 2));
  Ui2dLine across;  // straddles the right edge, Gouraud shaded
  across.v[0] = {600, 100, 0xFF000000};
  across.v[1] = {680, 180, 0xFF0000FF};
  across.flags = kUi2dGouraud;
  REQUIRE(list.queueLine(across, 3));
  Ui2dQuad panel;  // a filled rectangle straddling the right edge
  panel.v[0] = {600, 20, 0};
  panel.v[1] = {700, 20, 0};
  panel.v[2] = {700, 40, 0};
  panel.v[3] = {600, 40, 0};
  REQUIRE(list.queueQuad(panel, 4));
  Ui2dQuad gone = panel;  // entirely outside
  for (Ui2dVertex& v : gone.v) v.x += 200;
  REQUIRE(list.queueQuad(gone, 4));
  Ui2dBlit blit;  // at 1/2 scale, straddling the left edge
  blit.src = {0, 0, 100, 50};
  blit.dst = {-20, 0, 180, 100};
  blit.image = 1;
  REQUIRE(list.queueBlit(blit, 5));
  Ui2dTextBlit text;
  text.src = text.dst = {700, 200, 760, 230};
  REQUIRE(list.queueTextBlit(text, 6));
  list.setAnchor(Ui2dAnchor::Right);
  Ui2dQuad hud = gone;  // anchored to the screen edge: never clipped
  REQUIRE(list.queueQuad(hud, 7));

  list.placeInFrame(160, 640);
  const auto ordered = list.ordered();
  REQUIRE(ordered.size() == 4);  // the outside line, rectangle and text are skipped
  CHECK(list.insertionOrder().size() == 7);
  const auto& l = std::get<Ui2dLine>(ordered[0]->payload);
  CHECK(l.v[0].x == 760);
  CHECK(l.v[1].x == 800);
  CHECK(l.v[1].y == 140);
  CHECK((l.v[1].color & 0xFF) == 0x80);
  const auto& q = std::get<Ui2dQuad>(ordered[1]->payload);
  CHECK(q.v[0].x == 760);
  CHECK(q.v[1].x == 800);
  const auto& b = std::get<Ui2dBlit>(ordered[2]->payload);
  CHECK(b.dst.left == 160);
  CHECK(b.dst.right == 340);
  CHECK(b.src.left == 10);
  CHECK(b.src.right == 100);
  const auto& h = std::get<Ui2dQuad>(ordered[3]->payload);
  CHECK(h.v[0].x == 1120);
}
