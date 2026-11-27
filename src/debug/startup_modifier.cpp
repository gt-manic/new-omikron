#include "debug/startup_modifier.h"

#include <SDL3/SDL.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <CoreGraphics/CoreGraphics.h>
#endif

namespace omikron::debug {

namespace {

// Under X11, SDL 3.4 drops the modifier when it confirms focus but keeps the key down: check both.
bool sdlShiftDown() {
  const bool* keys = SDL_GetKeyboardState(nullptr);
  return (SDL_GetModState() & SDL_KMOD_SHIFT) != 0 || keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT];
}

#if !defined(_WIN32) && !defined(__APPLE__)
constexpr Uint64 kFocusTimeoutMs = 500;

void presentBlack(SDL_GPUDevice* gpu, SDL_Window* window) {
  SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(gpu);
  if (!cmd) return;
  SDL_GPUTexture* swapchain = nullptr;
  if (SDL_AcquireGPUSwapchainTexture(cmd, window, &swapchain, nullptr, nullptr) && swapchain) {
    SDL_GPUColorTargetInfo target{};
    target.texture = swapchain;
    target.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
    target.load_op = SDL_GPU_LOADOP_CLEAR;
    target.store_op = SDL_GPU_STOREOP_STORE;
    SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &target, 1, nullptr));
  }
  SDL_SubmitGPUCommandBuffer(cmd);
}
#endif

}  // namespace

bool systemShiftDown() {
#if defined(_WIN32)
  return (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
#elif defined(__APPLE__)
  return (CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) & kCGEventFlagMaskShift) != 0;
#else
  return false;
#endif
}

bool startupShiftDown([[maybe_unused]] SDL_GPUDevice* gpu, [[maybe_unused]] SDL_Window* window) {
  SDL_PumpEvents();  // events stay queued for the game loop
#if !defined(_WIN32) && !defined(__APPLE__)
  const Uint64 start = SDL_GetTicks();
  while (!sdlShiftDown() && (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) == 0 && SDL_GetTicks() - start < kFocusTimeoutMs) {
    presentBlack(gpu, window);
    SDL_Delay(10);
    SDL_PumpEvents();
  }
#endif
  return systemShiftDown() || sdlShiftDown();
}

}  // namespace omikron::debug
