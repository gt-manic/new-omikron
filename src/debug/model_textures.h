#pragma once

// GPU side of the original material pool (`render/model_pages`: 58 pages of 256 x 256): each page becomes an RGBA texture.
// The original uses ARGB 1555, where the first palette color is transparent when black.

#include <SDL3/SDL.h>

#include <memory>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/three_do.h"
#include "render/cpu_pipeline.h"
#include "render/model_pages.h"

namespace omikron::debug {

class ModelTextures {
 public:
  ModelTextures(SDL_GPUDevice* gpu, const GameFiles& files) : gpu_(gpu), pages_(files) {}
  ~ModelTextures() { clear(); }

  // Model materials (loaded into the pool on first call, `Load3DOTexturesAndPalettes`), pages uploaded to the GPU.
  // A full pool is cleared; models still in use reload on their next call.
  render::SceneRasterList::ModelMaterials materials(const formats::ThreeDoModel& model);
  // GPU texture per pool page (null: never written).
  const std::vector<SDL_GPUTexture*>& pages() const { return textures_; }
  // Returns materials of models the game freed to the pool (between frames).
  void collect() { pages_.collect(); }
  void clear();
  const std::string& error() const { return pages_.error(); }
  size_t loadedModels() const { return pages_.loadedModels(); }
  uint64_t clearCount() const { return pages_.clearCount(); }  // `ModelPages::clearCount`
  // CPU-side RGBA pages (software rasterizer).
  const render::ModelPages& cpuPages() const { return pages_; }

 private:
  void sync();

  SDL_GPUDevice* gpu_;
  render::ModelPages pages_;
  std::vector<SDL_GPUTexture*> textures_;
};

}  // namespace omikron::debug
