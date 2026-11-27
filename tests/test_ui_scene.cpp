#include <doctest/doctest.h>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <variant>
#include <vector>

#include "core/game_files.h"
#include "game/ui_hooks.h"
#include "game/scene_objects.h"
#include "game/ui_object_text.h"
#include "game/ui_scenes.h"
#include "render/model_pages.h"
#include "render/scene_layer.h"
#include "render/ui_command_list.h"

// UI 3D scene layers (`DrawSetekSceneSprite`, `DrawAnneauSceneSprite`, `DrawImagerSceneSprite`, `DrawAnimationScenePreview`,
// `DrawActiveScenePreview`, `DrawActiveSceneSprite` and type 2 of `RenderUiElementByType`): the original machine code
// (`CalculateCameraFitDistance`, `BuildRotationMatrix`, `QueueSceneLayerCommand`...) on 980 states against the port.

using namespace omikron;
using namespace omikron::game;

namespace {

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

uint32_t hex32(const std::string& s) { return static_cast<uint32_t>(std::stoul(s, nullptr, 16)); }
float floatOf(uint32_t bits) {
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}
uint32_t bitsOf(float f) {
  uint32_t b;
  std::memcpy(&b, &f, 4);
  return b;
}

uint64_t fnv(const std::vector<uint8_t>& data) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (uint8_t b : data) h = (h ^ b) * 0x100000001B3ull;
  return h;
}

// A synthetic scene from a line's nine hex words (position, min, max); `matrix` receives the rotation the hooks set.
ui::UiScene sceneOf(uint32_t handle, const std::string& info, std::array<float, 9>* matrix, bool* written) {
  ui::UiScene s;
  s.handle = static_cast<int>(handle);
  s.hasNode = info != "-";
  if (s.hasNode) {
    const std::vector<std::string> w = split(info, ',');
    for (size_t k = 0; k < 3; ++k) {
      s.position[k] = floatOf(hex32(w[k]));
      s.boxMin[k] = floatOf(hex32(w[3 + k]));
      s.boxMax[k] = floatOf(hex32(w[6 + k]));
    }
    s.setRotation = [matrix, written](const Mat3& m) {
      *matrix = m;
      *written = true;
    };
  }
  return s;
}

}  // namespace

