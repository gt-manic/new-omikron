#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/three_do.h"
#include "formats/three_dt.h"
#include "game/material_pool.h"

using namespace omikron;
using namespace omikron::formats;
using namespace omikron::game;

namespace {

// A raw texture (one byte per texel, `dataSize == width x height`) with its palette: a descriptor's `.3DT` stream.
struct Tex {
  TextureDescriptor descriptor;
  std::vector<uint8_t> palette;
  std::vector<uint8_t> pixels;
};

Tex makeTex(const std::string& textureName, const std::string& paletteName, uint8_t format, uint16_t w, uint16_t h, uint8_t seed) {
  Tex t;
  t.descriptor.name = textureName;
  t.descriptor.textureName = textureName;
  t.descriptor.paletteName = paletteName;
  t.descriptor.formatCode = format;
  t.descriptor.width = w;
  t.descriptor.height = h;
  t.descriptor.dataSize = static_cast<uint32_t>(w) * h;
  const size_t colors = size_t{1} << format;
  t.palette.resize(colors * 3);
  for (size_t i = 0; i < t.palette.size(); ++i) t.palette[i] = static_cast<uint8_t>(seed * 7 + i);
  t.pixels.resize(size_t{w} * h);
  for (size_t i = 0; i < t.pixels.size(); ++i) t.pixels[i] = static_cast<uint8_t>((seed + i * 5) % colors);
  return t;
}

std::vector<uint8_t> stream(const std::vector<Tex>& textures) {
  std::vector<uint8_t> out;
  for (const Tex& t : textures) {
    out.insert(out.end(), t.palette.begin(), t.palette.end());
    out.insert(out.end(), t.pixels.begin(), t.pixels.end());
  }
  return out;
}

std::vector<TextureDescriptor> descriptors(const std::vector<Tex>& textures) {
  std::vector<TextureDescriptor> d;
  for (const Tex& t : textures) d.push_back(t.descriptor);
  return d;
}

MaterialPool::SceneId load(MaterialPool& pool, const std::vector<Tex>& textures) {
  const auto d = descriptors(textures);
  const auto result = pool.load(d, stream(textures));
  REQUIRE_MESSAGE(result.ok(), (result.ok() ? std::string() : result.error()));
  return result.value();
}

template <class R>
std::string why(const R& r) {
  return r.ok() ? std::string() : r.error();
}

}  // namespace

TEST_CASE("Material pool: Initialize3DEngine configuration") {
  const MaterialPool pool = MaterialPool::forGame();
  CHECK(pool.materialCount() == 58);
  CHECK(pool.paletteCount() == 58);
  // 64 cells of 64 x 64 = 4 pages; 64 lines of 16 colors = 4 palettes.
  CHECK(pool.freeMaterials() == 54);
  CHECK(pool.freeAtlasCells(64, 64) == 64);
  CHECK(pool.freePalettes() == 54);
  CHECK(pool.freePaletteLines(16) == 64);
}

TEST_CASE("Material pool: AllocSubMaterialTexture and AllocSubMaterialPalette reject invalid parameters") {
  MaterialPool pool(8, 0);
  CHECK_FALSE(pool.allocSubMaterialTexture(4, 0, 64));
  CHECK_FALSE(pool.allocSubMaterialTexture(4, 64, 0));
  CHECK_FALSE(pool.allocSubMaterialTexture(4, 256, 64));  // more than 0xFF
  CHECK_FALSE(pool.allocSubMaterialTexture(4, 100, 64));  // does not divide 256
  CHECK_FALSE(pool.allocSubMaterialPalette(4, 0));
  CHECK_FALSE(pool.allocSubMaterialPalette(4, 100));
  CHECK(pool.freeMaterials() == 8);
  CHECK(pool.freePalettes() == 8);

  // Rounded up to whole pages: 17 cells of 64 x 64 = 2 pages of 16.
  CHECK(pool.allocSubMaterialTexture(17, 64, 64));
  CHECK(pool.freeMaterials() == 6);
  CHECK(pool.freeAtlasCells(64, 64) == 32);
  // Another cell size takes other pages.
  CHECK(pool.allocSubMaterialTexture(1, 128, 128));
  CHECK(pool.freeAtlasCells(128, 128) == 4);
  // Not enough free pages.
  CHECK_FALSE(pool.allocSubMaterialTexture(16 * 6, 64, 64));
}

