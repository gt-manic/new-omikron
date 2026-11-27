#pragma once

// SDL3 window, GPU device and ImGui layer shared by the game (`new-omikron`) and the viewer (`omikron-viewer`).

#include <SDL3/SDL.h>

#include <string>
#include <utility>
#include <vector>

#include "debug/imgui_layer.h"

namespace omikron::debug {

struct AppWindow {
  SDL_Window* window = nullptr;
  SDL_GPUDevice* gpu = nullptr;
  ImGuiLayer imgui;

  bool init(const char* title, int width, int height);
  void shutdown();
};

// For the options Video page: the display's fullscreen sizes (filtered later by `game::selectDisplayModes`), the GPU driver
// name, and resizing (closest display mode in fullscreen, else resize and recenter the window).
std::vector<std::pair<int, int>> windowDisplaySizes(SDL_Window* window, int* desktopWidth, int* desktopHeight);
std::string gpuDriverName(SDL_GPUDevice* gpu);
void applyWindowResolution(SDL_Window* window, int width, int height);

}  // namespace omikron::debug