TEST_CASE("UI scene: UI 3D scene layers match the original machine code") {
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
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/ui_scene_golden.tsv");
  REQUIRE(in.good());
  std::map<std::string, size_t> perKind, queued, refused;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    const std::string& kind = f[0];
    const std::string where = "case " + f[1] + " " + kind;
    ui::System system;
    const uint32_t address = hex32(f[3]);
    const int index = system.elementAt(address);
    REQUIRE(index >= 0);
    render::Ui2dList list;
    ui::UiDrawEnv env;
    env.list = &list;
    env.text.fonts = &loaded.value();
    env.text.screen.width = std::stoi(f[4]);
    env.text.screen.height = std::stoi(f[5]);
    env.timer2 = static_cast<uint8_t>(std::stoi(f[6]));
    std::vector<TextCall> calls;
    env.text.calls = &calls;
    env.text.textObject = &objects[address == 0x4E57E0 ? "Multip" : "Sneak"];
    const ui::PagePosition page = {static_cast<int16_t>(std::stoi(f[7])), static_cast<int16_t>(std::stoi(f[8]))};
    env.timer4 = std::stoi(f[9]);
    // List counters: commands already queued (pool nodes, scene layers).
    const int renderCount = std::stoi(f[10]), sprites = std::stoi(f[11]);
    for (int k = 0; k < renderCount - sprites; ++k) REQUIRE(list.queueCloud(640, 480, 0));
    for (int k = 0; k < sprites; ++k) REQUIRE(list.queueSceneLayer({{-7, -7, -7, -7}, 1, {}, 0}, 0));
    const std::vector<std::string> shape = split(f[12], ',');
    ui::UiElementView view = ui::elementView(system, index);
    view.display.x = static_cast<int16_t>(std::stoi(shape[0]));
    view.display.y = static_cast<int16_t>(std::stoi(shape[1]));
    view.display.w = static_cast<int16_t>(std::stoi(shape[2]));
    view.display.h = static_cast<int16_t>(std::stoi(shape[3]));
    view.display.layer = static_cast<uint8_t>(std::stoi(shape[4]));
    const uint32_t scene = hex32(f[13]);
    ui::UiHookState h;
    h.ui = &system;
    std::array<float, 9> matrix{};
    bool written = false;
    std::string queuedField, matrixField;
    uint32_t hook = hex32(f[2]);
    size_t firstQueued;
    if (kind == "active") {
      h.activeSceneHandle = static_cast<int>(scene);
      const std::vector<std::string> w = split(f[14], ',');
      for (size_t k = 0; k < 3; ++k) {
        h.gameCamera.position[k] = floatOf(hex32(w[5 + k]));
        h.gameCamera.target[k] = floatOf(hex32(w[8 + k]));
      }
      h.gameCamera.roll = floatOf(hex32(w[11]));
      h.gameCamera.fov = floatOf(hex32(w[12]));
      queuedField = f[15];
      matrixField = "-";
      firstQueued = 15;
    } else {
      const ui::UiScene s = sceneOf(scene, f[14] == "0" ? "-" : f[15], &matrix, &written);
      queuedField = f[16];
      matrixField = f[17];
      if (kind == "sprite") {
        h.cinematicScenes[hook == 0x49DF30 ? 0 : hook == 0x49DEE0 ? 1 : 2] = s;
      } else if (kind == "animation") {
        h.animationScene = s;
      } else {
        const int slot = std::stoi(f[18]);
        h.resolveActiveObject = [slot](int) { return slot; };
        h.objectScene = [s](int) { return s; };
        view.listIndex = std::stoi(f[19]);
      }
      firstQueued = 16;
    }
    (void)firstQueued;
    std::vector<ui::ObjectEntry> entries;
    ui::ObjectTextSource source;
    std::vector<int> types;
    if (kind == "bytype3d") {
      source.list = std::stoi(f[20]);
      for (const std::string& t : split(f[21], ',')) types.push_back(std::stoi(t));
      source.count = static_cast<int>(types.size());
      source.entry = [&types](int i) {
        ui::ObjectEntry entry;
        entry.type = static_cast<int16_t>(types[static_cast<size_t>(i)]);
        return entry;
      };
      h.objectTypeCode = [&source](int i) { return ui::getObjectTypeCode(source, i); };
      h.objectDescription = "[alpha beta] [gamma delta kay'l]";
      view.display.section = -1;
    }
    REQUIRE(ui::runPreDrawHook(hook, view, page, env, h));

    // The single queued record: priority, x, y, width, height, scene, camera (8 words), flags.
    std::string got = "-";
    size_t layers = 0;
    for (const render::Ui2dList::Command* c : list.insertionOrder()) {
      const auto* l = std::get_if<render::Ui2dSceneLayer>(&c->payload);
      if (l == nullptr || l->rect.left == -7) continue;  // layers queued beforehand by the test
      ++layers;
      char buffer[64];
      std::snprintf(buffer, sizeof buffer, "%d,%d,%d,%d,%d,%08x,", c->priority, l->rect.left, l->rect.top, l->rect.right, l->rect.bottom, static_cast<unsigned>(l->scene));
      got = buffer;
      const bool known = queuedField.find(",-,") == std::string::npos;  // without a node the camera is not compared
      if (known) {
        const render::Ui2dSceneLayer::Camera& cam = l->camera;
        for (float v : {cam.position[0], cam.position[1], cam.position[2], cam.target[0], cam.target[1], cam.target[2], cam.roll, cam.fov}) {
          std::snprintf(buffer, sizeof buffer, "%08x,", bitsOf(v));
          got += buffer;
        }
      } else {
        got += "-,";
      }
      std::snprintf(buffer, sizeof buffer, "%08x", l->flags);
      got += buffer;
    }
    CHECK_MESSAGE(layers <= 1, where);
    CHECK_MESSAGE(got == queuedField, where << ": " << got << " instead of " << queuedField);
    if (kind != "active") {
      std::string gotMatrix = "-";
      if (written) {
        gotMatrix.clear();
        for (size_t k = 0; k < 9; ++k) {
          char buffer[16];
          std::snprintf(buffer, sizeof buffer, k ? ",%08x" : "%08x", bitsOf(matrix[k]));
          gotMatrix += buffer;
        }
      }
      CHECK_MESSAGE(gotMatrix == matrixField, where << ": matrix " << gotMatrix << " instead of " << matrixField);
    }
    if (kind == "bytype3d") {
      std::vector<uint8_t> text;
      const auto append32 = [&](int32_t v) {
        const auto* b = reinterpret_cast<const uint8_t*>(&v);
        text.insert(text.end(), b, b + 4);
      };
      for (const TextCall& c : calls) {
        if (c.text.empty()) continue;
        append32(c.x);
        append32(c.y);
        text.push_back(c.r);
        text.push_back(c.g);
        text.push_back(c.b);
        text.push_back(0);
        append32(c.font);
        append32(static_cast<int32_t>(c.priority));
        text.insert(text.end(), c.text.begin(), c.text.end());
        text.push_back(0);
      }
      CHECK_MESSAGE(text.size() == std::stoul(f[23]), where << ": text of " << text.size() << " bytes");
      CHECK_MESSAGE(fnv(text) == std::stoull(f[22], nullptr, 16), where << ": text calls differ");
    }
    ++perKind[kind];
    ++(layers ? queued : refused)[kind];
  }
  CHECK(perKind["sprite"] == 240);
  CHECK(perKind["animation"] == 160);
  CHECK(perKind["preview"] == 200);
  CHECK(perKind["bytype3d"] == 260);
  CHECK(perKind["active"] == 120);
  for (const char* kind : {"sprite", "animation", "preview", "bytype3d", "active"}) {
    CHECK_MESSAGE(queued[kind] > 40, kind);
    CHECK_MESSAGE(refused[kind] > 20, kind);
  }
}

