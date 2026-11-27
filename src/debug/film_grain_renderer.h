#pragma once

// Film grain (`EngineSettings::filmGrain`). Deviation: the original has none.
// A full-screen pass adds per-frame monochrome noise to the world image (downsampled copy), stronger in midtones, before the UI.
// The noise is an integer hash in the shader, not `rand()`, so the game's random sequence is untouched.

#include <SDL3/SDL.h>

#include <cstdint>
#include <string>

namespace omikron::debug {

class FilmGrainRenderer {
 public:
  bool init(SDL_GPUDevice* gpu, SDL_GPUTextureFormat colorFormat, std::string* error);
  void shutdown();

  // Draws `source` with grain into `target` (same size, fully rewritten). `level` 1 to 3, other values draw nothing.
  // Call outside a render pass.
  void apply(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* source, SDL_GPUTexture* target, uint32_t width, uint32_t height, int level, uint32_t seed);

 private:
  SDL_GPUDevice* gpu_ = nullptr;
  SDL_GPUShader* vertexShader_ = nullptr;
  SDL_GPUShader* grainShader_ = nullptr;
  SDL_GPUGraphicsPipeline* pipeline_ = nullptr;
  SDL_GPUSampler* pointSampler_ = nullptr;
};

}  // namespace omikron::debug
