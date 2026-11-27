#include "debug/film_grain_renderer.h"

#include <algorithm>
#include <cstring>
#include <iterator>

#include "debug/gpu_shaders.h"

namespace omikron::debug {

namespace {

struct Uniforms {
  float strength;
  float cell;
  uint32_t seed;
  uint32_t pad;
};

// Peak deviation (out of 1) for Low, Medium and High, and the image height at which a grain is one pixel.
constexpr float kStrengths[] = {0.015f, 0.03f, 0.05f};
constexpr float kPixelGrainHeight = 720.0f;

}  // namespace

bool FilmGrainRenderer::init(SDL_GPUDevice* gpu, SDL_GPUTextureFormat colorFormat, std::string* error) {
  gpu_ = gpu;
  vertexShader_ = createGpuShader(gpu_, "screen_vs", SDL_GPU_SHADERSTAGE_VERTEX, {});
  grainShader_ = createGpuShader(gpu_, "film_grain", SDL_GPU_SHADERSTAGE_FRAGMENT, {.samplers = 1, .uniformBuffers = 1});
  if (!vertexShader_ || !grainShader_) {
    if (error) *error = std::string("Film grain: shaders: ") + SDL_GetError();
    return false;
  }

  SDL_GPUColorTargetDescription target{};
  target.format = colorFormat;
  SDL_GPUGraphicsPipelineCreateInfo info{};
  info.vertex_shader = vertexShader_;
  info.fragment_shader = grainShader_;
  info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
  info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
  info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
  info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
  info.target_info.color_target_descriptions = &target;
  info.target_info.num_color_targets = 1;
  pipeline_ = SDL_CreateGPUGraphicsPipeline(gpu_, &info);

  SDL_GPUSamplerCreateInfo si{};
  si.min_filter = si.mag_filter = SDL_GPU_FILTER_NEAREST;
  si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
  si.address_mode_u = si.address_mode_v = si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
  pointSampler_ = SDL_CreateGPUSampler(gpu_, &si);
  if (!pipeline_ || !pointSampler_) {
    if (error) *error = std::string("Film grain: pipeline: ") + SDL_GetError();
    return false;
  }
  return true;
}

void FilmGrainRenderer::shutdown() {
  if (!gpu_) return;
  if (pipeline_) SDL_ReleaseGPUGraphicsPipeline(gpu_, pipeline_), pipeline_ = nullptr;
  if (pointSampler_) SDL_ReleaseGPUSampler(gpu_, pointSampler_), pointSampler_ = nullptr;
  if (vertexShader_) SDL_ReleaseGPUShader(gpu_, vertexShader_), vertexShader_ = nullptr;
  if (grainShader_) SDL_ReleaseGPUShader(gpu_, grainShader_), grainShader_ = nullptr;
}

void FilmGrainRenderer::apply(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* source, SDL_GPUTexture* target, uint32_t width, uint32_t height, int level, uint32_t seed) {
  if (!pipeline_ || !source || !target || width == 0 || height == 0 || level < 1 || level > static_cast<int>(std::size(kStrengths))) return;
  Uniforms u{};
  u.strength = kStrengths[level - 1];
  u.cell = std::max(1.0f, static_cast<float>(height) / kPixelGrainHeight);
  u.seed = seed;

  SDL_GPUColorTargetInfo sceneTarget{};
  sceneTarget.texture = target;
  sceneTarget.load_op = SDL_GPU_LOADOP_DONT_CARE;  // every pixel is rewritten
  sceneTarget.store_op = SDL_GPU_STOREOP_STORE;
  SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &sceneTarget, 1, nullptr);
  SDL_BindGPUGraphicsPipeline(pass, pipeline_);
  SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
  SDL_GPUTextureSamplerBinding binding{source, pointSampler_};
  SDL_BindGPUFragmentSamplers(pass, 0, &binding, 1);
  SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
  SDL_EndGPURenderPass(pass);
}

}  // namespace omikron::debug
