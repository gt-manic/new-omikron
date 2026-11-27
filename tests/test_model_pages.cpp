#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <vector>

#include "core/game_files.h"
#include "formats/three_do.h"
#include "formats/three_dt.h"
#include "game/perso.h"
#include "game/scene_graph.h"
#include "render/model_pages.h"

using namespace omikron;

namespace {

// Counts texels where the RGBA page differs from the texture as the model's own `.3DT` describes it (its pixels and palette).
size_t mismatchedTexels(const render::ModelPages& pages, uint16_t page, const formats::DecodedTexture& texture) {
  const std::vector<uint8_t>& rgba = pages.rgba()[page];
  size_t bad = 0;
  for (size_t i = 0; i < texture.indices.size(); ++i) {
    const uint8_t* want = &texture.palette[size_t{texture.indices[i]} * 3];
    const uint8_t* got = &rgba[i * 4];
    if (got[0] != want[0] || got[1] != want[1] || got[2] != want[2]) ++bad;
  }
  return bad;
}

}  // namespace

// `ReleaseSceneHandle` -> `ReleaseSceneMaterials`: the PIx decor (area 153) and Astaroth (`AST_FNM`, area 175) each have a
// different 256 x 256 `TETE.BMP`. Pages are shared by name while a loaded scene uses them, so a released model must give its
// own back, or Astaroth's head gets PIx's pixels.
TEST_CASE("ModelPages: a released model's textures leave the pool (TETE.BMP of PIx then Astaroth)") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  game::GameDecorSource decors(files);
  game::GamePersoModelSource persos(files);

  auto astFile = files.read("MESHES/PERSOS/Ast_fnm.3dt");
  REQUIRE(astFile.ok());

  SUBCASE("PIx still loaded: the page is shared by name, as in the original") {
    render::ModelPages pages(files);
    auto pix = decors.decor("PIx.3DO");
    REQUIRE(pix.ok());
    const auto pixPages = pages.materials(*pix.value()).pages;
    REQUIRE(pixPages.size() == 10);
    auto ast = persos.model("AST_FNM.3DO");
    REQUIRE(ast.ok());
    const auto astPages = pages.materials(*ast.value()).pages;
    REQUIRE(astPages.size() == 5);
    CHECK(astPages[0] == pixPages[5]);  // TETE.BMP
  }

  SUBCASE("PIx released before Astaroth: Astaroth's head has its own pixels") {
    render::ModelPages pages(files);
    {
      auto pix = decors.decor("PIx.3DO");
      REQUIRE(pix.ok());
      pages.materials(*pix.value());
      CHECK(pages.loadedModels() == 1);
      pages.collect();  // still held: nothing is released
      CHECK(pages.loadedModels() == 1);
    }  // the decor's last `shared_ptr` goes away (the source cache does not hold it)
    pages.collect();
    CHECK(pages.loadedModels() == 0);

    auto ast = persos.model("AST_FNM.3DO");
    REQUIRE(ast.ok());
    const auto astPages = pages.materials(*ast.value()).pages;
    REQUIRE(astPages.size() == 5);
    auto decoded = formats::decodeThreeDt(ast.value()->textures, astFile.value());
    REQUIRE(decoded.ok());
    for (size_t i = 0; i < astPages.size(); ++i) {
      CAPTURE(i);
      CHECK(mismatchedTexels(pages, astPages[i], decoded.value().textures[i]) == 0);
    }
  }
}

// `Load3DOTexturesAndPalettes`: `CWH_FN` and `FFL_FNM` (Security HQ, area 181) each have a 256 x 256 `VERTE.BMP` with
// different pixels and palettes. The second finds the page by name and skips `UploadTextureSurface`: the surface keeps the first
// one's palette. Recoloring it with the second palette gave both characters a camouflage look.
TEST_CASE("ModelPages: a page shared by name keeps its first load's colors (VERTE.BMP of CWH_FN then FFL_FNM)") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  game::GamePersoModelSource persos(files);
  auto cwhFile = files.read("MESHES/PERSOS/CWH_FN.3DT");
  REQUIRE(cwhFile.ok());

  render::ModelPages pages(files);
  auto cwh = persos.model("CWH_FN.3DO");
  REQUIRE(cwh.ok());
  const auto cwhPages = pages.materials(*cwh.value()).pages;
  REQUIRE(cwhPages.size() == 2);
  auto ffl = persos.model("FFL_FNM.3DO");
  REQUIRE(ffl.ok());
  const auto fflPages = pages.materials(*ffl.value()).pages;
  REQUIRE(fflPages.size() == 3);
  CHECK(fflPages[0] == cwhPages[0]);  // VERTE.BMP

  auto decoded = formats::decodeThreeDt(cwh.value()->textures, cwhFile.value());
  REQUIRE(decoded.ok());
  CHECK(mismatchedTexels(pages, cwhPages[0], decoded.value().textures[0]) == 0);
}

TEST_CASE("ModelPages: model sources do not hold a model the game released") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  game::GamePersoModelSource persos(files);
  std::weak_ptr<const formats::ThreeDoModel> weak;
  {
    auto first = persos.model("AST_FNM.3DO");
    REQUIRE(first.ok());
    auto again = persos.model("ast_fnm.3do");  // held: same instance
    REQUIRE(again.ok());
    CHECK(again.value() == first.value());
    weak = first.value();
    CHECK(first.value()->weak_from_this().lock() == first.value());
  }
  CHECK(weak.expired());
}
