#pragma once

// GPU drawing of the original CPU pipeline's batches (`render/draw_list.h`): vertices already projected (screen + 1/z) that the
// GPU only rasterizes, as Direct3D 6 does in the original. One draw per bucket with its states (`render/bucket_state.h`).
// Fog is computed per fragment, linear in view depth ("W fog"). Shaders: `src/shaders/o3de.{vert,frag}`.

#include <SDL3/SDL.h>

#include <string>
#include <vector>

#include "render/draw_list.h"

namespace omikron::debug {

class O3deRenderer {
 public:
  // The original Z-buffer: 1 / W (`sz = rhw`) compared with `GREATER`. The game asks for 16 bits (`CreateZBufferSurface`) but
  // runs with finer depth on modern Windows: at 16 bits, smoke puffs and signs a few units from a wall collapse onto its depth.
  // 32-bit float, but each pixel rounds its depth to a 24-bit Z step (`zBuffer24` in the shader) so coplanar surfaces still tie
  // and the first draw wins (sliding door leaves stay behind their wall); raw floats would z-fight in a checkerboard.
  static constexpr SDL_GPUTextureFormat kOriginalDepthFormat = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
  // Second world-pass target with ambient occlusion on (`setLinearDepthOutput`): view depth of opaque surfaces, 0 where empty.
  static constexpr SDL_GPUTextureFormat kLinearDepthFormat = SDL_GPU_TEXTUREFORMAT_R32_FLOAT;

  // `depthFormat`: the depth target of the passes drawn into. The game uses `kOriginalDepthFormat`; the scene viewer keeps
  // `D32_FLOAT`, shared with its own pipeline.
  bool init(SDL_GPUDevice* gpu, SDL_GPUTextureFormat colorFormat, SDL_GPUTextureFormat depthFormat, std::string* error);
  void shutdown();

  struct Frame {
    float width = 1280, height = 720;   // render window in pixels
    float nearClip = 2.0f;              // scene+0x144
    float farClip = 7874.0157f;         // scene+0x154
    float fogStart = 1968.5f;           // scene+0x148
    float fogEnd = 7874.0157f;          // scene+0x154
    float fogColor[3] = {0.5f, 0.5f, 0.6f};
    // Render backend 1 (opcode 0x96, `render/grayscale.h`): the fragment reduces texels (`Create3DTextureSurfaceBackend1`) and
    // enhanced lighting to luminance; vertex and fog colors already are (`DrawListSettings::grayscale`).
    bool grayscale = false;
  };

  // Converts batches to clip-space vertices (w = view depth, for perspective-correct UV and fog) and uploads them. Call before
  // the render pass.
  void upload(const std::vector<render::DrawBatch>& batches, const Frame& frame);
  // `textures[page]` is the texture of material `page` (bucket & 0x3F); `environmentTexture` is the second texture of 0x40
  // buckets (sky, `game/sky`), without it they draw with stage 0 only. `phase`: everything in bucket order (the original), or,
  // for ambient occlusion, opaque depth-writing draws first and the rest in a second pass so occlusion does not darken them.
  enum class Phase { All, Opaque, Rest };
  void draw(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, const std::vector<SDL_GPUTexture*>& textures, SDL_GPUTexture* environmentTexture = nullptr, Phase phase = Phase::All);

  size_t vertexCount() const { return vertexCount_; }
  // `EngineSettings::textureFilter`: false is bilinear like the original, true is nearest.
  void setNearestFiltering(bool nearest) { nearest_ = nearest; }
  // The pass has a second target (`kLinearDepthFormat`) receiving view depth (`EngineSettings::ambientOcclusion`).
  void setLinearDepthOutput(bool on) { linearDepth_ = on; }
  // Sample count of the pass targets (`EngineSettings::msaa`): 1, 2, 4 or 8. Pipelines are created per count on demand.
  void setSampleCount(int samples) { sampleIndex_ = samples >= 8 ? 3 : samples >= 4 ? 2 : samples >= 2 ? 1 : 0; }
  static SDL_GPUSampleCount sampleCount(int samples) {
    return samples >= 8 ? SDL_GPU_SAMPLECOUNT_8 : samples >= 4 ? SDL_GPU_SAMPLECOUNT_4 : samples >= 2 ? SDL_GPU_SAMPLECOUNT_2 : SDL_GPU_SAMPLECOUNT_1;
  }

 private:
  SDL_GPUGraphicsPipeline* pipeline(int blend, bool depthWrite);

  SDL_GPUDevice* gpu_ = nullptr;
  SDL_GPUTextureFormat colorFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
  SDL_GPUTextureFormat depthFormat_ = kOriginalDepthFormat;
  SDL_GPUShader* vertexShader_ = nullptr;
  SDL_GPUShader* fragmentShader_ = nullptr;
  SDL_GPUShader* depthFragmentShader_ = nullptr;  // with linear depth as second target
  SDL_GPUShader* msFragmentShader_ = nullptr;       // multisampled variants (color key tested per sample)
  SDL_GPUShader* msDepthFragmentShader_ = nullptr;
  SDL_GPUGraphicsPipeline* pipelines_[4][4][2][2] = {};  // [samples: 1, 2, 4, 8][blend mode][depth write][linear depth]
  SDL_GPUBuffer* vertexBuffer_ = nullptr;
  SDL_GPUBuffer* lightBuffer_ = nullptr;  // enhanced lighting lights (`render::DrawBatch::lights`)
  SDL_GPUSampler* sampler_ = nullptr;  // bilinear, no mipmaps, wrap (original mode 0: `TEXTUREMAG` = `TEXTUREMIN` = 2)
  SDL_GPUSampler* nearestSampler_ = nullptr;
  bool nearest_ = false;
  bool linearDepth_ = false;
  int sampleIndex_ = 0;
  size_t vertexCount_ = 0;

  struct Range {
    uint32_t bucket, first, count;
  };
  std::vector<Range> ranges_;
  Frame frame_;
};

}  // namespace omikron::debug
