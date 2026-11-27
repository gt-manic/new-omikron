#include "debug/gpu_shaders.h"

#include <cstring>

namespace omikron::debug {

namespace {

struct GeneratedShader {
  const char* name;
  const uint32_t* spirv;
  size_t spirvSize;
  const char* msl;
};

#include "debug/gpu_shader_data.inc"

}  // namespace

SDL_GPUShader* createGpuShader(SDL_GPUDevice* gpu, const char* name, SDL_GPUShaderStage stage, const ShaderResources& resources) {
  const GeneratedShader* shader = nullptr;
  for (const GeneratedShader& s : kGeneratedShaders) {
    if (std::strcmp(s.name, name) == 0) shader = &s;
  }
  if (shader == nullptr) {
    SDL_SetError("GPU shaders: unknown shader %s", name);
    return nullptr;
  }
  SDL_GPUShaderCreateInfo info{};
  const SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(gpu);
  if (formats & SDL_GPU_SHADERFORMAT_SPIRV) {
    info.code = reinterpret_cast<const Uint8*>(shader->spirv);
    info.code_size = shader->spirvSize;
    info.entrypoint = "main";
    info.format = SDL_GPU_SHADERFORMAT_SPIRV;
  } else if (formats & SDL_GPU_SHADERFORMAT_MSL) {
    info.code = reinterpret_cast<const Uint8*>(shader->msl);
    info.code_size = std::strlen(shader->msl);
    info.entrypoint = "main0";  // SPIRV-Cross's name for `main`
    info.format = SDL_GPU_SHADERFORMAT_MSL;
  } else {
    SDL_SetError("GPU shaders: backend %s supports neither SPIR-V nor MSL", SDL_GetGPUDeviceDriver(gpu));
    return nullptr;
  }
  info.stage = stage;
  info.num_samplers = resources.samplers;
  info.num_storage_buffers = resources.storageBuffers;
  info.num_uniform_buffers = resources.uniformBuffers;
  return SDL_CreateGPUShader(gpu, &info);
}

}  // namespace omikron::debug
