#include <doctest/doctest.h>

#include <cmath>
#include <cstdlib>
#include <memory>
#include <string>

#include "core/game_files.h"
#include "formats/iam_area.h"
#include "formats/three_do.h"
#include "game/scene_graph.h"
#include "game/sky.h"
#include "render/env_animation.h"

using namespace omikron;
using namespace omikron::game;

namespace {

// A one-quad disc on one node, like the `MESHES\MISC\*sky.3DO` models.
std::shared_ptr<formats::ThreeDoModel> tinySky(uint32_t flags = 0x01000000, float pivotY = 401.0f) {
  auto m = std::make_shared<formats::ThreeDoModel>();
  formats::Node n;
  n.id = 1;
  n.name = "sky";
  n.flags = flags;
  n.flagsAfterLoad = flags;
  n.pivot[0] = 28.0f;
  n.pivot[1] = pivotY;
  n.pivot[2] = 909.0f;
  n.parent = n.firstChild = n.nextSibling = -1;
  m->nodes.push_back(n);
  m->topNode = 0;
  return m;
}

class FakeSkies : public MiscMeshSource {
 public:
  Result<std::shared_ptr<const formats::ThreeDoModel>> miscMesh(const std::string& fileName) override {
    requests.push_back(fileName);
    if (fileName == "MISSING.3DO") return omikron::fail("absent");
    return std::shared_ptr<const formats::ThreeDoModel>(tinySky());
  }
  std::vector<std::string> requests;
};

}  // namespace

TEST_CASE("Sky: LoadSkyMesh scales the node by 12.5, lowers it by 2250 and sets render flags") {
  FakeSkies source;
  SkyMesh sky;
  CHECK_FALSE(sky.loaded());
  REQUIRE(sky.load(source, "ASKY.3DO"));
  CHECK(sky.loaded());
  CHECK(sky.fileName() == "ASKY.3DO");
  const SceneNode& n = sky.tree().node(sky.node());
  CHECK(n.scale == formats::Vec3{12.5f, 12.5f, 12.5f});
  CHECK(n.position[0] == 28.0f);
  CHECK(n.position[1] == doctest::Approx(401.0f - 2250.0f));
  CHECK(n.position[2] == 909.0f);
  CHECK(n.flags == (0x01000000u | 0x10000u | 0x20000u));  // U scroll kept, extended fog, no near-plane rejection
  CHECK(sky.visible());  // the node is in its own scene until `RenderGameFrame` attaches it to the active scene
}

TEST_CASE("Sky: model alpha and additive flags (0x1000, 0x2000) are cleared") {
  struct One : MiscMeshSource {
    Result<std::shared_ptr<const formats::ThreeDoModel>> miscMesh(const std::string&) override { return std::shared_ptr<const formats::ThreeDoModel>(tinySky(0x01003000)); }
  } source;
  SkyMesh sky;
  REQUIRE(sky.load(source, "X.3DO"));
  CHECK(sky.tree().node(sky.node()).flags == (0x01000000u | 0x30000u));
}

TEST_CASE("Sky: same name does not reload, another replaces it, a missing name fails harmlessly") {
  FakeSkies source;
  SkyMesh sky;
  REQUIRE(sky.load(source, "ASKY.3DO"));
  sky.update({100, 0, 200}, true, 7);
  const formats::Vec3 placed = sky.tree().position(sky.node());
  REQUIRE(sky.load(source, "ASKY.3DO"));
  CHECK(source.requests.size() == 1);
  CHECK(sky.tree().position(sky.node()) == placed);  // nothing reloaded: the node stays where the frame put it
  REQUIRE(sky.load(source, "Asky.3DO"));  // compared with `strcmp`: case matters
  CHECK(source.requests.size() == 2);
  CHECK(sky.tree().position(sky.node())[0] == 28.0f);  // a new model, at its load position
  CHECK_FALSE(sky.load(source, "MISSING.3DO"));
}

