#include "debug/gamepad.h"
#include "debug/movie_player.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstring>
#include <memory>

#include "debug/dinput_keys.h"
#include "formats/bmp.h"
#include "formats/mpeg_movie.h"

namespace omikron::debug {

namespace {

double nowSeconds() { return static_cast<double>(SDL_GetPerformanceCounter()) / static_cast<double>(SDL_GetPerformanceFrequency()); }

}  // namespace

// `g_pClearBackSurfaceFn(ConvertRgbToSurfaceColor(g_dwCurrentClearColor))` then `PresentFrame`.
void WindowMoviePlayer::clear(const std::array<float, 3>& rgb) {
  SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(gpu_);
  SDL_GPUTexture* swapchain = nullptr;
  if (SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window_, &swapchain, nullptr, nullptr) && swapchain) {
    SDL_GPUColorTargetInfo target{};
    target.texture = swapchain;
    target.load_op = SDL_GPU_LOADOP_CLEAR;
    target.store_op = SDL_GPU_STOREOP_STORE;
    target.clear_color = {rgb[0], rgb[1], rgb[2], 1.0f};
    SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &target, 1, nullptr));
  }
  SDL_SubmitGPUCommandBuffer(cmd);
}

// `OpenAndPlayMovieFile` (0x43b4e0) and `PlayPsygnosisMovieFile` (0x48f8e0); decoding is pl_mpeg.
// A missing file plays nothing (`OpenFileWithCDCheck` returns 0).
void WindowMoviePlayer::play(const std::string& file, game::MoviePoll poll, bool& introPlayed, bool clearFirst) {
  if (quit_) return;
  if (clearFirst) {
    const std::array<float, 3> rgb = clearColor ? clearColor() : std::array<float, 3>{0.0f, 0.0f, 0.0f};
    clear(rgb);
    clear(rgb);
  }
  auto bytes = files_.read(file);
  if (!bytes.ok()) {
    spdlog::warn("Movie: {}: {}", file, bytes.error());
    return;
  }
  auto opened = formats::MpegMovie::open(std::move(bytes.value()));
  if (!opened.ok()) {
    spdlog::warn("Movie: {}: {}", file, opened.error());
    return;
  }
  formats::MpegMovie& movie = *opened.value();
  const uint32_t width = static_cast<uint32_t>(movie.width()), height = static_cast<uint32_t>(movie.height());
  spdlog::info("Movie: {}: {} x {}, {:.2f} fps, sound {} Hz", file, width, height, movie.frameRate(), movie.sampleRate());

  SDL_GPUTextureCreateInfo info{};
  info.type = SDL_GPU_TEXTURETYPE_2D;
  info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
  info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
  info.width = width;
  info.height = height;
  info.layer_count_or_depth = 1;
  info.num_levels = 1;
  SDL_GPUTexture* texture = SDL_CreateGPUTexture(gpu_, &info);
  SDL_GPUTransferBufferCreateInfo transferInfo{};
  transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
  transferInfo.size = width * height * 4;
  SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(gpu_, &transferInfo);
  if (texture == nullptr || transfer == nullptr) {
    spdlog::warn("Movie: {}: {}", file, SDL_GetError());
    if (texture) SDL_ReleaseGPUTexture(gpu_, texture);
    if (transfer) SDL_ReleaseGPUTransferBuffer(gpu_, transfer);
    return;
  }

  SDL_AudioStream* sound = nullptr;
  if (movie.sampleRate() > 0) {
    if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) != 0 || SDL_InitSubSystem(SDL_INIT_AUDIO)) {
      const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, movie.sampleRate()};
      sound = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    }
    if (sound != nullptr) SDL_ResumeAudioStreamDevice(sound);
    else spdlog::warn("Movie: {}: no sound ({})", file, SDL_GetError());
  }

  game::MovieRun run(poll, (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) == 0, introPlayed);
  bool haveFrame = false, finished = false;
  double last = nowSeconds();
  while (run.playing) {
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
      if (ev.type == SDL_EVENT_QUIT) {
        quit_ = true;
        run.playing = false;
      }
      if (ev.type == SDL_EVENT_WINDOW_FOCUS_LOST || ev.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
        run.windowed = (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) == 0;
        run.focus(ev.type == SDL_EVENT_WINDOW_FOCUS_GAINED);
        if (sound != nullptr) run.paused ? SDL_PauseAudioStreamDevice(sound) : SDL_ResumeAudioStreamDevice(sound);
      }
    }
    if (!run.playing) break;
    const double now = nowSeconds();
    const double elapsed = std::min(now - last, 0.1);
    last = now;
    if (run.paused) {  // `PresentMovieToScreen` presents nothing until the render mode is zero
      SDL_Delay(16);
      continue;
    }
    run.input(game::movieStopCode(dikKeyboardState(), game::joystickAnyButton(gamepadState())));
    if (!run.playing) break;
    const bool fresh = movie.advance(elapsed);
    if (sound != nullptr) {
      const std::vector<float> samples = movie.takeAudio();
      if (!samples.empty()) SDL_PutAudioStreamData(sound, samples.data(), static_cast<int>(samples.size() * sizeof(float)));
    }
    if (movie.ended()) {
      run.ended();
      finished = true;
      break;
    }
    haveFrame = haveFrame || fresh;
    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(gpu_);
    if (fresh) {
      if (void* mapped = SDL_MapGPUTransferBuffer(gpu_, transfer, true)) {
        std::memcpy(mapped, movie.rgba().data(), movie.rgba().size());
        SDL_UnmapGPUTransferBuffer(gpu_, transfer);
        SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureTransferInfo src{};
        src.transfer_buffer = transfer;
        SDL_GPUTextureRegion dst{};
        dst.texture = texture;
        dst.w = width;
        dst.h = height;
        dst.d = 1;
        SDL_UploadToGPUTexture(copy, &src, &dst, true);
        SDL_EndGPUCopyPass(copy);
      }
    }
    SDL_GPUTexture* swapchain = nullptr;
    Uint32 targetWidth = 0, targetHeight = 0;
    if (haveFrame && SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window_, &swapchain, &targetWidth, &targetHeight) && swapchain) {
      SDL_GPUBlitInfo blit{};
      blit.source.texture = texture;
      blit.source.w = width;
      blit.source.h = height;
      const game::MovieRect place = game::movieDestination(static_cast<int>(width), static_cast<int>(height), static_cast<int>(targetWidth), static_cast<int>(targetHeight), widescreen && widescreen());
      blit.destination.texture = swapchain;
      blit.destination.x = static_cast<Uint32>(place.x);
      blit.destination.y = static_cast<Uint32>(place.y);
      blit.destination.w = static_cast<Uint32>(place.width);
      blit.destination.h = static_cast<Uint32>(place.height);
      blit.load_op = place.width == static_cast<int>(targetWidth) ? SDL_GPU_LOADOP_DONT_CARE : SDL_GPU_LOADOP_CLEAR;  // bars: black (zero `clear_color`)
      blit.filter = SDL_GPU_FILTER_LINEAR;
      SDL_BlitGPUTexture(cmd, &blit);
    }
    SDL_SubmitGPUCommandBuffer(cmd);
    if (!haveFrame) SDL_Delay(1);
  }
  spdlog::info("Movie: {}: {} frame(s), {}", file, movie.frames(), finished ? "finished" : (introPlayed ? "stopped (following ones too)" : "stopped"));
  if (sound != nullptr) {
    for (int wait = 0; finished && wait < 50 && SDL_GetAudioStreamQueued(sound) > 0; ++wait) SDL_Delay(20);  // drain decoded sound
    SDL_DestroyAudioStream(sound);
  }
  SDL_WaitForGPUIdle(gpu_);
  SDL_ReleaseGPUTransferBuffer(gpu_, transfer);
  SDL_ReleaseGPUTexture(gpu_, texture);
}

