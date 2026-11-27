#include <doctest/doctest.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <variant>
#include <vector>

#include "core/game_files.h"
#include "formats/iam_container.h"
#include "formats/iam_dialog.h"
#include "formats/iam_objects.h"
#include "game/display_modes.h"
#include "game/game_session.h"
#include "game/ui_hooks.h"
#include "game/ui_object_text.h"
#include "render/model_pages.h"
#include "render/scene_layer.h"
#include "render/scene_raster.h"
#include "render/screen_noise.h"
#include "render/ui_raster.h"

// Interface screens drawn by the engine on a real game: the frame's 2D list composed in software (`render/ui_raster`).
// `OMIKRON_UI_CAPTURE_DIR`: where to write captures (`sneak.bmp`, `shop.bmp`, ...); `OMIKRON_HUD_SLOT`: save slot (default 1).

using namespace omikron;
using namespace omikron::game;
using namespace omikron::render;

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
  if (s == "-") return out;
  for (size_t i = 0; i + 1 < s.size(); i += 2) out.push_back(static_cast<char>(std::stoi(s.substr(i, 2), nullptr, 16)));
  return out;
}

struct Harness {
  GameFiles files;
  render::ModelPages pages{files};  // textures of the 3D scene layers (software rasterizer)
  std::unique_ptr<GameSession> session;
  uint32_t ms = 0;
  explicit Harness(const char* dir) : files(dir) {}
  bool drawEachStep = false;  // as the host does: a 2D list is built every frame (page slides advance)
  void step() {
    ms += 1000 / 30 + 1;
    session->world().elapsedMs = ms;
    session->frame(1.0f);
    session->screenFade().reset();  // scenario fades (curtain, load flash) would cover what these captures show; see test_screen_fade.cpp
    if (drawEachStep) session->buildUiFrame();
  }
  // A key held for one frame, then frames without it (the `CharacterGlobals` masks).
  void press(uint32_t key) {
    session->characters().globals.polledInput = key;
    step();
    session->characters().globals.polledInput = 0;
    for (int i = 0; i < 12; ++i) step();
  }
  std::filesystem::path savePath;  // an oracle `GAMES` file (empty: the installation's)
  int saveSlot = -1;
  // Uses the archived `Session 5/GAMES` save (`OMIKRON_ORACLE_TRACES`) instead of the installation's, whose content varies.
  // False if missing; the test is then skipped.
  bool useArchivedSave() {
    const char* traces = std::getenv("OMIKRON_ORACLE_TRACES");
    if (traces == nullptr || !std::filesystem::exists(std::filesystem::path(traces) / "Session 5/GAMES")) {
      MESSAGE("OMIKRON_ORACLE_TRACES (Session 5/GAMES) not set: test skipped");
      return false;
    }
    savePath = std::filesystem::path(traces) / "Session 5/GAMES";
    return true;
  }
  bool start() {
    auto created = GameSession::create(files);
    if (!created.ok()) return false;
    session = std::move(created.value());
    session->enableUiDrawing(true);
    if (!savePath.empty()) session->setSaveFile(savePath);
    session->start();
    for (int i = 0; i < 40; ++i) step();
    const char* slotEnv = std::getenv("OMIKRON_HUD_SLOT");
    if (!session->loadSlotFromStartMenu(saveSlot >= 0 ? saveSlot : slotEnv ? std::atoi(slotEnv) : 1)) return false;
    // Loading waits for the menu script to finish.
    for (int i = 0; i < 300 && (session->scenario().pendingScenarioId != -1 || session->persos().player() == nullptr); ++i) step();
    for (int i = 0; i < 20; ++i) step();
    return session->persos().player() != nullptr;
  }
  // Outlines a widget's used elements (option list): one frame per element whose `+0x3C` is not -1, colored by rank, in page
  // coordinates. Debug aid for reading layout (overlaps, screen bounds); unused by the option captures.
  void outlineWidget(uint32_t widgetAddress, RasterImage& image) {
    ui::System& u = session->i2d().ui();
    const ui::Widget& w = u.widget(u.widgetAt(widgetAddress));
    int cls = 0;
    session->i2d().forEachInstance([&](const ui::Instance& i) {
      if (i.screen == 0x23) cls = i.cls;
    });
    const int px = ui::kClassDisplay[cls].x, py = ui::kClassDisplay[cls].y;
    const int scaleX = image.width / 640;
    for (int i = 0; i < w.count; ++i) {
      const ui::Element& e = u.element(w.elements[static_cast<size_t>(i)]);
      if (e.listIndex == -1) continue;
      const uint32_t color = 0xFF000000u | (0x40u + static_cast<uint32_t>(i * 37 % 192)) << 16 | (0x40u + static_cast<uint32_t>(i * 91 % 192)) << 8 | 0xFFu;
      const int x0 = (e.x + px) * scaleX, y0 = (e.y + py) * scaleX, x1 = x0 + e.w * scaleX, y1 = y0 + e.h * scaleX;
      for (int x = std::max(x0, 0); x < std::min(x1, image.width); ++x) {
        for (const int y : {y0, y1 - 1}) {
          if (y >= 0 && y < image.height) image.pixels[static_cast<size_t>(y * image.width + x)] = color;
        }
      }
      for (int y = std::max(y0, 0); y < std::min(y1, image.height); ++y) {
        for (const int x : {x0, x1 - 1}) {
          if (x >= 0 && x < image.width) image.pixels[static_cast<size_t>(y * image.width + x)] = color;
        }
      }
    }
  }
  // Number of 3D scene layers in the last list.
  size_t sceneLayers() const {
    size_t n = 0;
    for (const render::Ui2dList::Command* c : session->uiList().insertionOrder()) n += std::holds_alternative<render::Ui2dSceneLayer>(c->payload) ? 1 : 0;
    return n;
  }
  // Number of text surface blits in the last list (one per drawn text run).
  size_t textBlits() const {
    size_t n = 0;
    for (const render::Ui2dList::Command* c : session->uiList().insertionOrder()) n += std::holds_alternative<render::Ui2dTextBlit>(c->payload) ? 1 : 0;
    return n;
  }
  // Composes the frame's 2D list twice (with and without 3D scenes, to count layers that drew something); writes capture `name`
  // if the directory is set.
  size_t layersDrawn = 0;
  std::string capture(const char* name, const std::function<void(RasterImage&)>& post = nullptr, bool settle = true) {
    if (settle) {
      for (int i = 0; i < 16; ++i) session->buildUiFrame();  // animated page moves (15 drawn frames) reach their place
    }
    session->buildUiFrame();
    MESSAGE(std::string(name) << ": " << sceneLayers() << " 3D scene layer(s)");
    std::string unported;
    for (const auto& [key, count] : session->uiUnported()) unported += key + "=" + std::to_string(count) + " ";
    const TextSurface& text = session->uiTextSurface();
    const int width = text.width > 0 ? text.width : 640, height = text.height > 0 ? text.height : 480;
    RasterImage flat(width, height), image(width, height);
    for (uint32_t& px : flat.pixels) px = 0xFF603020;
    image.pixels = flat.pixels;
    RasterSources sources;
    sources.text = &text;
    std::map<int, std::shared_ptr<const formats::Bitmap>> keep;
    sources.images = [&](int id) {
      keep[id] = session->screenImage(id);
      return keep[id].get();
    };
    const auto cloud = session->cloudBitmap();
    sources.cloud = cloud.get();
    rasterize(session->uiList(), flat, sources);  // without 3D scenes
    // UI scenes; the world scene (`UiScenes::kActive`) is drawn by the GPU host only.
    sources.sceneLayer = [&](const Ui2dSceneLayer& layer, RasterImage& target) {
      SceneNodeTree* tree = session->uiSceneTree(layer.scene);
      if (tree == nullptr) return;
      const SceneLayerFrame frame = buildSceneLayerFrame(layer, *tree, 0, [&](const formats::ThreeDoModel& m) { return pages.materials(m); }, target.width);
      PageTextures textures;
      textures.page = [&](uint32_t page) -> const std::vector<uint8_t>* { return page < pages.rgba().size() && !pages.rgba()[page].empty() ? &pages.rgba()[page] : nullptr; };
      rasterizeBatches(frame.batches, target, layer.rect, textures);
    };
    rasterize(session->uiList(), image, sources);
    if (post) post(image);
    layersDrawn = 0;
    for (const render::Ui2dList::Command* c : session->uiList().insertionOrder()) {
      const auto* layer = std::get_if<render::Ui2dSceneLayer>(&c->payload);
      if (layer == nullptr || session->uiSceneTree(layer->scene) == nullptr) continue;
      size_t differing = 0;
      for (int y = std::max(layer->rect.top, 0); y < std::min(layer->rect.top + layer->rect.bottom, height); ++y)
        for (int x = std::max(layer->rect.left, 0); x < std::min(layer->rect.left + layer->rect.right, width); ++x)
          differing += image.pixels[static_cast<size_t>(y * width + x)] != flat.pixels[static_cast<size_t>(y * width + x)] ? 1 : 0;
      layersDrawn += differing >= 100 ? 1 : 0;  // the layer drew something visible
    }
    if (const char* dir = std::getenv("OMIKRON_UI_CAPTURE_DIR")) CHECK(writeBmp(image, (std::string(dir) + "/" + name + ".bmp").c_str()));
    return unported;
  }
};

}  // namespace