TEST_CASE("Material pool: a 256 x 256 texture takes the first free page and palette") {
  MaterialPool pool = MaterialPool::forGame();
  const std::vector<Tex> a = {makeTex("A.BMP", "A.TGA", 8, 256, 256, 1)};
  const auto id = load(pool, a);

  const auto& slot = pool.slots(id)[0];
  CHECK(slot.material == 4);  // pages 0 to 3 are the atlas
  CHECK(slot.palette == 4);
  CHECK(slot.subMaterial == 0);
  CHECK(slot.paletteSub == 0);
  CHECK(slot.offsetA == 0);
  CHECK(slot.offsetB == 0);

  CHECK(std::equal(a[0].pixels.begin(), a[0].pixels.end(), pool.page(4).begin()));  // indices unchanged
  CHECK(std::equal(a[0].palette.begin(), a[0].palette.end(), pool.palette(4).begin()));
  CHECK(pool.freeMaterials() == 53);
  CHECK(pool.freePalettes() == 53);

  const auto color = pool.texel(4, 4, 5, 0);
  CHECK(color[0] == a[0].palette[a[0].pixels[5] * 3]);
  CHECK(color[2] == a[0].palette[a[0].pixels[5] * 3 + 2]);
}

TEST_CASE("Material pool: name cache, sharing and release") {
  MaterialPool pool = MaterialPool::forGame();
  std::vector<Tex> first = {makeTex("SHARED.BMP", "SHARED.TGA", 8, 256, 256, 3)};
  const auto a = load(pool, first);
  const uint32_t pageVersion = pool.pageVersion(4);
  const uint32_t paletteVersion = pool.paletteVersion(4);

  // Another model names the same files with different pixels and palette: the engine does not reload, the first version stays.
  std::vector<Tex> second = {makeTex("SHARED.BMP", "SHARED.TGA", 8, 256, 256, 9), makeTex("OTHER.BMP", "SHARED.TGA", 8, 256, 256, 11)};
  const auto b = load(pool, second);
  CHECK(pool.slots(b)[0].material == 4);
  CHECK(pool.slots(b)[0].palette == 4);
  CHECK(pool.slots(b)[0].subMaterial == MaterialPool::kNone);  // the cache keeps the -1 from disk
  CHECK(pool.slots(b)[0].paletteSub == MaterialPool::kNone);
  CHECK(pool.slots(b)[1].material == 5);                       // new texture: the next free page
  CHECK(pool.slots(b)[1].palette == 4);                        // palette shared by name
  CHECK(pool.pageVersion(4) == pageVersion);
  CHECK(pool.paletteVersion(4) == paletteVersion);
  CHECK(std::equal(first[0].pixels.begin(), first[0].pixels.end(), pool.page(4).begin()));
  CHECK(std::equal(first[0].palette.begin(), first[0].palette.end(), pool.palette(4).begin()));
  CHECK(pool.freeMaterials() == 52);
  CHECK(pool.freePalettes() == 53);

  // With the first scene gone, what the second references stays.
  pool.release(a);
  CHECK(pool.freeMaterials() == 52);
  CHECK(pool.freePalettes() == 53);
  CHECK(std::equal(first[0].pixels.begin(), first[0].pixels.end(), pool.page(4).begin()));
  // With the second gone, everything is freed.
  pool.release(b);
  CHECK(pool.freeMaterials() == 54);
  CHECK(pool.freePalettes() == 54);
  CHECK(pool.sceneCount() == 0);

  // A later load takes the first free page again, and the name is forgotten (no ghost cache).
  std::vector<Tex> third = {makeTex("SHARED.BMP", "SHARED.TGA", 8, 256, 256, 5)};
  const auto c = load(pool, third);
  CHECK(pool.slots(c)[0].material == 4);
  CHECK(std::equal(third[0].pixels.begin(), third[0].pixels.end(), pool.page(4).begin()));
}

