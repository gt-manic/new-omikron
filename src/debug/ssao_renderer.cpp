#include "debug/ssao_renderer.h"

#include <cstring>

#include "debug/gpu_shaders.h"
#include "debug/o3de_renderer.h"

namespace omikron::debug {

namespace {

struct Uniforms {
  float frame[4];
  float projection[4];
  float fade[4];
};

// World units (inches, 39.37 per meter): a ~55 cm hemisphere, an intensity keeping full occlusion above 0, a self-occlusion bias.
constexpr float kRadius = 22.0f, kIntensity = 1.1f, kBias = 0.4f, kBiasPerDepth = 0.004f;

}  // namespace

bool SsaoRenderer::init(SDL_GPUDevice* gpu, SDL_GPUTextureFormat colorFormat, std::string* error) {
  gpu_ = gpu;
  vertexShader_ = createGpuShader(gpu_, "screen_vs", SDL_GPU_SHADERSTAGE_VERTEX, {});
  occlusionShader_ = createGpuShader(gpu_, "ssao_occlusion", SDL_GPU_SHADERSTAGE_FRAGMENT, {.samplers = 1, .uniformBuffers = 1});
  compositeShader_ = createGpuShader(gpu_, "ssao_composite", SDL_GPU_SHADERSTAGE_FRAGMENT, {.samplers = 2});
  if (!vertexShader_ || !occlusionShader_ || !compositeShader_) {
    if (error) *error = std::string("SSAO: shaders: ") + SDL_GetError();
    return false;
  }

  SDL_GPUColorTargetDescription target{};
  target.format = SDL_GPU_TEXTUREFORMAT_R8_UNORM;
  target.blend_state.color_write_mask = SDL_GPU_COLORCOMPONENT_R;
  SDL_GPUGraphicsPipelineCreateInfo info{};
  info.vertex_shader = vertexShader_;
  info.fragment_shader = occlusionShader_;
  info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
  info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
  info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
  info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
  info.target_info.color_target_descriptions = &target;
  info.target_info.num_color_targets = 1;
  occlusionPipeline_ = SDL_CreateGPUGraphicsPipeline(gpu_, &info);

  colorFormat_ = colorFormat;
  SDL_GPUSamplerCreateInfo si{};
  si.min_filter = si.mag_filter = SDL_GPU_FILTER_NEAREST;
  si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
  si.address_mode_u = si.address_mode_v = si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
  pointSampler_ = SDL_CreateGPUSampler(gpu_, &si);
  if (!occlusionPipeline_ || !compositePipeline(1) || !pointSampler_) {
    if (error) *error = std::string("SSAO: pipelines: ") + SDL_GetError();
    return false;
  }
  return true;
}

void SsaoRenderer::shutdown() {
  if (!gpu_) return;
  if (occlusion_) SDL_ReleaseGPUTexture(gpu_, occlusion_), occlusion_ = nullptr;
  if (occlusionPipeline_) SDL_ReleaseGPUGraphicsPipeline(gpu_, occlusionPipeline_), occlusionPipeline_ = nullptr;
  for (SDL_GPUGraphicsPipeline*& p : compositePipelines_)
    if (p) SDL_ReleaseGPUGraphicsPipeline(gpu_, p), p = nullptr;
  if (pointSampler_) SDL_ReleaseGPUSampler(gpu_, pointSampler_), pointSampler_ = nullptr;
  if (vertexShader_) SDL_ReleaseGPUShader(gpu_, vertexShader_), vertexShader_ = nullptr;
  if (occlusionShader_) SDL_ReleaseGPUShader(gpu_, occlusionShader_), occlusionShader_ = nullptr;
  if (compositeShader_) SDL_ReleaseGPUShader(gpu_, compositeShader_), compositeShader_ = nullptr;
}

// Blur-and-multiply pass for a `samples`-sample target: the fragment runs once per pixel and blends into each sample.
SDL_GPUGraphicsPipeline* SsaoRenderer::compositePipeline(int samples) {
  const int index = samples >= 8 ? 3 : samples >= 4 ? 2 : samples >= 2 ? 1 : 0;
  SDL_GPUGraphicsPipeline*& slot = compositePipelines_[index];
  if (slot) return slot;
  SDL_GPUColorTargetDescription target{};
  target.format = colorFormat_;
  SDL_GPUColorTargetBlendState& b = target.blend_state;
  b.color_write_mask = SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B;
  b.enable_blend = true;
  b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
  b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_COLOR;  // scene color x occlusion
  b.color_blend_op = SDL_GPU_BLENDOP_ADD;
  b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
  b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
  b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
  SDL_GPUGraphicsPipelineCreateInfo info{};
  info.vertex_shader = vertexShader_;
  info.fragment_shader = compositeShader_;
  info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
  info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
  info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
  info.multisample_state.sample_count = O3deRenderer::sampleCount(samples);
  info.target_info.color_target_descriptions = &target;
  info.target_info.num_color_targets = 1;
  slot = SDL_CreateGPUGraphicsPipeline(gpu_, &info);
  return slot;
}

bool SsaoRenderer::ensureOcclusion(uint32_t width, uint32_t height) {
  if (occlusion_ && occlusionWidth_ == width && occlusionHeight_ == height) return true;
  if (occlusion_) SDL_ReleaseGPUTexture(gpu_, occlusion_), occlusion_ = nullptr;
  SDL_GPUTextureCreateInfo info{};
  info.type = SDL_GPU_TEXTURETYPE_2D;
  info.format = SDL_GPU_TEXTUREFORMAT_R8_UNORM;
  info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
  info.width = width;
  info.height = height;
  info.layer_count_or_depth = 1;
  info.num_levels = 1;
  occlusion_ = SDL_CreateGPUTexture(gpu_, &info);
  occlusionWidth_ = occlusion_ ? width : 0;
  occlusionHeight_ = occlusion_ ? height : 0;
  return occlusion_ != nullptr;
}

void SsaoRenderer::apply(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* linearDepth, SDL_GPUTexture* target, uint32_t width, uint32_t height, const View& view, int samples) {
  SDL_GPUGraphicsPipeline* composite = compositePipeline(samples);
  if (!occlusionPipeline_ || !composite || !linearDepth || !target || width == 0 || height == 0 || !(view.scaleX > 0) || !(view.scaleY > 0)) return;
  // Occlusion is window-sized; `target` may be larger (supersampled) and the blur upscales.
  if (!ensureOcclusion(width, height)) return;
  Uniforms u{};
  u.frame[0] = view.frameWidth;
  u.frame[1] = view.frameHeight;
  u.frame[2] = kRadius;
  u.frame[3] = kIntensity;
  u.projection[0] = view.scaleX;
  u.projection[1] = view.scaleY;
  u.projection[2] = view.halfWidth;
  u.projection[3] = view.halfHeight;
  u.fade[0] = view.fadeStart;
  u.fade[1] = view.fadeEnd;
  u.fade[2] = kBias;
  u.fade[3] = kBiasPerDepth;

  SDL_GPUColorTargetInfo occlusionTarget{};
  occlusionTarget.texture = occlusion_;
  occlusionTarget.clear_color = {1, 1, 1, 1};
  occlusionTarget.load_op = SDL_GPU_LOADOP_CLEAR;
  occlusionTarget.store_op = SDL_GPU_STOREOP_STORE;
  SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &occlusionTarget, 1, nullptr);
  SDL_BindGPUGraphicsPipeline(pass, occlusionPipeline_);
  SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
  SDL_GPUTextureSamplerBinding depthBinding{linearDepth, pointSampler_};
  SDL_BindGPUFragmentSamplers(pass, 0, &depthBinding, 1);
  SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
  SDL_EndGPURenderPass(pass);

  SDL_GPUColorTargetInfo sceneTarget{};
  sceneTarget.texture = target;
  sceneTarget.load_op = SDL_GPU_LOADOP_LOAD;
  sceneTarget.store_op = SDL_GPU_STOREOP_STORE;
  pass = SDL_BeginGPURenderPass(cmd, &sceneTarget, 1, nullptr);
  SDL_BindGPUGraphicsPipeline(pass, composite);
  SDL_GPUTextureSamplerBinding bindings[2] = {{occlusion_, pointSampler_}, {linearDepth, pointSampler_}};
  SDL_BindGPUFragmentSamplers(pass, 0, bindings, 2);
  SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
  SDL_EndGPURenderPass(pass);
}

}  // namespace omikron::debug
