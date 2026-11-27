#include "game/material_pool.h"

#include <algorithm>
#include <cstring>

#include "core/orig_addr.h"

namespace omikron::game {

using formats::DecodedTexture;
using formats::TextureDescriptor;

namespace {

// `strncpy(..., 0x13)`: the stored name is cut to 19 characters, but later lookups compare it with the descriptor's full name.
std::string storedName(const std::string& name) { return name.substr(0, 0x13); }

}  // namespace

MaterialPool::MaterialPool(uint32_t materialCount, uint32_t extraPalettes) {
  ORIG_ADDR(0x004406b0);  // SetMaterialsMemory
  const uint32_t paletteCount = materialCount + extraPalettes;
  materials_.resize(materialCount);
  palettes_.resize(paletteCount);
  pages_.assign(size_t{materialCount} * kPageBytes, 0);
  paletteMemory_.assign(size_t{paletteCount} * kPaletteColors * 3, 0);
  pageVersions_.assign(materialCount, 0);
  paletteVersions_.assign(paletteCount, 0);
}

// The three material-memory calls of `Initialize3DEngine` (0x41fa00).
MaterialPool MaterialPool::forGame() {
  MaterialPool pool(0x3A, 0);
  pool.allocSubMaterialTexture(0x40, 0x40, 0x40);
  pool.allocSubMaterialPalette(0x40, 0x10);
  return pool;
}

bool MaterialPool::allocSubMaterialTexture(uint32_t count, uint32_t width, uint32_t height) {
  ORIG_ADDR(0x004407a0);  // AllocSubMaterialTexture
  if (width == 0 || height == 0 || width > 0xFF || height > 0xFF) return false;
  const uint32_t across = kPageSize / width, down = kPageSize / height;
  if (across * width != kPageSize || down * height != kPageSize) return false;
  const uint32_t cells = across * down;
  const uint32_t pages = (cells - 1 + count) / cells;
  for (uint32_t done = 0; done < pages; ++done) {
    const auto free = std::find_if(materials_.begin(), materials_.end(), [](const Material& m) { return !m.used; });
    if (free == materials_.end()) return false;
    free->cellUsed.assign(cells, 0);
    free->width = static_cast<uint16_t>(width);
    free->height = static_cast<uint16_t>(height);
    free->used = true;
  }
  return true;
}

bool MaterialPool::allocSubMaterialPalette(uint32_t count, uint32_t colors) {
  ORIG_ADDR(0x00440910);  // AllocSubMaterialPalette
  if (colors == 0 || colors > 0xFF) return false;
  const uint32_t lines = kPaletteColors / colors;
  if (lines * colors != kPaletteColors) return false;
  const uint32_t entries = (lines - 1 + count) / lines;
  for (uint32_t done = 0; done < entries; ++done) {
    const auto free = std::find_if(palettes_.begin(), palettes_.end(), [](const Palette& p) { return !p.used; });
    if (free == palettes_.end()) return false;
    free->lineUsed.assign(lines, 0);
    free->colors = static_cast<uint16_t>(colors);
    free->used = true;
  }
  return true;
}

uint32_t MaterialPool::freeMaterials() const {
  return static_cast<uint32_t>(std::count_if(materials_.begin(), materials_.end(), [](const Material& m) { return !m.used; }));
}
uint32_t MaterialPool::freePalettes() const {
  return static_cast<uint32_t>(std::count_if(palettes_.begin(), palettes_.end(), [](const Palette& p) { return !p.used; }));
}
uint32_t MaterialPool::freeAtlasCells(uint32_t width, uint32_t height) const {
  uint32_t free = 0;
  for (const Material& m : materials_) {
    if (m.cellUsed.empty() || m.width != width || m.height != height) continue;
    free += static_cast<uint32_t>(std::count(m.cellUsed.begin(), m.cellUsed.end(), 0));
  }
  return free;
}
uint32_t MaterialPool::freePaletteLines(uint32_t colors) const {
  uint32_t free = 0;
  for (const Palette& p : palettes_) {
    if (p.lineUsed.empty() || p.colors != colors) continue;
    free += static_cast<uint32_t>(std::count(p.lineUsed.begin(), p.lineUsed.end(), 0));
  }
  return free;
}

size_t MaterialPool::sceneCount() const {
  return static_cast<size_t>(std::count_if(scenes_.begin(), scenes_.end(), [](const auto& s) { return s.has_value(); }));
}

std::span<const uint8_t> MaterialPool::page(uint32_t material) const {
  return std::span<const uint8_t>(pages_).subspan(size_t{material} * kPageBytes, kPageBytes);
}
std::span<const uint8_t> MaterialPool::palette(uint32_t index) const {
  return std::span<const uint8_t>(paletteMemory_).subspan(size_t{index} * kPaletteColors * 3, kPaletteColors * 3);
}
std::array<uint8_t, 3> MaterialPool::texel(uint32_t material, uint32_t paletteIndex, uint32_t u, uint32_t v) const {
  const uint8_t pixel = page(material)[(v & 0xFF) * kPageSize + (u & 0xFF)];
  const auto colors = palette(paletteIndex);
  return {colors[pixel * 3], colors[pixel * 3 + 1], colors[pixel * 3 + 2]};
}

// The per-texture part of `Load3DOTexturesAndPalettes` (0x4a6cf0), with `UploadTextureSurface` (0x4a75e0: index shift, atlas
// placement, offsets) and `LoadTextureFromFile` (0x4a77e0: palette storage).
std::string MaterialPool::loadTexture(Scene& scene, size_t index, const DecodedTexture& decoded) {
  const TextureDescriptor& d = scene.descriptors[index];
  TextureSlot& slot = scene.slots[index];
  const bool bigPalette = d.formatCode == 8;  // the original tests the word (formatCode + reserved byte, always 0)

  // --- Palette ---------------------------------------------------------------------------------------
  bool paletteCached = false;
  uint16_t paletteIndex = kNone, paletteLine = 0;
  if (bigPalette) {
    // A 256-color palette already loaded under the same name is skipped (`fseek` of 0x300 bytes).
    for (size_t i = 0; i < palettes_.size(); ++i) {
      if (palettes_[i].lineUsed.empty() && palettes_[i].name == d.paletteName) {
        palettes_[i].used = true;
        paletteIndex = static_cast<uint16_t>(i);
        paletteCached = true;
        break;
      }
    }
    if (!paletteCached) {
      for (size_t i = 0; i < palettes_.size(); ++i) {
        if (!palettes_[i].used) {
          paletteIndex = static_cast<uint16_t>(i);
          break;
        }
      }
      if (paletteIndex == kNone) return "no free palette";
    }
  } else {
    // A free 16-color line in a palette reserved for that size.
    for (size_t i = 0; i < palettes_.size() && paletteIndex == kNone; ++i) {
      Palette& p = palettes_[i];
      if (p.lineUsed.empty() || p.colors != (1u << d.formatCode)) continue;
      for (size_t line = 0; line < p.lineUsed.size(); ++line) {
        if (p.lineUsed[line] == 0) {
          p.lineUsed[line] = 1;
          paletteIndex = static_cast<uint16_t>(i);
          paletteLine = static_cast<uint16_t>(line);
          break;
        }
      }
    }
    if (paletteIndex == kNone) return "no free palette line";
  }
  slot.palette = paletteIndex;
  // `LoadTextureFromFile` writes the line (0 for 256 colors); a cached palette keeps the -1 from disk.
  slot.paletteSub = paletteCached ? kNone : paletteLine;
  if (!paletteCached) {
    // Name (for line-less entries), then colors at (colors x line + palette x 256) x 3.
    Palette& p = palettes_[paletteIndex];
    p.used = true;
    if (p.lineUsed.empty()) p.name = storedName(d.paletteName);
    const size_t at = (size_t{p.colors} * paletteLine + size_t{paletteIndex} * kPaletteColors) * 3;
    std::copy(decoded.palette.begin(), decoded.palette.end(), paletteMemory_.begin() + static_cast<std::ptrdiff_t>(at));
    ++paletteVersions_[paletteIndex];
  }

  // --- Texture ---------------------------------------------------------------------------------------
  if (d.width == 256 && d.height == 256) {
    uint16_t material = kNone;
    bool cached = false;
    for (size_t i = 0; i < materials_.size(); ++i) {
      if (materials_[i].cellUsed.empty() && materials_[i].name == d.textureName) {
        materials_[i].used = true;
        material = static_cast<uint16_t>(i);
        cached = true;
        break;
      }
    }
    if (!cached) {
      for (size_t i = 0; i < materials_.size(); ++i) {
        if (!materials_[i].used) {
          material = static_cast<uint16_t>(i);
          break;
        }
      }
      if (material == kNone) return "no free textures";
      Material& m = materials_[material];
      m.used = true;
      if (m.cellUsed.empty()) m.name = storedName(d.textureName);
      // Whole page: indices unshifted.
      std::copy(decoded.indices.begin(), decoded.indices.end(), pages_.begin() + static_cast<std::ptrdiff_t>(size_t{material} * kPageBytes));
      ++pageVersions_[material];
    }
    slot.material = material;
    slot.subMaterial = cached ? slot.subMaterial : 0;  // a cache hit leaves the sub-index at -1
    return {};
  }

  // Atlas cell: first free cell of a page of this size.
  uint16_t material = kNone, cell = 0;
  for (size_t i = 0; i < materials_.size() && material == kNone; ++i) {
    Material& m = materials_[i];
    if (m.cellUsed.empty() || m.width != d.width || m.height != d.height) continue;
    for (size_t c = 0; c < m.cellUsed.size(); ++c) {
      if (m.cellUsed[c] == 0) {
        m.cellUsed[c] = 1;
        material = static_cast<uint16_t>(i);
        cell = static_cast<uint16_t>(c);
        break;
      }
    }
  }
  if (material == kNone) return "no free atlas cell";
  slot.material = material;
  slot.subMaterial = cell;
  materials_[material].used = true;

  // `UploadTextureSurface`: indices shifted into the 256-color palette, cell offsets, row-by-row copy.
  const uint32_t across = kPageSize / d.width;
  slot.offsetB = static_cast<uint8_t>((cell / across) * d.width);   // V: cell row x width (as the original)
  slot.offsetA = static_cast<uint8_t>((cell % across) * d.height);  // U: cell column x height
  const uint8_t shift = static_cast<uint8_t>((1u << d.formatCode) * paletteLine);
  size_t at = size_t{material} * kPageBytes + slot.offsetA + size_t{slot.offsetB} * kPageSize;
  for (uint32_t y = 0; y < d.height; ++y) {
    for (uint32_t x = 0; x < d.width; ++x) {
      pages_[at + x] = static_cast<uint8_t>(decoded.indices[size_t{y} * d.width + x] + shift);
    }
    at += kPageSize;
  }
  ++pageVersions_[material];
  return {};
}

Result<MaterialPool::SceneId> MaterialPool::load(std::span<const TextureDescriptor> descriptors, std::span<const uint8_t> threeDt) {
  ORIG_ADDR(0x004a6cf0);  // Load3DOTexturesAndPalettes
  auto decoded = formats::decodeThreeDt(descriptors, threeDt);
  if (!decoded) return fail(decoded.error());

  Scene scene;
  scene.descriptors.assign(descriptors.begin(), descriptors.end());
  scene.slots.assign(descriptors.size(), TextureSlot{});
  for (size_t i = 0; i < descriptors.size(); ++i) {
    const std::string error = loadTexture(scene, i, decoded.value().textures[i]);
    if (!error.empty()) {
      releaseSlots(scene);  // `ReleaseSceneMaterials` on the partial load
      return fail("Materials: texture " + std::to_string(i) + " (" + descriptors[i].textureName + "): " + error);
    }
  }

  const auto free = std::find_if(scenes_.begin(), scenes_.end(), [](const auto& s) { return !s.has_value(); });
  if (free != scenes_.end()) {
    *free = std::move(scene);
    return static_cast<SceneId>(free - scenes_.begin());
  }
  scenes_.emplace_back(std::move(scene));
  return static_cast<SceneId>(scenes_.size() - 1);
}

// Is page or palette `index` used by another loaded scene? (the `g_pLoadedScenes` loop of `ReleaseSceneMaterials`)
bool MaterialPool::sharedWithOtherScene(const Scene& self, uint16_t index, bool palette) const {
  for (const auto& other : scenes_) {
    if (!other || &*other == &self) continue;
    for (const TextureSlot& s : other->slots) {
      if ((palette ? s.palette : s.material) == index) return true;
    }
  }
  return false;
}

void MaterialPool::releaseSlots(Scene& scene) {
  ORIG_ADDR(0x00441840);  // ReleaseSceneMaterials
  for (size_t i = 0; i < scene.slots.size(); ++i) {
    TextureSlot& slot = scene.slots[i];
    const TextureDescriptor& d = scene.descriptors[i];
    if (slot.material != kNone) {
      Material& m = materials_[slot.material];
      if (d.width == 256 && d.height == 256) {
        if (!sharedWithOtherScene(scene, slot.material, false)) {
          m.name.clear();  // the name's first byte
          m.used = false;
        }
      } else if (slot.subMaterial < m.cellUsed.size()) {
        m.cellUsed[slot.subMaterial] = 0;
      }
      slot.material = slot.subMaterial = kNone;
    }
    if (slot.palette != kNone) {
      Palette& p = palettes_[slot.palette];
      if (d.formatCode == 8) {
        if (!sharedWithOtherScene(scene, slot.palette, true)) {
          p.name.clear();
          p.used = false;
        }
      } else if (slot.paletteSub < p.lineUsed.size()) {
        p.lineUsed[slot.paletteSub] = 0;
      }
      slot.palette = slot.paletteSub = kNone;
    }
  }
}

void MaterialPool::release(SceneId id) {
  auto& entry = scenes_[static_cast<size_t>(id)];
  if (!entry) return;
  releaseSlots(*entry);
  entry.reset();
}

MaterialPool::AtlasUvs MaterialPool::atlasUvs(const formats::ThreeDoModel& model, SceneId id) const {
  const auto& slots = scenes_[static_cast<size_t>(id)]->slots;
  AtlasUvs out;
  out.triangles.resize(model.triangles.size());
  out.quads.resize(model.quads.size());
  const auto offsets = [&](uint32_t texture, uint8_t& a, uint8_t& b) {
    a = b = 0;
    if (texture < slots.size()) {
      a = slots[texture].offsetA;
      b = slots[texture].offsetB;
    }
  };
  for (size_t i = 0; i < model.triangles.size(); ++i) {
    const formats::Triangle& t = model.triangles[i];
    uint8_t a, b;
    offsets(t.texture, a, b);
    for (int k = 0; k < 3; ++k) {
      out.triangles[i][2 * k] = static_cast<uint8_t>(t.uv[k][0] + a);
      out.triangles[i][2 * k + 1] = static_cast<uint8_t>(t.uv[k][1] + b);
    }
  }
  for (size_t i = 0; i < model.quads.size(); ++i) {
    const formats::Quad& q = model.quads[i];
    uint8_t a, b;
    offsets(q.texture, a, b);
    for (int k = 0; k < 4; ++k) {
      out.quads[i][2 * k] = static_cast<uint8_t>(q.uv[k][0] + a);
      out.quads[i][2 * k + 1] = static_cast<uint8_t>(q.uv[k][1] + b);
    }
  }
  return out;
}

}  // namespace omikron::game