TEST_CASE("Sky: each frame recenters it on camera X and Z, keeps node Y; Display Sky off detaches it") {
  FakeSkies source;
  SkyMesh sky;
  REQUIRE(sky.load(source, "ASKY.3DO"));
  sky.update({1000, -612, 2000}, true, 7);
  CHECK(sky.visible());
  CHECK(sky.tree().position(sky.node())[0] == 1000.0f);
  CHECK(sky.tree().position(sky.node())[1] == doctest::Approx(401.0f - 2250.0f));  // camera height is ignored
  CHECK(sky.tree().position(sky.node())[2] == 2000.0f);
  sky.update({-5, 77, 6}, true, 7);
  CHECK(sky.tree().position(sky.node())[0] == -5.0f);
  CHECK(sky.tree().position(sky.node())[2] == 6.0f);
  CHECK(sky.tree().sceneTop(0) == sky.node());
  sky.update({-5, 77, 6}, false, 7);
  CHECK_FALSE(sky.visible());
  CHECK(sky.loaded());
  sky.update({0, 0, 0}, true, 7);  // option back on: the node returns
  CHECK(sky.visible());
}

TEST_CASE("Sky: frame does nothing without a sky; ReleaseSkyMesh frees it") {
  FakeSkies source;
  SkyMesh sky;
  sky.update({1, 2, 3}, true, 7);
  CHECK_FALSE(sky.visible());
  REQUIRE(sky.load(source, "ASKY.3DO"));
  sky.release();
  CHECK_FALSE(sky.loaded());
  CHECK_FALSE(sky.visible());
  CHECK(sky.fileName().empty());
  sky.release();  // no effect
}

TEST_CASE("Sky: LoadSceneSlotAsync step 4 loads the area sky, an empty field keeps the previous one") {
  struct Scx : ScxSource {
    Result<std::shared_ptr<const formats::Scx>> scx(const std::string&) override { return omikron::fail("aucune"); }
  } scx;
  SceneGraph graph(scx);
  FakeSkies source;
  graph.setMiscMeshSource(&source);
  formats::Area withSky, without;
  withSky.sky = "ASKY";
  graph.loadAssets(4, 0, 1, without, nullptr);
  CHECK_FALSE(graph.sky().loaded());  // no area has a sky: nothing requested
  CHECK(source.requests.empty());
  graph.loadAssets(4, 0, 2, withSky, nullptr);
  REQUIRE(graph.sky().loaded());
  CHECK(source.requests == std::vector<std::string>{"ASKY.3DO"});  // extension from `g_szModelFileExt`
  graph.loadAssets(4, 1, 3, without, nullptr);
  CHECK(graph.sky().loaded());  // the skyless area keeps the other's sky
  graph.releaseAreaScene();
  CHECK_FALSE(graph.sky().loaded());
}

TEST_CASE("Sky: RemoveSceneSlotFromSceneGraph frees it when the remaining active scene is not the one it was attached to") {
  struct Scx : ScxSource {
    Result<std::shared_ptr<const formats::Scx>> scx(const std::string&) override { return omikron::fail("aucune"); }
  } scx;
  FakeSkies source;
  formats::Area decor, withSky;
  decor.decor = "D";
  withSky.decor = "D";
  withSky.sky = "ASKY";
  // Two areas loaded, the sky from the second; `head` is the active scene (chain head), `other` the neighbour.
  struct Two {
    SceneGraph graph;
    uint32_t head = 0, other = 0;
  };
  auto setup = [&](Two& t) {
    t.graph.setMiscMeshSource(&source);
    for (int step : {1, 2}) t.graph.loadAssets(step, 0, 1, decor, nullptr);
    for (int step : {1, 2, 4}) t.graph.loadAssets(step, 1, 2, withSky, nullptr);
    REQUIRE(t.graph.chain().size() == 2);
    REQUIRE(t.graph.sky().loaded());
    t.head = t.graph.chain().front();
    t.other = t.graph.chain().back();
  };
  {
    Two t{SceneGraph(scx)};
    setup(t);
    t.graph.placeSky({0, 0, 0}, true);  // attached to the active scene
    t.graph.unloadSlotContent(t.other, -1, true);
    CHECK(t.graph.sky().loaded());  // neighbour leaves: the active scene still holds the sky
    t.graph.unloadSlotContent(t.head, -1, true);
    CHECK_FALSE(t.graph.sky().loaded());  // back to menu: no scene holds the sky any more
  }
  {
    Two t{SceneGraph(scx)};
    setup(t);
    t.graph.placeSky({0, 0, 0}, true);
    t.graph.unloadSlotContent(t.head, -1, true);
    CHECK_FALSE(t.graph.sky().loaded());  // the neighbour becomes active: the node is not attached there
  }
  {
    Two t{SceneGraph(scx)};
    setup(t);
    t.graph.unloadSlotContent(t.other, -1, true);
    CHECK_FALSE(t.graph.sky().loaded());  // never attached by a frame: the node is in its own scene
  }
  {
    Two t{SceneGraph(scx)};
    setup(t);
    t.graph.placeSky({0, 0, 0}, false);  // Display Sky off: detached, its scene is null
    t.graph.unloadSlotContent(t.other, -1, true);
    CHECK_FALSE(t.graph.sky().loaded());
  }
  {
    Two t{SceneGraph(scx)};
    setup(t);
    t.graph.placeSky({0, 0, 0}, true);
    t.graph.unloadSlotContent(t.other, -1, false);  // linked scene only: the area entry stays, and so does the sky
    CHECK(t.graph.sky().loaded());
  }
}

