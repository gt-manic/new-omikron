#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/three_do.h"
#include "game/material_pool.h"
#include "render/cpu_pipeline.h"

namespace omikron::render {

// CPU-side model textures: the original material pool (`game/material_pool`: 58 pages of 256 x 256, 64 x 64 textures in atlas
// cells, palettes), each page rebuilt as RGBA. The original uses ARGB 1555, where a black first palette color is transparent.
class ModelPages {
 public:
  explicit ModelPages(const GameFiles& files) : files_(files), pool_(game::MaterialPool::forGame()) {}

  // Model materials (loaded into the pool on first call, `Load3DOTexturesAndPalettes`). A full pool is cleared; models still in
  // use reload on their next call.
  SceneRasterList::ModelMaterials materials(const formats::ThreeDoModel& model);
  // `ReleaseSceneHandle` (0x441a00, material part `ReleaseSceneMaterials`): models freed since the last call return their pages,
  // cells and palettes. Otherwise a later model with a same-named texture would get the old pixels. Only models held by a
  // `shared_ptr` are tracked. Call between frames, not during submission.
  void collect();
  // RGBA pages (256 x 256 x 4 bytes; empty: never written).
  const std::vector<std::vector<uint8_t>>& rgba() const { return rgba_; }
  // Pages written since the last call (to upload).
  std::vector<uint32_t> takeTouched();
  // True if `clear` ran since the last call (uploads must be redone).
  bool takeCleared() {
    const bool c = cleared_;
    cleared_ = false;
    return c;
  }
  void clear();
  // Pool clears so far: a frame that saw it change holds stale page indices and must be resubmitted.
  uint64_t clearCount() const { return clearCount_; }
  const std::string& error() const { return error_; }
  size_t loadedModels() const { return loaded_.size(); }

 private:
  struct Loaded {
    game::MaterialPool::SceneId scene = -1;
    uint64_t serial = 0;  // the key is the model address, which a later model can reuse
    std::weak_ptr<const formats::ThreeDoModel> owner;  // empty if not held by a `shared_ptr`
    bool tracked = false;                              // `owner` was alive at load time
    std::vector<uint16_t> pages;
    game::MaterialPool::AtlasUvs uvs;
  };
  bool upload(const formats::ThreeDoModel& model, Loaded& loaded);
  void release(const Loaded& loaded);

  const GameFiles& files_;
  game::MaterialPool pool_;
  std::map<const formats::ThreeDoModel*, Loaded> loaded_;
  std::vector<std::vector<uint8_t>> rgba_;
  std::vector<bool> touched_;
  bool cleared_ = false;
  uint64_t clearCount_ = 0;
  std::string error_;
};

}  // namespace omikron::render