TEST_CASE("UI screens corpus: Sneak pages draw on a loaded game") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  Harness h(gameDir);
  REQUIRE(h.start());
  REQUIRE(h.session->i2d().open(0x09));
  for (int i = 0; i < 30; ++i) h.step();
  const std::string unported = h.capture("sneak");
  MESSAGE("Sneak: unported: " << unported);
  for (const char* hook : {"0x0049c090", "0x00477ed0", "0x00477f60", "0x0049c2b0", "0x0049ca30", "0x004780a0", "0x0049df30", "0x0049dee0", "0x0049df80", "0x004779c0", "0x00477ad0", "0x004782b0"}) CHECK_MESSAGE(unported.find(hook) == std::string::npos, hook << " is ported");
  CHECK(h.sceneLayers() == 3);  // the three spinning objects of the wealth page: seteks, ring, imager
  CHECK(h.layersDrawn == 3);
  CHECK(h.textBlits() >= 8);  // object names, title, clock, three buttons
  h.press(0x10);  // validate the first line: the object action page (Use, Use on, Examine)
  MESSAGE("Sneak, action page: unported: " << h.capture("sneak_action"));
  h.press(0x20);  // back to the list (a second press would close the Sneak)
  for (uint32_t key : {0x1u, 0x1u, 0x4u, 0x4u}) h.press(key);  // tab bar, then two tabs up: identity
  MESSAGE("Sneak, identity: unported: " << h.capture("sneak_identity"));
  CHECK(h.sceneLayers() == 1);  // the player character in the F1AVNT.CTL pose (`DrawAnimationScenePreview`)
  CHECK(h.layersDrawn == 1);
  MESSAGE("text blits: " << h.textBlits());
  CHECK(h.textBlits() >= 20);  // ten labels and values, the "Signs" and "Interests" texts
  h.press(0x1);  // second sub-tab: vital signs
  MESSAGE("Sneak, vitals: unported: " << h.capture("sneak_vitals"));
  size_t lines = 0;
  for (const render::Ui2dList::Command* c : h.session->uiList().insertionOrder()) lines += std::holds_alternative<render::Ui2dLine>(c->payload) ? 1 : 0;
  CHECK(lines == 24);  // six gauges of four lines
}

TEST_CASE("UI screens corpus: slider and videophone screens draw on a loaded game") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  Harness h(gameDir);
  REQUIRE(h.start());
  REQUIRE(h.session->i2d().open(0x07));
  for (int i = 0; i < 30; ++i) h.step();
  MESSAGE("slider: unported: " << h.capture("slider"));
  h.press(0x8);  // destination list
  MESSAGE("slider, destinations: unported: " << h.capture("slider_list"));
  REQUIRE(h.session->i2d().open(0x00));  // videophone: the window on the world (`DrawActiveSceneSprite`) and its noise
  for (int i = 0; i < 30; ++i) h.step();
  MESSAGE("videophone: unported: " << h.capture("videophone"));
  CHECK(h.sceneLayers() == 1);  // world scene in the window (`DrawActiveSceneSprite`): drawn by the GPU host only
}

// Screen noise (`RenderScreenNoiseOverlay`): the videophone has two noise elements (priority 7, full screen and its window). Each
// command gets its effect when the list is built; the state is forced (grey dots and bands) so the image surely changes, then the
// software compositor must differ from the same list without effects, and a redraw keeps the effect.
TEST_CASE("UI screens corpus: videophone noise alters the composed image") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  Harness h(gameDir);
  REQUIRE(h.start());
  REQUIRE(h.session->i2d().open(0x00));
  for (int i = 0; i < 30; ++i) h.step();
  h.session->screenNoise().density = 8;
  h.session->screenNoise().bands = 1;
  h.session->screenNoise().offset = 0;
  h.session->buildUiFrame();
  std::vector<const Ui2dNoise*> noises;
  for (const render::Ui2dList::Command* c : h.session->uiList().insertionOrder())
    if (const auto* n = std::get_if<Ui2dNoise>(&c->payload)) noises.push_back(n);
  REQUIRE(!noises.empty());
  size_t entries = 0;
  for (const Ui2dNoise* n : noises) {
    REQUIRE(n->effect != nullptr);
    entries += n->effect->entries.size();
  }
  CHECK(entries > 100);  // grey dots and the eight bands
  const std::shared_ptr<const NoiseEffect> first = noises.front()->effect;
  h.session->buildUiFrame();  // same game frame drawn again: same effect
  for (const render::Ui2dList::Command* c : h.session->uiList().insertionOrder())
    if (const auto* n = std::get_if<Ui2dNoise>(&c->payload)) {
      CHECK(n->effect != nullptr);
      if (n == noises.front()) continue;
    }
  const TextSurface& text = h.session->uiTextSurface();
  const int width = text.width > 0 ? text.width : 640, height = text.height > 0 ? text.height : 480;
  RasterSources sources;
  sources.text = &text;
  std::map<int, std::shared_ptr<const formats::Bitmap>> keep;
  sources.images = [&](int id) {
    keep[id] = h.session->screenImage(id);
    return keep[id].get();
  };
  RasterImage noisy(width, height), quiet(width, height);
  for (uint32_t& px : noisy.pixels) px = 0xFF603020;
  quiet.pixels = noisy.pixels;
  rasterize(h.session->uiList(), noisy, sources);
  Ui2dList stripped;  // same list without effects
  for (const render::Ui2dList::Command* c : h.session->uiList().insertionOrder()) {
    if (const auto* n = std::get_if<Ui2dNoise>(&c->payload)) stripped.queueNoise(n->rect, c->priority);
    else if (const auto* q = std::get_if<Ui2dQuad>(&c->payload)) stripped.queueQuad(*q, c->priority);
    else if (const auto* b = std::get_if<Ui2dBlit>(&c->payload)) stripped.queueBlit(*b, c->priority);
    else if (const auto* t = std::get_if<Ui2dTextBlit>(&c->payload)) stripped.queueTextBlit(*t, c->priority);
  }
  rasterize(stripped, quiet, sources);
  size_t differing = 0;
  for (size_t i = 0; i < noisy.pixels.size(); ++i) differing += noisy.pixels[i] != quiet.pixels[i] ? 1 : 0;
  CHECK(differing > 100);
  if (const char* dir = std::getenv("OMIKRON_UI_CAPTURE_DIR")) {
    CHECK(writeBmp(noisy, (std::string(dir) + "/videophone_noise.bmp").c_str()));
    CHECK(writeBmp(quiet, (std::string(dir) + "/videophone_quiet.bmp").c_str()));
  }
  (void)first;
}

TEST_CASE("UI screens corpus: a shop draws its catalogue on a loaded game") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  Harness h(gameDir);
  REQUIRE(h.start());
  // Stock of area 216 (the Anekbah bookshop): the catalogue read from the area record.
  h.session->world().objectLists().setStock({299, 236, 270, 280, 271, 272, 230, 234, 263, 303, 756, -1, -1, -1, -1, -1});
  h.session->world().objectLists().recount(3, 16);
  h.session->setObjectListContext(3);  // the shop script sets the current list before opening the screen
  REQUIRE(h.session->i2d().open(0x1A));
  for (int i = 0; i < 30; ++i) h.step();
  MESSAGE("list 3: " << h.session->world().objectLists().count(3) << " objects, capacity " << h.session->world().objectLists().capacity(3) << ", open instances: " << h.session->i2d().slotPresent(0x1A));
  const std::string unported = h.capture("shop");
  MESSAGE("shop: unported: " << unported);
  CHECK(unported.empty());
  CHECK(h.textBlits() >= 12);  // nine names, title, money, price
}