TEST_CASE("Material pool: a 64 x 64 texture goes in the atlas with indices offset in the 256-color palette") {
  MaterialPool pool = MaterialPool::forGame();
  std::vector<Tex> textures;
  for (int i = 0; i < 6; ++i) textures.push_back(makeTex("S" + std::to_string(i), "P" + std::to_string(i), 4, 64, 64, static_cast<uint8_t>(i + 1)));
  const auto id = load(pool, textures);

  const auto& slots = pool.slots(id);
  for (int i = 0; i < 6; ++i) {
    const auto& s = slots[static_cast<size_t>(i)];
    CHECK(s.material == 0);  // the first atlas page, while it has cells (16)
    CHECK(s.subMaterial == i);
    CHECK(s.palette == 0);   // the first line palette
    CHECK(s.paletteSub == i);
    // U adds (cell % 4) x height, V adds (cell / 4) x width.
    CHECK(s.offsetA == (i % 4) * 64);
    CHECK(s.offsetB == (i / 4) * 64);

    const uint8_t shift = static_cast<uint8_t>(16 * i);
    const Tex& t = textures[static_cast<size_t>(i)];
    for (int y : {0, 1, 63}) {
      for (int x : {0, 1, 63}) {
        CHECK(pool.page(0)[(s.offsetB + y) * 256 + s.offsetA + x] == static_cast<uint8_t>(t.pixels[static_cast<size_t>(y) * 64 + x] + shift));
      }
    }
    // The palette's 16 colors are at line `i` of palette 0.
    CHECK(std::equal(t.palette.begin(), t.palette.end(), pool.palette(0).begin() + 16 * 3 * i));
    // Final texel: the resulting color is the source palette's.
    const auto rgb = pool.texel(0, s.palette, s.offsetA + 7u, s.offsetB + 3u);
    const uint8_t original = t.pixels[3 * 64 + 7];
    CHECK(rgb[1] == t.palette[original * 3 + 1]);
  }
  CHECK(pool.freeAtlasCells(64, 64) == 64 - 6);
  CHECK(pool.freePaletteLines(16) == 64 - 6);

  pool.release(id);
  CHECK(pool.freeAtlasCells(64, 64) == 64);
  CHECK(pool.freePaletteLines(16) == 64);
  CHECK(pool.freeMaterials() == 54);
  CHECK(pool.freePalettes() == 54);
}

TEST_CASE("Material pool: exhaustion fails like the original and frees what was taken") {
  SUBCASE("no 256 x 256 page left") {
    MaterialPool pool(3, 0);
    std::vector<Tex> textures;
    for (int i = 0; i < 3; ++i) textures.push_back(makeTex("T" + std::to_string(i), "Q" + std::to_string(i), 8, 256, 256, static_cast<uint8_t>(i)));
    const auto a = load(pool, textures);
    CHECK(pool.freeMaterials() == 0);
    const auto d = descriptors({makeTex("EXTRA", "Q0", 8, 256, 256, 1)});
    const auto failed = pool.load(d, stream({makeTex("EXTRA", "Q0", 8, 256, 256, 1)}));
    REQUIRE_FALSE(failed.ok());
    CHECK(failed.error().find("no free textures") != std::string::npos);
    CHECK(pool.sceneCount() == 1);
    // Palette Q0 is still referenced by the first scene: the failure did not free it.
    pool.release(a);
    CHECK(pool.freeMaterials() == 3);
    CHECK(pool.freePalettes() == 3);
  }
  SUBCASE("no 256-color palette left") {
    MaterialPool pool(2, 0);
    const std::vector<Tex> textures = {makeTex("A", "P1", 8, 256, 256, 1), makeTex("B", "P2", 8, 256, 256, 2)};
    load(pool, textures);
    const std::vector<Tex> more = {makeTex("A", "P3", 8, 256, 256, 3)};  // cached texture, new palette
    const auto failed = pool.load(descriptors(more), stream(more));
    REQUIRE_FALSE(failed.ok());
    CHECK(failed.error().find("no free palette") != std::string::npos);
  }
  SUBCASE("no atlas cell left: the partial scene is freed") {
    MaterialPool pool(4, 0);
    REQUIRE(pool.allocSubMaterialTexture(2, 64, 64));
    REQUIRE(pool.allocSubMaterialPalette(16, 16));
    // A 3-texture scene whose 3rd finds no cell: fill the atlas page first.
    std::vector<Tex> fill;
    for (int i = 0; i < 16; ++i) fill.push_back(makeTex("F" + std::to_string(i), "G" + std::to_string(i), 4, 64, 64, static_cast<uint8_t>(i)));
    // The 16 palette lines barely suffice: the 17th fails on palette or cell.
    const auto a = load(pool, fill);
    CHECK(pool.freePaletteLines(16) == 0);
    const std::vector<Tex> one = {makeTex("H", "I", 8, 256, 256, 1), makeTex("J", "K", 4, 64, 64, 2)};
    const auto before = pool.freeMaterials();
    const auto failed = pool.load(descriptors(one), stream(one));
    REQUIRE_FALSE(failed.ok());
    CHECK(pool.freeMaterials() == before);  // the first texture's page is freed
    CHECK(pool.freePalettes() == 3);  // the line palette is the only one taken
    pool.release(a);
    CHECK(pool.freePaletteLines(16) == 16);
  }
  SUBCASE("truncated .3DT stream") {
    MaterialPool pool = MaterialPool::forGame();
    const std::vector<Tex> t = {makeTex("A", "B", 8, 256, 256, 1)};
    auto bytes = stream(t);
    bytes.pop_back();
    CHECK_FALSE(pool.load(descriptors(t), bytes).ok());
    CHECK(pool.freeMaterials() == 54);
  }
}

