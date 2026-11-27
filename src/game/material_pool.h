#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "core/result.h"
#include "formats/three_do.h"
#include "formats/three_dt.h"

namespace omikron::game {

// The 3D engine's material and palette pool, filled by `Load3DOTexturesAndPalettes` (0x4a6cf0) with each loaded `.3DO`'s textures:
//   - a 256 x 256 texture takes a whole page (`g_pMaterialDataBase + material * 0x10000`), shared by name (`aTextureName`)
//     between models, as a 256-color palette is by `aPaletteName`;
//   - a smaller texture (64 x 64, 16 colors) goes into a cell of an atlas page reserved for its size, its pixel indices shifted
//     by `16 x palette line` into the 256-color palette that holds 16 palettes of 16;
//   - triangle and quad UVs get their atlas cell offset (`bOffsetA` in U, `bOffsetB` in V, one byte).
// Assignment depends on load order, not on the file: first free slot of the right class.
// The renderer's side (`RebuildPaletteLut`, Direct3D surfaces) is not here: `pageVersion` / `paletteVersion` say when to re-upload.
class MaterialPool {
 public:
  static constexpr uint32_t kPageSize = 256;           // page side
  static constexpr uint32_t kPageBytes = 0x10000;
  static constexpr uint32_t kPaletteColors = 256;      // colors per palette, 3 bytes each
  static constexpr uint16_t kNone = 0xFFFF;            // no slot (-1 on disk)

  // What `Load3DOTexturesAndPalettes` writes into each model `TextureEntry`.
  struct TextureSlot {
    uint16_t material = kNone;     // +0x40: page
    uint16_t subMaterial = kNone;  // +0x42: atlas cell (non-256 x 256 textures only)
    uint16_t palette = kNone;      // +0x44
    uint16_t paletteSub = kNone;   // +0x46: 16-color line (16-color palettes only)
    uint8_t offsetA = 0;           // +0x4A: cell U offset
    uint8_t offsetB = 0;           // +0x4B: cell V offset
  };

  using SceneId = int;

  // `SetMaterialsMemory` (0x4406b0): `materialCount` pages and `materialCount + extraPalettes` palettes, all free.
  explicit MaterialPool(uint32_t materialCount = 0x3A, uint32_t extraPalettes = 0);
  // `Initialize3DEngine` (0x41fa00): `SetMaterialsMemory(0x3A, 0)`, `AllocSubMaterialTexture(0x40, 0x40, 0x40)`,
  // `AllocSubMaterialPalette(0x40, 0x10)`: 58 pages, 4 of them atlases (64 cells of 64 x 64), and 58 palettes, 4 of 16 x 16 colors.
  static MaterialPool forGame();

  // `AllocSubMaterialTexture` (0x4407a0): reserves the first free pages for `count` cells of `width` x `height` (both divide 256).
  bool allocSubMaterialTexture(uint32_t count, uint32_t width, uint32_t height);
  // `AllocSubMaterialPalette` (0x440910): reserves the first free palettes for `count` lines of `colors` colors (`colors` divides 256).
  bool allocSubMaterialPalette(uint32_t count, uint32_t colors);

  // `Load3DOTexturesAndPalettes`: for each descriptor in order, its palette then its texture from the `.3DT` stream.
  // On failure (no free palette, texture or cell, unreadable stream) the partial load is released (`ReleaseSceneMaterials`).
  Result<SceneId> load(std::span<const formats::TextureDescriptor> descriptors, std::span<const uint8_t> threeDt);
  // `ReleaseSceneMaterials` (0x441840): frees cells, and palettes and pages no other scene uses.
  void release(SceneId scene);

  size_t sceneCount() const;  // loaded scenes
  const std::vector<TextureSlot>& slots(SceneId scene) const { return scenes_[static_cast<size_t>(scene)]->slots; }

  // UVs plus their texture's cell offset, wrapping on a byte (end of `Load3DOTexturesAndPalettes`).
  // Deviation: untextured faces (`kNoTexture`) keep their UVs; the original adds garbage read before the table (never drawn).
  struct AtlasUvs {
    std::vector<std::array<uint8_t, 6>> triangles;  // u0 v0 u1 v1 u2 v2
    std::vector<std::array<uint8_t, 8>> quads;      // u0 v0 .. u3 v3
  };
  AtlasUvs atlasUvs(const formats::ThreeDoModel& model, SceneId scene) const;

  // A page (256 x 256 pixel indices, row by row) and a palette (256 RGB colors).
  std::span<const uint8_t> page(uint32_t material) const;
  std::span<const uint8_t> palette(uint32_t index) const;
  // RGB color of a texel of page `material` through palette `palette`.
  std::array<uint8_t, 3> texel(uint32_t material, uint32_t palette, uint32_t u, uint32_t v) const;
  // Change counters, compared before uploading.
  uint32_t pageVersion(uint32_t material) const { return pageVersions_[material]; }
  uint32_t paletteVersion(uint32_t index) const { return paletteVersions_[index]; }

  // Occupancy, for tests and debugging.
  uint32_t materialCount() const { return static_cast<uint32_t>(materials_.size()); }
  uint32_t paletteCount() const { return static_cast<uint32_t>(palettes_.size()); }
  uint32_t freeMaterials() const;  // neither atlas nor 256 x 256 texture
  uint32_t freePalettes() const;
  uint32_t freeAtlasCells(uint32_t width, uint32_t height) const;
  uint32_t freePaletteLines(uint32_t colors) const;

 private:
  struct Material {  // `g_pMaterialTable`, 0x24 bytes
    std::string name;               // +0x00: at most 19 characters (`strncpy`)
    std::vector<uint8_t> cellUsed;  // +0x14: empty for a 256 x 256 page
    uint16_t width = 0, height = 0; // +0x1C / +0x1E: cell size
    bool used = false;              // +0x20
  };
  struct Palette {  // `g_pPaletteTable`, 0x20 bytes
    std::string name;               // +0x00
    std::vector<uint8_t> lineUsed;  // +0x14: empty for a 256-color palette
    uint16_t colors = 0;            // +0x1A: colors per line
    bool used = false;              // +0x1C
  };
  struct Scene {
    std::vector<formats::TextureDescriptor> descriptors;
    std::vector<TextureSlot> slots;
  };

  // One texture table entry; returns the error text, empty on success.
  std::string loadTexture(Scene& scene, size_t index, const formats::DecodedTexture& decoded);
  void releaseSlots(Scene& scene);
  bool sharedWithOtherScene(const Scene& self, uint16_t index, bool palette) const;

  std::vector<Material> materials_;
  std::vector<Palette> palettes_;
  std::vector<uint8_t> pages_;         // `g_pMaterialDataBase`
  std::vector<uint8_t> paletteMemory_; // `g_pMaterialsMemory`
  std::vector<uint32_t> pageVersions_, paletteVersions_;
  std::vector<std::optional<Scene>> scenes_;  // `g_pLoadedScenes`
};

}  // namespace omikron::game