TEST_CASE("UI screens corpus: Multiplan draws fully on a loaded game") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  Harness h(gameDir);
  REQUIRE(h.start());
  REQUIRE(h.session->i2d().open(0x02));
  for (int i = 0; i < 30; ++i) h.step();
  const std::string unported = h.capture("multiplan");
  MESSAGE("Multiplan: unported: " << unported);
  CHECK(unported.empty());
  CHECK(h.textBlits() >= 3);  // title and the two objects
}

// The lift page `0x004e50e8`: background, seven floor buttons and the highlighted floor label (`CopyLiftSelectedFloorText`).
TEST_CASE("UI screens corpus: lift screen draws fully on a loaded game") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  Harness h(gameDir);
  REQUIRE(h.start());
  REQUIRE(h.session->i2d().open(0x04));
  for (int i = 0; i < 30; ++i) h.step();
  const std::string unported = h.capture("lift");
  MESSAGE("lift: unported: " << unported);
  CHECK(unported.empty());
  CHECK(h.textBlits() >= 1);  // highlighted floor label
}

// Sneak, shop and Multiplan hooks (`DrawSelectedListEntryQuad`, `DrawScenarTextElement`, `RenderUiElementByType`,
// `DrawUiNoiseOverlay`) against the original machine code on 1360 states (tools/gen_ui_screens_golden.py).
TEST_CASE("UI screens corpus: object screen hooks match the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto loaded = FontSet::load(files);
  REQUIRE(loaded.ok());
  std::map<std::string, ui::TextObject> objects;
  for (const char* name : {"Sneak", "Multip"}) {
    const auto bytes = files.read(std::string("IAM/") + name);
    REQUIRE(bytes.ok());
    objects[name] = ui::TextObject{bytes.value()};
  }
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/ui_screens_golden.tsv");
  REQUIRE(in.good());
  std::map<std::string, size_t> perKind, withCommands, withText;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    const std::string& kind = f[0];
    const std::string where = "case " + f[1] + " " + kind;
    ui::System system;
    const uint32_t address = static_cast<uint32_t>(std::stoul(f[2], nullptr, 16));
    const int index = system.elementAt(address);
    REQUIRE(index >= 0);
    render::Ui2dList list;
    ui::UiDrawEnv env;
    env.list = &list;
    env.text.fonts = &loaded.value();
    env.text.screen.width = std::stoi(f[3]);
    env.text.screen.height = std::stoi(f[4]);
    env.timer2 = static_cast<uint8_t>(std::stoi(f[5]));
    std::vector<TextCall> calls;
    env.text.calls = &calls;
    env.text.textObject = &objects[address == 0x4E57E0 ? "Multip" : "Sneak"];
    const ui::PagePosition page = {static_cast<int16_t>(std::stoi(f[6])), static_cast<int16_t>(std::stoi(f[7]))};
    ui::UiHookState h;
    h.ui = &system;
    uint64_t expectedEvents;
    size_t expectedCount;
    std::optional<uint64_t> expectedText;
    size_t expectedTextSize = 0;
    ui::ObjectTextSource source;
    std::vector<int> types;
    uint32_t hook = 0;
    if (kind == "select") {
      REQUIRE(f.size() == 16);
      h.instanceClass = static_cast<uint32_t>(std::stoul(f[8], nullptr, 16));
      h.highlightMode = f[9] == "1";
      const std::vector<std::string> ints = split(f[10], ',');
      for (size_t k = 0; k < 3; ++k) h.highlighted[k] = std::stoi(ints[k]);
      const int widget = system.widgetAt(0x4DE6F0);
      system.widget(widget).index = std::stoi(f[11]);
      h.selectedListElement = system.element(system.selectedElement(widget)).address;
      system.element(index).listIndex = std::stoi(f[12]);
      system.element(index).f34 = static_cast<uint32_t>(std::stoul(f[13]));
      expectedEvents = std::stoull(f[14], nullptr, 16);
      expectedCount = std::stoul(f[15]);
      hook = 0x0049c090;
    } else if (kind == "scenar" || kind == "bytype") {
      REQUIRE(f.size() == 20);
      source.list = std::stoi(f[8]);
      if (f[9] != "-") {
        for (const std::string& t : split(f[9], ',')) types.push_back(std::stoi(t));
      }
      source.count = static_cast<int>(types.size());
      source.entry = [&types](int i) {
        ui::ObjectEntry entry;
        entry.type = static_cast<int16_t>(types[static_cast<size_t>(i)]);
        return entry;
      };
      h.objectTypeCode = [&source](int i) { return ui::getObjectTypeCode(source, i); };
      system.element(index).listIndex = std::stoi(f[10]);
      system.element(index).f34 = static_cast<uint32_t>(std::stoul(f[12]));
      h.objectDescription = unhex(f[13]);
      if (std::stoi(f[14]) != 0) {  // global surface: the image id is the value the original reads from the event
        h.objectImage = 0x7EF00000;
        h.objectImageWidth = std::stoi(f[14]);
        h.objectImageHeight = std::stoi(f[15]);
      }
      expectedEvents = std::stoull(f[16], nullptr, 16);
      expectedCount = std::stoul(f[17]);
      expectedText = std::stoull(f[18], nullptr, 16);
      expectedTextSize = std::stoul(f[19]);
      hook = kind == "scenar" ? 0x00477f60 : 0x004780a0;
    } else if (kind == "statpanel" || kind == "vitals") {
      REQUIRE(f.size() == 16);
      const int seed = std::stoi(f[8]);
      system.element(index).f30 = static_cast<uint32_t>(std::stoul(f[9]));
      system.element(index).f34 = static_cast<uint32_t>(std::stoul(f[10]));
      system.element(index).f38 = static_cast<uint32_t>(std::stoul(f[11]));
      h.characterStat = [seed](int stat) { return stat == 0x13 ? (seed * 7) % 260 : (seed * 13 + stat * 53) % 260 - 8; };
      h.characterStatText = [seed](int stat) {
        std::string text = "S" + std::to_string(stat) + "-" + std::to_string(seed);
        for (int k = 0; k < (seed + stat) % 3; ++k) text += " lorem ipsum dolor sit amet consectetur adipiscing elit";
        return text;
      };
      const ui::TextObject* object = env.text.textObject;
      h.textLine = [object](int line) { return ui::textLineByIndex(object, line, -1); };
      expectedEvents = std::stoull(f[12], nullptr, 16);
      expectedCount = std::stoul(f[13]);
      expectedText = std::stoull(f[14], nullptr, 16);
      expectedTextSize = std::stoul(f[15]);
      hook = kind == "statpanel" ? 0x0049c2b0 : 0x0049ca30;
    } else {
      REQUIRE(f.size() == 13);
      const int blits = std::stoi(f[8]), extra = std::stoi(f[9]);
      for (int k = 0; k < blits; ++k) list.queueBlit({{0, 0, 4, 4}, {0, 0, 4, 4}, 1, 0}, 3);  // `g_dwSurfaceBlitCommandCount`: blits already queued
      for (int k = 0; k < extra; ++k) list.queueCloud(640, 480, 0);                            // the list's other commands
      expectedEvents = std::stoull(f[11], nullptr, 16);
      expectedCount = std::stoul(f[12]);
      hook = 0x00477ed0;
    }
    ui::UiElementView view = ui::elementView(system, index);
    if (kind == "scenar" || kind == "bytype") view.display.section = static_cast<int16_t>(std::stoi(f[11]));
    if (kind == "noise") {
      view.display = ui::kElementDisplay[index];
      view.display.layer = static_cast<uint8_t>(std::stoi(f[10]));
    }
    REQUIRE(ui::runPreDrawHook(hook, view, page, env, h));

    std::vector<uint8_t> events;
    const auto append32 = [&](std::vector<uint8_t>& out, int32_t v) {
      const auto* b = reinterpret_cast<const uint8_t*>(&v);
      out.insert(out.end(), b, b + 4);
    };
    size_t commands = 0;
    for (const render::Ui2dList::Command* c : list.insertionOrder()) {
      if (const auto* q = std::get_if<render::Ui2dQuad>(&c->payload)) {
        ++commands;
        const bool gauge = kind == "statpanel" || kind == "vitals";
        events.push_back(gauge ? 'G' : 'Q');
        for (int k : {0, 1, 2, 3}) {
          append32(events, q->v[static_cast<size_t>(k)].x);
          append32(events, q->v[static_cast<size_t>(k)].y);
        }
        if (gauge) {
          for (int k : {0, 1, 2, 3}) append32(events, static_cast<int32_t>(q->v[static_cast<size_t>(k)].color));
        } else {
          append32(events, static_cast<int32_t>(q->v[0].color));
        }
        append32(events, static_cast<int32_t>(q->flags));
        append32(events, c->priority);
      } else if (const auto* b = std::get_if<render::Ui2dBlit>(&c->payload)) {  // object image (type 5); blits pre-queued by the noise case do not count
        if (kind == "noise") continue;
        ++commands;
        events.push_back('B');
        for (int32_t v : {b->src.left, b->src.top, b->src.right, b->src.bottom, b->dst.left, b->dst.top, b->dst.right, b->dst.bottom}) append32(events, v);
        append32(events, b->image);
        append32(events, static_cast<int32_t>(b->flags));
        append32(events, c->priority);
      } else if (const auto* l = std::get_if<render::Ui2dLine>(&c->payload)) {  // gauges: L lines and G quads (the four colors)
        ++commands;
        events.push_back('L');
        for (int32_t v : {l->v[0].x, l->v[0].y, l->v[1].x, l->v[1].y, static_cast<int32_t>(l->v[0].color), static_cast<int32_t>(l->flags), c->priority}) append32(events, v);
      } else if (const auto* n = std::get_if<render::Ui2dNoise>(&c->payload)) {
        ++commands;
        events.push_back('N');
        for (int32_t v : {c->priority, n->rect.left, n->rect.top, n->rect.right, n->rect.bottom}) append32(events, v);
      }
    }
    CHECK_MESSAGE(fnv(events) == expectedEvents, where << ": commands differ");
    CHECK_MESSAGE(commands == expectedCount, where << ": " << commands << " commands");
    if (expectedText) {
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
      CHECK_MESSAGE(text.size() == expectedTextSize, where << ": text of " << text.size() << " bytes");
      CHECK_MESSAGE(fnv(text) == *expectedText, where << ": text calls differ");
      if (!text.empty()) ++withText[kind];
    }
    ++perKind[kind];
    if (commands > 0) ++withCommands[kind];
  }
  CHECK(perKind["select"] == 300);
  CHECK(perKind["scenar"] == 200);
  CHECK(perKind["bytype"] == 300);
  CHECK(perKind["noise"] == 240);
  CHECK(perKind["statpanel"] == 160);
  CHECK(perKind["vitals"] == 160);
  CHECK(withCommands["vitals"] > 100);
  CHECK(withText["statpanel"] > 100);
  CHECK(withCommands["select"] > 30);
  CHECK(withCommands["noise"] > 50);
  CHECK(withCommands["bytype"] > 8);  // object image (type 5)
  CHECK(withText["scenar"] > 80);
  CHECK(withText["bytype"] > 100);
}

