#include "debug/texture_viewer.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cstring>

#include "core/game_models.h"

#include "debug/gpu_upload.h"
#include "formats/three_do.h"

namespace omikron::debug {

namespace {

std::string lower(const std::string& s) {
  std::string out = s;
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

}  // namespace

void TextureViewer::init(SDL_GPUDevice* gpu, const std::filesystem::path& gameDir) {
  gpu_ = gpu;
  if (gameDir.empty()) return;

  files_.emplace(gameDir);
  models_ = listThreeDoModels(*files_);
}

void TextureViewer::shutdown() { releaseTexture(); }

void TextureViewer::releaseTexture() {
  if (texture_) SDL_ReleaseGPUTexture(gpu_, texture_);
  texture_ = nullptr;
}

void TextureViewer::select(const std::string& model, int textureIndex) {
  const std::string wanted = lower(model);
  for (const std::string& m : models_) {
    if (lower(m) == wanted) {
      loadModel(m);
      if (loaded_ && !loaded_->textures.empty()) {
        textureIndex_ = std::clamp(textureIndex, 0, static_cast<int>(loaded_->textures.size()) - 1);
        uploadCurrentTexture();
      }
      return;
    }
  }
  error_ = "Texture viewer: model not found: " + model;
}

void TextureViewer::loadModel(const std::string& model) {
  selectedModel_ = model;
  loaded_.reset();
  error_.clear();
  textureIndex_ = 0;
  releaseTexture();

  const auto doFile = files_->read("MESHES/" + model);
  if (!doFile) {
    error_ = doFile.error();
    return;
  }
  const auto table = formats::parseTextureTable(doFile.value());
  if (!table) {
    error_ = table.error();
    return;
  }
  const auto dtFile = files_->read("MESHES/" + model.substr(0, model.size() - 4) + ".3DT");
  if (!dtFile) {
    error_ = dtFile.error();
    return;
  }
  auto decoded = formats::decodeThreeDt(table.value(), dtFile.value());
  if (!decoded) {
    error_ = decoded.error();
    return;
  }
  loaded_ = std::move(decoded.value());
  uploadCurrentTexture();
}

void TextureViewer::uploadCurrentTexture() {
  releaseTexture();
  if (!loaded_ || loaded_->textures.empty()) return;

  const formats::DecodedTexture& t = loaded_->textures[static_cast<size_t>(textureIndex_)];
  std::vector<uint8_t> rgba(t.indices.size() * 4);
  for (size_t i = 0; i < t.indices.size(); ++i) {
    const size_t p = static_cast<size_t>(t.indices[i]) * 3;
    if (p + 2 < t.palette.size()) {
      rgba[i * 4 + 0] = t.palette[p];
      rgba[i * 4 + 1] = t.palette[p + 1];
      rgba[i * 4 + 2] = t.palette[p + 2];
    } else {
      rgba[i * 4 + 0] = 255;  // index outside the palette: magenta
      rgba[i * 4 + 2] = 255;
    }
    rgba[i * 4 + 3] = 255;
  }
  texture_ = uploadRgbaTexture(gpu_, t.descriptor.width, t.descriptor.height, rgba);
  if (!texture_) error_ = std::string("GPU: ") + SDL_GetError();
}

void TextureViewer::draw() {
  ImGui::SetNextWindowSize(ImVec2(820, 560), ImGuiCond_FirstUseEver);
  ImGui::Begin("Textures 3DT");

  if (!files_) {
    ImGui::TextWrapped(
        "Game installation not set. Run with --game-dir <folder> or set "
        "OMIKRON_GAME_DIR.");
    ImGui::End();
    return;
  }

  // Left column: filter and model list.
  ImGui::BeginChild("modeles", ImVec2(250, 0), ImGuiChildFlags_Borders);
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##filtre", "filter", filter_, sizeof(filter_));
  ImGui::Text("%zu models", models_.size());
  ImGui::BeginChild("liste", ImVec2(0, 0));
  const std::string needle = lower(filter_);
  for (const std::string& m : models_) {
    if (!needle.empty() && lower(m).find(needle) == std::string::npos) continue;
    if (ImGui::Selectable(m.c_str(), m == selectedModel_)) loadModel(m);
  }
  ImGui::EndChild();
  ImGui::EndChild();

  ImGui::SameLine();
  ImGui::BeginGroup();
  ImGui::PushItemWidth(-70);  // room for slider labels

  if (!error_.empty()) ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", error_.c_str());

  if (loaded_) {
    const int count = static_cast<int>(loaded_->textures.size());
    ImGui::Text("%s: %d texture(s)", selectedModel_.c_str(), count);
    if (count > 0) {
      if (ImGui::SliderInt("Texture", &textureIndex_, 0, count - 1)) uploadCurrentTexture();
      ImGui::SliderFloat("Zoom", &zoom_, 1.0f, 4.0f, "%.1f×");

      const formats::DecodedTexture& t = loaded_->textures[static_cast<size_t>(textureIndex_)];
      const formats::TextureDescriptor& d = t.descriptor;
      ImGui::Text("name: %s    source texture: %s    source palette: %s", d.name.c_str(),
                  d.textureName.c_str(), d.paletteName.c_str());
      ImGui::Text("%u × %u, %zu colors, %u bytes in the .3DT (%s)", d.width, d.height,
                  t.palette.size() / 3, d.dataSize, t.wasCompressed ? "LZSS" : "raw");

      // Palette: one swatch per color, 16 per row.
      const float cell = 10.0f;
      const size_t colors = t.palette.size() / 3;
      const ImVec2 origin = ImGui::GetCursorScreenPos();
      ImDrawList* dl = ImGui::GetWindowDrawList();
      for (size_t c = 0; c < colors; ++c) {
        const ImVec2 a(origin.x + static_cast<float>(c % 16) * cell,
                       origin.y + static_cast<float>(c / 16) * cell);
        dl->AddRectFilled(a, ImVec2(a.x + cell - 1, a.y + cell - 1),
                          IM_COL32(t.palette[c * 3], t.palette[c * 3 + 1], t.palette[c * 3 + 2], 255));
      }
      ImGui::Dummy(ImVec2(16 * cell, static_cast<float>((colors + 15) / 16) * cell + 4));

      if (texture_) {
        ImGui::BeginChild("image", ImVec2(0, 0), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::Image(ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(texture_))),
                     ImVec2(static_cast<float>(d.width) * zoom_, static_cast<float>(d.height) * zoom_));
        ImGui::EndChild();
      }
    }
  }
  ImGui::PopItemWidth();
  ImGui::EndGroup();
  ImGui::End();
}

}  // namespace omikron::debug