TEST_CASE("UI scene layer: command rejection and list order") {
  render::Ui2dSceneLayer layer;
  layer.rect = {10, 20, 30, 40};
  layer.scene = 7;
  render::Ui2dList list;
  CHECK_FALSE(list.queueSceneLayer(layer, 16));  // priority above 15
  CHECK_FALSE(list.queueSceneLayer(layer, -1));
  render::Ui2dSceneLayer none = layer;
  none.scene = 0;  // `param_2 != 0`: a null scene is not queued
  CHECK_FALSE(list.queueSceneLayer(none, 5));
  CHECK(list.size() == 0);
  // Quads at priorities 3 and 7 surround the priority-5 layer: it draws between them.
  render::Ui2dQuad quad;
  CHECK(list.queueQuad(quad, 7));
  CHECK(list.queueSceneLayer(layer, 5));
  CHECK(list.queueQuad(quad, 3));
  const auto order = list.ordered();
  REQUIRE(order.size() == 3);
  CHECK(order[0]->priority == 3);
  CHECK(std::holds_alternative<render::Ui2dSceneLayer>(order[1]->payload));
  CHECK(order[2]->priority == 7);
  // The layer pool: 16 records.
  render::Ui2dList full;
  for (int k = 0; k < 16; ++k) CHECK(full.queueSceneLayer(layer, 5));
  CHECK_FALSE(full.queueSceneLayer(layer, 5));
  full.clear();
  CHECK(full.queueSceneLayer(layer, 5));  // the pool is reset with the list
}

TEST_CASE("UI scenes: the hooks see the top node") {
  formats::ThreeDoModel model;
  formats::Node node;
  node.name = "objet";
  node.pivot[0] = 1.0f;
  node.pivot[1] = 2.0f;
  node.pivot[2] = 3.0f;
  node.boxMin[0] = -4.0f;
  node.boxMax[0] = 5.0f;
  model.nodes.push_back(node);
  model.topNode = 0;
  UiScenes scenes;
  CHECK(scenes.view(UiScenes::kSetek).handle == 0);  // no scene loaded
  scenes.load(UiScenes::kSetek, std::make_shared<const formats::ThreeDoModel>(model));
  ui::UiScene view = scenes.view(UiScenes::kSetek);
  CHECK(view.handle == UiScenes::kSetek);
  REQUIRE(view.hasNode);
  CHECK(view.position == std::array<float, 3>{1.0f, 2.0f, 3.0f});
  CHECK(view.boxMin[0] == -4.0f);
  CHECK(view.boxMax[0] == 5.0f);
  // `BuildRotationMatrix` writes to node + 0x38 (the local matrix).
  const Mat3 rotation = {0, 1, 0, -1, 0, 0, 0, 0, 1};
  view.setRotation(rotation);
  CHECK(scenes.tree(UiScenes::kSetek)->node(0).localRotation == rotation);
  scenes.release(UiScenes::kSetek);
  CHECK(scenes.tree(UiScenes::kSetek) == nullptr);
  CHECK(scenes.view(UiScenes::kSetek).handle == 0);
}

TEST_CASE("UI scene layer: Sneak objects are rendered by the pipeline") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  const GameFiles files(gameDir);
  GameObjectModelSource source(files);
  render::ModelPages pages(files);
  for (const char* name : {"setek.3DO", "anneau.3DO", "imager.3DO"}) {
    auto model = source.object(name);
    REQUIRE_MESSAGE(model.ok(), name);
    UiScenes scenes;
    scenes.load(UiScenes::kSetek, model.value());
    const ui::UiScene scene = scenes.view(UiScenes::kSetek);
    REQUIRE(scene.hasNode);
    render::Ui2dSceneLayer layer;
    layer.rect = {100, 100, 200, 200};
    layer.scene = scene.handle;
    const auto camera = ui::calculateCameraFitDistance(scene, 0.0f);
    layer.camera = camera;
    CHECK(camera.fov == 50.0f);
    CHECK(camera.position[2] > camera.target[2]);  // the camera backs away in front of the object
    const render::SceneLayerFrame frame = render::buildSceneLayerFrame(layer, *scenes.tree(UiScenes::kSetek), 0, [&](const formats::ThreeDoModel& m) { return pages.materials(m); }, 640);
    CHECK_MESSAGE(frame.trianglesQueued > 0, name << ": no triangle");
    CHECK_MESSAGE(!frame.batches.empty(), name);
    for (const render::DrawBatch& batch : frame.batches) {
      for (const render::DrawVertex& v : batch.vertices) {  // vertices stay within the layer window (up to the projection margin)
        CHECK(v.x > 0.0f);
        CHECK(v.x < 640.0f);
      }
    }
  }
}