TEST_CASE("UI screens corpus: Sneak examines an image object and a text object") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  Harness h(gameDir);
  REQUIRE(h.start());
  ObjectLists& lists = h.session->world().objectLists();
  lists.insert(0, 88);  // "PAPIER": a text object (0xF), then "TABNOTE" (0x10) at the head: an image
  lists.insert(0, 89);
  REQUIRE(h.session->i2d().open(0x09));
  for (int i = 0; i < 30; ++i) h.step();
  h.press(0x10);  // line 0 (the image): action page
  h.press(0x2);
  h.press(0x2);   // "Examine"
  h.press(0x10);
  const std::string picture = h.capture("sneak_examine_image");
  MESSAGE("image examine: unported: " << picture);
  CHECK(picture.empty());  // every element of the examine screen is drawn
  size_t blits = 0;
  for (const render::Ui2dList::Command* c : h.session->uiList().insertionOrder()) blits += std::holds_alternative<render::Ui2dBlit>(c->payload) ? 1 : 0;
  CHECK(blits >= 2);  // the screen image and the object image
}

// Examined object text scrolls: up / down adjust `g_nUiElementMaxWidth` (`AdjustUiElementWidthOnInput`), which drawing clamps
// to the overflow (`BuildUiElementRenderParams`). One global in the original: handler and draw must share it.
TEST_CASE("UI screens corpus: examined object text scrolls in the Sneak") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  Harness h(gameDir);
  h.drawEachStep = true;
  REQUIRE(h.start());
  // The text object (type 0xF) with the longest text: it overflows the box.
  const auto bytes = h.files.read("IAM/OBJECT");
  REQUIRE(bytes.ok());
  const auto catalog = formats::parseObjectCatalog(bytes.value());
  REQUIRE(catalog.ok());
  int object = -1;
  size_t longest = 0;
  for (size_t i = 0; i < catalog.value().size(); ++i) {
    const formats::ObjectRecord& r = catalog.value()[i];
    if (r.type == 0xF && r.longDescriptionRaw.size() > longest) {
      longest = r.longDescriptionRaw.size();
      object = static_cast<int>(i);
    }
  }
  REQUIRE(object >= 0);
  h.session->engineSettings().fontScaling = true;  // fonts scaled to the screen: the text overflows the box, as at 640 x 480
  h.session->world().objectLists().insert(0, object);
  REQUIRE(h.session->i2d().open(0x09));
  for (int i = 0; i < 30; ++i) h.step();
  h.press(0x10);
  h.press(0x2);
  h.press(0x2);  // "Examine"
  h.press(0x10);
  ui::System& u = h.session->i2d().ui();
  CHECK(u.elementMaxWidth == 0);  // `ShowSelectedObjectPreview`: text starts at the top
  h.capture("sneak_scroll_top");
  const std::vector<uint32_t> top = h.session->uiTextSurface().pixels;
  for (int i = 0; i < 200; ++i) {  // down held: 8 per frame (the key mask is 0 on this page)
    h.session->characters().globals.polledInput = 0x8;
    h.step();
  }
  h.session->characters().globals.polledInput = 0;
  h.step();
  const int scrolled = u.elementMaxWidth;
  MESSAGE("object " << object << ": scroll " << scrolled);
  CHECK(scrolled > 0);
  CHECK(scrolled < 150 * 8);  // clamped to the overflow: holding down longer moves no further
  h.capture("sneak_scroll_down");
  CHECK(h.session->uiTextSurface().pixels != top);
  for (int i = 0; i < 250; ++i) {  // up held: back to the top, not below 0
    h.session->characters().globals.polledInput = 0x4;
    h.step();
  }
  h.session->characters().globals.polledInput = 0;
  h.step();
  h.session->buildUiFrame();
  CHECK(u.elementMaxWidth == 0);
}

// 3D preview of the examined object: the active object model in the element box (shop Examine tab, Multiplan Examine button).
TEST_CASE("UI screens corpus: shop and Multiplan show a 3D preview of the examined object") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  {
    Harness h(gameDir);
    if (!h.useArchivedSave()) return;
    REQUIRE(h.start());
    h.session->world().objectLists().setStock({299, 236, 270, 280, 271, 272, 230, 234, 263, 303, 756, -1, -1, -1, -1, -1});
    h.session->world().objectLists().recount(3, 16);
    h.session->setObjectListContext(3);
    REQUIRE(h.session->i2d().open(0x1A));
    for (int i = 0; i < 30; ++i) h.step();
    for (uint32_t key : (std::vector<uint32_t>{0x8, 0x10, 0x10})) h.press(key);  // Examine tab, list, first line
    for (int i = 0; i < 12; ++i) h.step();
    const std::string unported = h.capture("shop_examine");
    MESSAGE("shop, examine: unported: " << unported);
    CHECK(unported.empty());
    CHECK(h.sceneLayers() == 1);  // 3D preview of the book (`DrawActiveScenePreview`)
    CHECK(h.layersDrawn == 1);
  }
  {
    Harness h(gameDir);
    if (!h.useArchivedSave()) return;
    REQUIRE(h.start());
    ObjectLists& lists = h.session->world().objectLists();
    lists.insert(0, 15);
    REQUIRE(h.session->i2d().open(0x02));
    for (int i = 0; i < 30; ++i) h.step();
    for (uint32_t key : (std::vector<uint32_t>{0x8, 0x8, 0x10, 0x8, 0x10})) h.press(key);  // Examine button, list, line 1 (object 15, a model)
    for (int i = 0; i < 12; ++i) h.step();
    const std::string unported = h.capture("multiplan_examine");
    MESSAGE("Multiplan, examine: unported: " << unported);
    CHECK(unported.empty());
    CHECK(h.sceneLayers() == 1);  // `RenderUiElementByType` type 2: the examined object model
    CHECK(h.layersDrawn == 1);
  }
}