TEST_CASE("Environment animation: RenderGameFrame counters advance by 2 and 0.0004 per frame and wrap") {
  render::EnvironmentAnimation env;
  CHECK(env.angle == 0.0f);
  CHECK(env.centerU == 0.0f);
  env.advance(1.0f);
  CHECK(env.angle == 2.0f);
  CHECK(env.centerU == doctest::Approx(0.0004f));
  CHECK(env.centerV == doctest::Approx(0.0004f));
  for (int i = 1; i < 529; ++i) env.advance(1.0f);
  CHECK(env.centerU == doctest::Approx(0.2116f).epsilon(1e-4));  // value captured at frame 530
  CHECK(env.angle == doctest::Approx(std::fmod(2.0f * 529.0f, 256.0f)));
  render::EnvironmentAnimation wrap;
  wrap.angle = 255.0f;
  wrap.centerU = 1.0f;
  wrap.centerV = 0.9999f;
  wrap.advance(1.0f);
  CHECK(wrap.angle == doctest::Approx(1.0f));  // 257 - 256
  CHECK(wrap.centerU == doctest::Approx(0.0004f).epsilon(1e-3));  // 1.0004 exceeds 1: wrapped by 1
  CHECK(wrap.centerV == doctest::Approx(0.9999f + 0.0004f - 1.0f).epsilon(1e-3));
  render::EnvironmentAnimation half;
  half.centerU = 0.5f;
  half.advance(0.5f);  // dt = 0.5: half step
  CHECK(half.angle == 1.0f);
  CHECK(half.centerU == doctest::Approx(0.5002f));
}

// The installed skies: one node, a 144-quad disc with scroll flag 0x01000000, one 256 x 256 texture.
TEST_CASE("Sky: installed MESHES\\MISC\\*sky.3DO models load like the original") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files{gameDir};
  GameMiscMeshSource source(files);
  for (const char* name : {"ASKY", "Docksky", "Lsky", "Masky", "Ssky", "jansky", "toitsky"}) {
    SkyMesh sky;
    REQUIRE_MESSAGE(sky.load(source, std::string(name) + ".3DO"), name);
    const SceneNode& n = sky.tree().node(sky.node());
    CHECK_MESSAGE(n.flags == (0x01000000u | 0x30000u), name);
    CHECK_MESSAGE(n.position[1] == doctest::Approx(401.092f - 2250.0f).epsilon(1e-4), name);
    REQUIRE(sky.model() != nullptr);
    CHECK(sky.model()->nodes.size() == 1);
    CHECK(sky.model()->quads.size() == 144);
    CHECK(sky.model()->textures.size() == 1);
    CHECK(sky.model()->path == std::string("MISC/") + name + ".3DO");
  }
}
