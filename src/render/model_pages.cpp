#include "render/model_pages.h"

#include <cstdio>

namespace omikron::render {

void ModelPages::clear() {
  rgba_.clear();
  touched_.clear();
  loaded_.clear();
  pool_ = game::MaterialPool::forGame();
  cleared_ = true;
  ++clearCount_;
}

SceneRasterList::ModelMaterials ModelPages::materials(const formats::ThreeDoModel& model) {
  auto it = loaded_.find(&model);
  if (it != loaded_.end() && it->second.serial != model.serial) {
    // The entry's model was freed and another one reuses its address: load the new one.
    std::fprintf(stderr, "Textures: model address reused: %s (serial %llu, entry was serial %llu)\n", (model.path.empty() ? model.label : model.path).c_str(),
                 static_cast<unsigned long long>(model.serial), static_cast<unsigned long long>(it->second.serial));
    // Release the dead model's materials; shared 256 pages and palettes stay while another scene uses them (`ReleaseSceneMaterials`).
    release(it->second);
    loaded_.erase(it);
    it = loaded_.end();
  }
  if (it == loaded_.end()) {
    Loaded loaded;
    loaded.serial = model.serial;
    loaded.owner = model.weak_from_this();
    loaded.tracked = !loaded.owner.expired();
    if (!upload(model, loaded)) {
      // Pool full: clear and retry; other models reload on their next call.
      clear();
      if (!upload(model, loaded)) return {};
    }
    it = loaded_.emplace(&model, std::move(loaded)).first;
  }
  return {it->second.pages, &it->second.uvs};
}

void ModelPages::release(const Loaded& loaded) {
  if (loaded.scene >= 0) pool_.release(loaded.scene);
}

void ModelPages::collect() {
  for (auto it = loaded_.begin(); it != loaded_.end();) {
    if (it->second.tracked && it->second.owner.expired()) {
      release(it->second);
      it = loaded_.erase(it);
    } else {
      ++it;
    }
  }
}

std::vector<uint32_t> ModelPages::takeTouched() {
  std::vector<uint32_t> out;
  for (uint32_t p = 0; p < touched_.size(); ++p) {
    if (touched_[p]) out.push_back(p);
    touched_[p] = false;
  }
  return out;
}

// `Load3DOTexturesAndPalettes` (0x4a6cf0): loads the companion `.3DT` into the pool, then rebuilds touched pages as RGBA.
bool ModelPages::upload(const formats::ThreeDoModel& model, Loaded& loaded) {
  if (model.textures.empty()) return true;
  Result<std::vector<uint8_t>> bytes = std::vector<uint8_t>{};
  if (model.embeddedTextures) {
    bytes = *model.embeddedTextures;  // `SCX` sprite: textures follow the model in the file
  } else {
    if (model.path.size() < 5) return true;
    const std::string dt = "MESHES/" + model.path.substr(0, model.path.size() - 4) + ".3DT";
    bytes = files_.read(dt);
    if (!bytes.ok()) {
      error_ = bytes.error();
      return true;  // not a full pool: the model stays untextured (clearing would scramble every other page)
    }
  }
  auto scene = pool_.load(model.textures, bytes.value());
  if (!scene.ok()) {
    error_ = scene.error();
    return false;
  }
  loaded.scene = scene.value();
  const auto& slots = pool_.slots(loaded.scene);
  loaded.pages.resize(model.textures.size(), 0);
  loaded.uvs = pool_.atlasUvs(model, loaded.scene);
  const uint32_t pageCount = pool_.materialCount();
  if (rgba_.size() < pageCount) {
    rgba_.resize(pageCount);
    touched_.resize(pageCount, false);
  }
  for (size_t i = 0; i < model.textures.size(); ++i) {
    const auto& s = slots[i];
    if (s.material == game::MaterialPool::kNone || s.palette == game::MaterialPool::kNone) continue;
    loaded.pages[i] = s.material;
    // A 256 page found by name (sub-index -1) keeps the colors of its first load: `Load3DOTexturesAndPalettes` skips
    // `UploadTextureSurface`, so the surface keeps the first model's palette. Do not recolor it with the newcomer's.
    if (s.subMaterial == game::MaterialPool::kNone) continue;
    std::vector<uint8_t>& page = rgba_[s.material];
    if (page.empty()) page.assign(256 * 256 * 4, 0);
    touched_[s.material] = true;
    const auto& d = model.textures[i];
    const bool atlas = s.subMaterial != game::MaterialPool::kNone;
    const uint32_t x0 = atlas ? s.offsetA : 0, y0 = atlas ? s.offsetB : 0;
    const uint32_t w = atlas ? d.width : 256, h = atlas ? d.height : 256;
    const auto palette = pool_.palette(s.palette);
    const uint32_t firstIndex = atlas && s.paletteSub != game::MaterialPool::kNone ? 16u * s.paletteSub : 0u;
    const bool blackFirst = palette.size() >= (firstIndex + 1) * 3 && palette[firstIndex * 3] == 0 && palette[firstIndex * 3 + 1] == 0 && palette[firstIndex * 3 + 2] == 0;
    const auto src = pool_.page(s.material);
    for (uint32_t y = 0; y < h && y0 + y < 256; ++y)
      for (uint32_t x = 0; x < w && x0 + x < 256; ++x) {
        const uint8_t index = src[(y0 + y) * 256 + (x0 + x)];
        uint8_t* px = &page[((y0 + y) * 256 + (x0 + x)) * 4];
        if (static_cast<size_t>(index) * 3 + 2 < palette.size()) {
          px[0] = palette[static_cast<size_t>(index) * 3];
          px[1] = palette[static_cast<size_t>(index) * 3 + 1];
          px[2] = palette[static_cast<size_t>(index) * 3 + 2];
        }
        px[3] = (blackFirst && index == firstIndex) ? 0 : 255;
      }
  }
  return true;
}

}  // namespace omikron::render