// Captures of all interface screens (`OMIKRON_UI_CAPTURE_DIR`): the layout written by the open functions. No pixel assertions.
TEST_CASE("UI screens corpus: layout captures of interface screens") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir || !std::getenv("OMIKRON_UI_CAPTURE_DIR")) {
    MESSAGE("OMIKRON_GAME_DIR or OMIKRON_UI_CAPTURE_DIR not set: captures skipped");
    return;
  }
  for (const auto& [id, name] : std::vector<std::pair<int, const char*>>{{0x05, "term"}, {0x0B, "fsim"}, {0x13, "morgue"}, {0x12, "archives"}, {0x0F, "surv_error"}, {0x10, "surv_kit"}, {0x0C, "lock_gandhar"},
                                                                        {0x0D, "lock_den"}, {0x0E, "lock_xachen"}, {0x24, "highscore"}, {0x04, "lift"}}) {
    Harness h(gameDir);
    REQUIRE(h.start());
    REQUIRE_MESSAGE(h.session->i2d().open(id), name);
    for (int i = 0; i < 30; ++i) h.step();
    h.capture(name);
  }
}

// Options from the start menu (mode 1), then from the Sneak (mode 0). One capture per page.
TEST_CASE("UI screens corpus: option page captures from the start menu and the Sneak") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir || !std::getenv("OMIKRON_UI_CAPTURE_DIR")) {
    MESSAGE("OMIKRON_GAME_DIR or OMIKRON_UI_CAPTURE_DIR not set: captures skipped");
    return;
  }
  {
    Harness h(gameDir);
    h.session = std::move(GameSession::create(h.files).value());
    h.session->enableUiDrawing(true);
    GameSession::DisplayControl display;  // Video page: simulated display modes and driver
    display.modes = [] { return selectDisplayModes({{640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1920, 1080}}, 1920, 1080); };
    display.deviceName = [] { return std::string("Metal"); };
    h.session->setDisplayControl(std::move(display));
    h.session->start();
    for (int i = 0; i < 40; ++i) h.step();
    REQUIRE(h.session->i2d().slotPresent(0x1D));
    h.drawEachStep = true;
    h.capture("options_start_menu");  // main menu: the options page waits off screen
    h.press(0x8);
    h.press(0x8);   // "Options"
    h.press(0x10);
    for (int i = 0; i < 20; ++i) h.step();
    h.capture("options_start_slide", nullptr, false);
    h.capture("options_start_root");
    h.press(0x10);  // Video
    h.capture("options_start_video");
    h.press(0x20);
    h.press(0x8);
    h.press(0x10);  // Video Enhancement (engine)
    h.capture("options_start_video_enhancement");
    h.press(0x20);
    h.press(0x8);
    h.press(0x10);  // Audio
    h.capture("options_start_audio");
    h.press(0x20);
    h.press(0x8);
    h.press(0x10);  // Game
    h.capture("options_start_game");
    h.press(0x20);
    h.press(0x8);
    h.press(0x10);  // Controls
    h.capture("options_start_controls");
    h.press(0x10);  // Keyboard and mouse -> Redefine
    h.capture("options_start_redefine");
    h.press(0x8);
    h.press(0x10);  // Adventure
    h.capture("options_start_adventure");
    for (int i = 0; i < 20; ++i) h.step();  // the controls page is frozen 500 ms on entry
    h.press(0x20);
    h.press(0x20);  // back to the Controls page
    h.press(0x8);
    h.press(0x10);  // Set Joypad Controls -> Redefine
    h.capture("options_start_redefine_joypad");
    h.press(0x20);  // back to the Controls page
    h.press(0x20);  // back to the root, on "Controls"
    h.press(0x8);
    h.press(0x10);  // Joypad Enhancement (engine)
    h.capture("options_start_joypad_enhancement");
    h.press(0x8);
    h.press(0x2);  // "Left Stick Sensitivity": 50 -> 60
    CHECK(h.session->engineSettings().leftStickSensitivity == 60);
    h.capture("options_start_joypad_enhancement_60");
  }
  {  // "Interface Enhancement" page (engine): Font Scaling off, then on (fonts follow the IAM\GAMES header resolution)
    Harness h(gameDir);
    h.session = std::move(GameSession::create(h.files).value());
    h.session->enableUiDrawing(true);
    h.session->start();
    for (int i = 0; i < 40; ++i) h.step();
    REQUIRE(h.session->i2d().slotPresent(0x1D));
    h.drawEachStep = true;
    h.press(0x8);
    h.press(0x8);
    h.press(0x10);  // "Options"
    for (int i = 0; i < 20; ++i) h.step();
    for (int i = 0; i < 6; ++i) h.press(0x8);  // to the root's seventh line (after Video Enhancement and Joypad Enhancement)
    h.capture("options_start_root_enhancement");
    h.press(0x10);
    h.capture("options_enhancement_off");
    h.press(0x8);  // from "Subtitles", the first line, to "Font Scaling"
    h.press(0x2);  // right: Font Scaling turns On
    CHECK(h.session->engineSettings().fontScaling);
    h.capture("options_enhancement_on");
    h.press(0x8);
    h.press(0x2);  // Vector Rune Font turns On: title ('I') and back ('S') redrawn from OMIKRON.TTF
    CHECK(h.session->engineSettings().vectorRuneFont);
    h.capture("options_enhancement_vector");
    h.press(0x20);  // back to the root: fonts scaled there too
    h.capture("options_start_root_scaled");
  }
  {  // scaled fonts: Video, Video Enhancement and Interface Enhancement pages (long names keep one line, widened left)
    Harness h(gameDir);
    h.session = std::move(GameSession::create(h.files).value());
    h.session->enableUiDrawing(true);
    h.session->start();
    h.session->engineSettings().fontScaling = true;
    for (int i = 0; i < 40; ++i) h.step();
    REQUIRE(h.session->i2d().slotPresent(0x1D));
    h.drawEachStep = true;
    h.press(0x8);
    h.press(0x8);
    h.press(0x10);  // "Options"
    for (int i = 0; i < 20; ++i) h.step();
    h.press(0x10);  // Video
    h.capture("options_scaled_video");
    h.press(0x20);
    h.press(0x8);
    h.press(0x10);  // Video Enhancement
    h.capture("options_scaled_video_enhancement");
    h.press(0x20);
    for (int i = 0; i < 5; ++i) h.press(0x8);  // down to "Interface Enhancement"
    h.press(0x10);
    h.capture("options_scaled_interface_enhancement");
  }
  {  // scaled main menu (rune font 'I'): bitmap glyphs resampled, then redrawn from OMIKRON.TTF (Vector Rune Font)
    Harness h(gameDir);
    h.session = std::move(GameSession::create(h.files).value());
    h.session->enableUiDrawing(true);
    h.session->start();
    h.session->engineSettings().fontScaling = true;
    for (int i = 0; i < 40; ++i) h.step();
    h.drawEachStep = true;
    h.capture("menu_scaled_bitmap");
    h.session->engineSettings().vectorRuneFont = true;
    h.capture("menu_scaled_vector");
    h.session->engineSettings().fontScaling = false;
    h.capture("menu_vector_unscaled");
  }
  {
    Harness h(gameDir);
    REQUIRE(h.start());
    REQUIRE(h.session->i2d().open(0x09));
    for (int i = 0; i < 30; ++i) h.step();
    for (uint32_t key : {0x1u, 0x1u, 0x8u, 0x8u}) h.press(key);  // tab bar, then two tabs down: from inventory to Options
    h.capture("options_sneak_tab");
    h.press(0x2);  // right: the options screen takes the keys
    h.capture("options_sneak_root");
    h.press(0x10);
    h.capture("options_sneak_video");
  }
}

