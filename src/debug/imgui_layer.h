#pragma once

// Dear ImGui debug layer (SDL3 + SDL3 GPU), for development only: the game UI is data-driven (scenario + tag VM), never ImGui.

#include <SDL3/SDL.h>

namespace omikron::debug {

class ImGuiLayer {
 public:
  bool init(SDL_Window* window, SDL_GPUDevice* gpu);
  void shutdown();

  void processEvent(const SDL_Event& ev);

  // Builds the debug windows.
  void newFrame(float frameMs);

  // Before the render pass: uploads draw buffers.
  void prepare(SDL_GPUCommandBuffer* cmd);

  // Frame without display (minimized window): ends the ImGui frame without GPU work.
  void skip();

  // Inside the render pass.
  void draw(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass);

  bool visible() const { return visible_; }
  void toggle() { visible_ = !visible_; }

 private:
  SDL_GPUDevice* gpu_ = nullptr;
  bool visible_ = true;
  bool ready_ = false;
};

}  // namespace omikron::debug
