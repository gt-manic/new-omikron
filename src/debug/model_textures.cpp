#include "debug/model_textures.h"

#include "debug/gpu_upload.h"

namespace omikron::debug {

void ModelTextures::clear() {
  for (SDL_GPUTexture* t : textures_)
    if (t) SDL_ReleaseGPUTexture(gpu_, t);
  textures_.clear();
  pages_.clear();
  pages_.takeCleared();
  pages_.takeTouched();
}

// Uploads pages the pool rebuilt since the last call; when the pool was cleared (full), old textures are released first.
void ModelTextures::sync() {
  if (pages_.takeCleared()) {
    for (SDL_GPUTexture*& t : textures_) {
      if (t) SDL_ReleaseGPUTexture(gpu_, t);
      t = nullptr;
    }
  }
  const auto& rgba = pages_.rgba();
  if (textures_.size() < rgba.size()) textures_.resize(rgba.size(), nullptr);
  for (uint32_t p : pages_.takeTouched()) {
    if (textures_[p]) SDL_ReleaseGPUTexture(gpu_, textures_[p]);
    textures_[p] = uploadRgbaTexture(gpu_, 256, 256, rgba[p]);
  }
}

render::SceneRasterList::ModelMaterials ModelTextures::materials(const formats::ThreeDoModel& model) {
  const render::SceneRasterList::ModelMaterials m = pages_.materials(model);
  sync();
  return m;
}

}  // namespace omikron::debug