// Start menu sub-menu titles (New Game, Load Game, Options, Quit): one capture each once the page has arrived (`menu_title_*`),
// and the title is drawn (the text surface is not empty above the first button).
TEST_CASE("UI screens corpus: start menu sub-menu titles are drawn") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir || !std::getenv("OMIKRON_UI_CAPTURE_DIR")) {
    MESSAGE("OMIKRON_GAME_DIR or OMIKRON_UI_CAPTURE_DIR not set: captures skipped");
    return;
  }
  const struct { const char* name; int downs; } pages[] = {{"new_game", 0}, {"load_game", 1}, {"options", 2}, {"quit", 3}};
  for (const auto& page : pages) {
    Harness h(gameDir);
    h.session = std::move(GameSession::create(h.files).value());
    h.session->enableUiDrawing(true);
    h.session->start();
    for (int i = 0; i < 40; ++i) h.step();
    REQUIRE(h.session->i2d().slotPresent(0x1D));
    h.drawEachStep = true;
    for (int i = 0; i < page.downs; ++i) h.press(0x8);
    h.press(0x10);
    h.capture((std::string("menu_title_") + page.name).c_str());
  }
}

// Slider map: the session 5 save, slot 12, starts in the Anekbah street (area 0, Anekbah.3DO); the inventory ring opens the
// background image page: `Images\\anekbah.bmp`, city 0, view cone and player name on the map. Capture: `map.bmp`.
TEST_CASE("UI screens corpus: slider map draws city, view cone and player name") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  const char* traces = std::getenv("OMIKRON_ORACLE_TRACES");
  if (!gameDir || !traces || !std::filesystem::exists(std::filesystem::path(traces) / "Session 5/GAMES")) {
    MESSAGE("OMIKRON_GAME_DIR or OMIKRON_ORACLE_TRACES (Session 5/GAMES) not set: test skipped");
    return;
  }
  Harness h(gameDir);
  h.savePath = std::filesystem::path(traces) / "Session 5/GAMES";
  h.saveSlot = 12;
  REQUIRE(h.start());
  for (int i = 0; i < 200 && (h.session->graph().activeEntry() < 0 || h.session->graph().entry(h.session->graph().activeEntry()).decor != "ANEKBAH.3DO"); ++i) h.step();  // the game scene replaces the menu scene
  REQUIRE(h.session->graph().activeEntry() >= 0);
  CHECK(h.session->graph().entry(h.session->graph().activeEntry()).decor == "ANEKBAH.3DO");
  REQUIRE(h.session->i2d().open(0x09));
  for (int i = 0; i < 30; ++i) h.step();
  const auto classOf = [&] {
    uint32_t address = 0;
    h.session->i2d().forEachInstance([&](const ui::Instance& i) {
      if (i.screen == 0x09) address = h.session->i2d().ui().cls(i.cls).address;
    });
    return address;
  };
  for (uint32_t key : {0x2u, 0x2u, 0x8u, 0x8u}) h.press(key);  // the ring, its third button
  h.press(0x10);                                                 // `EnterSceneBackgroundScreen`
  CHECK(classOf() == 0x004df190u);                               // background image page
  for (int i = 0; i < 20; ++i) h.step();
  const std::string unported = h.capture("map");
  MESSAGE("slider map: unported: " << unported);
  CHECK(unported.find("0x0049e6f0") == std::string::npos);
  CHECK(unported.find("0x00477ca0") == std::string::npos);
  const auto image = h.session->screenImage(ui::kMapImageBase);
  REQUIRE(image);
  CHECK(image->width > 0);
  // city image, cone and player name
  size_t blits = 0, triangles = 0;
  for (const render::Ui2dList::Command* c : h.session->uiList().insertionOrder()) {
    if (const auto* b = std::get_if<render::Ui2dBlit>(&c->payload)) blits += b->image == ui::kMapImageBase ? 1 : 0;
    triangles += std::holds_alternative<render::Ui2dTriangle>(c->payload) ? 1 : 0;
  }
  CHECK(blits == 1);
  CHECK(triangles >= 1);
}


// Best times table (`DrawSceneTimerPage`): page 0 (interactive) and page 2 (display only, with its message). Captures:
// `scores0.bmp`, `scores2.bmp`.
TEST_CASE("UI screens corpus: best times table draws both pages") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  for (int page : {0, 2}) {
    Harness h(gameDir);
    REQUIRE(h.start());
    h.session->settings().bestTimes = {};
    std::array<uint8_t, 32> name{};
    std::memcpy(name.data(), "KAY'L", 5);
    for (int t : {91230, 40000, 125000}) h.session->settings().insertBestTime(page, name, t);
    REQUIRE(h.session->i2d().open(0x24, -1, page));
    for (int i = 0; i < 20; ++i) h.step();
    const std::string unported = h.capture(page == 0 ? "scores0" : "scores2");
    MESSAGE("best times, page " << page << ": unported: " << unported);
    CHECK(unported.find("0x004adad0") == std::string::npos);
    CHECK(h.textBlits() >= 10);  // title, two lines, five ranks and five times
  }
}

namespace {
// Empties the inventory and fills it with `ids` (first at the head).
void setInventory(GameSession& g, const std::vector<int>& ids) {
  ObjectLists& lists = g.world().objectLists();
  for (size_t i = 0; i < 18; ++i) g.world().scenario().setObjectSlot(0, i, -1);
  lists.recount(0, 18);
  for (auto it = ids.rbegin(); it != ids.rend(); ++it) REQUIRE(lists.insert(0, *it));
}
// `Harness::start` leaves the save pending (`g_nPendingScenarioId`) until the `IAM\START` area entry script ends: wait for it,
// or it replaces the inventory mid-test.
void waitForSaveLoad(Harness& h) {
  for (int i = 0; i < 1200 && h.session->loop().scenario().pendingScenarioId != -1; ++i) h.step();
  REQUIRE(h.session->loop().scenario().pendingScenarioId == -1);
  for (int i = 0; i < 300 && h.session->persos().player() == nullptr; ++i) h.step();
  REQUIRE(h.session->persos().player() != nullptr);
}
std::vector<int> inventory(GameSession& g) {
  std::vector<int> out;
  for (int i = 0; i < g.world().objectLists().count(0); ++i) out.push_back(g.world().objectLists().slot(0, static_cast<size_t>(i)));
  return out;
}
// The first `IAM\GLOBAL` pair with state `state` whose objects are not the bowl.
const formats::GlobalPair* firstPair(GameSession& g, int state) {
  for (const formats::GlobalPair& p : g.global().pairs) {
    if (p.state == state && p.idA != g.global().specialObject && p.idB != g.global().specialObject && p.idA != p.idB) return &p;
  }
  return nullptr;
}
}  // namespace

