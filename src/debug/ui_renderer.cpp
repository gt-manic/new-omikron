#include "debug/ui_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <variant>

#include "debug/gpu_shaders.h"
#include "debug/gpu_upload.h"
#include "render/screen_fade_noise.h"
#include "render/screen_noise.h"

namespace omikron::debug {

namespace {

struct GpuVertex {
  float position[2];
  float uv[2];
  float color[4];
};

GpuVertex vertex(float x, float y, uint32_t argb, float u = 0, float v = 0) {
  GpuVertex g{};
  g.position[0] = x;
  g.position[1] = y;
  g.uv[0] = u;
  g.uv[1] = v;
  g.color[0] = static_cast<float>((argb >> 16) & 0xFF) / 255.0f;
  g.color[1] = static_cast<float>((argb >> 8) & 0xFF) / 255.0f;
  g.color[2] = static_cast<float>(argb & 0xFF) / 255.0f;
  g.color[3] = static_cast<float>(argb >> 24) / 255.0f;
  return g;
}

int blendOf(uint32_t flags) {
  if (flags & render::kUi2dAdditive) return 1;
  if (flags & render::kUi2dSubtractive) return 2;
  if (flags & render::kUi2dAlpha) return 3;
  return 0;
}

}  // namespace

bool UiRenderer::init(SDL_GPUDevice* gpu, SDL_GPUTextureFormat colorFormat, std::string* error) {
  gpu_ = gpu;
  colorFormat_ = colorFormat;
  vertexShader_ = createGpuShader(gpu_, "ui_vs", SDL_GPU_SHADERSTAGE_VERTEX, {.uniformBuffers = 1});
  colorShader_ = createGpuShader(gpu_, "ui_color", SDL_GPU_SHADERSTAGE_FRAGMENT, {});
  textureShader_ = createGpuShader(gpu_, "ui_texture", SDL_GPU_SHADERSTAGE_FRAGMENT, {.samplers = 1});
  noiseShader_ = createGpuShader(gpu_, "ui_noise", SDL_GPU_SHADERSTAGE_FRAGMENT, {.samplers = 1});
  shiftShader_ = createGpuShader(gpu_, "ui_shift", SDL_GPU_SHADERSTAGE_FRAGMENT, {.samplers = 1, .uniformBuffers = 1});
  if (!vertexShader_ || !colorShader_ || !textureShader_ || !noiseShader_ || !shiftShader_) {
    if (error) *error = std::string("UI renderer: shaders: ") + SDL_GetError();
    return false;
  }
  SDL_GPUSamplerCreateInfo si{};
  si.min_filter = SDL_GPU_FILTER_NEAREST;  // `Blt` stretches nearest-neighbour
  si.mag_filter = SDL_GPU_FILTER_NEAREST;
  si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
  si.address_mode_u = si.address_mode_v = si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
  sampler_ = SDL_CreateGPUSampler(gpu_, &si);
  return sampler_ != nullptr;
}

void UiRenderer::shutdown() {
  if (!gpu_) return;
  for (auto& row : pipelines_)
    for (SDL_GPUGraphicsPipeline*& p : row)
      if (p) SDL_ReleaseGPUGraphicsPipeline(gpu_, p), p = nullptr;
  if (vertexBuffer_) SDL_ReleaseGPUBuffer(gpu_, vertexBuffer_), vertexBuffer_ = nullptr;
  if (textTexture_) SDL_ReleaseGPUTexture(gpu_, textTexture_), textTexture_ = nullptr;
  if (cloudTexture_) SDL_ReleaseGPUTexture(gpu_, cloudTexture_), cloudTexture_ = nullptr;
  for (auto& [id, t] : images_)
    if (t) SDL_ReleaseGPUTexture(gpu_, t);
  images_.clear();
  if (sampler_) SDL_ReleaseGPUSampler(gpu_, sampler_), sampler_ = nullptr;
  if (vertexShader_) SDL_ReleaseGPUShader(gpu_, vertexShader_), vertexShader_ = nullptr;
  if (colorShader_) SDL_ReleaseGPUShader(gpu_, colorShader_), colorShader_ = nullptr;
  if (textureShader_) SDL_ReleaseGPUShader(gpu_, textureShader_), textureShader_ = nullptr;
  if (noiseShader_) SDL_ReleaseGPUShader(gpu_, noiseShader_), noiseShader_ = nullptr;
  if (shiftShader_) SDL_ReleaseGPUShader(gpu_, shiftShader_), shiftShader_ = nullptr;
}

SDL_GPUGraphicsPipeline* UiRenderer::pipeline(int blend, bool textured) {
  SDL_GPUGraphicsPipeline*& slot = pipelines_[blend][textured ? 1 : 0];
  if (slot) return slot;
  SDL_GPUVertexBufferDescription desc{};
  desc.pitch = sizeof(GpuVertex);
  desc.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
  SDL_GPUVertexAttribute attrs[3]{};
  attrs[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(GpuVertex, position)};
  attrs[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(GpuVertex, uv)};
  attrs[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(GpuVertex, color)};

  SDL_GPUColorTargetDescription target{};
  target.format = colorFormat_;
  SDL_GPUColorTargetBlendState& b = target.blend_state;
  b.color_write_mask = SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B | SDL_GPU_COLORCOMPONENT_A;
  switch (blend) {
    case 1:  // additive: ONE, ONE
      b.enable_blend = true;
      b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
      b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
      break;
    case 2:  // subtractive: ZERO, INVSRCCOLOR
      b.enable_blend = true;
      b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
      b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
      break;
    case 3:  // 2D alpha: INVSRCALPHA, SRCALPHA (vertex alpha is the kept background share)
      b.enable_blend = true;
      b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
      b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
      break;
    default:
      break;
  }
  b.color_blend_op = SDL_GPU_BLENDOP_ADD;
  b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
  b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
  b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;

  SDL_GPUGraphicsPipelineCreateInfo info{};
  info.vertex_shader = vertexShader_;
  info.fragment_shader = blend == 5 ? shiftShader_ : blend == 4 ? noiseShader_ : (textured ? textureShader_ : colorShader_);
  info.vertex_input_state.vertex_buffer_descriptions = &desc;
  info.vertex_input_state.num_vertex_buffers = 1;
  info.vertex_input_state.vertex_attributes = attrs;
  info.vertex_input_state.num_vertex_attributes = 3;
  info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
  info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
  info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
  info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
  info.target_info.color_target_descriptions = &target;
  info.target_info.num_color_targets = 1;
  info.target_info.has_depth_stencil_target = false;
  slot = SDL_CreateGPUGraphicsPipeline(gpu_, &info);
  return slot;
}

SDL_GPUTexture* UiRenderer::imageTexture(int image, const Sources& sources) {
  const auto found = images_.find(image);
  if (found != images_.end()) return found->second;
  SDL_GPUTexture* texture = nullptr;
  if (sources.images) {
    if (const std::shared_ptr<const formats::Bitmap> bmp = sources.images(image)) {
      std::vector<uint8_t> rgba(bmp->pixels.size() * 4);
      std::memcpy(rgba.data(), bmp->pixels.data(), rgba.size());  // 0xAABBGGRR little-endian = R, G, B, A
      texture = uploadRgbaTexture(gpu_, bmp->width, bmp->height, rgba);
    }
  }
  images_[image] = texture;
  return texture;
}

void UiRenderer::upload(const render::Ui2dList& list, int width, int height, const Sources& sources) {
  logicalWidth_ = std::max(1, width);
  logicalHeight_ = std::max(1, height);
  ranges_.clear();
  segments_.clear();
  size_t segmentStart = 0;  // first range of the current segment: ranges never merge across a scene layer
  std::vector<GpuVertex> vertices;
  const auto addRange = [&](int blend, SDL_GPUTexture* texture, size_t first) {
    const uint32_t count = static_cast<uint32_t>(vertices.size() - first);
    if (count == 0) return;
    if (ranges_.size() > segmentStart && ranges_.back().blend == blend && ranges_.back().texture == texture && ranges_.back().first + ranges_.back().count == first) {
      ranges_.back().count += count;
      return;
    }
    ranges_.push_back({blend, texture, static_cast<uint32_t>(first), count});
  };

  if (sources.text && sources.text->width > 0 && sources.text->height > 0) {
    const game::TextSurface& t = *sources.text;
    if (!textTexture_ || textWidth_ != t.width || textHeight_ != t.height || textPixels_ != t.pixels) {
      if (textTexture_) SDL_ReleaseGPUTexture(gpu_, textTexture_), textTexture_ = nullptr;
      std::vector<uint8_t> rgba(t.pixels.size() * 4);
      std::memcpy(rgba.data(), t.pixels.data(), rgba.size());
      textTexture_ = uploadRgbaTexture(gpu_, t.width, t.height, rgba);
      textWidth_ = t.width;
      textHeight_ = t.height;
      textPixels_ = t.pixels;
    }
  }

  const auto rectQuad = [&](const render::Ui2dRect& src, const render::Ui2dRect& dst, int texW, int texH) {
    const float u0 = static_cast<float>(src.left) / static_cast<float>(texW), u1 = static_cast<float>(src.right) / static_cast<float>(texW);
    const float v0 = static_cast<float>(src.top) / static_cast<float>(texH), v1 = static_cast<float>(src.bottom) / static_cast<float>(texH);
    const float x0 = static_cast<float>(dst.left), x1 = static_cast<float>(dst.right), y0 = static_cast<float>(dst.top), y1 = static_cast<float>(dst.bottom);
    vertices.push_back(vertex(x0, y0, 0xFFFFFFFF, u0, v0));
    vertices.push_back(vertex(x1, y0, 0xFFFFFFFF, u1, v0));
    vertices.push_back(vertex(x1, y1, 0xFFFFFFFF, u1, v1));
    vertices.push_back(vertex(x0, y0, 0xFFFFFFFF, u0, v0));
    vertices.push_back(vertex(x1, y1, 0xFFFFFFFF, u1, v1));
    vertices.push_back(vertex(x0, y1, 0xFFFFFFFF, u0, v1));
  };

  const auto draw = [&](const render::Ui2dPayload& payload) {
    const size_t first = vertices.size();
    if (const auto* q = std::get_if<render::Ui2dQuad>(&payload)) {
      const bool gouraud = (q->flags & render::kUi2dGouraud) != 0;  // GPU-interpolated, alpha included; else vertex 0's
      const auto v = [&](int i) { return vertex(static_cast<float>(q->v[static_cast<size_t>(i)].x), static_cast<float>(q->v[static_cast<size_t>(i)].y), q->v[static_cast<size_t>(gouraud ? i : 0)].color); };
      vertices.push_back(v(0));  // diagonal v0 - v2
      vertices.push_back(v(1));
      vertices.push_back(v(2));
      vertices.push_back(v(0));
      vertices.push_back(v(3));
      vertices.push_back(v(2));
      addRange(blendOf(q->flags), nullptr, first);
    } else if (const auto* t = std::get_if<render::Ui2dTriangle>(&payload)) {
      const bool gouraud = (t->flags & render::kUi2dGouraud) != 0;
      for (int i = 0; i < 3; ++i) vertices.push_back(vertex(static_cast<float>(t->v[static_cast<size_t>(i)].x), static_cast<float>(t->v[static_cast<size_t>(i)].y), t->v[static_cast<size_t>(gouraud ? i : 0)].color));
      addRange(blendOf(t->flags), nullptr, first);
    } else if (const auto* l = std::get_if<render::Ui2dLine>(&payload)) {
      const float x0 = static_cast<float>(l->v[0].x), y0 = static_cast<float>(l->v[0].y), x1 = static_cast<float>(l->v[1].x), y1 = static_cast<float>(l->v[1].y);
      float dx = x1 - x0, dy = y1 - y0;
      const float len = std::sqrt(dx * dx + dy * dy);
      if (len > 0) {
        dx /= len;
        dy /= len;
      }
      const float nx = -dy * 0.5f, ny = dx * 0.5f;  // 1-pixel strip
      const uint32_t c0 = l->v[0].color;
      const uint32_t c1 = (l->flags & render::kUi2dGouraud) != 0 ? l->v[1].color : c0;  // Gouraud (rain streaks)
      vertices.push_back(vertex(x0 + nx, y0 + ny, c0));
      vertices.push_back(vertex(x1 + nx, y1 + ny, c1));
      vertices.push_back(vertex(x1 - nx, y1 - ny, c1));
      vertices.push_back(vertex(x0 + nx, y0 + ny, c0));
      vertices.push_back(vertex(x1 - nx, y1 - ny, c1));
      vertices.push_back(vertex(x0 - nx, y0 - ny, c0));
      addRange(blendOf(l->flags), nullptr, first);
    } else if (const auto* b = std::get_if<render::Ui2dBlit>(&payload)) {
      SDL_GPUTexture* texture = imageTexture(b->image, sources);
      const std::shared_ptr<const formats::Bitmap> bmp = sources.images ? sources.images(b->image) : nullptr;
      if (!texture || !bmp) return;
      rectQuad(b->src, b->dst, bmp->width, bmp->height);
      addRange(0, texture, first);
    } else if (const auto* cl = std::get_if<render::Ui2dCloud>(&payload)) {
      if (!sources.cloud) return;
      if (cloudTexture_) SDL_ReleaseGPUTexture(gpu_, cloudTexture_), cloudTexture_ = nullptr;  // the surface changes every frame
      std::vector<uint8_t> rgba(sources.cloud->pixels.size() * 4);
      std::memcpy(rgba.data(), sources.cloud->pixels.data(), rgba.size());
      cloudTexture_ = uploadRgbaTexture(gpu_, sources.cloud->width, sources.cloud->height, rgba);
      if (!cloudTexture_) return;
      rectQuad(cl->src, cl->dst, sources.cloud->width, sources.cloud->height);
      addRange(0, cloudTexture_, first);
    } else if (const auto* tb = std::get_if<render::Ui2dTextBlit>(&payload)) {
      if (!textTexture_) return;
      rectQuad(tb->src, tb->dst, textWidth_, textHeight_);
      addRange(0, textTexture_, first);
    } else if (const auto* nz = std::get_if<render::Ui2dNoise>(&payload)) {
      if (!nz->effect || nz->effect->entries.empty()) return;
      // Changed pixels grouped in runs (same row, offset and mask); the host copies the target at the segment boundary.
      const render::NoiseEffect& fx = *nz->effect;
      const float W = static_cast<float>(logicalWidth_), H = static_cast<float>(logicalHeight_);
      const auto quad = [&](float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, const float color[4]) {
        const auto v = [&](float x, float y, float u, float w) {
          GpuVertex g = vertex(x, y, 0, u, w);
          for (int k = 0; k < 4; ++k) g.color[k] = color[k];
          return g;
        };
        vertices.push_back(v(x0, y0, u0, v0));
        vertices.push_back(v(x1, y0, u1, v0));
        vertices.push_back(v(x1, y1, u1, v1));
        vertices.push_back(v(x0, y0, u0, v0));
        vertices.push_back(v(x1, y1, u1, v1));
        vertices.push_back(v(x0, y1, u0, v1));
      };
      const size_t noiseStart = vertices.size();
      const int pitch = fx.pitch;
      size_t i = 0;
      while (i < fx.entries.size()) {
        const render::NoiseEffect::Entry& e = fx.entries[i];
        const int row = e.index / pitch, col = e.index % pitch;
        if (e.source < 0) {  // plain color: adjacent pixels of the same color make one run
          const uint32_t rgba = render::expand565(static_cast<uint16_t>(e.value | e.mask));
          size_t j = i + 1;
          while (j < fx.entries.size() && fx.entries[j].index == fx.entries[j - 1].index + 1 && fx.entries[j].index / pitch == row && fx.entries[j].source < 0 && (fx.entries[j].value | fx.entries[j].mask) == (e.value | e.mask)) ++j;
          const float color[4] = {static_cast<float>(rgba & 0xFF) / 255.0f, static_cast<float>((rgba >> 8) & 0xFF) / 255.0f, static_cast<float>((rgba >> 16) & 0xFF) / 255.0f, 0.0f};
          quad(static_cast<float>(col), static_cast<float>(row), static_cast<float>(col + static_cast<int>(j - i)), static_cast<float>(row + 1), 0, 0, 0, 0, color);
          i = j;
          continue;
        }
        const int delta = e.source - e.index, srcRow = e.source / pitch;
        size_t j = i + 1;
        while (j < fx.entries.size() && fx.entries[j].index == fx.entries[j - 1].index + 1 && fx.entries[j].index / pitch == row && fx.entries[j].source >= 0 && fx.entries[j].source - fx.entries[j].index == delta &&
               fx.entries[j].source / pitch == srcRow && fx.entries[j].mask == e.mask)
          ++j;
        const int len = static_cast<int>(j - i), srcCol = e.source % pitch;
        const float color[4] = {static_cast<float>((e.mask >> 11) & 31), static_cast<float>((e.mask >> 5) & 63), static_cast<float>(e.mask & 31), 1.0f};
        quad(static_cast<float>(col), static_cast<float>(row), static_cast<float>(col + len), static_cast<float>(row + 1), static_cast<float>(srcCol) / W, static_cast<float>(srcRow) / H, static_cast<float>(srcCol + len) / W,
             static_cast<float>(srcRow + 1) / H, color);
        i = j;
      }
      Segment seg{segmentStart, ranges_.size(), nullptr, nz, static_cast<uint32_t>(noiseStart), static_cast<uint32_t>(vertices.size() - noiseStart)};
      segments_.push_back(seg);
      segmentStart = ranges_.size();
    } else if (const auto* sl = std::get_if<render::Ui2dSceneLayer>(&payload)) {
      segments_.push_back({segmentStart, ranges_.size(), sl});
      segmentStart = ranges_.size();
    }
    };
  // Weather: drawn by the world layer command right after its scene, before any command.
  for (const render::Ui2dPayload& payload : list.worldOverlay) draw(payload);
  for (const render::Ui2dList::Command* c : list.ordered()) draw(c->payload);
  segments_.push_back({segmentStart, ranges_.size(), nullptr});

  // World noise: one square per touched pixel, its segments in `color` (`ui_shift.frag`). A row's first pixel has no left
  // neighbour on its row (it would be the previous row's last), so that segment is lost.
  shiftFirst_ = shiftCount_ = 0;
  if (list.worldShift && list.worldShift->pitch > 0 && !list.worldShift->entries.empty()) {
    const render::ShiftEffect& fx = *list.worldShift;
    const float W = static_cast<float>(logicalWidth_), H = static_cast<float>(logicalHeight_);
    shiftFirst_ = static_cast<uint32_t>(vertices.size());
    vertices.reserve(vertices.size() + fx.entries.size() * 6);
    for (const render::ShiftEffect::Entry& e : fx.entries) {
      const int row = e.index / fx.pitch, col = e.index % fx.pitch;
      GpuVertex g{};
      g.uv[0] = (static_cast<float>(col) + 0.5f) / W;
      g.uv[1] = (static_cast<float>(row) + 0.5f) / H;
      for (uint32_t k = 0, used = 0; k < e.count && used < 4; ++k) {
        const render::ShiftSegment& seg = fx.segments[e.first + k];
        const int delta = seg.source - e.index;
        if ((delta != 0 && delta != -1) || (delta == -1 && col == 0)) continue;
        g.color[used++] = static_cast<float>(static_cast<uint32_t>(seg.mask) + 65536u * static_cast<uint32_t>(seg.shift + 32 + (delta == -1 ? 64 : 0)));
      }
      const float x0 = static_cast<float>(col), x1 = x0 + 1.0f, y0 = static_cast<float>(row), y1 = y0 + 1.0f;
      const auto corner = [&](float x, float y) {
        GpuVertex v = g;
        v.position[0] = x;
        v.position[1] = y;
        vertices.push_back(v);
      };
      corner(x0, y0);
      corner(x1, y0);
      corner(x1, y1);
      corner(x0, y0);
      corner(x1, y1);
      corner(x0, y1);
    }
    shiftCount_ = static_cast<uint32_t>(vertices.size()) - shiftFirst_;
  }
  vertexCount_ = vertices.size();
  if (vertexBuffer_) SDL_ReleaseGPUBuffer(gpu_, vertexBuffer_), vertexBuffer_ = nullptr;
  if (!vertices.empty()) vertexBuffer_ = uploadBuffer(gpu_, SDL_GPU_BUFFERUSAGE_VERTEX, vertices.data(), vertices.size() * sizeof(GpuVertex));
}

void UiRenderer::draw(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, float targetWidth, float targetHeight, size_t firstRange, size_t endRange) {
  endRange = std::min(endRange, ranges_.size());
  if (!vertexBuffer_ || firstRange >= endRange) return;
  SDL_GPUViewport vp{0, 0, targetWidth, targetHeight, 0.0f, 1.0f};
  SDL_SetGPUViewport(pass, &vp);
  const float size[2] = {static_cast<float>(logicalWidth_), static_cast<float>(logicalHeight_)};
  SDL_PushGPUVertexUniformData(cmd, 0, size, sizeof(size));
  SDL_GPUBufferBinding binding{};
  binding.buffer = vertexBuffer_;
  SDL_BindGPUVertexBuffers(pass, 0, &binding, 1);
  for (size_t i = firstRange; i < endRange; ++i) {
    const Range& r = ranges_[i];
    SDL_GPUGraphicsPipeline* p = pipeline(r.blend, r.texture != nullptr);
    if (!p) continue;
    SDL_BindGPUGraphicsPipeline(pass, p);
    if (r.texture) {
      SDL_GPUTextureSamplerBinding sb{};
      sb.texture = r.texture;
      sb.sampler = sampler_;
      SDL_BindGPUFragmentSamplers(pass, 0, &sb, 1);
    }
    SDL_DrawGPUPrimitives(pass, r.count, 1, r.first, 0);
  }
}

bool UiRenderer::hasNoise() const {
  for (const Segment& s : segments_)
    if (s.noise != nullptr && s.noiseCount > 0) return true;
  return shiftCount_ > 0;
}

void UiRenderer::drawShift(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, float targetWidth, float targetHeight, SDL_GPUTexture* source) {
  if (!vertexBuffer_ || !source || shiftCount_ == 0) return;
  SDL_GPUGraphicsPipeline* p = pipeline(5, true);
  if (!p) return;
  SDL_GPUViewport vp{0, 0, targetWidth, targetHeight, 0.0f, 1.0f};
  SDL_SetGPUViewport(pass, &vp);
  const float size[2] = {static_cast<float>(logicalWidth_), static_cast<float>(logicalHeight_)};
  SDL_PushGPUVertexUniformData(cmd, 0, size, sizeof(size));
  const float texel[2] = {1.0f / static_cast<float>(logicalWidth_), 0.0f};
  SDL_PushGPUFragmentUniformData(cmd, 0, texel, sizeof(texel));
  SDL_GPUBufferBinding binding{};
  binding.buffer = vertexBuffer_;
  SDL_BindGPUVertexBuffers(pass, 0, &binding, 1);
  SDL_BindGPUGraphicsPipeline(pass, p);
  SDL_GPUTextureSamplerBinding sb{};
  sb.texture = source;
  sb.sampler = sampler_;
  SDL_BindGPUFragmentSamplers(pass, 0, &sb, 1);
  SDL_DrawGPUPrimitives(pass, shiftCount_, 1, shiftFirst_, 0);
}

void UiRenderer::drawNoise(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, float targetWidth, float targetHeight, SDL_GPUTexture* source, const Segment& segment) {
  if (!vertexBuffer_ || !source || segment.noiseCount == 0) return;
  SDL_GPUGraphicsPipeline* p = pipeline(4, true);
  if (!p) return;
  SDL_GPUViewport vp{0, 0, targetWidth, targetHeight, 0.0f, 1.0f};
  SDL_SetGPUViewport(pass, &vp);
  const float size[2] = {static_cast<float>(logicalWidth_), static_cast<float>(logicalHeight_)};
  SDL_PushGPUVertexUniformData(cmd, 0, size, sizeof(size));
  SDL_GPUBufferBinding binding{};
  binding.buffer = vertexBuffer_;
  SDL_BindGPUVertexBuffers(pass, 0, &binding, 1);
  SDL_BindGPUGraphicsPipeline(pass, p);
  SDL_GPUTextureSamplerBinding sb{};
  sb.texture = source;
  sb.sampler = sampler_;
  SDL_BindGPUFragmentSamplers(pass, 0, &sb, 1);
  SDL_DrawGPUPrimitives(pass, segment.noiseCount, 1, segment.noiseFirst, 0);
}

}  // namespace omikron::debug
