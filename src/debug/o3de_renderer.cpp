#include "debug/o3de_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

#include "debug/gpu_shaders.h"
#include "debug/gpu_upload.h"
#include "render/bucket_state.h"

namespace omikron::debug {

namespace {

struct GpuVertex {
  float position[4];
  float uv[2];
  float color[4];
  float depth;
  float uv2[2];
  float viewPos[3];
  float normal[3];
  float ambient[4];
  float light[2];  // first light in the light buffer, light count (0: vertex color)
};

struct GpuLight {
  float position[4];
  float direction[4];
  float color[4];
  float radii[4];
};

struct FragmentUniforms {
  float fog[4];
  float fogColor[4];
  float flags[4];
};

}  // namespace

bool O3deRenderer::init(SDL_GPUDevice* gpu, SDL_GPUTextureFormat colorFormat, SDL_GPUTextureFormat depthFormat, std::string* error) {
  gpu_ = gpu;
  colorFormat_ = colorFormat;
  depthFormat_ = depthFormat;
  // Storage buffer: enhanced lighting lights.
  vertexShader_ = createGpuShader(gpu_, "o3de_vs", SDL_GPU_SHADERSTAGE_VERTEX, {});
  const ShaderResources fragment{.samplers = 2, .storageBuffers = 1, .uniformBuffers = 1};
  fragmentShader_ = createGpuShader(gpu_, "o3de_main", SDL_GPU_SHADERSTAGE_FRAGMENT, fragment);
  depthFragmentShader_ = createGpuShader(gpu_, "o3de_depth", SDL_GPU_SHADERSTAGE_FRAGMENT, fragment);
  msFragmentShader_ = createGpuShader(gpu_, "o3de_main_ms", SDL_GPU_SHADERSTAGE_FRAGMENT, fragment);
  msDepthFragmentShader_ = createGpuShader(gpu_, "o3de_depth_ms", SDL_GPU_SHADERSTAGE_FRAGMENT, fragment);
  if (!vertexShader_ || !fragmentShader_ || !depthFragmentShader_ || !msFragmentShader_ || !msDepthFragmentShader_) {
    if (error) *error = std::string("O3DE renderer: shaders: ") + SDL_GetError();
    return false;
  }
  SDL_GPUSamplerCreateInfo si{};
  si.min_filter = SDL_GPU_FILTER_LINEAR;
  si.mag_filter = SDL_GPU_FILTER_LINEAR;
  si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
  si.address_mode_u = si.address_mode_v = si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
  sampler_ = SDL_CreateGPUSampler(gpu_, &si);
  si.min_filter = si.mag_filter = SDL_GPU_FILTER_NEAREST;
  nearestSampler_ = SDL_CreateGPUSampler(gpu_, &si);
  return sampler_ != nullptr && nearestSampler_ != nullptr;
}

void O3deRenderer::shutdown() {
  if (!gpu_) return;
  for (auto& samples : pipelines_)
    for (auto& row : samples)
      for (auto& pair : row)
        for (SDL_GPUGraphicsPipeline*& p : pair)
          if (p) SDL_ReleaseGPUGraphicsPipeline(gpu_, p), p = nullptr;
  if (vertexBuffer_) SDL_ReleaseGPUBuffer(gpu_, vertexBuffer_), vertexBuffer_ = nullptr;
  if (lightBuffer_) SDL_ReleaseGPUBuffer(gpu_, lightBuffer_), lightBuffer_ = nullptr;
  if (sampler_) SDL_ReleaseGPUSampler(gpu_, sampler_), sampler_ = nullptr;
  if (nearestSampler_) SDL_ReleaseGPUSampler(gpu_, nearestSampler_), nearestSampler_ = nullptr;
  if (vertexShader_) SDL_ReleaseGPUShader(gpu_, vertexShader_), vertexShader_ = nullptr;
  if (fragmentShader_) SDL_ReleaseGPUShader(gpu_, fragmentShader_), fragmentShader_ = nullptr;
  if (depthFragmentShader_) SDL_ReleaseGPUShader(gpu_, depthFragmentShader_), depthFragmentShader_ = nullptr;
  if (msFragmentShader_) SDL_ReleaseGPUShader(gpu_, msFragmentShader_), msFragmentShader_ = nullptr;
  if (msDepthFragmentShader_) SDL_ReleaseGPUShader(gpu_, msDepthFragmentShader_), msDepthFragmentShader_ = nullptr;
}

SDL_GPUGraphicsPipeline* O3deRenderer::pipeline(int blend, bool depthWrite) {
  SDL_GPUGraphicsPipeline*& slot = pipelines_[sampleIndex_][blend][depthWrite ? 1 : 0][linearDepth_ ? 1 : 0];
  if (slot) return slot;
  SDL_GPUVertexBufferDescription desc{};
  desc.slot = 0;
  desc.pitch = sizeof(GpuVertex);
  desc.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
  SDL_GPUVertexAttribute attrs[9]{};
  attrs[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(GpuVertex, position)};
  attrs[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(GpuVertex, uv)};
  attrs[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(GpuVertex, color)};
  attrs[3] = {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, offsetof(GpuVertex, depth)};
  attrs[4] = {4, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(GpuVertex, uv2)};
  attrs[5] = {5, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(GpuVertex, viewPos)};
  attrs[6] = {6, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(GpuVertex, normal)};
  attrs[7] = {7, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(GpuVertex, ambient)};
  attrs[8] = {8, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(GpuVertex, light)};

  SDL_GPUColorTargetDescription targets[2]{};
  SDL_GPUColorTargetDescription& target = targets[0];
  target.format = colorFormat_;
  // Linear depth (ambient occlusion) is written only by opaque depth-writing surfaces.
  targets[1].format = kLinearDepthFormat;
  targets[1].blend_state.color_write_mask = static_cast<render::BlendMode>(blend) == render::BlendMode::Opaque && depthWrite ? SDL_GPU_COLORCOMPONENT_R : 0;
  SDL_GPUColorTargetBlendState& b = target.blend_state;
  b.color_write_mask = SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B | SDL_GPU_COLORCOMPONENT_A;
  switch (static_cast<render::BlendMode>(blend)) {
    case render::BlendMode::Opaque:
      break;
    case render::BlendMode::Alpha:
      b.enable_blend = true;
      b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
      b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
      break;
    case render::BlendMode::Additive:
      b.enable_blend = true;
      b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
      b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
      break;
    case render::BlendMode::Subtractive:
      b.enable_blend = true;
      b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
      b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
      break;
  }
  b.color_blend_op = SDL_GPU_BLENDOP_ADD;
  b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
  b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
  b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;

  SDL_GPUGraphicsPipelineCreateInfo info{};
  info.vertex_shader = vertexShader_;
  if (sampleIndex_ > 0) info.fragment_shader = linearDepth_ ? msDepthFragmentShader_ : msFragmentShader_;
  else info.fragment_shader = linearDepth_ ? depthFragmentShader_ : fragmentShader_;
  info.vertex_input_state.vertex_buffer_descriptions = &desc;
  info.vertex_input_state.num_vertex_buffers = 1;
  info.vertex_input_state.vertex_attributes = attrs;
  info.vertex_input_state.num_vertex_attributes = 9;
  info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
  info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
  info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;  // back faces already culled on the CPU (CULLMODE = NONE in the original)
  info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
  info.multisample_state.sample_count = sampleCount(1 << sampleIndex_);
  info.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_GREATER;  // `ZFUNC = GREATER` on 1 / W: first draw wins ties
  info.depth_stencil_state.enable_depth_test = true;
  info.depth_stencil_state.enable_depth_write = depthWrite;
  info.target_info.color_target_descriptions = targets;
  info.target_info.num_color_targets = linearDepth_ ? 2 : 1;
  info.target_info.depth_stencil_format = depthFormat_;
  info.target_info.has_depth_stencil_target = true;
  slot = SDL_CreateGPUGraphicsPipeline(gpu_, &info);
  return slot;
}

void O3deRenderer::upload(const std::vector<render::DrawBatch>& batches, const Frame& frame) {
  frame_ = frame;
  ranges_.clear();
  std::vector<GpuVertex> vertices;
  std::vector<GpuLight> lights;
  // Depth is the original's `sz = rhw = 1 / view depth` (`DrawVertex::z`), independent of scene settings: neighbour and current
  // areas share the Z-buffer, and an object in both (transition door leaves) must get the same depth in each. Clip Z = 1 and
  // W = depth give 1 / W, screen-linear like Direct3D `sz`; needs W >= 1 (near plane is 2); nothing is clipped far away.
  for (const render::DrawBatch& batch : batches) {
    Range r{batch.bucket, static_cast<uint32_t>(vertices.size()), static_cast<uint32_t>(batch.vertices.size())};
    const uint32_t lightBase = static_cast<uint32_t>(lights.size());
    for (const render::ViewLight& l : batch.lights) {
      GpuLight g{};
      std::copy(l.position, l.position + 3, g.position);
      g.position[3] = l.outerRadiusSquared;
      std::copy(l.direction, l.direction + 3, g.direction);
      g.direction[3] = l.innerRadiusSquared;
      g.color[0] = static_cast<float>(l.colorRed) / 255.0f;
      g.color[1] = static_cast<float>(l.colorGreen) / 255.0f;
      g.color[2] = static_cast<float>(l.colorBlue) / 255.0f;
      g.color[3] = l.intensity;
      g.radii[0] = l.outerRadius;
      g.radii[1] = l.innerRadius;
      lights.push_back(g);
    }
    for (const render::DrawVertex& v : batch.vertices) {
      GpuVertex g{};
      const double w = v.viewZ;
      const double ndcX = static_cast<double>(v.x) / frame.width * 2.0 - 1.0;
      const double ndcY = 1.0 - static_cast<double>(v.y) / frame.height * 2.0;
      g.position[0] = static_cast<float>(ndcX * w);
      g.position[1] = static_cast<float>(ndcY * w);
      g.position[2] = 1.0f;
      g.position[3] = static_cast<float>(w);
      g.uv[0] = v.u;
      g.uv[1] = v.v;
      g.uv2[0] = v.u2;
      g.uv2[1] = v.v2;
      g.color[0] = static_cast<float>((v.diffuse >> 16) & 0xff) / 255.0f;
      g.color[1] = static_cast<float>((v.diffuse >> 8) & 0xff) / 255.0f;
      g.color[2] = static_cast<float>(v.diffuse & 0xff) / 255.0f;
      g.color[3] = static_cast<float>(v.diffuse >> 24) / 255.0f;
      g.depth = v.viewZ;
      if (v.lightCount > 0) {  // enhanced lighting
        g.viewPos[0] = v.viewX;
        g.viewPos[1] = v.viewY;
        g.viewPos[2] = v.viewZ;
        std::copy(v.normal, v.normal + 3, g.normal);
        g.ambient[0] = static_cast<float>((v.ambient >> 16) & 0xff) / 255.0f;
        g.ambient[1] = static_cast<float>((v.ambient >> 8) & 0xff) / 255.0f;
        g.ambient[2] = static_cast<float>(v.ambient & 0xff) / 255.0f;
        g.light[0] = static_cast<float>(lightBase + v.lightFirst);
        g.light[1] = static_cast<float>(v.lightCount);
      }
      vertices.push_back(g);
    }
    ranges_.push_back(r);
  }
  vertexCount_ = vertices.size();
  if (vertexBuffer_) SDL_ReleaseGPUBuffer(gpu_, vertexBuffer_), vertexBuffer_ = nullptr;
  if (!vertices.empty()) vertexBuffer_ = uploadBuffer(gpu_, SDL_GPU_BUFFERUSAGE_VERTEX, vertices.data(), vertices.size() * sizeof(GpuVertex));
  // The fragment shader always declares the light buffer: upload one null light if there are none.
  if (lights.empty()) lights.push_back(GpuLight{});
  if (lightBuffer_) SDL_ReleaseGPUBuffer(gpu_, lightBuffer_), lightBuffer_ = nullptr;
  lightBuffer_ = uploadBuffer(gpu_, SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, lights.data(), lights.size() * sizeof(GpuLight));
}

void O3deRenderer::draw(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, const std::vector<SDL_GPUTexture*>& textures, SDL_GPUTexture* environmentTexture, Phase phase) {
  if (!vertexBuffer_) return;
  SDL_GPUBufferBinding binding{};
  binding.buffer = vertexBuffer_;
  SDL_BindGPUVertexBuffers(pass, 0, &binding, 1);
  if (lightBuffer_) SDL_BindGPUFragmentStorageBuffers(pass, 0, &lightBuffer_, 1);
  for (const Range& r : ranges_) {
    const size_t page = r.bucket & 0x3F;
    if (page >= textures.size() || !textures[page]) continue;
    const render::BucketState state = render::bucketState(r.bucket);
    const bool opaque = state.blend == render::BlendMode::Opaque && state.depthWrite;
    if ((phase == Phase::Opaque && !opaque) || (phase == Phase::Rest && opaque)) continue;
    SDL_GPUGraphicsPipeline* p = pipeline(static_cast<int>(state.blend), state.depthWrite);
    if (!p) continue;
    SDL_BindGPUGraphicsPipeline(pass, p);
    FragmentUniforms u{};
    u.fog[0] = frame_.fogStart * state.fogScale;
    u.fog[1] = frame_.fogEnd * state.fogScale;
    u.fog[2] = state.fog ? 1.0f : 0.0f;
    u.fog[3] = static_cast<float>(1 << sampleIndex_);
    std::memcpy(u.fogColor, frame_.fogColor, sizeof(float) * 3);
    // Additive and subtractive keep the filtered color as is: black color-key texels have no effect there.
    u.fogColor[3] = state.blend == render::BlendMode::Opaque || state.blend == render::BlendMode::Alpha ? 1.0f : 0.0f;
    u.flags[0] = state.alphaTest ? 1.0f : 0.0f;
    u.flags[1] = state.textureAlpha ? 1.0f : 0.0f;
    const bool dual = state.secondTexture && environmentTexture;
    u.flags[2] = dual ? 1.0f : 0.0f;
    u.flags[3] = frame_.grayscale ? 1.0f : 0.0f;
    SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
    SDL_GPUTextureSamplerBinding sb[2]{};
    SDL_GPUSampler* sampler = nearest_ ? nearestSampler_ : sampler_;
    sb[0].texture = textures[page];
    sb[0].sampler = sampler;
    sb[1].texture = dual ? environmentTexture : textures[page];  // no second texture: stage 1 disabled, not sampled
    sb[1].sampler = sampler;
    SDL_BindGPUFragmentSamplers(pass, 0, sb, 2);
    SDL_DrawGPUPrimitives(pass, r.count, 1, r.first, 0);
  }
}

}  // namespace omikron::debug
