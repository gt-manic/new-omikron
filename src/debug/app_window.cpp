#include "debug/app_window.h"

#include <spdlog/spdlog.h>

#include "debug/gpu_shaders.h"

namespace omikron::debug {

bool AppWindow::init(const char* title, int width, int height) {
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
    spdlog::error("SDL_Init: {}", SDL_GetError());
    return false;
  }
  window = SDL_CreateWindow(title, width, height, SDL_WINDOW_RESIZABLE);
  if (!window) {
    spdlog::error("SDL_CreateWindow: {}", SDL_GetError());
    return false;
  }
  gpu = SDL_CreateGPUDevice(kShaderFormats, /*debug_mode=*/true, /*name=*/nullptr);
  if (!gpu || !SDL_ClaimWindowForGPUDevice(gpu, window)) {
    spdlog::error("GPU: {}", SDL_GetError());
    return false;
  }
  spdlog::info("GPU: backend {}", SDL_GetGPUDeviceDriver(gpu));
  if (!imgui.init(window, gpu)) {
    spdlog::error("ImGui: initialization failed");
    return false;
  }
  return true;
}

std::vector<std::pair<int, int>> windowDisplaySizes(SDL_Window* window, int* desktopWidth, int* desktopHeight) {
  std::vector<std::pair<int, int>> sizes;
  SDL_DisplayID display = window != nullptr ? SDL_GetDisplayForWindow(window) : 0;
  if (display == 0) display = SDL_GetPrimaryDisplay();
  *desktopWidth = *desktopHeight = 0;
  if (const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(display)) {
    *desktopWidth = desktop->w;
    *desktopHeight = desktop->h;
  }
  int count = 0;
  if (SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(display, &count)) {
    for (int i = 0; i < count; ++i) sizes.emplace_back(modes[i]->w, modes[i]->h);
    SDL_free(modes);
  }
  return sizes;
}

std::string gpuDriverName(SDL_GPUDevice* gpu) {
  const char* driver = gpu != nullptr ? SDL_GetGPUDeviceDriver(gpu) : nullptr;
  if (driver == nullptr) return {};
  const std::string name = driver;
  if (name == "metal") return "Metal";
  if (name == "vulkan") return "Vulkan";
  if (name == "direct3d12") return "Direct3D 12";
  return name;
}

void applyWindowResolution(SDL_Window* window, int width, int height) {
  if (window == nullptr || width <= 0 || height <= 0) return;
  if ((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0) {
    SDL_DisplayID display = SDL_GetDisplayForWindow(window);
    if (display == 0) display = SDL_GetPrimaryDisplay();
    SDL_DisplayMode mode;
    if (SDL_GetClosestFullscreenDisplayMode(display, width, height, 0.0f, false, &mode)) SDL_SetWindowFullscreenMode(window, &mode);
    return;
  }
  SDL_SetWindowSize(window, width, height);
  SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
  spdlog::info("Window: {} x {}", width, height);
}

void AppWindow::shutdown() {
  imgui.shutdown();
  if (gpu && window) SDL_ReleaseWindowFromGPUDevice(gpu, window);
  if (gpu) SDL_DestroyGPUDevice(gpu);
  if (window) SDL_DestroyWindow(window);
  gpu = nullptr;
  window = nullptr;
  SDL_Quit();
}

}  // namespace omikron::debug