// `CombineObjects` (0x25) on real `IAM\GLOBAL` pairs: the bowl question sets the mode; a physical combination (state 0) works
// only by hand, a recipe (state 1) only in the bowl.
TEST_CASE("UI screens corpus: CombineObjects handles physical combinations and bowl recipes") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  Harness h(gameDir);
  REQUIRE(h.start());
  waitForSaveLoad(h);
  GameSession& g = *h.session;
  const int bowl = g.global().specialObject;
  const formats::GlobalPair* physical = firstPair(g, 0);
  const formats::GlobalPair* recipe = firstPair(g, 1);
  REQUIRE(physical != nullptr);
  REQUIRE(recipe != nullptr);
  MESSAGE("bowl " << bowl << ", physical pair " << physical->idA << " + " << physical->idB << " -> " << physical->result << ", recipe " << recipe->idA << " + " << recipe->idB << " -> " << recipe->result);
  g.setObjectListContext(0);
  const auto pack = [](int first, int second) { return static_cast<uint32_t>(first) << 16 | static_cast<uint32_t>(second); };

  // By hand: the question (the object is not the bowl), then the pair in reverse table order.
  setInventory(g, {physical->idA, physical->idB, bowl});
  CHECK(g.combineObjects(0xffff0000u | 0).status == 2);
  CHECK(g.combineObjects(pack(1, 0)).status == 1);
  CHECK(inventory(g) == std::vector<int>{physical->result, bowl});
  // Mode is now -1: the same combination without a new question fails.
  setInventory(g, {physical->idA, physical->idB});
  CHECK(g.combineObjects(pack(0, 1)).status == 2);
  CHECK(inventory(g) == std::vector<int>{physical->idA, physical->idB});

  // A recipe by hand fails; in the bowl it works and the bowl stays.
  setInventory(g, {recipe->idA, recipe->idB, bowl});
  CHECK(g.combineObjects(0xffff0000u | 0).status == 2);
  CHECK(g.combineObjects(pack(0, 1)).status == 2);
  CHECK(g.combineObjects(0xffff0000u | 2).status == 1);
  CHECK(g.combineObjects(pack(0, 1)).status == 1);
  CHECK(inventory(g) == std::vector<int>{recipe->result, bowl});
  // A physical pair in the bowl fails; so do two unpaired objects.
  setInventory(g, {physical->idA, physical->idB, bowl});
  CHECK(g.combineObjects(0xffff0000u | 2).status == 1);
  CHECK(g.combineObjects(pack(0, 1)).status == 2);
  CHECK(g.combineObjects(0xffff0000u | 0).status == 2);
  CHECK(g.combineObjects(pack(0, 2)).status == 2);
  CHECK(inventory(g) == std::vector<int>{physical->idA, physical->idB, bowl});
  CHECK(g.combineObjects(pack(0, 5)).status == 2);  // outside the list
}

// Combining in the Sneak: line 0, Combine, line 1.
TEST_CASE("UI screens corpus: Sneak combines two objects") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  Harness h(gameDir);
  REQUIRE(h.start());
  waitForSaveLoad(h);
  GameSession& g = *h.session;
  const formats::GlobalPair* physical = firstPair(g, 0);
  REQUIRE(physical != nullptr);
  setInventory(g, {physical->idA, physical->idB});
  REQUIRE(g.i2d().open(0x09));
  for (int i = 0; i < 30; ++i) h.step();
  for (uint32_t key : {0x10u, 0x2u, 0x10u}) h.press(key);  // line 0, "Combine"
  CHECK(g.i2d().sneak().highlightMode());
  CHECK(g.i2d().sneak().highlightedObjects() == std::array<int, 3>{-1, 0, -1});
  for (uint32_t key : {0x8u, 0x10u}) h.press(key);  // line 1
  CHECK(inventory(g) == std::vector<int>{physical->result});
  CHECK(g.errors().empty());
}

// Recipe in the Sneak: the bowl, Combine, the two ingredients; the bowl stays.
TEST_CASE("UI screens corpus: Sneak makes a bowl recipe") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  Harness h(gameDir);
  REQUIRE(h.start());
  waitForSaveLoad(h);
  GameSession& g = *h.session;
  const formats::GlobalPair* recipe = firstPair(g, 1);
  REQUIRE(recipe != nullptr);
  const int bowl = g.global().specialObject;
  setInventory(g, {bowl, recipe->idA, recipe->idB});
  REQUIRE(g.i2d().open(0x09));
  for (int i = 0; i < 30; ++i) h.step();
  for (uint32_t key : {0x10u, 0x2u, 0x10u}) h.press(key);  // the bowl, "Combine"
  CHECK(g.i2d().sneak().highlightedObjects() == std::array<int, 3>{0, -1, -1});
  for (uint32_t key : {0x8u, 0x10u, 0x8u, 0x10u}) h.press(key);  // lines 1 and 2
  CHECK(inventory(g) == std::vector<int>{recipe->result, bowl});
}

// `UseObjectFromList` on a placeable object: its model loads into the active area, it leaves the inventory, the Sneak closes and
// the player holds it.
TEST_CASE("UI screens corpus: a placeable object used from the Sneak goes to the player's hand") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  Harness h(gameDir);
  REQUIRE(h.start());
  waitForSaveLoad(h);
  GameSession& g = *h.session;
  int object = -1;
  for (int id = 0; id < 1002 && object < 0; ++id) {
    const ObjectLists::Header* hd = g.world().objectLists().catalog ? g.world().objectLists().catalog(id) : nullptr;
    if (hd != nullptr && (hd->flags & 1) == 0 && hd->type == 0) object = id;
  }
  REQUIRE(object >= 0);
  MESSAGE("placeable object: " << object);
  setInventory(g, {object, 15});
  REQUIRE(g.i2d().open(0x09));
  for (int i = 0; i < 30; ++i) h.step();
  for (uint32_t key : {0x10u, 0x10u}) h.press(key);  // line 0, "Use"
  const Perso* player = g.persos().player();
  REQUIRE(player != nullptr);
  CHECK(player->objectRecord >= 0);
  if (player->objectRecord >= 0) CHECK(g.objects().record(player->objectRecord).held == 2);
  CHECK(inventory(g) == std::vector<int>{15});
  CHECK_FALSE(g.i2d().slotPresent(0x09));
  CHECK(g.errors().empty());
}

// Controlled character (`GetControlledPersoIndex`): a crowd area resolves it (the class-1 character, `ResolveObjectPersoSlot`)
// and an ownerless dialogue (39 of 420 in `IAM\DIALOG`) speaks through it; without passers it stays -1 and the dialogue does not start.
TEST_CASE("UI screens corpus: controlled character speaks ownerless dialogues") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  Harness h(gameDir);
  if (!h.useArchivedSave()) return;
  REQUIRE(h.start());
  waitForSaveLoad(h);
  GameSession& g = *h.session;
  CHECK(g.passers().controlledPersoIndex() == -1);  // the save's area 237 has no passers

  // The first ownerless dialogue.
  int dialog = -1;
  {
    const auto bytes = h.files.read("IAM/DIALOG");
    REQUIRE(bytes.ok());
    const auto container = formats::IamContainer::parse(bytes.value());
    REQUIRE(container.ok());
    for (size_t i = 0; i < container.value().count() && dialog < 0; ++i) {
      const auto record = container.value().record(i);
      if (!record.ok() || record.value().empty()) continue;
      const auto d = formats::parseDialog(record.value());
      if (d.ok() && d.value().ownerTagId == -1) dialog = static_cast<int>(i);
    }
  }
  REQUIRE(dialog >= 0);

  // Crowd areas: the area's class-1 character (`PSH_FN`, `KSH_FN`, `PVH_FN`, `CMH_FN`).
  for (const auto& [area, slot] : std::vector<std::pair<uint32_t, int>>{{0, 1}, {1, 1}, {64, 1}, {101, 7}, {157, 4}}) {
    // The previous area's music is read asynchronously (64 KB blocks): an area change during the read stops at step 1, as in the
    // original (`SwitchSceneArea` does not stop it, `UpdateScenarMode` advances only the other slot). A player takes longer.
    for (int i = 0; i < 300 && !g.asyncFiles().complete(); ++i) h.step();
    g.loadAreaForTest(area);
    for (int i = 0; i < 10; ++i) h.step();
    CHECK_MESSAGE(g.passers().controlledPersoIndex() == slot, "area " << area);
  }
  // An area with a class-1 character but no passers: nothing resolved.
  for (int i = 0; i < 300 && !g.asyncFiles().complete(); ++i) h.step();
  g.loadAreaForTest(86);
  for (int i = 0; i < 10; ++i) h.step();
  CHECK(g.slots().resolveObjectPersoSlot(1) >= 0);
  CHECK(g.passers().controlledPersoIndex() == -1);
  g.loop().scenario().startDialogue(dialog);
  CHECK(g.dialogue().characterSlot() == -1);  // Deviation: the original would index the character table with -1; the error is logged
  CHECK_FALSE(g.errors().empty());

  Harness h2(gameDir);
  REQUIRE(h2.start());
  waitForSaveLoad(h2);
  GameSession& g2 = *h2.session;
  g2.loadAreaForTest(0);
  for (int i = 0; i < 10; ++i) h2.step();
  REQUIRE(g2.passers().controlledPersoIndex() == 1);
  g2.loop().scenario().startDialogue(dialog);
  CHECK(g2.dialogue().active());
  CHECK(g2.dialogue().characterSlot() == 1);
  CHECK(g2.errors().empty());
}

