#include "debug/gpu_upload.h"

#include <cstring>

namespace omikron::debug {

SDL_GPUTexture* uploadRgbaTexture(SDL_GPUDevice* gpu, int width, int height,
                                  const std::vector<uint8_t>& rgba) {
  SDL_GPUTextureCreateInfo info{};
  info.type = SDL_GPU_TEXTURETYPE_2D;
  info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
  info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
  info.width = static_cast<Uint32>(width);
  info.height = static_cast<Uint32>(height);
  info.layer_count_or_depth = 1;
  info.num_levels = 1;
  SDL_GPUTexture* texture = SDL_CreateGPUTexture(gpu, &info);
  if (!texture) return nullptr;

  SDL_GPUTransferBufferCreateInfo tbInfo{};
  tbInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
  tbInfo.size = static_cast<Uint32>(rgba.size());
  SDL_GPUTransferBuffer* staging = SDL_CreateGPUTransferBuffer(gpu, &tbInfo);
  if (!staging) {
    SDL_ReleaseGPUTexture(gpu, texture);
    return nullptr;
  }
  void* mapped = SDL_MapGPUTransferBuffer(gpu, staging, false);
  if (!mapped) {
    SDL_ReleaseGPUTransferBuffer(gpu, staging);
    SDL_ReleaseGPUTexture(gpu, texture);
    return nullptr;
  }
  std::memcpy(mapped, rgba.data(), rgba.size());
  SDL_UnmapGPUTransferBuffer(gpu, staging);

  SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(gpu);
  SDL_GPUCopyPass* pass = SDL_BeginGPUCopyPass(cmd);
  SDL_GPUTextureTransferInfo src{};
  src.transfer_buffer = staging;
  SDL_GPUTextureRegion dst{};
  dst.texture = texture;
  dst.w = static_cast<Uint32>(width);
  dst.h = static_cast<Uint32>(height);
  dst.d = 1;
  SDL_UploadToGPUTexture(pass, &src, &dst, false);
  SDL_EndGPUCopyPass(pass);
  SDL_SubmitGPUCommandBuffer(cmd);
  SDL_ReleaseGPUTransferBuffer(gpu, staging);
  return texture;
}

SDL_GPUBuffer* uploadBuffer(SDL_GPUDevice* gpu, SDL_GPUBufferUsageFlags usage, const void* data,
                            size_t size) {
  SDL_GPUBufferCreateInfo info{};
  info.usage = usage;
  info.size = static_cast<Uint32>(size);
  SDL_GPUBuffer* buffer = SDL_CreateGPUBuffer(gpu, &info);
  if (!buffer) return nullptr;

  SDL_GPUTransferBufferCreateInfo tbInfo{};
  tbInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
  tbInfo.size = static_cast<Uint32>(size);
  SDL_GPUTransferBuffer* staging = SDL_CreateGPUTransferBuffer(gpu, &tbInfo);
  void* mapped = staging ? SDL_MapGPUTransferBuffer(gpu, staging, false) : nullptr;
  if (!mapped) {
    if (staging) SDL_ReleaseGPUTransferBuffer(gpu, staging);
    SDL_ReleaseGPUBuffer(gpu, buffer);
    return nullptr;
  }
  std::memcpy(mapped, data, size);
  SDL_UnmapGPUTransferBuffer(gpu, staging);

  SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(gpu);
  SDL_GPUCopyPass* pass = SDL_BeginGPUCopyPass(cmd);
  SDL_GPUTransferBufferLocation src{};
  src.transfer_buffer = staging;
  SDL_GPUBufferRegion dst{};
  dst.buffer = buffer;
  dst.size = static_cast<Uint32>(size);
  SDL_UploadToGPUBuffer(pass, &src, &dst, false);
  SDL_EndGPUCopyPass(pass);
  SDL_SubmitGPUCommandBuffer(cmd);
  SDL_ReleaseGPUTransferBuffer(gpu, staging);
  return buffer;
}

bool updateBuffer(SDL_GPUDevice* gpu, SDL_GPUBuffer* buffer, const void* data, size_t size) {
  SDL_GPUTransferBufferCreateInfo tbInfo{};
  tbInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
  tbInfo.size = static_cast<Uint32>(size);
  SDL_GPUTransferBuffer* staging = SDL_CreateGPUTransferBuffer(gpu, &tbInfo);
  void* mapped = staging ? SDL_MapGPUTransferBuffer(gpu, staging, false) : nullptr;
  if (!mapped) {
    if (staging) SDL_ReleaseGPUTransferBuffer(gpu, staging);
    return false;
  }
  std::memcpy(mapped, data, size);
  SDL_UnmapGPUTransferBuffer(gpu, staging);

  SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(gpu);
  SDL_GPUCopyPass* pass = SDL_BeginGPUCopyPass(cmd);
  SDL_GPUTransferBufferLocation src{};
  src.transfer_buffer = staging;
  SDL_GPUBufferRegion dst{};
  dst.buffer = buffer;
  dst.size = static_cast<Uint32>(size);
  SDL_UploadToGPUBuffer(pass, &src, &dst, false);
  SDL_EndGPUCopyPass(pass);
  const bool ok = SDL_SubmitGPUCommandBuffer(cmd);
  SDL_ReleaseGPUTransferBuffer(gpu, staging);
  return ok;
}

}  // namespace omikron::debug
