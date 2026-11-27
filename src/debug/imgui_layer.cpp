#include "debug/imgui_layer.h"

#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlgpu3.h>

#include <string>

#include "core/version.h"

namespace omikron::debug {

bool ImGuiLayer::init(SDL_Window* window, SDL_GPUDevice* gpu) {
  gpu_ = gpu;

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.IniFilename = nullptr;  // no imgui.ini in the current directory
  ImGui::StyleColorsDark();

  if (!ImGui_ImplSDL3_InitForSDLGPU(window)) return false;

  ImGui_ImplSDLGPU3_InitInfo info{};
  info.Device = gpu;
  info.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(gpu, window);
  info.MSAASamples = SDL_GPU_SAMPLECOUNT_1;
  if (!ImGui_ImplSDLGPU3_Init(&info)) return false;

  ready_ = true;
  return true;
}

void ImGuiLayer::shutdown() {
  if (!ready_) return;
  SDL_WaitForGPUIdle(gpu_);
  ImGui_ImplSDLGPU3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  ready_ = false;
}

void ImGuiLayer::processEvent(const SDL_Event& ev) {
  if (ready_) ImGui_ImplSDL3_ProcessEvent(&ev);
}

void ImGuiLayer::newFrame(float frameMs) {
  ImGui_ImplSDLGPU3_NewFrame();
  ImGui_ImplSDL3_NewFrame();
  ImGui::NewFrame();

  if (visible_) {
    ImGui::Begin("new-omikron");
    ImGui::Text("Version: %s", std::string(omikron::engineVersion()).c_str());
    ImGui::Text("Frame: %.2f ms (%.0f fps)", frameMs, frameMs > 0.0f ? 1000.0f / frameMs : 0.0f);
    ImGui::TextDisabled("F1: show / hide");
    ImGui::End();
  }
}

void ImGuiLayer::prepare(SDL_GPUCommandBuffer* cmd) {
  ImGui::Render();
  ImGui_ImplSDLGPU3_PrepareDrawData(ImGui::GetDrawData(), cmd);
}

void ImGuiLayer::skip() { ImGui::Render(); }

void ImGuiLayer::draw(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass) {
  ImGui_ImplSDLGPU3_RenderDrawData(ImGui::GetDrawData(), cmd, pass);
}

}  // namespace omikron::debug
