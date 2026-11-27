// `omikron-viewer`: development viewers (3DT textures, 3DO geometry, area scenery, animations and the `.CTL` driver).
// The game itself is `new-omikron` (src/main.cpp).

#include <SDL3/SDL.h>
#include <spdlog/spdlog.h>

#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "core/version.h"
#include "debug/app_window.h"
#include "debug/model_viewer.h"
#include "debug/texture_viewer.h"

int main(int argc, char** argv) {
  // --frames N: quit after N frames (automated checks).
  // --game-dir D: game installation (default: OMIKRON_GAME_DIR).
  // --model M [--texture N]: open this model in the texture and geometry viewers.
  // --yaw A --pitch B: initial geometry-viewer camera orientation (degrees).
  // --anim F --anim-class C --anim-id N --anim-frame T: apply animation N of class C from file F (`ANIMS\\`), stopped at frame T
  //   (without --anim-frame it plays). --walk-frames N: N frames of playback with root motion before the capture.
  //   With a `.CTL` for --anim (--anim H1Avnt.CTL), --ctl-input MASK --ctl-frames N [...] simulates N driver frames with these
  //   logical inputs held (repeatable, pairs run in sequence), then stops playback.
  //   --fade-id M [--fade-frames K] [--fade-steps S]: then blend to animation M (K frames, default 5) and advance S frames.
  // --area N: scenery of area N (IAM\AREA), free camera; --eye X Y Z places it (viewer frame, Y up), --yaw / --pitch orient it
  //   (yaw 0 looks toward -Z; the view direction is opposite the orbit offset).
  // --screenshot F.bmp: render the model off screen into F (BMP, 1024 x 768) and quit.
  int maxFrames = -1;
  std::string gameDir;
  std::string model;
  std::string screenshot;
  int textureIndex = 0;
  float yaw = 20.0f, pitch = 10.0f;
  int areaId = -1;
  bool haveEye = false;
  float eye[3] = {0, 0, 0};
  std::string animFile;
  unsigned animClass = 0, animId = 0;
  float animFrame = -1.0f;
  int walkFrames = 0, fadeId = -1, fadeFrames = 5, fadeSteps = 0;
  int ctlFrames = 0;
  unsigned ctlInput = 0;
  std::vector<std::pair<unsigned, int>> ctlScript;  // (inputs, frames); several --ctl-input / --ctl-frames run in sequence
  if (const char* env = std::getenv("OMIKRON_GAME_DIR")) gameDir = env;
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::strcmp(argv[i], "--frames") == 0) maxFrames = std::atoi(argv[i + 1]);
    if (std::strcmp(argv[i], "--game-dir") == 0) gameDir = argv[i + 1];
    if (std::strcmp(argv[i], "--model") == 0) model = argv[i + 1];
    if (std::strcmp(argv[i], "--texture") == 0) textureIndex = std::atoi(argv[i + 1]);
    if (std::strcmp(argv[i], "--area") == 0) areaId = std::atoi(argv[i + 1]);
    if (std::strcmp(argv[i], "--eye") == 0 && i + 3 < argc) {
      haveEye = true;
      for (int a = 0; a < 3; ++a) eye[a] = static_cast<float>(std::atof(argv[i + 1 + a]));
    }
    if (std::strcmp(argv[i], "--yaw") == 0) yaw = static_cast<float>(std::atof(argv[i + 1]));
    if (std::strcmp(argv[i], "--pitch") == 0) pitch = static_cast<float>(std::atof(argv[i + 1]));
    if (std::strcmp(argv[i], "--anim") == 0) animFile = argv[i + 1];
    if (std::strcmp(argv[i], "--anim-class") == 0) animClass = static_cast<unsigned>(std::atoi(argv[i + 1]));
    if (std::strcmp(argv[i], "--anim-id") == 0) animId = static_cast<unsigned>(std::atoi(argv[i + 1]));
    if (std::strcmp(argv[i], "--anim-frame") == 0) animFrame = static_cast<float>(std::atof(argv[i + 1]));
    if (std::strcmp(argv[i], "--walk-frames") == 0) walkFrames = std::atoi(argv[i + 1]);
    if (std::strcmp(argv[i], "--fade-id") == 0) fadeId = std::atoi(argv[i + 1]);
    if (std::strcmp(argv[i], "--fade-frames") == 0) fadeFrames = std::atoi(argv[i + 1]);
    if (std::strcmp(argv[i], "--fade-steps") == 0) fadeSteps = std::atoi(argv[i + 1]);
    if (std::strcmp(argv[i], "--ctl-input") == 0) ctlInput = static_cast<unsigned>(std::strtoul(argv[i + 1], nullptr, 0));
    if (std::strcmp(argv[i], "--ctl-frames") == 0) {
      ctlFrames = std::atoi(argv[i + 1]);
      ctlScript.emplace_back(ctlInput, ctlFrames);
    }
    if (std::strcmp(argv[i], "--screenshot") == 0) screenshot = argv[i + 1];
  }

  spdlog::info("omikron-viewer {}", omikron::engineVersion());
  omikron::debug::AppWindow app;
  if (!app.init("omikron-viewer", 1280, 960)) return 1;

  omikron::debug::TextureViewer textures;
  textures.init(app.gpu, gameDir);
  if (!model.empty()) textures.select(model, textureIndex);

  omikron::debug::ModelViewer models;
  models.init(app.gpu, app.window, gameDir);
  models.setCamera(yaw, pitch);
  if (!model.empty()) models.select(model);
  if (haveEye) models.setFlyPosition(eye[0], eye[1], eye[2]);
  if (areaId >= 0 && !models.selectArea(static_cast<uint32_t>(areaId))) spdlog::error("Viewer: area {} scenery not loaded", areaId);
  if (!animFile.empty()) models.selectAnimation(animFile, animClass, animId);
  for (const auto& [mask, frames] : ctlScript) models.simulateControl(mask, static_cast<uint32_t>(frames));
  if (walkFrames > 0) models.advanceFrames(static_cast<uint32_t>(walkFrames));
  if (fadeId >= 0) models.fadeTo(static_cast<uint32_t>(fadeId), static_cast<uint32_t>(fadeFrames), static_cast<uint32_t>(fadeSteps));
  if (animFrame >= 0.0f) models.setAnimationFrame(animFrame);

  if (!screenshot.empty()) {
    const bool ok = models.saveScreenshot(screenshot, 1024, 768);
    spdlog::info("Viewer: screenshot {}: {}", screenshot, ok ? "written" : SDL_GetError());
    models.shutdown();
    textures.shutdown();
    app.shutdown();
    return ok ? 0 : 1;
  }

  bool running = true;
  int frame = 0;
  Uint64 last = SDL_GetPerformanceCounter();
  const double freq = static_cast<double>(SDL_GetPerformanceFrequency());
  while (running) {
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
      app.imgui.processEvent(ev);
      models.handleEvent(ev);
      if (ev.type == SDL_EVENT_QUIT) running = false;
      if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
        if (ev.key.key == SDLK_ESCAPE) running = false;
        if (ev.key.key == SDLK_F1) app.imgui.toggle();
      }
    }

    const Uint64 now = SDL_GetPerformanceCounter();
    const float frameMs = static_cast<float>(static_cast<double>(now - last) * 1000.0 / freq);
    last = now;

    models.update(frameMs);
    app.imgui.newFrame(frameMs);
    if (app.imgui.visible()) {
      textures.draw();
      models.drawUi();
    }

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(app.gpu);
    SDL_GPUTexture* swapchain = nullptr;
    Uint32 width = 0, height = 0;
    if (SDL_WaitAndAcquireGPUSwapchainTexture(cmd, app.window, &swapchain, &width, &height) && swapchain) {
      app.imgui.prepare(cmd);  // ImGui buffer copies: before any render pass
      models.render(cmd, swapchain, width, height);  // 3D pass: clears color and depth

      SDL_GPUColorTargetInfo target{};
      target.texture = swapchain;
      target.load_op = SDL_GPU_LOADOP_LOAD;  // ImGui draws over the 3D scene
      target.store_op = SDL_GPU_STOREOP_STORE;
      SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &target, 1, nullptr);
      app.imgui.draw(cmd, pass);
      SDL_EndGPURenderPass(pass);
    } else {
      // Minimized window: still close the ImGui frame begun by newFrame().
      app.imgui.skip();
    }
    SDL_SubmitGPUCommandBuffer(cmd);

    if (maxFrames >= 0 && ++frame >= maxFrames) running = false;
  }

  models.shutdown();
  textures.shutdown();
  app.shutdown();
  return 0;
}
