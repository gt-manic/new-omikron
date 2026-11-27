#pragma once

// Deviation: screen-space ambient occlusion (`EngineSettings::ambientOcclusion`); the original has none.
// The world pass writes opaque view depth to a second target (`O3deRenderer::setLinearDepthOutput`). One pass rebuilds view
// positions (inverse `SetupCameraProjection`) and estimates how much of each pixel's normal hemisphere is buried; a second blurs
// it without crossing depth edges and multiplies the scene color, before the UI. Shaders: `src/shaders/ssao_*.frag`.

#include <SDL3/SDL.h>

#include <string>

namespace omikron::debug {

class SsaoRenderer {
 public:
  bool init(SDL_GPUDevice* gpu, SDL_GPUTextureFormat colorFormat, std::string* error);
  void shutdown();

  // Scene projection in vertex space (the window, `O3deRenderer::Frame`): screen = view / depth x scale + half size.
  struct View {
    float frameWidth = 0, frameHeight = 0;
    float scaleX = 0, scaleY = 0, halfWidth = 0, halfHeight = 0;
    float fadeStart = 0, fadeEnd = 0;  // occlusion fades out between these depths (fog would cover it)
  };

  // Computes occlusion (`width` x `height`) from `linearDepth` and multiplies it into `target` (the world color target, same size).
  // Call outside a pass, between opaque surfaces and the rest (`O3deRenderer::Phase`).
  // `samples`: MSAA sample count of `target`; `linearDepth` is always single-sample (resolved).
  void apply(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* linearDepth, SDL_GPUTexture* target, uint32_t width, uint32_t height, const View& view, int samples = 1);

 private:
  bool ensureOcclusion(uint32_t width, uint32_t height);
  SDL_GPUGraphicsPipeline* compositePipeline(int samples);

  SDL_GPUDevice* gpu_ = nullptr;
  SDL_GPUShader* vertexShader_ = nullptr;
  SDL_GPUShader* occlusionShader_ = nullptr;
  SDL_GPUShader* compositeShader_ = nullptr;
  SDL_GPUGraphicsPipeline* occlusionPipeline_ = nullptr;
  SDL_GPUGraphicsPipeline* compositePipelines_[4] = {};  // by target samples: 1, 2, 4, 8
  SDL_GPUTextureFormat colorFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
  SDL_GPUSampler* pointSampler_ = nullptr;
  SDL_GPUTexture* occlusion_ = nullptr;  // raw occlusion, target size
  uint32_t occlusionWidth_ = 0, occlusionHeight_ = 0;
};

}  // namespace omikron::debug