TEST_CASE("Material pool: UVs get their cell offset, wrapping on one byte") {
  MaterialPool pool = MaterialPool::forGame();
  std::vector<Tex> textures = {makeTex("BIG", "BIGP", 8, 256, 256, 1)};
  for (int i = 0; i < 6; ++i) textures.push_back(makeTex("S" + std::to_string(i), "P" + std::to_string(i), 4, 64, 64, static_cast<uint8_t>(i + 2)));
  const auto id = load(pool, textures);

  ThreeDoModel model;
  Triangle t;
  t.texture = 5;  // small texture no. 4: cell 4, offsetA 0, offsetB 64
  t.uv[0][0] = 3;
  t.uv[0][1] = 4;
  t.uv[1][0] = 63;
  t.uv[1][1] = 63;
  t.uv[2][0] = 64;  // like the game's 18 faces that overflow their cell
  t.uv[2][1] = 250;
  model.triangles.push_back(t);
  Triangle plain;  // 256 x 256 texture: no offset
  plain.texture = 0;
  plain.uv[0][0] = 200;
  plain.uv[0][1] = 201;
  model.triangles.push_back(plain);
  Triangle none;  // no texture: untouched
  none.texture = kNoTexture;
  none.uv[1][0] = 9;
  model.triangles.push_back(none);
  Quad q;
  q.texture = 2;  // cell 1: offsetA 64, offsetB 0
  q.uv[3][0] = 10;
  q.uv[3][1] = 20;
  q.uv[0][0] = 200;  // 200 + 64 = 264 -> 8 (the carry is lost)
  model.quads.push_back(q);

  const auto uvs = pool.atlasUvs(model, id);
  REQUIRE(uvs.triangles.size() == 3);
  CHECK(uvs.triangles[0][0] == 3);
  CHECK(uvs.triangles[0][1] == 4 + 64);
  CHECK(uvs.triangles[0][2] == 63);
  CHECK(uvs.triangles[0][3] == 63 + 64);
  CHECK(uvs.triangles[0][4] == 64);
  CHECK(uvs.triangles[0][5] == static_cast<uint8_t>(250 + 64));  // 314 -> 58
  CHECK(uvs.triangles[1][0] == 200);
  CHECK(uvs.triangles[1][1] == 201);
  CHECK(uvs.triangles[2][2] == 9);
  CHECK(uvs.quads[0][0] == 8);
  CHECK(uvs.quads[0][6] == 10 + 64);
  CHECK(uvs.quads[0][7] == 20);
}