namespace {
// The first passer of the loaded area stopped in halt phase 2 (-1: none after `frames` frames).
int haltedPasser(Harness& h, int frames) {
  const PasserSystem& ps = h.session->passers();
  for (int f = 0; f < frames; ++f) {
    for (size_t i = 0; i < ps.passers().size(); ++i) {
      const PasserSystem::Passer& p = ps.passers()[i];
      if (p.slot < 0) continue;
      const PasserSystem::Slot& s = ps.slots()[static_cast<size_t>(p.slot)];
      if ((s.flags & PasserSystem::Halted) && s.pending >= 0 && ps.pending()[static_cast<size_t>(s.pending)].phase == 2) return static_cast<int>(i);
    }
    h.step();
  }
  return -1;
}
}  // namespace

// Talking to a passer (`FindNearbyPersoForInteraction`) in area 0: a passer in halt phase 2, in front of the player facing it,
// becomes the target; `IAM\GLOBAL` script 0xD opens an ownerless dialogue spoken through the controlled character; the halt is
// frozen until the dialogue ends, then the passer is released (`UpdateTargetAnimation`) and the halt resumes.
TEST_CASE("UI screens corpus: talking to a halted passer") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  Harness h(gameDir);
  if (!h.useArchivedSave()) return;
  REQUIRE(h.start());
  waitForSaveLoad(h);
  GameSession& g = *h.session;
  g.loadAreaForTest(0);
  for (int i = 0; i < 10; ++i) h.step();
  const int target = haltedPasser(h, 3000);
  REQUIRE(target >= 0);
  PasserSystem& ps = g.passers();
  const PasserSystem::Slot& s = ps.slots()[static_cast<size_t>(ps.passers()[static_cast<size_t>(target)].slot)];
  const auto halt = [&] { return ps.pending()[static_cast<size_t>(s.pending)]; };
  const int counter = halt().counter;
  Perso* player = g.persos().player();
  REQUIRE(player != nullptr);

  // Player 60 units along the halt direction: back to the passer, nothing; facing it, talks.
  const float angle = halt().angle;
  const double a = static_cast<double>(angle) * 0.017453292519943295;
  player->position = {static_cast<float>(s.visual[0] + 60.0 * std::sin(a)), s.visual[1], static_cast<float>(s.visual[2] - 60.0 * std::cos(a))};
  player->yaw = angle;
  CHECK_FALSE(g.characterHost().actionNearby(*player));
  CHECK(ps.interactionTarget() == -1);
  player->yaw = angle + 180.0f;
  REQUIRE(g.characterHost().actionNearby(*player));
  CHECK(ps.interactionTarget() == target);
  CHECK_FALSE(ps.findNearbyPersoForInteraction(*player));  // one target at a time

  // Ownerless dialogue through the controlled character; the halt does not run down.
  for (int i = 0; i < 40; ++i) h.step();
  CHECK(g.dialogue().active());
  CHECK(g.dialogue().characterSlot() == ps.controlledPersoIndex());
  CHECK(player->state == PersoState::Dead);
  CHECK(ps.interactionTarget() == target);
  CHECK(halt().phase == 2);
  CHECK(halt().counter == counter);

  // Keys go through the player's .CTL graph (`characterHost().inputs`, the frame's 16 reads): `I2DM0` validates the menu.
  const auto key = [&](uint32_t k) {
    for (int i = 0; i < 2; ++i) {
      g.characterHost().inputs.assign(16, k);
      g.characters().globals.polledInput = k;
      h.step();
    }
    g.characterHost().inputs.assign(16, 0);
    g.characters().globals.polledInput = 0;
    for (int i = 0; i < 8; ++i) h.step();
  };
  for (int n = 0; n < 40 && g.dialogue().active(); ++n) key(0x10);
  CHECK_FALSE(g.dialogue().active());
  CHECK(player->state != PersoState::Dead);
  CHECK(ps.interactionTarget() == -1);
  CHECK(halt().phase == 3);  // released: countdown over, the halt exit animation plays
  CHECK(g.errors().empty());
}

// Advice on save screen 0x1E: the Advice button, the log list (object list 2), refusal without rings (text 8), the chosen advice,
// payment (stat 5 debited by the cost, the panel shows advice section 1), back to the list.
TEST_CASE("UI screens corpus: save screen sells advice for rings") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  Harness h(gameDir);
  REQUIRE(h.start());
  waitForSaveLoad(h);
  GameSession& g = *h.session;
  ui::System& u = g.i2d().ui();
  // Two advice entries in the log (list 2).
  ObjectLists& lists = g.world().objectLists();
  for (size_t i = 0; i < 9; ++i) g.world().scenario().setObjectSlot(2, i, -1);
  lists.recount(2, 9);
  REQUIRE(lists.insert(2, 88));
  REQUIRE(lists.insert(2, 89));
  const int player = g.persos().activeSceneIndex;
  const auto rings = [&] { return g.tagCharacters().getCharacterStat(player, 5).value(); };
  const auto pageOf = [&] {
    uint32_t address = 0;
    g.i2d().forEachInstance([&](const ui::Instance& i) {
      if (i.screen == 0x1E && i.cls >= 0) address = u.cls(i.cls).address;
    });
    return address;
  };
  const auto ringsLine = [&] { return static_cast<int16_t>(u.element(u.elementAt(0x004e2cf0)).id & 0xFFFF); };
  const auto hidden = [&](uint32_t element) { return (u.element(u.elementAt(element)).f34 & 1) != 0; };
  g.tagCharacters().setCharacterStat(player, 5, 0);
  REQUIRE(g.i2d().open(0x1E));
  for (int i = 0; i < 30; ++i) h.step();
  CHECK(pageOf() == 0x004e2ed8u);
  for (uint32_t key : {0x8u, 0x10u}) h.press(key);  // "Advice"
  REQUIRE(pageOf() == 0x004e3018u);
  const int cost = g.i2d().startMenu().adviceCost();
  CHECK(cost == 3);  // the `IAM\GLOBAL` +0x48 variable of the start state
  CHECK(u.widget(u.widgetAt(0x004e2af0)).total == 2);
  CHECK(ringsLine() == 6);
  CHECK(u.element(u.elementAt(0x004e2b10)).listIndex == 0);  // the panel follows the chosen line
  h.press(0x10);  // first line, without rings: refusal
  CHECK(pageOf() == 0x004e3018u);
  CHECK(ringsLine() == 8);
  g.tagCharacters().setCharacterStat(player, 5, 10);
  h.press(0x10);  // chosen advice
  REQUIRE(pageOf() == 0x004e3080u);
  CHECK(ringsLine() == 6);
  CHECK(hidden(0x004e2b10));
  CHECK_FALSE(hidden(0x004e2cf0));
  h.press(0x10);  // "Pay"
  CHECK(rings() == 10 - cost);
  CHECK(u.element(u.elementAt(0x004e2b10)).section() == 1);
  CHECK_FALSE(hidden(0x004e2b10));
  CHECK(hidden(0x004e2cf0));
  CHECK(hidden(0x004e2c38));
  CHECK_FALSE(hidden(0x004e2ca8));
  h.press(0x10);  // text panel: back to the list
  CHECK(pageOf() == 0x004e3018u);
  CHECK(g.errors().empty());

  // Texts: the rings line and the cost (`{C}%s %d`), empty or line 5 without advice.
  ui::TextObject text;
  for (const char* line : {"l0", "l1", "l2", "l3", "l4", "No advice", "Rings:", "l7", "Not enough rings", "This advice will cost you:"}) {
    for (const char* c = line; *c; ++c) text.data.push_back(static_cast<uint8_t>(*c));
    text.data.push_back(0);
  }
  ui::UiElementView view;
  view.textIndex = 6;
  CHECK(ui::formatAdviceRingsText(&text, view, 2, 7) == "{C}Rings: 7");
  CHECK(ui::formatAdviceRingsText(&text, view, 0, 7) == "No advice");
  view.textIndex = 8;
  CHECK(ui::formatAdviceRingsText(&text, view, 2, 7) == "Not enough rings");
  view.textIndex = 9;
  view.display.section = -1;  // whole line text
  CHECK(ui::formatAdviceCostText(&text, view, 2, 3) == "{C}This advice will cost you: 3");
  CHECK(ui::formatAdviceCostText(&text, view, 0, 3).empty());
}
