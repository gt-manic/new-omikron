#pragma once

#include <SDL3/SDL.h>

#include <cstdint>

namespace omikron::debug {

// Shader resources declared to SDL (`SDL_GPUShaderCreateInfo`).
struct ShaderResources {
  uint32_t samplers = 0;
  uint32_t storageBuffers = 0;
  uint32_t uniformBuffers = 0;
};

// Shader formats the engine provides, generated from `src/shaders` by `tools/gen_shaders.py`. Pass to `SDL_CreateGPUDevice`.
constexpr SDL_GPUShaderFormat kShaderFormats = SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL;

// Creates shader `name` (a `tools/gen_shaders.py` entry, e.g. "ui_vs") in the format of `gpu`'s backend. nullptr on failure
// (unknown name, backend without SPIR-V or MSL, or SDL_GetError()).
SDL_GPUShader* createGpuShader(SDL_GPUDevice* gpu, const char* name, SDL_GPUShaderStage stage, const ShaderResources& resources);

}  // namespace omikron::debug