// Corpus: each model alone in a game pool, then texels sampled through the atlas against direct `.3DT` decoding.
TEST_CASE("Corpus: textures of all 634 models go through the pool texel for texel") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  size_t models = 0, textures = 0, small = 0, faces = 0, sampled = 0, outsideCell = 0, mismatches = 0;
  size_t maxBig = 0;
  for (const char* dir : {"DECORS", "OBJETS", "PERSOS", "MISC"}) {
    const auto names = files.list(std::string("MESHES/") + dir);
    REQUIRE(names.ok());
    for (const std::string& name : names.value()) {
      std::string lower = name;
      std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
      if (lower.size() < 4 || lower.substr(lower.size() - 4) != ".3do") continue;
      const std::string key = std::string("MESHES/") + dir + "/" + name;
      const auto threeDo = files.read(key);
      REQUIRE(threeDo.ok());
      const auto model = parseThreeDo(threeDo.value());
      if (!model.ok()) continue;  // GUNBL2 (version 3)
      const auto threeDt = files.read(key.substr(0, key.size() - 4) + (name.substr(name.size() - 4) == ".3DO" ? ".3DT" : ".3dt"));
      REQUIRE_MESSAGE(threeDt.ok(), key);
      const ThreeDoModel& m = model.value();

      MaterialPool pool = MaterialPool::forGame();
      const auto loaded = pool.load(m.textures, threeDt.value());
      REQUIRE_MESSAGE(loaded.ok(), key << ": " << why(loaded));
      ++models;
      const auto decoded = decodeThreeDt(m.textures, threeDt.value());
      REQUIRE(decoded.ok());
      const auto& slots = pool.slots(loaded.value());
      REQUIRE(slots.size() == m.textures.size());
      textures += slots.size();
      size_t big = 0;
      for (const auto& d : m.textures) big += (d.width == 256 && d.height == 256);
      maxBig = std::max(maxBig, big);
      for (const auto& d : m.textures) small += !(d.width == 256 && d.height == 256);

      const auto uvs = pool.atlasUvs(m, loaded.value());
      // Direct texel: the source texture's index and its source palette.
      auto direct = [&](uint32_t tex, int u, int v) {
        const DecodedTexture& t = decoded.value().textures[tex];
        const uint8_t index = t.indices[static_cast<size_t>(v) * t.descriptor.width + static_cast<size_t>(u)];
        return std::array<uint8_t, 3>{t.palette[index * 3], t.palette[index * 3 + 1], t.palette[index * 3 + 2]};
      };
      auto check = [&](uint32_t tex, uint8_t pu, uint8_t pv, uint8_t du, uint8_t dv) {
        ++sampled;
        if (du >= m.textures[tex].width || dv >= m.textures[tex].height) {
          ++outsideCell;  // overflows its cell: reads the neighbor, like the original
          return;
        }
        const auto& slot = slots[tex];
        if (pool.texel(slot.material, slot.palette, pu, pv) != direct(tex, du, dv)) ++mismatches;
      };
      for (size_t i = 0; i < m.triangles.size(); ++i) {
        const Triangle& t = m.triangles[i];
        if (t.texture >= m.textures.size()) continue;
        ++faces;
        for (int k = 0; k < 3; ++k) check(t.texture, uvs.triangles[i][2 * k], uvs.triangles[i][2 * k + 1], t.uv[k][0], t.uv[k][1]);
      }
      for (size_t i = 0; i < m.quads.size(); ++i) {
        const Quad& q = m.quads[i];
        if (q.texture >= m.textures.size()) continue;
        ++faces;
        for (int k = 0; k < 4; ++k) check(q.texture, uvs.quads[i][2 * k], uvs.quads[i][2 * k + 1], q.uv[k][0], q.uv[k][1]);
      }

      // Everything is freed on release.
      MaterialPool& p = pool;
      p.release(loaded.value());
      CHECK_MESSAGE(p.freeMaterials() == 54, key);
      CHECK_MESSAGE(p.freePalettes() == 54, key);
      CHECK_MESSAGE(p.freeAtlasCells(64, 64) == 64, key);
      CHECK_MESSAGE(p.freePaletteLines(16) == 64, key);
    }
  }
  CHECK(models == 634);
  CHECK(mismatches == 0);
  CHECK(sampled > 1000000);
  MESSAGE("models " << models << ", textures " << textures << " (" << small << " small), textured faces " << faces << ", texels checked " << sampled
                     << " (outside cell, skipped: " << outsideCell << "), at most " << maxBig << " 256 x 256 textures per model");
}

// Several models together, like an area: scenery and characters share pages and palettes, then all are freed in any order.
TEST_CASE("Corpus: scenery and several characters share one pool, then are freed out of order") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  MaterialPool pool = MaterialPool::forGame();
  std::vector<MaterialPool::SceneId> ids;
  size_t loaded = 0, refused = 0;
  for (const char* dir : {"DECORS", "PERSOS", "OBJETS"}) {
    const auto names = files.list(std::string("MESHES/") + dir);
    REQUIRE(names.ok());
    size_t taken = 0;
    for (const std::string& name : names.value()) {
      if (name.size() < 4 || (name.substr(name.size() - 4) != ".3DO" && name.substr(name.size() - 4) != ".3do")) continue;
      if (taken >= 4) break;
      const std::string key = std::string("MESHES/") + dir + "/" + name;
      const auto threeDo = files.read(key);
      REQUIRE(threeDo.ok());
      const auto model = parseThreeDo(threeDo.value());
      if (!model.ok()) continue;
      const auto threeDt = files.read(key.substr(0, key.size() - 4) + ".3DT");
      if (!threeDt.ok()) continue;
      const auto id = pool.load(model.value().textures, threeDt.value());
      if (id.ok()) {
        ids.push_back(id.value());
        ++loaded;
      } else {
        ++refused;
      }
      ++taken;
    }
  }
  CHECK(loaded > 6);
  CHECK(refused == 0);
  CHECK(pool.sceneCount() == ids.size());
  std::reverse(ids.begin(), ids.end());
  std::rotate(ids.begin(), ids.begin() + 3, ids.end());
  for (const auto id : ids) pool.release(id);
  CHECK(pool.sceneCount() == 0);
  CHECK(pool.freeMaterials() == 54);
  CHECK(pool.freePalettes() == 54);
  CHECK(pool.freeAtlasCells(64, 64) == 64);
  CHECK(pool.freePaletteLines(16) == 64);
}