// `ShowSplashImage` (0x420a20): full image -> full screen (`g_dwScreenResolution`), no color key, priority 0xF,
// `Flush2DRenderList(0)`, `PresentFrame`, `FreeLoadedImage`, `Sleep(5000)`.
void WindowMoviePlayer::showImage(const std::string& file, int milliseconds) {
  if (quit_) return;
  SDL_GPUTexture* texture = nullptr;
  int width = 0, height = 0;
  if (auto bytes = files_.read(file); !bytes.ok()) {
    spdlog::warn("Splash: {}: {}", file, bytes.error());
  } else if (auto image = formats::parseBmp(bytes.value()); !image.ok()) {
    spdlog::warn("Splash: {}: {}", file, image.error());
  } else {
    width = image.value().width;
    height = image.value().height;
    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    info.width = static_cast<Uint32>(width);
    info.height = static_cast<Uint32>(height);
    info.layer_count_or_depth = 1;
    info.num_levels = 1;
    texture = SDL_CreateGPUTexture(gpu_, &info);
    SDL_GPUTransferBufferCreateInfo transferInfo{};
    transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    transferInfo.size = static_cast<Uint32>(width * height * 4);
    SDL_GPUTransferBuffer* transfer = texture ? SDL_CreateGPUTransferBuffer(gpu_, &transferInfo) : nullptr;
    void* mapped = transfer ? SDL_MapGPUTransferBuffer(gpu_, transfer, false) : nullptr;
    if (mapped == nullptr) {
      spdlog::warn("Splash: {}: {}", file, SDL_GetError());
      if (texture) SDL_ReleaseGPUTexture(gpu_, texture), texture = nullptr;
    } else {
      std::memcpy(mapped, image.value().pixels.data(), transferInfo.size);
      SDL_UnmapGPUTransferBuffer(gpu_, transfer);
      SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(gpu_);
      SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
      SDL_GPUTextureTransferInfo src{};
      src.transfer_buffer = transfer;
      SDL_GPUTextureRegion dst{};
      dst.texture = texture;
      dst.w = info.width;
      dst.h = info.height;
      dst.d = 1;
      SDL_UploadToGPUTexture(copy, &src, &dst, false);
      SDL_EndGPUCopyPass(copy);
      SDL_SubmitGPUCommandBuffer(cmd);
    }
    if (transfer) SDL_ReleaseGPUTransferBuffer(gpu_, transfer);
  }
  spdlog::info("Splash: {}: {} x {}, {} ms", file, width, height, milliseconds);
  // Deviation: a key or gamepad button skips the wait (read like a video, `MoviePoll::StopOnly`; a key held since the previous
  // video must be released first). The original `Sleep`s.
  bool introPlayed = false;
  game::MovieRun wait(game::MoviePoll::StopOnly, true, introPlayed);
  const double end = nowSeconds() + milliseconds / 1000.0;
  while (!quit_ && wait.playing && nowSeconds() < end) {
    SDL_Event ev;
    while (SDL_PollEvent(&ev))
      if (ev.type == SDL_EVENT_QUIT) quit_ = true;
    wait.input(game::movieStopCode(dikKeyboardState(), game::joystickAnyButton(gamepadState())));
    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(gpu_);
    SDL_GPUTexture* swapchain = nullptr;
    Uint32 targetWidth = 0, targetHeight = 0;
    if (SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window_, &swapchain, &targetWidth, &targetHeight) && swapchain) {
      if (texture == nullptr) {
        SDL_GPUColorTargetInfo target{};
        target.texture = swapchain;
        target.load_op = SDL_GPU_LOADOP_CLEAR;
        target.store_op = SDL_GPU_STOREOP_STORE;
        target.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
        SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &target, 1, nullptr));
      } else {
        const game::MovieRect place = game::movieDestination(width, height, static_cast<int>(targetWidth), static_cast<int>(targetHeight), widescreen && widescreen());
        SDL_GPUBlitInfo blit{};
        blit.source.texture = texture;
        blit.source.w = static_cast<Uint32>(width);
        blit.source.h = static_cast<Uint32>(height);
        blit.destination.texture = swapchain;
        blit.destination.x = static_cast<Uint32>(place.x);
        blit.destination.y = static_cast<Uint32>(place.y);
        blit.destination.w = static_cast<Uint32>(place.width);
        blit.destination.h = static_cast<Uint32>(place.height);
        blit.load_op = place.width == static_cast<int>(targetWidth) ? SDL_GPU_LOADOP_DONT_CARE : SDL_GPU_LOADOP_CLEAR;
        blit.filter = SDL_GPU_FILTER_LINEAR;
        SDL_BlitGPUTexture(cmd, &blit);
      }
    }
    SDL_SubmitGPUCommandBuffer(cmd);
    SDL_Delay(16);
  }
  if (!wait.playing) spdlog::info("Splash: {}: skipped", file);
  SDL_WaitForGPUIdle(gpu_);
  if (texture) SDL_ReleaseGPUTexture(gpu_, texture);
}

}  // namespace omikron::debug
