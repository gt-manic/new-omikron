#pragma once

// ImGui debug window showing the `.3DT` textures of a `.3DO` model, with their palette.

#include <SDL3/SDL.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/three_dt.h"

namespace omikron::debug {

class TextureViewer {
 public:
  // Empty `gameDir`: the viewer only explains how to point at the game installation.
  void init(SDL_GPUDevice* gpu, const std::filesystem::path& gameDir);
  void shutdown();

  // Command-line selection: model like `DECORS/ACSA3.3DO` (case-insensitive), then texture index.
  void select(const std::string& model, int textureIndex = 0);

  // Between ImGui::NewFrame() and ImGui::Render().
  void draw();

 private:
  void loadModel(const std::string& model);
  void uploadCurrentTexture();
  void releaseTexture();

  SDL_GPUDevice* gpu_ = nullptr;
  std::optional<GameFiles> files_;
  std::vector<std::string> models_;  // "DECORS/ABar06.3DO", sorted

  std::string selectedModel_;
  std::optional<formats::ThreeDt> loaded_;
  std::string error_;

  int textureIndex_ = 0;
  float zoom_ = 2.0f;
  char filter_[64] = "";
  SDL_GPUTexture* texture_ = nullptr;
};

}  // namespace omikron::debug
