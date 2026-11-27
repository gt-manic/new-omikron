#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <vector>

namespace omikron::debug {

// Uploads an RGBA8 image as a sampled 2D texture; nullptr on failure (see SDL_GetError()). Submits its own copy pass.
SDL_GPUTexture* uploadRgbaTexture(SDL_GPUDevice* gpu, int width, int height,
                                  const std::vector<uint8_t>& rgba);

// `usage`: SDL_GPU_BUFFERUSAGE_*.
SDL_GPUBuffer* uploadBuffer(SDL_GPUDevice* gpu, SDL_GPUBufferUsageFlags usage, const void* data,
                            size_t size);

// Rewrites a whole existing buffer (same size as created) with its own copy pass: call outside a render pass.
bool updateBuffer(SDL_GPUDevice* gpu, SDL_GPUBuffer* buffer, const void* data, size_t size);

}  // namespace omikron::debug
