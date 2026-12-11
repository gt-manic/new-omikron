#include "debug/game_view.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <span>
#include <utility>

#include "core/game_locator.h"
#include "core/version.h"
#include "debug/app_window.h"
#include "debug/dinput_keys.h"
#include "debug/gamepad.h"
#include "debug/gpu_upload.h"
#include "game/display_modes.h"
#include "game/save_thumbnail.h"
#include "render/cpu_pipeline.h"
#include "render/billboards.h"
#include "render/crowd.h"
#include "render/day_cycle.h"
#include "render/draw_list.h"
#include "render/grayscale.h"
#include "render/world_scene.h"

namespace omikron::debug {

namespace {

// System uptime in microseconds (`timeGetTime`: since machine boot).
uint64_t systemUptimeUs() { return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }

double nowMs() { return static_cast<double>(SDL_GetPerformanceCounter()) * 1000.0 / static_cast<double>(SDL_GetPerformanceFrequency()); }

double percentile(std::vector<double> v, double p) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  return v[std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size() - 1) + 0.5))];
}

}  // namespace

void GameView::setTiming(FrameTiming::Mode mode, std::optional<uint32_t> seed) {
  timing_.configure(mode, systemUptimeUs());
  seed_ = seed;
}

bool GameView::loadRecording(const std::filesystem::path& directory) {
  auto recording = SessionRecording::load(directory);
  if (!recording.ok()) {
    error_ = recording.error();
    return false;
  }
  recording_ = std::move(recording.value());
  recordingDirectory_ = directory;
  const RecordHeader& header = recording_->header();
  spdlog::info("Replay: {} frames recorded by {} ({}), seed {}", recording_->lastFrame(), header.engineVersion, header.measured ? "measured dt" : "dt = 1", header.seed);
  if (header.engineVersion != engineVersion()) spdlog::warn("Replay: this engine is {}, the game may diverge from the recording", engineVersion());
  return true;
}

// Replays run on copies: a save made during the recording is redone without touching the user's files or the recording.
bool GameView::prepareReplayFiles() {
  std::error_code ec;
  replayFiles_ = std::filesystem::temp_directory_path(ec) / ("new-omikron-rejeu-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(replayFiles_, ec);
  for (const char* name : {SessionRecorder::kSaveName, SessionRecorder::kSettingsName}) {
    if (ec) break;
    if (std::filesystem::exists(recordingDirectory_ / name)) std::filesystem::copy_file(recordingDirectory_ / name, replayFiles_ / name, ec);
  }
  if (ec) {
    error_ = "Replay: " + ec.message();
    return false;
  }
  std::filesystem::permissions(replayFiles_ / SessionRecorder::kSaveName, std::filesystem::perms::owner_write, std::filesystem::perm_options::add, ec);
  return true;
}

// The `--record` directory: copies of `GAMES` and the engine settings, then the trace; before the first frame.
bool GameView::startRecording() {
  RecordHeader header;
  header.engineVersion = engineVersion();
  header.measured = !timing_.deterministic();
  header.finishOnExactEnd = session_->characters().finishOnExactEnd;
  header.startTimeMs = session_->world().elapsedMs;
  header.seed = seed_.value_or(header.startTimeMs);
  header.slot = autoSlot_;
  auto recorder = SessionRecorder::create(recordDirectory_, header);
  if (!recorder.ok()) {
    error_ = recorder.error();
    return false;
  }
  std::error_code ec;
  if (const std::filesystem::path save = session_->saveFilePath(); std::filesystem::exists(save)) std::filesystem::copy_file(save, recordDirectory_ / SessionRecorder::kSaveName, ec);
  if (ec) {
    error_ = "Record: GAMES: " + ec.message();
    return false;
  }
  if (auto settings = game::loadEngineSettings(engineSettingsFile_); settings.ok()) {
    settings.value().gameDir.clear();  // machine-specific
    std::string problem;
    if (!game::saveEngineSettings(recordDirectory_ / SessionRecorder::kSettingsName, settings.value(), &problem)) {
      error_ = problem;
      return false;
    }
  }
  recorder_ = std::move(recorder.value());
  spdlog::info("Record: into {}", pathToUtf8(recordDirectory_));
  return true;
}

FrameDigest GameView::digest() {
  FrameDigest d;
  d.random = session_->random().state();
  if (const auto& chain = session_->graph().chain(); !chain.empty()) d.area = static_cast<uint32_t>(chain.front());
  if (const game::Perso* player = session_->persos().player())
    d.player = {std::bit_cast<uint32_t>(player->position[0]), std::bit_cast<uint32_t>(player->position[1]), std::bit_cast<uint32_t>(player->position[2]), std::bit_cast<uint32_t>(player->yaw)};
  return d;
}

// Checks the frame just finished against the recording; logs the first divergence.
void GameView::checkReplay() {
  if (const std::optional<FrameDigest> expected = recording_->digest(frame_)) {
    const FrameDigest got = digest();
    if (got == *expected) {
      if (!replayDiverged_) ++replayIdentical_;
    } else if (!replayDiverged_) {
      replayDiverged_ = true;
      const auto f = [](uint32_t bits) { return std::bit_cast<float>(bits); };
      spdlog::warn("Replay: divergence at frame {}: rand {:08x} (recorded {:08x}), area {} ({}), player {} {} {} yaw {} ({} {} {} yaw {})", frame_, got.random, expected->random, got.area, expected->area,
                   f(got.player[0]), f(got.player[1]), f(got.player[2]), f(got.player[3]), f(expected->player[0]), f(expected->player[1]), f(expected->player[2]), f(expected->player[3]));
    }
  }
  if (frame_ == recording_->lastFrame())
    spdlog::info("Replay: end of recording at frame {}, {}", frame_, replayDiverged_ ? "divergence above after " + std::to_string(replayIdentical_) + " identical frames" : "all identical");
}

void GameView::typeCharacter(char c) {
  if (recording_) return;  // the recording's characters are used
  if (recorder_ && session_->capturingChars()) pendingChars_.push_back(c);
  session_->typeCharacter(c);
}

bool GameView::init(SDL_GPUDevice* gpu, SDL_Window* window, const std::filesystem::path& gameDir, int slot, const std::string& saveFile, bool skipIntro, bool splash) {
  gpu_ = gpu;
  window_ = window;
  colorFormat_ = SDL_GetGPUSwapchainTextureFormat(gpu, window);
  if (gameDir.empty()) {
    error_ = "Game view: no game installation given";
    return false;
  }
  files_.emplace(gameDir);
  auto session = game::GameSession::create(*files_);
  if (!session.ok()) {
    error_ = session.error();
    return false;
  }
  session_ = std::move(session.value());
  // At exactly `dt` = 1.0 the original loses the last key's step at clip loops (walking stalls a frame); a measured `dt` never
  // hits it. Deviation: deterministic mode fixes it, except in replays (`loadReplay`).
  session_->characters().finishOnExactEnd = recording_ ? recording_->header().finishOnExactEnd : timing_.deterministic();
  session_->enableUiDrawing(true);
  if (!audio_.open(session_->audio().device())) spdlog::warn("Audio: continuing without sound");
  textures_ = std::make_unique<ModelTextures>(gpu, *files_);
  areaSource_ = std::make_unique<game::GameSceneSource>(*files_);
  renderersReady_ = true;
  if (std::string e; !ui_.init(gpu, colorFormat_, &e)) {
    error_ = e;
    renderersReady_ = false;
  }
  for (O3deRenderer& r : renderers_) {
    std::string e;
    if (!r.init(gpu, colorFormat_, O3deRenderer::kOriginalDepthFormat, &e)) {
      error_ = e;
      renderersReady_ = false;
    }
  }
  if (std::string e; !(ssaoReady_ = ssao_.init(gpu, colorFormat_, &e))) spdlog::warn("{}: running without ambient occlusion", e);
  if (std::string e; !(filmGrainReady_ = filmGrain_.init(gpu, colorFormat_, &e))) spdlog::warn("{}: running without film grain", e);
  autoSlot_ = recording_ ? recording_->header().slot : slot;
  if (recording_) {
    if (!prepareReplayFiles()) return false;
    session_->setSaveFile(replayFiles_ / SessionRecorder::kSaveName);
  } else if (!saveFile.empty()) {
    session_->setSaveFile(saveFile);
  }
  // Options Video page: screen sizes, GPU driver, window size. Saving writes the `IAM\GAMES` header (resolution reread at launch).
  game::GameSession::DisplayControl display;
  display.modes = [window] {
    int desktopWidth = 0, desktopHeight = 0;
    const std::vector<std::pair<int, int>> sizes = windowDisplaySizes(window, &desktopWidth, &desktopHeight);
    return game::selectDisplayModes(sizes, desktopWidth, desktopHeight);
  };
  display.apply = [window](int width, int height) { applyWindowResolution(window, width, height); };
  display.fullscreen = [window](bool fullscreen) { SDL_SetWindowFullscreen(window, fullscreen); };
  display.deviceName = [gpu] { return gpuDriverName(gpu); };
  display.msaaSupported = [this](int samples) { return msaaSupported(samples); };
  session_->setDisplayControl(std::move(display));
  game::GameSession::InputControl input;
  input.firstPressedButton = [this](int deviceMask, uint32_t& code) { return firstPressedButton(deviceMask, code); };
  session_->setInputControl(std::move(input));
  // Engine-only settings live in the user's preferences directory (macOS: `~/Library/Application Support/Omikron/new-omikron/`),
  // not in the installation.
  if (char* prefs = SDL_GetPrefPath("Omikron", "new-omikron")) {
    engineSettingsFile_ = std::filesystem::path(prefs) / "engine.ini";
    SDL_free(prefs);
  }
  if (recording_) engineSettingsFile_ = replayFiles_ / SessionRecorder::kSettingsName;
  if (!engineSettingsFile_.empty()) session_->setEngineSettingsFile(engineSettingsFile_);
  session_->enableSettingsWriteBack(true);
  session_->enableSaveWriteBack(true);  // `SaveCurrentGameToSlot` & co write `IAM\GAMES` (the `--save` one, else the installation's)
  if (seed_) session_->random().setSeedOverride(*seed_);
  session_->world().elapsedMs = timing_.timeMs(0, systemUptimeUs());  // `srand(GetElapsedTime())` (`SeedScenarioStart`)
  if (recording_) {
    session_->world().elapsedMs = recording_->header().startTimeMs;
    session_->random().setSeedOverride(recording_->header().seed);
  } else if (!recordDirectory_.empty() && !startRecording()) {
    return false;
  }
  session_->start();
  timing_.setFrameRate(session_->engineSettings().frameRate);  // settings are read by `start`
  if (recording_)
    spdlog::info("Clock: from the recording");
  else if (timing_.deterministic())
    spdlog::info("Clock: deterministic (dt = 1, seed {})", seed_.value_or(session_->world().elapsedMs));
  else
    spdlog::info("Clock: original (measured dt, {} fps, seed {})", timing_.frameRate(), seed_.value_or(session_->world().elapsedMs));
  spdlog::info("Engine settings: filtering {}, supersampling {}x, MSAA {}x", session_->engineSettings().textureFilter == game::EngineSettings::TextureFilter::Nearest ? "nearest" : "bilinear",
               session_->engineSettings().supersampling, session_->engineSettings().msaa);
  if (const game::GameSettings& settings = session_->settings(); settings.screenWidth != 0 && settings.screenHeight != 0) applyWindowResolution(window, settings.screenWidth, settings.screenHeight);  // `g_dwScreenResolution`
  movies_ = std::make_unique<WindowMoviePlayer>(gpu, window, *files_);
  movies_->clearColor = [this] { return std::array<float, 3>{clearColor_[0], clearColor_[1], clearColor_[2]}; };
  movies_->widescreen = [this] { return session_->engineSettings().widescreen; };
  session_->setMoviePlayer(movies_.get());
  session_->setSkipIntro(skipIntro);
  session_->playStartupMovies(splash);  // `GameStartup`: after `Initialize3DEngine`, before `MainLoop`
  return true;
}

void GameView::shutdown() {
  if (recorder_) spdlog::info("Record: {} frames in {}", recorder_->frames(), pathToUtf8(recordDirectory_));
  recorder_.reset();
  if (!replayFiles_.empty()) {
    std::error_code ec;
    std::filesystem::remove_all(replayFiles_, ec);
    replayFiles_.clear();
  }
  if (measured_.frames > 1 && measured_.lastUs > measured_.firstUs) {
    const double seconds = static_cast<double>(measured_.lastUs - measured_.firstUs) / 1e6;
    spdlog::info("Clock: {} frames in {:.1f} s ({:.2f} per second), mean dt {:.3f} ({:.2f} to {:.2f}), game time {:.1f} %", measured_.frames, seconds, measured_.frames / seconds, measured_.sum / measured_.frames,
                 measured_.minimum, measured_.maximum, measured_.sum / 30.0 / seconds * 100.0);
  }
  for (O3deRenderer& r : renderers_) r.shutdown();
  for (O3deRenderer& r : layerRenderers_) r.shutdown();
  ssao_.shutdown();
  filmGrain_.shutdown();
  if (linearDepth_) SDL_ReleaseGPUTexture(gpu_, linearDepth_), linearDepth_ = nullptr;
  layerRenderers_.clear();
  preparedLayers_.clear();
  ui_.shutdown();
  textures_.reset();
  if (depth_) SDL_ReleaseGPUTexture(gpu_, depth_), depth_ = nullptr;
  if (worldHi_) SDL_ReleaseGPUTexture(gpu_, worldHi_), worldHi_ = nullptr;
  if (worldMid_) SDL_ReleaseGPUTexture(gpu_, worldMid_), worldMid_ = nullptr;
  if (depthHi_) SDL_ReleaseGPUTexture(gpu_, depthHi_), depthHi_ = nullptr;
  if (colorMs_) SDL_ReleaseGPUTexture(gpu_, colorMs_), colorMs_ = nullptr;
  if (depthMs_) SDL_ReleaseGPUTexture(gpu_, depthMs_), depthMs_ = nullptr;
  if (linearDepthMs_) SDL_ReleaseGPUTexture(gpu_, linearDepthMs_), linearDepthMs_ = nullptr;
  if (canvas_) SDL_ReleaseGPUTexture(gpu_, canvas_), canvas_ = nullptr;
  if (scratch_) SDL_ReleaseGPUTexture(gpu_, scratch_), scratch_ = nullptr;
  if (benchTarget_) SDL_ReleaseGPUTexture(gpu_, benchTarget_), benchTarget_ = nullptr;
  if (thumbnailDownload_) SDL_ReleaseGPUTransferBuffer(gpu_, thumbnailDownload_), thumbnailDownload_ = nullptr;
  audio_.close();
  if (session_) session_->setMoviePlayer(nullptr);
  movies_.reset();
  session_.reset();
}

// Logical inputs: bit k if the key bound to action k of the current family is down (`g_dwInputConfigIndex`: 0 adventure, 1 swim,
// 2 shoot, 3 fight; pause switches to adventure for its menu), or if the gamepad gives it (`game::joystickInputMask`).
uint32_t GameView::inputMask() const {
  const bool* keys = SDL_GetKeyboardState(nullptr);
  uint32_t mask = 0;
  const auto& bindings = session_->settings().keyboardBindings;
  const size_t family = static_cast<size_t>(std::clamp(session_->characterHost().inputConfigIndex(), 0, 3)) * game::GameSettings::kActionsPerFamily;
  for (size_t action = 0; action < game::GameSettings::kActionsPerFamily; ++action) {
    const SDL_Scancode sc = scancodeOfDik(bindings[family + action]);
    if (sc != SDL_SCANCODE_UNKNOWN && keys[sc]) mask |= 1u << action;
  }
  const std::span<const uint32_t> joystick = std::span<const uint32_t>(session_->settings().joystickBindings).subspan(family, game::GameSettings::kActionsPerFamily);
  const game::JoystickState pad = gamepadState(game::leftStickDeadZone(session_->engineSettings().leftStickSensitivity));
  mask |= session_->rightStickAimActive() ? game::joystickTwinStickMask(pad, joystick) : game::joystickInputMask(pad, joystick);
  return mask;
}

// Mouse part: a mouse event whose id is bound to action k sets `g_abInputButtonState[k]` like a key; `PollInputState` (menus,
// `g_dwPolledInputState`) only reads keyboard and gamepad. The original reads events, here the per-frame button state: a click
// shorter than a frame is missed, as a press and release read in the same original call would be.
uint32_t GameView::mouseButtonMask() const {
  ORIG_ADDR(0x0043d920);  // PollInputDevices
  const SDL_MouseButtonFlags buttons = SDL_GetMouseState(nullptr, nullptr);
  const auto& bindings = session_->settings().mouseBindings;
  const size_t family = static_cast<size_t>(std::clamp(session_->characterHost().inputConfigIndex(), 0, 3)) * game::GameSettings::kActionsPerFamily;
  uint32_t mask = 0;
  for (size_t action = 0; action < game::GameSettings::kActionsPerFamily; ++action) {
    const uint32_t b = bindings[family + action];
    if (b < 0x0C || b > 0x0F) continue;
    static constexpr SDL_MouseButtonFlags kButton[4] = {SDL_BUTTON_LMASK, SDL_BUTTON_RMASK, SDL_BUTTON_MMASK, SDL_BUTTON_X1MASK};
    if (buttons & kButton[b - 0x0C]) mask |= 1u << action;
  }
  return mask;
}

void GameView::step(uint64_t uptimeUs) {
  if (!session_) return;
  if (autoSlot_ >= 0 && !started_ && session_->loadSlotFromStartMenu(autoSlot_)) {
    started_ = true;
    loadedFrame_ = frame_;
    spdlog::info("Game view: frame {}: save {} requested from the start menu", frame_, autoSlot_);
  }
  if (forceFade_ && started_ && frame_ == loadedFrame_ + 150) {  // menu hands over ~100; `SwapActiveScene` resets fades, load flash blocks them to ~135
    session_->screenFade().setMode(1);
    const bool armed = session_->screenFade().beginColorFade(0x336699, 60, 0);
    spdlog::info("Game view: frame {}: --force-fade: curtain closed, blue fade {} (previous type: {})", frame_, armed ? "armed" : "refused", session_->screenFade().type());
  }
  if (forceFadeNoise_ && started_ && !session_->screenFadeNoise().active()) session_->armFadeNoise();
  if (forceWeather_ && started_ && session_->weather().state() == game::Weather::kClear)  // after the first pass (4 -> 0) drew the field
    session_->weather().restore(game::Weather::kSnow, session_->world().elapsedTime(), 0x3FFFFFFF, 200);
  if (speechQueued_ && started_ && frame_ >= loadedFrame_ + speechDelay_) {
    speechQueued_ = false;
    const int slot = speechSlot_ >= 0 ? speechSlot_ : session_->persos().activeSceneIndex;
    spdlog::info("Game view: frame {}: --speak: character {} says {}", frame_, slot, speechFile_);
    session_->startSpeech(slot, speechFile_);
  }
  if (tagMessageId_ >= 0 && started_ && frame_ >= loadedFrame_ + tagMessageDelay_) {
    const int32_t args[] = {tagMessageId_};
    spdlog::info("Game view: frame {}: --tag-message: DisplayTagMessage({})", frame_, tagMessageId_);
    session_->displayTagMessage(args);
    tagMessageId_ = -1;
  }
  if (openScreen_ >= 0 && started_ && frame_ >= loadedFrame_ + openScreenDelay_) {
    session_->i2d().open(openScreen_);
    openScreen_ = -1;
  }
  uint32_t mask = ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureKeyboard ? 0u : inputMask();
  // `FlushInputBuffers`: what is held at the flush is ignored until released (`game::HeldInputFilter`).
  uint32_t mouse = mouseButtonMask();
  const uint32_t allowed = heldFilter_.apply(session_->inputFlushes(), mask | mouse);
  mask &= allowed;
  mouse &= allowed;
  const TraceInputFrame* replayed = replay_ ? replay_->frame(frame_ + 1) : nullptr;  // the frame about to run is frame_ + 1, as in the trace
  if (replay_) {
    if (replayed && replayed->hasPolledInput) replayPolled_ = replayed->polledInput;
    mask = replayPolled_;
  }
  if (scriptedIndex_ < scripted_.size() && started_ && frame_ >= loadedFrame_ + 60) {  // 1.5 s after the load: the game has settled
    mask = scripted_[scriptedIndex_].first;
    if (++scriptedUsed_ >= scripted_[scriptedIndex_].second) {
      ++scriptedIndex_;
      scriptedUsed_ = 0;
    }
  }
  if (recording_) {
    input_ = recording_->frame(frame_ + 1);
    mask = input_.polledInput;
  }
  const bool scriptedEscape = (mask & kScriptedEscape) != 0;  // `--hold 0x80000000 1`: Escape during this frame
  mask &= ~kScriptedEscape;
  game::GameCharacterHost& host = session_->characterHost();
  if (recording_) {
    host.inputs.assign(16, input_.polledDevices);
  } else if (replayed && !replayed->polls.empty()) {  // the values the original read, in call order
    host.inputs.clear();
    for (const auto& [rank, polled] : replayed->polls) host.inputs.push_back(polled);
  } else {
    // The original reads 16 values per frame (`PollInputDevices`): keyboard and mouse buttons (not the latter in `g_dwPolledInputState`).
    const bool live = !replay_ && !(scriptedIndex_ < scripted_.size() && started_ && frame_ >= loadedFrame_ + 60);
    host.inputs.assign(16, live ? (mask | mouse) : mask);
  }
  if (replay_) {
    host.mouse.clear();
    if (replayed)
      for (const auto& [rank, dx, dy] : replayed->mouse) host.mouse.emplace_back(dx, dy);
  } else {
    // Relative `GetDeviceState`: motion accumulated since the last frame goes to the first read (free look, shooting), later reads
    // in the frame get 0. Unread motion is kept.
    ORIG_ADDR(0x0043d870);  // GetMouseDeltas
    // `RotateCameraByMouse`: yaw is proportional to motion, pitch to motion x `dt`. Deviation: at 60 fps (not in the original) mouse
    // pitch is doubled to keep its sensitivity, and stick yaw, one motion per frame, halved.
    const float rateScale = static_cast<float>(timing_.frameRate()) / static_cast<float>(FrameTiming::kOriginalFrameRate);
    const bool scripted = scriptedIndex_ < scripted_.size() && started_ && frame_ >= loadedFrame_ + 60;
    const bool imguiInput = ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureKeyboard;
    if (!recording_ && !scripted && !imguiInput && session_->rightStickAimActive()) {  // Deviation: right-stick aim adds mouse motion
      const game::JoystickState pad = gamepadState();
      const game::StickLook look = game::stickLookDelta(pad.rightX, pad.rightY, game::rightStickGain(session_->engineSettings().rightStickSensitivity));
      mouseX_ += static_cast<float>(look.dx) / rateScale;
      mouseY_ += static_cast<float>(look.dy);
    }
    int dx = static_cast<int>(mouseX_), dy = static_cast<int>(mouseY_);
    mouseX_ -= static_cast<float>(dx);
    mouseY_ -= static_cast<float>(dy);
    if (recording_) dx = input_.mouseX, dy = input_.mouseY;
    input_.mouseX = dx;
    input_.mouseY = dy;
    if (dx != 0 || dy != 0) {
      if (host.mouse.empty()) host.mouse.emplace_back(dx, dy);
      else host.mouse.front() = {host.mouse.front().first + dx, host.mouse.front().second + dy};
    }
  }
  session_->characters().globals.polledInput = mask;
  if (!recording_) {
    input_.polledInput = mask;
    input_.polledDevices = host.inputs.empty() ? mask : host.inputs.front();
    input_.escape = replay_ ? (replayed && replayed->escape) : (escapeDown_ || scriptedEscape);
    input_.startButton = !replay_ && !(ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureKeyboard) && (gamepadState().buttons[game::kGamepadStartButton] & 0x80) != 0;
    input_.timeMs = timing_.timeMs(frame_ + 1, uptimeUs);  // `timeGetTime`, read once per frame
    input_.delta = timing_.delta();
    input_.characters = std::exchange(pendingChars_, {});
  } else {
    for (const char typed : input_.characters) session_->typeCharacter(typed);
  }
  session_->setEscapeKey(input_.escape);
  session_->setStartButton(input_.startButton);
  session_->world().elapsedMs = input_.timeMs;
  if (recorder_) recorder_->beginFrame(frame_ + 1, input_);
  replayRands_ = replayed;
  if (replayed) replayRandUsed_.assign(replayed->rands.size(), false);
  if (!timing_.deterministic()) {
    const float dt = input_.delta;
    if (measured_.frames++ == 0) measured_.firstUs = uptimeUs, measured_.minimum = measured_.maximum = dt;
    measured_.lastUs = uptimeUs;
    measured_.sum += dt;
    measured_.minimum = std::min(measured_.minimum, dt);
    measured_.maximum = std::max(measured_.maximum, dt);
  }
  session_->frame(input_.delta);
  timing_.endFrame(uptimeUs, session_->speechClock(), session_->characters().globals.gameplaySuspended);
  replayRands_ = nullptr;
  ++frame_;
  if (recorder_) {
    recorder_->endFrame(digest());
    if (!recorder_->ok() && !std::exchange(recordFailed_, true)) spdlog::error("Record: write failed at frame {}, the rest is lost", frame_);
  }
  if (recording_) checkReplay();
  if (const bool suspended = session_->characters().globals.gameplaySuspended; suspended != suspended_) {  // pause screen 0x1F
    suspended_ = suspended;
    spdlog::info("Game view: frame {}: game {}", frame_, suspended ? "suspended (pause)" : "resumed");
  }
  shownEnv_ = env_;  // rendering gets the values before the advance (`RenderGameFrame` passes then advances them)
  env_.advance(session_->lastFrameDelta());  // zero during pause: color wave and cloud scroll stop with the game
}

void GameView::update(float frameMs) {
  if (!session_) return;
  if (paused_) {
    timing_.interrupt();
    return;
  }
  // `EnableKeyboardCharCapture` / `DisableKeyboardCharCapture`: SDL only produces typed characters (`WM_CHAR`) during text input.
  if (window_ != nullptr && session_->capturingChars() != SDL_TextInputActive(window_)) {
    if (session_->capturingChars())
      SDL_StartTextInput(window_);
    else
      SDL_StopTextInput(window_);
  }
  timing_.setFrameRate(session_->engineSettings().frameRate);
  const int steps = timing_.stepsDue(frameMs);
  for (int i = 0; i < steps; ++i) step(systemUptimeUs());
}

void GameView::advance(uint32_t frames) {
  for (uint32_t i = 0; i < frames; ++i) {
    step(0);  // virtual clock: system time is not read
    if (frame_ % 100 == 0 && session_ && !session_->errors().empty()) spdlog::warn("Game view: error: {}", session_->errors().front());
    if (frame_ % 100 == 0 && session_)
      spdlog::info("Game view: frame {}: start menu {}, chain of {} scene(s) (area {}), player {}, camera mode {}, {} error(s)", frame_, session_->i2d().slotPresent(0x1D) ? "open" : "closed", session_->graph().chain().size(),
                   session_->graph().chain().empty() ? -1 : static_cast<int>(session_->graph().chain().front()), session_->persos().player() ? "present" : "absent", session_->camera().current().mode, session_->errors().size());
  }
}

void GameView::handleEvent(const SDL_Event& ev) {
  if (ev.type == SDL_EVENT_MOUSE_MOTION) {
    mouseX_ += ev.motion.xrel;
    mouseY_ += ev.motion.yrel * static_cast<float>(timing_.frameRate()) / static_cast<float>(FrameTiming::kOriginalFrameRate);  // see `step`
  }
  // Whatever switched the window (the "Fullscreen" option, F11, the window's own controls), the option follows.
  if (session_ && (ev.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || ev.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN))
    session_->windowFullscreenChanged(ev.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN);
  if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE && !ev.key.repeat) escapeDown_ = true;
  if (ev.type == SDL_EVENT_KEY_UP && ev.key.key == SDLK_ESCAPE) escapeDown_ = false;
  // `HandleGameWindowMessage` (0x438c00), `WM_CHAR`: the typed ANSI character, repeats included. SDL gives UTF-8: Latin-1 letters
  // are kept as one byte (code page 1252), others dropped; control keys come separately (Backspace, Tab, Enter, Escape).
  if (!session_ || (ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureKeyboard)) return;
  if (ev.type == SDL_EVENT_TEXT_INPUT && ev.text.text != nullptr) {
    const auto* p = reinterpret_cast<const unsigned char*>(ev.text.text);
    while (*p != 0) {
      uint32_t codepoint = *p++;
      if (codepoint >= 0xC0 && codepoint < 0xE0 && (*p & 0xC0) == 0x80) {
        codepoint = ((codepoint & 0x1F) << 6) | (*p++ & 0x3F);
      } else if (codepoint >= 0x80) {
        while ((*p & 0xC0) == 0x80) ++p;  // outside the code page: dropped
        continue;
      }
      if (codepoint >= 0x20 && codepoint != 0x7F) typeCharacter(static_cast<char>(codepoint));
    }
  }
  if (ev.type == SDL_EVENT_KEY_DOWN) {
    switch (ev.key.key) {
      case SDLK_BACKSPACE: typeCharacter('\b'); break;
      case SDLK_TAB: typeCharacter('\t'); break;
      case SDLK_RETURN:
      case SDLK_KP_ENTER: typeCharacter('\r'); break;
      case SDLK_ESCAPE: typeCharacter('\x1b'); break;
      default: break;
    }
  }
}

// `GetFirstPressedButton` reads one device: keyboard (1) gives the lowest DirectInput code down, mouse (2) 0x0C / 0x0D / 0x0E for
// left / right / middle, gamepad (4) 0x30 + button or 0 / 4 by dominant axis. The mouse test is on byte 12 of `DIMOUSESTATE`
// (`rgbButtons`); decompilers wrongly show it as `lX`.
bool GameView::firstPressedButton(int deviceMask, uint32_t& code) {
  code = 0;
  if (recording_) {
    const auto hit = std::find_if(input_.buttons.begin(), input_.buttons.end(), [&](const auto& b) { return b.first == static_cast<uint32_t>(deviceMask); });
    if (hit == input_.buttons.end()) return false;
    code = hit->second;
    input_.buttons.erase(hit);
    return true;
  }
  const bool pressed = liveFirstPressedButton(deviceMask, code);
  if (pressed && recorder_) recorder_->button(static_cast<uint32_t>(deviceMask), code);
  return pressed;
}

bool GameView::liveFirstPressedButton(int deviceMask, uint32_t& code) const {
  ORIG_ADDR(0x0043e360);  // GetFirstPressedButton
  code = 0;
  if (replay_ || (ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureKeyboard)) return false;
  if (deviceMask == 1) {
    const bool* keys = SDL_GetKeyboardState(nullptr);
    for (uint32_t dik = 0; dik < 0x100; ++dik) {
      const SDL_Scancode sc = scancodeOfDik(dik);
      if (sc != SDL_SCANCODE_UNKNOWN && keys[sc]) {
        code = dik;
        return true;
      }
    }
  } else if (deviceMask == 2) {
    const SDL_MouseButtonFlags buttons = SDL_GetMouseState(nullptr, nullptr);
    static constexpr SDL_MouseButtonFlags kButton[3] = {SDL_BUTTON_LMASK, SDL_BUTTON_RMASK, SDL_BUTTON_MMASK};
    for (uint32_t b = 0; b < 3; ++b) {
      if (buttons & kButton[b]) {
        code = 0x0C + b;
        return true;
      }
    }
  } else if (deviceMask == 4) {
    return game::joystickFirstPressedButton(gamepadState(game::leftStickDeadZone(session_->engineSettings().leftStickSensitivity)), code);
  }
  return false;
}

void GameView::ensureNoiseTextures(uint32_t width, uint32_t height) {
  if (canvas_ && scratch_ && noiseTexturesWidth_ == width && noiseTexturesHeight_ == height) return;
  if (canvas_) SDL_ReleaseGPUTexture(gpu_, canvas_), canvas_ = nullptr;
  if (scratch_) SDL_ReleaseGPUTexture(gpu_, scratch_), scratch_ = nullptr;
  SDL_GPUTextureCreateInfo info{};
  info.type = SDL_GPU_TEXTURETYPE_2D;
  info.format = colorFormat_;
  info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
  info.width = width;
  info.height = height;
  info.layer_count_or_depth = 1;
  info.num_levels = 1;
  canvas_ = SDL_CreateGPUTexture(gpu_, &info);
  info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
  scratch_ = SDL_CreateGPUTexture(gpu_, &info);
  noiseTexturesWidth_ = width;
  noiseTexturesHeight_ = height;
}

void GameView::ensureDepth(uint32_t width, uint32_t height) {
  if (depth_ && depthWidth_ == width && depthHeight_ == height) return;
  if (depth_) SDL_ReleaseGPUTexture(gpu_, depth_);
  SDL_GPUTextureCreateInfo info{};
  info.type = SDL_GPU_TEXTURETYPE_2D;
  info.format = O3deRenderer::kOriginalDepthFormat;
  info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
  info.width = width;
  info.height = height;
  info.layer_count_or_depth = 1;
  info.num_levels = 1;
  depth_ = SDL_CreateGPUTexture(gpu_, &info);
  depthWidth_ = width;
  depthHeight_ = height;
}

// Requested supersampling factor, halved while the target exceeds 16384 per side or 64 Mpixels (4K at 4x would need 1 GB).
int GameView::supersampleFactor(uint32_t width, uint32_t height) const {
  constexpr uint64_t kMaxSide = 16384, kMaxPixels = 64ull << 20;
  int factor = session_ ? session_->engineSettings().supersampling : 1;
  while (factor > 1 && (width * static_cast<uint64_t>(factor) > kMaxSide || height * static_cast<uint64_t>(factor) > kMaxSide ||
                        static_cast<uint64_t>(width) * height * static_cast<uint64_t>(factor * factor) > kMaxPixels))
    factor /= 2;
  return std::max(factor, 1);
}

// Supersampled color and depth at `factor` times the size, plus a 2x step at 4x: downsampling goes by halves, since a bilinear
// tap at each destination pixel center averages exactly 2 x 2 source pixels, which it no longer does at 4x.
bool GameView::ensureSupersampleTargets(uint32_t width, uint32_t height, int factor) {
  if (worldHi_ && depthHi_ && supersampleWidth_ == width && supersampleHeight_ == height && supersampleFactor_ == factor) return true;
  if (worldHi_) SDL_ReleaseGPUTexture(gpu_, worldHi_), worldHi_ = nullptr;
  if (worldMid_) SDL_ReleaseGPUTexture(gpu_, worldMid_), worldMid_ = nullptr;
  if (depthHi_) SDL_ReleaseGPUTexture(gpu_, depthHi_), depthHi_ = nullptr;
  supersampleWidth_ = supersampleHeight_ = 0;
  SDL_GPUTextureCreateInfo info{};
  info.type = SDL_GPU_TEXTURETYPE_2D;
  info.format = colorFormat_;
  info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
  info.width = width * static_cast<uint32_t>(factor);
  info.height = height * static_cast<uint32_t>(factor);
  info.layer_count_or_depth = 1;
  info.num_levels = 1;
  worldHi_ = SDL_CreateGPUTexture(gpu_, &info);
  if (factor == 4) {
    info.width = width * 2;
    info.height = height * 2;
    worldMid_ = SDL_CreateGPUTexture(gpu_, &info);
  }
  info.format = O3deRenderer::kOriginalDepthFormat;
  info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
  info.width = width * static_cast<uint32_t>(factor);
  info.height = height * static_cast<uint32_t>(factor);
  depthHi_ = SDL_CreateGPUTexture(gpu_, &info);
  if (!worldHi_ || !depthHi_ || (factor == 4 && !worldMid_)) {
    spdlog::warn("Supersampling {}x: targets not created ({}), frame without supersampling", factor, SDL_GetError());
    return false;
  }
  supersampleWidth_ = width;
  supersampleHeight_ = height;
  supersampleFactor_ = factor;
  return true;
}

// World-pass view depth for SSAO, at the color target's size.
bool GameView::ensureLinearDepth(uint32_t width, uint32_t height) {
  if (linearDepth_ && linearDepthWidth_ == width && linearDepthHeight_ == height) return true;
  if (linearDepth_) SDL_ReleaseGPUTexture(gpu_, linearDepth_), linearDepth_ = nullptr;
  SDL_GPUTextureCreateInfo info{};
  info.type = SDL_GPU_TEXTURETYPE_2D;
  info.format = O3deRenderer::kLinearDepthFormat;
  info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
  info.width = width;
  info.height = height;
  info.layer_count_or_depth = 1;
  info.num_levels = 1;
  linearDepth_ = SDL_CreateGPUTexture(gpu_, &info);
  linearDepthWidth_ = linearDepth_ ? width : 0;
  linearDepthHeight_ = linearDepth_ ? height : 0;
  if (!linearDepth_) spdlog::warn("SSAO: linear depth not created ({})", SDL_GetError());
  return linearDepth_ != nullptr;
}

// Whether every world-pass target supports `samples`, SSAO view depth included, so a menu choice also holds with SSAO on.
bool GameView::msaaSupported(int samples) const {
  const SDL_GPUSampleCount count = O3deRenderer::sampleCount(samples);
  return SDL_GPUTextureSupportsSampleCount(gpu_, colorFormat_, count) && SDL_GPUTextureSupportsSampleCount(gpu_, O3deRenderer::kOriginalDepthFormat, count) &&
         SDL_GPUTextureSupportsSampleCount(gpu_, O3deRenderer::kLinearDepthFormat, count);
}

// Requested MSAA count, halved while unsupported (a setting from another machine) or over 64 M samples (`worldWidth` x
// `worldHeight` already includes supersampling).
int GameView::msaaSamples(uint32_t worldWidth, uint32_t worldHeight) const {
  constexpr uint64_t kMaxSamples = 64ull << 20;
  int samples = session_ ? session_->engineSettings().msaa : 1;
  while (samples > 1 && (!msaaSupported(samples) || static_cast<uint64_t>(worldWidth) * worldHeight * static_cast<uint64_t>(samples) > kMaxSamples)) samples /= 2;
  return std::max(samples, 1);
}

// World-pass multisample targets: never sampled, only resolved at the end of the pass.
bool GameView::ensureMsaaTargets(uint32_t worldWidth, uint32_t worldHeight, int samples, bool linearDepth) {
  if (colorMs_ && depthMs_ && (!linearDepth || linearDepthMs_) && msaaWidth_ == worldWidth && msaaHeight_ == worldHeight && msaaSamples_ == samples) return true;
  if (colorMs_) SDL_ReleaseGPUTexture(gpu_, colorMs_), colorMs_ = nullptr;
  if (depthMs_) SDL_ReleaseGPUTexture(gpu_, depthMs_), depthMs_ = nullptr;
  if (linearDepthMs_) SDL_ReleaseGPUTexture(gpu_, linearDepthMs_), linearDepthMs_ = nullptr;
  msaaWidth_ = msaaHeight_ = 0;
  SDL_GPUTextureCreateInfo info{};
  info.type = SDL_GPU_TEXTURETYPE_2D;
  info.format = colorFormat_;
  info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
  info.width = worldWidth;
  info.height = worldHeight;
  info.layer_count_or_depth = 1;
  info.num_levels = 1;
  info.sample_count = O3deRenderer::sampleCount(samples);
  colorMs_ = SDL_CreateGPUTexture(gpu_, &info);
  if (linearDepth) {
    info.format = O3deRenderer::kLinearDepthFormat;
    linearDepthMs_ = SDL_CreateGPUTexture(gpu_, &info);
  }
  info.format = O3deRenderer::kOriginalDepthFormat;
  info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
  depthMs_ = SDL_CreateGPUTexture(gpu_, &info);
  if (!colorMs_ || !depthMs_ || (linearDepth && !linearDepthMs_)) {
    spdlog::warn("MSAA {}x: targets not created ({}), frame without MSAA", samples, SDL_GetError());
    return false;
  }
  msaaWidth_ = worldWidth;
  msaaHeight_ = worldHeight;
  msaaSamples_ = samples;
  spdlog::info("MSAA: {}x requested, {}x used ({} x {})", session_->engineSettings().msaa, samples, worldWidth, worldHeight);
  return true;
}

// Downsamples the supersampled world into `target` by halves.
void GameView::resolveSupersample(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, uint32_t width, uint32_t height) {
  const auto halve = [&](SDL_GPUTexture* from, uint32_t fromW, uint32_t fromH, SDL_GPUTexture* to, uint32_t toW, uint32_t toH) {
    SDL_GPUBlitInfo blit{};
    blit.source = {from, 0, 0, 0, 0, fromW, fromH};
    blit.destination = {to, 0, 0, 0, 0, toW, toH};
    blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
    blit.filter = SDL_GPU_FILTER_LINEAR;
    SDL_BlitGPUTexture(cmd, &blit);
  };
  if (supersampleFactor_ == 4) {
    halve(worldHi_, width * 4, height * 4, worldMid_, width * 2, height * 2);
    halve(worldMid_, width * 2, height * 2, target, width, height);
  } else {
    halve(worldHi_, width * 2, height * 2, target, width, height);
  }
}

// Runs the original's CPU pipeline for entry `entryIndex` (scenery, active scene's sky, shadows and crowd) and uploads the draws
// to `renderer`. False if the entry has no nodes or its area is unreadable.
bool GameView::prepareEntry(int entryIndex, const render::SceneView& baseView, const render::DrawListSettings& baseSettings, float frameWidth, float frameHeight, O3deRenderer& renderer, std::array<float, 3>* fogColorOut,
                            SceneStats* stats) {
  game::SceneGraph& graph = session_->graph();
  const game::SceneGraph::Entry& entry = graph.entry(entryIndex);
  if (entry.state == 0 || !entry.hasNodes) return false;
  auto found = areas_.find(entry.areaId);
  if (found == areas_.end()) {
    auto area = areaSource_->area(entry.areaId);
    if (!area.ok()) return false;
    found = areas_.emplace(entry.areaId, area.value()).first;
  }
  const formats::Area& area = *found->second;
  double mark = nowMs();
  const render::WorldEntryFrame world =
      render::buildWorldEntryFrame(*session_, entryIndex, area, baseView, baseSettings, shownEnv_, [&](const formats::ThreeDoModel& m) { return textures_->materials(m); });
  renderTimings_.submitMs += nowMs() - mark;
  if (!world.ok) return false;
  const render::SceneView& view = world.view;
  const render::AreaColors& colors = world.colors;
  const std::vector<render::DrawBatch>& batches = world.batches;
  O3deRenderer::Frame frame;
  frame.width = frameWidth;
  frame.height = frameHeight;
  frame.nearClip = view.nearClip;
  frame.farClip = view.farClip;
  frame.fogStart = view.nearBand;
  frame.fogEnd = view.farClip;
  const uint32_t fog = colors.fog;
  frame.fogColor[0] = static_cast<float>(fog & 0xff) / 255.0f;  // 0x00BBGGRR
  frame.fogColor[1] = static_cast<float>((fog >> 8) & 0xff) / 255.0f;
  frame.fogColor[2] = static_cast<float>((fog >> 16) & 0xff) / 255.0f;
  if (fogColorOut) std::copy(frame.fogColor, frame.fogColor + 3, fogColorOut->begin());  // before grayscale (clear color has its own table)
  frame.grayscale = baseSettings.grayscale;
  if (frame.grayscale) {  // `Render3DSceneBackend1`: g_dwFogColorRed = Green = Blue = luminance of scene+0x150
    const float l = static_cast<float>(render::luminance(fog & 0xff, (fog >> 8) & 0xff, (fog >> 16) & 0xff)) / 255.0f;
    frame.fogColor[0] = frame.fogColor[1] = frame.fogColor[2] = l;
  }
  mark = nowMs();
  renderer.upload(batches, frame);
  renderTimings_.uploadMs += nowMs() - mark;
  const bool worldRenderer = &renderer == &renderers_[0] || &renderer == &renderers_[1];  // not the UI 3D scenes
  if (worldRenderer && entryIndex == graph.activeEntry()) {  // SSAO uses the active scene's projection
    const render::Projection projection = render::setupCameraProjection(view);
    ssaoView_ = {frameWidth, frameHeight, projection.scaleX, projection.scaleY, projection.halfWidth, projection.halfHeight, view.nearBand, view.farClip * 0.6f};
  }
  if (stats) *stats = {entry.areaId, world.stats.objectsVisible, world.stats.trianglesQueued, batches.size(), world.stats.litObjects};
  return true;
}

// Prepares the frame's UI 3D scenes (`Ui2dSceneLayer`, `RenderSceneLayerCommand`), each in its own renderer (one per chain entry
// for the world scene). Vertices are in the UI logical screen space, like the 2D commands.
void GameView::prepareSceneLayers(uint32_t width, uint32_t height) {
  preparedLayers_.clear();
  if (!session_ || !renderersReady_) return;
  const int logicalW = ui_.logicalWidth(), logicalH = ui_.logicalHeight();
  const bool gray = grayscale();  // `g_pRender3DSceneFn` also serves the UI scenes
  size_t used = 0;
  const auto next = [&]() -> O3deRenderer* {
    if (used >= layerRenderers_.size()) {
      if (layerRenderers_.size() >= 32) return nullptr;
      layerRenderers_.emplace_back();
      std::string e;
      if (!layerRenderers_.back().init(gpu_, colorFormat_, O3deRenderer::kOriginalDepthFormat, &e)) {
        error_ = e;
        layerRenderers_.pop_back();
        return nullptr;
      }
    }
    return &layerRenderers_[used++];
  };
  for (const UiRenderer::Segment& segment : ui_.segments()) {
    if (segment.layer == nullptr) continue;
    const render::Ui2dSceneLayer& layer = *segment.layer;
    PreparedLayer prepared;
    prepared.layer = &layer;
    prepared.segment = &segment;
    if (layer.scene == game::UiScenes::kActive) {
      game::SceneGraph& graph = session_->graph();
      render::DrawListSettings dls;
      dls.viewportLeft = static_cast<float>(layer.rect.left);
      dls.viewportTop = static_cast<float>(layer.rect.top);
      dls.screenWidth = static_cast<float>(logicalW);
      dls.wireframe = (layer.flags & 1) != 0;
      dls.grayscale = gray;
      const render::SceneView view = render::sceneLayerView(layer);
      const std::vector<uint32_t>& chain = graph.chain();
      size_t slot = 0;
      for (auto it = chain.rbegin(); it != chain.rend() && slot < 2; ++it) {  // neighbour first, as for the world
        int entryIndex = -1;
        for (int i = 0; i < 2; ++i)
          if (graph.entry(i).state != 0 && graph.entry(i).areaId == *it) entryIndex = i;
        if (entryIndex < 0) continue;
        O3deRenderer* renderer = next();
        if (renderer == nullptr) break;
        std::array<float, 3> fog{};
        if (!prepareEntry(entryIndex, view, dls, static_cast<float>(logicalW), static_cast<float>(logicalH), *renderer, &fog, nullptr)) {
          --used;
          continue;
        }
        prepared.renderers.push_back(renderer);
        ++slot;
      }
    } else if (game::SceneNodeTree* tree = session_->uiSceneTree(layer.scene)) {
      const render::SceneLayerFrame frame =
          render::buildSceneLayerFrame(layer, *tree, 0, [&](const formats::ThreeDoModel& m) { return textures_->materials(m); }, logicalW, gray);
      O3deRenderer* renderer = next();
      if (renderer == nullptr) continue;
      O3deRenderer::Frame f;
      f.grayscale = gray;
      f.width = static_cast<float>(logicalW);
      f.height = static_cast<float>(logicalH);
      f.nearClip = frame.nearClip;
      f.farClip = frame.farClip;
      f.fogStart = frame.fogStart;
      f.fogEnd = frame.fogEnd;
      f.fogColor[0] = f.fogColor[1] = f.fogColor[2] = 0;
      renderer->upload(frame.batches, f);
      prepared.renderers.push_back(renderer);
    }
    if (prepared.renderers.empty()) continue;
    // Layer rectangle in target pixels: depth is cleared only there and nothing draws outside it.
    const double sx = static_cast<double>(width) / logicalW, sy = static_cast<double>(height) / logicalH;
    const int left = std::clamp(static_cast<int>(std::floor(layer.rect.left * sx)), 0, static_cast<int>(width));
    const int top = std::clamp(static_cast<int>(std::floor(layer.rect.top * sy)), 0, static_cast<int>(height));
    const int right = std::clamp(static_cast<int>(std::ceil((layer.rect.left + layer.rect.right) * sx)), 0, static_cast<int>(width));  // rect is {x, y, w, h}
    const int bottom = std::clamp(static_cast<int>(std::ceil((layer.rect.top + layer.rect.bottom) * sy)), 0, static_cast<int>(height));
    if (right <= left || bottom <= top) continue;
    prepared.scissor = {left, top, right - left, bottom - top};
    preparedLayers_.push_back(std::move(prepared));
  }
}

// One frame: each chain scene from the game camera (neighbour first, priority 0 then 1) sharing one Z-buffer; then the UI, 2D
// list segment by segment, with each UI 3D layer (object preview, turning character, slider window) between segments, in its
// own rectangle and Z-buffer.
void GameView::render(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, uint32_t width, uint32_t height) {
  ensureDepth(width, height);
  sceneStats_.clear();
  renderTimings_ = {};
  std::vector<std::pair<int, size_t>> drawn;  // (entry, renderer index)
  bool any = false;
  // UI first: its draw hooks set up the scenes the list carries (object rotation), prepared with the world. Nothing draws yet.
  if (session_ && renderersReady_) {
    if (forceNoise_) {
      session_->screenNoise().density = 8;
      session_->screenNoise().bands = 1;
      session_->screenNoise().offset = 0;
    }
    session_->buildUiFrame();
    const game::TextSurface& text = session_->uiTextSurface();
    UiRenderer::Sources sources;
    sources.text = &text;
    sources.images = [this](int image) { return session_->screenImage(image); };
    sources.cloud = session_->cloudBitmap();
    const auto [screenWidth, screenHeight] = session_->screenResolution();  // whole screen, not just the 4:3 text frame
    ui_.upload(session_->uiList(), screenWidth, screenHeight, sources);
  }
  if (session_ && renderersReady_ && width > 0 && height > 0) {
    game::SceneGraph& graph = session_->graph();
    double mark = nowMs();
    session_->persos().prepareRender();
    session_->buildCharacterShadows();
    // `RenderGameFrame` draws with `g_adwGameCameraState`, the SHOWN camera (`CopyCameraState`, 0x418bf0): during a transition, the
    // blend of both objects, not the current one, which is only the destination.
    const game::CameraSystem::Published& cam = session_->camera().published();
    renderTimings_.prepMs += nowMs() - mark;
    const std::vector<uint32_t>& chain = graph.chain();
    // World scenes, then UI scenes. If the full texture pool is cleared mid-preparation, already-submitted scenes keep page indices
    // other models have overwritten (wrong textures, mostly while the neighbour loads); so prepare again into the emptied pool.
    const auto prepareScenes = [&]() {
      sceneStats_.clear();
      drawn.clear();
      any = false;
      // Scenery enters the material pool in load order, before any other model: the original loads it in `Load3DSceneFile`
      // (`Load3DOTexturesAndPalettes`), not on first draw. Order matters: buckets start with the page, draw in page order, and 256 x 256
      // pages are shared by name. Loaded on first draw, street textures took the low pages and the hall 27 door leaves (BATITR07, also in
      // the street) drew before the hall walls and won the depth tie. Same order after a pool clear.
      {
        std::array<int, 2> order = {0, 1};
        std::sort(order.begin(), order.end(), [&](int a, int b) { return graph.entry(a).loadOrder < graph.entry(b).loadOrder; });
        for (const int i : order) {
          const game::SceneGraph::Entry& e = graph.entry(i);
          if (e.state == 0 || !e.hasNodes) continue;
          if (const formats::ThreeDoModel* decor = e.nodes.sceneModel(0)) textures_->materials(*decor);
        }
      }
      size_t slotIndex = 0;
      std::vector<std::array<float, 3>> fogs;
      bool dayCycle[2] = {};
      size_t activeDrawn = 0;
      for (auto it = chain.rbegin(); it != chain.rend() && slotIndex < renderers_.size(); ++it) {
        int entryIndex = -1;
        for (int i = 0; i < 2; ++i)
          if (graph.entry(i).state != 0 && graph.entry(i).areaId == *it) entryIndex = i;
        if (entryIndex < 0) continue;
        render::SceneView view;
        for (int k = 0; k < 3; ++k) {
          view.cameraPosition[k] = cam.position[static_cast<size_t>(k)];
          view.cameraTarget[k] = cam.target[static_cast<size_t>(k)];
        }
        view.roll = cam.roll;
        view.fov = cam.fov > 1.0f ? cam.fov : 80.0f;
        view.viewportWidth = static_cast<uint16_t>(std::min<uint32_t>(width, 65535));
        view.viewportHeight = static_cast<uint16_t>(std::min<uint32_t>(height, 65535));
        view.widescreen = session_->engineSettings().widescreen;
        render::DrawListSettings dls;
        dls.screenWidth = static_cast<float>(width);
        dls.grayscale = grayscale();  // `Render3DSceneBackend1`
        std::array<float, 3> fog{};
        SceneStats stats;
        if (!prepareEntry(entryIndex, view, dls, static_cast<float>(width), static_cast<float>(height), renderers_[slotIndex], &fog, &stats)) continue;
        sceneStats_.push_back(stats);
        if (entryIndex == graph.activeEntry()) activeDrawn = fogs.size();
        if (fogs.size() < 2) dayCycle[fogs.size()] = areas_.at(graph.entry(entryIndex).areaId)->renderByte == 1;
        fogs.push_back(fog);
        drawn.emplace_back(entryIndex, slotIndex);
        any = true;
        ++slotIndex;
      }
      if (any) {  // `UpdateAreaSlotObjectColors`: the day-cycle area's color, else the active scene's
        const std::array<float, 3>& clear = fogs[render::clearColorScene(std::span<const bool>(dayCycle, std::min<size_t>(fogs.size(), 2)), activeDrawn)];
        std::copy(clear.begin(), clear.end(), clearColor_);
        if (grayscale()) {  // `FillBackSurfaceRectBackend1`: color goes through the gray table at 0x4eb8d8 (`BuildColorLookupTable`)
          const auto byte = [](float c) { return static_cast<uint32_t>(std::lround(std::clamp(c, 0.0f, 1.0f) * 255.0f)); };
          const float l = static_cast<float>(render::grayClearComponent(byte(clear[0]), byte(clear[1]), byte(clear[2]))) / 255.0f;
          clearColor_[0] = clearColor_[1] = clearColor_[2] = l;
        }
      }
      prepareSceneLayers(width, height);
    };
    textures_->collect();  // freed models release their textures (`ReleaseSceneHandle`)
    const uint64_t clears = textures_->clearCount();
    prepareScenes();
    if (textures_->clearCount() != clears) {
      spdlog::warn("Game view: frame {}: full texture pool cleared during preparation, preparing again", frame_);
      const uint64_t again = textures_->clearCount();
      prepareScenes();
      if (textures_->clearCount() != again) spdlog::warn("Game view: frame {}: the frame's models do not fit in the texture pool", frame_);
    }
  }

  // Environment-mapped objects' second texture is the sky's first texture (`InitializeSecondTexture` in `LoadSkyMesh`).
  SDL_GPUTexture* environmentTexture = nullptr;
  if (session_ && textures_ && session_->graph().sky().model()) {
    const auto mm = textures_->materials(*session_->graph().sky().model());
    if (!mm.pages.empty() && mm.pages[0] < textures_->pages().size()) environmentTexture = textures_->pages()[mm.pages[0]];
  }
  // With noise in the list, everything draws into a copyable texture (the target may be the swapchain), blitted to the target at the end.
  SDL_GPUTexture* canvas = target;
  // Save thumbnail requested: the world also draws into `canvas_`, copied before the UI.
  const bool captureThumbnail = session_ && renderersReady_ && session_->saveThumbnailPending() && width > 0 && height > 0;
  // Film grain (deviation) rereads the world, so it also draws into `canvas_`.
  const bool grain = any && filmGrainReady_ && session_->engineSettings().filmGrain > 0;
  if (session_ && renderersReady_ && (ui_.hasNoise() || captureThumbnail || grain) && width > 0 && height > 0) {
    ensureNoiseTextures(width, height);
    if (canvas_ && scratch_) canvas = canvas_;
  }
  SDL_GPUColorTargetInfo color{};
  color.texture = canvas;
  color.clear_color = {clearColor_[0], clearColor_[1], clearColor_[2], 1.0f};
  color.load_op = SDL_GPU_LOADOP_CLEAR;
  color.store_op = SDL_GPU_STOREOP_STORE;
  SDL_GPUDepthStencilTargetInfo depth{};
  depth.texture = depth_;
  depth.clear_depth = 0.0f;  // 1 / W compared with GREATER: 0 is infinity
  depth.load_op = SDL_GPU_LOADOP_CLEAR;
  depth.store_op = SDL_GPU_STOREOP_DONT_CARE;
  depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
  depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
  const double encodeStart = nowMs();
  // Texture filtering applies to all scenes; only the world is supersampled, drawn enlarged then reduced before the UI. Vertices
  // stay in window space (`Frame::width` / `height`): only the target size changes.
  const bool nearest = session_ && session_->engineSettings().textureFilter == game::EngineSettings::TextureFilter::Nearest;
  for (O3deRenderer& r : renderers_) r.setNearestFiltering(nearest);
  for (O3deRenderer& r : layerRenderers_) r.setNearestFiltering(nearest);
  const int factor = session_ && renderersReady_ && width > 0 && height > 0 ? supersampleFactor(width, height) : 1;
  const bool supersample = factor > 1 && ensureSupersampleTargets(width, height, factor);
  SDL_GPUColorTargetInfo worldColor = color;
  SDL_GPUDepthStencilTargetInfo worldDepth = depth;
  if (supersample) {
    worldColor.texture = worldHi_;
    worldDepth.texture = depthHi_;
  }
  // SSAO (deviation): the world pass also writes view depth to a second target.
  const uint32_t worldWidth = supersample ? width * static_cast<uint32_t>(factor) : width, worldHeight = supersample ? height * static_cast<uint32_t>(factor) : height;
  const bool occlusion = any && ssaoReady_ && session_->engineSettings().ambientOcclusion && ensureLinearDepth(worldWidth, worldHeight);
  for (O3deRenderer& r : renderers_) r.setLinearDepthOutput(occlusion);
  // MSAA (deviation): the world draws into multisample targets, resolved into the world target at the end of its last pass (view
  // depth into `linearDepth_` at the end of the first). The fragment writes its depth (`zBuffer24`), one value per pixel: polygon
  // edges are smoothed by coverage, intersections are not.
  const int samples = any ? msaaSamples(worldWidth, worldHeight) : 1;
  const bool msaa = samples > 1 && ensureMsaaTargets(worldWidth, worldHeight, samples, occlusion);
  for (O3deRenderer& r : renderers_) r.setSampleCount(msaa ? samples : 1);
  SDL_GPUTexture* const worldResolve = worldColor.texture;  // where the world ends up, single-sampled
  if (msaa) {
    worldColor.texture = colorMs_;
    worldColor.store_op = SDL_GPU_STOREOP_RESOLVE;
    worldColor.resolve_texture = worldResolve;
    worldDepth.texture = depthMs_;
  }
  SDL_GPUColorTargetInfo worldTargets[2] = {worldColor, {}};
  worldTargets[1].texture = msaa ? linearDepthMs_ : linearDepth_;
  worldTargets[1].clear_color = {0, 0, 0, 0};  // nothing drawn
  worldTargets[1].load_op = SDL_GPU_LOADOP_CLEAR;
  worldTargets[1].store_op = msaa ? SDL_GPU_STOREOP_RESOLVE : SDL_GPU_STOREOP_STORE;
  worldTargets[1].resolve_texture = msaa ? linearDepth_ : nullptr;
  // With SSAO: opaque surfaces first (with linear depth), SSAO applied, then the rest (transparent, additive, sprites) in a second
  // pass that keeps depth.
  if (occlusion) {
    worldDepth.store_op = SDL_GPU_STOREOP_STORE;
    worldTargets[0].store_op = SDL_GPU_STOREOP_STORE;  // multisampled: resolved at the end of the second pass
    worldTargets[0].resolve_texture = nullptr;
  }
  SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, worldTargets, occlusion ? 2 : 1, &worldDepth);
  const O3deRenderer::Phase first = occlusion ? O3deRenderer::Phase::Opaque : O3deRenderer::Phase::All;
  if (any)
    for (const auto& [entryIndex, slotIndex] : drawn) renderers_[slotIndex].draw(cmd, pass, textures_->pages(), environmentTexture, first);
  SDL_EndGPURenderPass(pass);
  if (occlusion) {
    ssao_.apply(cmd, linearDepth_, worldColor.texture, width, height, ssaoView_, msaa ? samples : 1);
    for (O3deRenderer& r : renderers_) r.setLinearDepthOutput(false);
    SDL_GPUColorTargetInfo restColor = worldColor;
    restColor.load_op = SDL_GPU_LOADOP_LOAD;
    SDL_GPUDepthStencilTargetInfo restDepth = worldDepth;
    restDepth.load_op = SDL_GPU_LOADOP_LOAD;
    restDepth.store_op = SDL_GPU_STOREOP_DONT_CARE;
    pass = SDL_BeginGPURenderPass(cmd, &restColor, 1, &restDepth);
    for (const auto& [entryIndex, slotIndex] : drawn) renderers_[slotIndex].draw(cmd, pass, textures_->pages(), environmentTexture, O3deRenderer::Phase::Rest);
    SDL_EndGPURenderPass(pass);
  }
  if (supersample) resolveSupersample(cmd, canvas, width, height);
  if (captureThumbnail && canvas == canvas_ && canvas_ != nullptr) {  // `CaptureSaveThumbnail`: before the 2D list
    const uint32_t bytes = width * height * 4;
    if (!thumbnailDownload_ || thumbnailCapacity_ < bytes) {
      if (thumbnailDownload_) SDL_ReleaseGPUTransferBuffer(gpu_, thumbnailDownload_);
      SDL_GPUTransferBufferCreateInfo tb{};
      tb.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
      tb.size = bytes;
      thumbnailDownload_ = SDL_CreateGPUTransferBuffer(gpu_, &tb);
      thumbnailCapacity_ = thumbnailDownload_ ? bytes : 0;
    }
    if (thumbnailDownload_) {
      SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
      SDL_GPUTextureRegion region{};
      region.texture = canvas_;
      region.w = width;
      region.h = height;
      region.d = 1;
      SDL_GPUTextureTransferInfo dst{};
      dst.transfer_buffer = thumbnailDownload_;
      SDL_DownloadFromGPUTexture(copy, &region, &dst);
      SDL_EndGPUCopyPass(copy);
      thumbnailWidth_ = width;
      thumbnailHeight_ = height;
      thumbnailCopied_ = true;
    }
  }
  if (grain && canvas == canvas_ && canvas_ != nullptr) {  // after the thumbnail (no grain), before the UI (stays sharp)
    SDL_GPUCopyPass* copyPass = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureLocation from{}, to{};
    from.texture = canvas;
    to.texture = scratch_;
    SDL_CopyGPUTextureToTexture(copyPass, &from, &to, width, height, 1, false);
    SDL_EndGPUCopyPass(copyPass);
    // One draw per 1/30 s of wall clock (not `frame_`, which stops in pause): grain moves at the same pace at any refresh rate.
    const uint32_t seed = static_cast<uint32_t>(SDL_GetTicks() * 3 / 100);
    filmGrain_.apply(cmd, scratch_, canvas, width, height, session_->engineSettings().filmGrain, seed);
  }

  // UI: the 2D command list over the scene, a 3D layer between segments.
  if (session_ && renderersReady_) {
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    SDL_GPUColorTargetInfo overlay{};
    overlay.texture = canvas;
    overlay.load_op = SDL_GPU_LOADOP_LOAD;
    overlay.store_op = SDL_GPU_STOREOP_STORE;
    if (ui_.hasShift() && canvas != target) {  // `ApplyScreenFadeNoise`, before any list command
      SDL_GPUCopyPass* copyPass = SDL_BeginGPUCopyPass(cmd);
      SDL_GPUTextureLocation from{}, to{};
      from.texture = canvas;
      to.texture = scratch_;
      SDL_CopyGPUTextureToTexture(copyPass, &from, &to, width, height, 1, false);
      SDL_EndGPUCopyPass(copyPass);
      SDL_GPURenderPass* shiftPass = SDL_BeginGPURenderPass(cmd, &overlay, 1, nullptr);
      ui_.drawShift(cmd, shiftPass, w, h, scratch_);
      SDL_EndGPURenderPass(shiftPass);
    }
    for (const UiRenderer::Segment& segment : ui_.segments()) {
      if (segment.endRange > segment.firstRange) {
        SDL_GPURenderPass* uiPass = SDL_BeginGPURenderPass(cmd, &overlay, 1, nullptr);
        ui_.draw(cmd, uiPass, w, h, segment.firstRange, segment.endRange);
        SDL_EndGPURenderPass(uiPass);
      }
      if (segment.noise != nullptr && segment.noiseCount > 0 && canvas != target) {  // `RenderScreenNoiseOverlay`
        SDL_GPUCopyPass* copyPass = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureLocation from{}, to{};
        from.texture = canvas;
        to.texture = scratch_;
        SDL_CopyGPUTextureToTexture(copyPass, &from, &to, width, height, 1, false);
        SDL_EndGPUCopyPass(copyPass);
        SDL_GPURenderPass* noisePass = SDL_BeginGPURenderPass(cmd, &overlay, 1, nullptr);
        ui_.drawNoise(cmd, noisePass, w, h, scratch_, segment);
        SDL_EndGPURenderPass(noisePass);
      }
      if (segment.layer == nullptr) continue;
      for (const PreparedLayer& prepared : preparedLayers_) {
        if (prepared.segment != &segment) continue;
        SDL_GPUDepthStencilTargetInfo layerDepth = depth;  // `ClearZBufferRect`: depth cleared before the layer
        SDL_GPURenderPass* layerPass = SDL_BeginGPURenderPass(cmd, &overlay, 1, &layerDepth);
        SDL_Rect scissor{prepared.scissor.x, prepared.scissor.y, prepared.scissor.w, prepared.scissor.h};
        SDL_SetGPUScissor(layerPass, &scissor);
        for (O3deRenderer* renderer : prepared.renderers) renderer->draw(cmd, layerPass, textures_->pages(), environmentTexture);
        SDL_EndGPURenderPass(layerPass);
      }
    }
  }
  if (canvas != target) {
    SDL_GPUBlitInfo blit{};
    blit.source = {canvas, 0, 0, 0, 0, width, height};
    blit.destination = {target, 0, 0, 0, 0, width, height};
    blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
    blit.filter = SDL_GPU_FILTER_NEAREST;
    SDL_BlitGPUTexture(cmd, &blit);
  }
  renderTimings_.encodeMs = nowMs() - encodeStart;
}

void GameView::finishThumbnail() {
  if (!thumbnailCopied_ || !session_ || !thumbnailDownload_) return;
  thumbnailCopied_ = false;
  SDL_WaitForGPUIdle(gpu_);  // rare (camera change): waiting for the GPU is fine
  if (void* pixels = SDL_MapGPUTransferBuffer(gpu_, thumbnailDownload_, false)) {
    std::span<const uint8_t> image(static_cast<const uint8_t*>(pixels), static_cast<size_t>(thumbnailWidth_) * thumbnailHeight_ * 4);
    const game::PixelOrder order = colorFormat_ == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM ? game::PixelOrder::Bgra : game::PixelOrder::Rgba;
    int width = static_cast<int>(thumbnailWidth_);
    const int height = static_cast<int>(thumbnailHeight_);
    std::vector<uint8_t> cropped;
    if (session_->uiFrameLeft() > 0 && width * 3 > height * 4) {  // widescreen: the 4:3 thumbnail is the center (the UI frame)
      const int frameWidth = height * 4 / 3, left = (width - frameWidth) / 2;
      cropped.resize(static_cast<size_t>(frameWidth) * static_cast<size_t>(height) * 4);
      for (int y = 0; y < height; ++y)
        std::memcpy(cropped.data() + static_cast<size_t>(y) * static_cast<size_t>(frameWidth) * 4, image.data() + (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(left)) * 4,
                    static_cast<size_t>(frameWidth) * 4);
      image = cropped;
      width = frameWidth;
    }
    session_->captureSaveThumbnail(game::makeSaveThumbnail(image, width, height, order));
    SDL_UnmapGPUTransferBuffer(gpu_, thumbnailDownload_);
  }
}

bool GameView::saveScreenshot(const std::string& bmpPath, uint32_t width, uint32_t height) {
  SDL_GPUTextureCreateInfo info{};
  info.type = SDL_GPU_TEXTURETYPE_2D;
  info.format = colorFormat_;
  info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
  info.width = width;
  info.height = height;
  info.layer_count_or_depth = 1;
  info.num_levels = 1;
  SDL_GPUTexture* offscreen = SDL_CreateGPUTexture(gpu_, &info);
  if (!offscreen) return false;
  SDL_GPUTransferBufferCreateInfo tb{};
  tb.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
  tb.size = width * height * 4;
  SDL_GPUTransferBuffer* download = SDL_CreateGPUTransferBuffer(gpu_, &tb);
  SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(gpu_);
  render(cmd, offscreen, width, height);
  SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
  SDL_GPUTextureRegion region{};
  region.texture = offscreen;
  region.w = width;
  region.h = height;
  region.d = 1;
  SDL_GPUTextureTransferInfo dst{};
  dst.transfer_buffer = download;
  SDL_DownloadFromGPUTexture(copy, &region, &dst);
  SDL_EndGPUCopyPass(copy);
  SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
  SDL_WaitForGPUFences(gpu_, true, &fence, 1);
  SDL_ReleaseGPUFence(gpu_, fence);
  finishThumbnail();
  bool ok = false;
  if (void* pixels = SDL_MapGPUTransferBuffer(gpu_, download, false)) {
    const SDL_PixelFormat fmt = (colorFormat_ == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM) ? SDL_PIXELFORMAT_ARGB8888 : SDL_PIXELFORMAT_ABGR8888;
    if (SDL_Surface* surface = SDL_CreateSurfaceFrom(static_cast<int>(width), static_cast<int>(height), fmt, pixels, static_cast<int>(width * 4))) {
      ok = SDL_SaveBMP(surface, bmpPath.c_str());
      SDL_DestroySurface(surface);
    }
    SDL_UnmapGPUTransferBuffer(gpu_, download);
  }
  SDL_ReleaseGPUTransferBuffer(gpu_, download);
  SDL_ReleaseGPUTexture(gpu_, offscreen);
  return ok;
}

bool GameView::loadReplay(const std::string& tracePath) {
  auto inputs = std::make_unique<TraceInputs>();
  std::string e;
  if (!inputs->load(tracePath, &e)) {
    error_ = e;
    return false;
  }
  spdlog::info("Replay: {} trace frames with inputs, up to frame {}", inputs->frameCount(), inputs->lastFrame());
  // The trace forces its seed on every `srand`: redo the startup `srand(GetElapsedTime())` (`SeedScenarioStart`, already done by
  // `start`) with it, or crowd, traffic and effects draw other numbers and the player drifts.
  if (session_) {
    // The window's walk-loop deviation would move the player: traces are recorded without it.
    session_->characters().finishOnExactEnd = false;
    if (const std::optional<uint32_t> seed = inputs->seed()) {
      session_->random().setSeedOverride(*seed);
      session_->random().srand(*seed);
    }
    // Serve simulation rand from the trace: each caller gets, within the frame, the next value the original gave it. Needed because
    // the engine draws UI cursor sparks from a separate stream (`ui::ParticleEmitter`) where the original uses the shared one (64 per
    // init), which shifts crowd and traffic. Callers missing from the trace, or extra calls, get the engine stream.
    session_->random().setSource([this](uint32_t caller) -> std::optional<int> {
      if (!replayRands_) return std::nullopt;
      const auto& rands = replayRands_->rands;
      for (size_t i = 0; i < rands.size(); ++i) {
        if (replayRandUsed_[i] || rands[i].first != caller) continue;
        replayRandUsed_[i] = true;
        return rands[i].second;
      }
      return std::nullopt;
    });
  }
  replay_ = std::move(inputs);
  replayPolled_ = 0;
  autoSlot_ = -1;  // the trace's keys drive the start menu
  return true;
}

bool GameView::benchFrame(uint32_t width, uint32_t height, FrameTimings& out) {
  if (!session_) return false;
  if (!benchTarget_ || benchWidth_ != width || benchHeight_ != height) {
    if (benchTarget_) SDL_ReleaseGPUTexture(gpu_, benchTarget_);
    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.format = colorFormat_;
    info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    info.width = width;
    info.height = height;
    info.layer_count_or_depth = 1;
    info.num_levels = 1;
    benchTarget_ = SDL_CreateGPUTexture(gpu_, &info);
    benchWidth_ = width;
    benchHeight_ = height;
    if (!benchTarget_) return false;
  }
  out = {};
  double mark = nowMs();
  step(0);
  out.simMs = nowMs() - mark;
  out.frame = frame_;
  SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(gpu_);
  mark = nowMs();
  render(cmd, benchTarget_, width, height);
  out.renderCpuMs = nowMs() - mark;
  out.render = renderTimings_;
  SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
  mark = nowMs();
  SDL_WaitForGPUFences(gpu_, true, &fence, 1);
  SDL_ReleaseGPUFence(gpu_, fence);
  out.gpuWaitMs = nowMs() - mark;
  finishThumbnail();
  out.totalMs = out.simMs + out.renderCpuMs + out.gpuWaitMs;
  if (!sceneStats_.empty()) out.areaId = sceneStats_.front().areaId;
  for (const SceneStats& s : sceneStats_) {
    out.objects += s.objects;
    out.triangles += s.triangles;
    out.draws += s.draws;
  }
  return true;
}

bool GameView::bench(uint32_t frames, uint32_t width, uint32_t height, const std::string& csvPath) {
  if (!session_) return false;
  std::vector<FrameTimings> all;
  all.reserve(frames);
  for (uint32_t i = 0; i < frames; ++i) {
    FrameTimings t;
    if (!benchFrame(width, height, t)) return false;
    all.push_back(t);
  }

  if (!csvPath.empty()) {
    FILE* csv = std::fopen(csvPath.c_str(), "w");
    if (!csv) {
      spdlog::error("Bench: cannot open {} for writing", csvPath);
      return false;
    }
    std::fprintf(csv, "frame,area,sim_ms,prep_ms,submit_ms,batch_ms,upload_ms,encode_ms,load_ms,gpu_wait_ms,total_ms,objects,triangles,draws\n");
    for (const FrameTimings& t : all) {
      const double other = std::max(0.0, t.renderCpuMs - t.render.prepMs - t.render.submitMs - t.render.batchMs - t.render.uploadMs - t.render.encodeMs);
      std::fprintf(csv, "%u,%u,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%zu,%zu,%zu\n", t.frame, t.areaId, t.simMs, t.render.prepMs, t.render.submitMs, t.render.batchMs, t.render.uploadMs,
                   t.render.encodeMs, other, t.gpuWaitMs, t.totalMs, t.objects, t.triangles, t.draws);
    }
    std::fclose(csv);
  }

  struct Column {
    const char* name;
    std::vector<double> v;
  };
  std::vector<Column> columns = {{"engine (simulation)", {}}, {"preparation", {}}, {"queueing (submitScene)", {}}, {"bucket sort", {}}, {"vertex upload", {}},
                                 {"render pass (CPU)", {}}, {"loads (areas, textures)", {}}, {"GPU wait", {}}, {"TOTAL", {}}};
  for (const FrameTimings& t : all) {
    const double other = std::max(0.0, t.renderCpuMs - t.render.prepMs - t.render.submitMs - t.render.batchMs - t.render.uploadMs - t.render.encodeMs);
    columns[0].v.push_back(t.simMs);
    columns[1].v.push_back(t.render.prepMs);
    columns[2].v.push_back(t.render.submitMs);
    columns[3].v.push_back(t.render.batchMs);
    columns[4].v.push_back(t.render.uploadMs);
    columns[5].v.push_back(t.render.encodeMs);
    columns[6].v.push_back(other);
    columns[7].v.push_back(t.gpuWaitMs);
    columns[8].v.push_back(t.totalMs);
  }
  std::printf("\nBench: %zu frames at %ux%u (%u to %u)\n", all.size(), width, height, all.empty() ? 0u : all.front().frame, all.empty() ? 0u : all.back().frame);
  std::printf("%-32s %9s %9s %9s %9s\n", "phase (ms)", "median", "p95", "max", "mean");
  for (const Column& c : columns) {
    double sum = 0;
    for (double x : c.v) sum += x;
    std::printf("%-32s %9.2f %9.2f %9.2f %9.2f\n", c.name, percentile(c.v, 0.5), percentile(c.v, 0.95), percentile(c.v, 1.0), c.v.empty() ? 0.0 : sum / static_cast<double>(c.v.size()));
  }
  const double median = percentile(columns[8].v, 0.5), p95 = percentile(columns[8].v, 0.95);
  std::printf("frames per second: %.1f at median, %.1f at p95 (one engine step per drawn frame; the window does one every other frame at 60 Hz)\n", median > 0 ? 1000.0 / median : 0.0,
              p95 > 0 ? 1000.0 / p95 : 0.0);

  std::vector<const FrameTimings*> order;
  for (const FrameTimings& t : all) order.push_back(&t);
  std::sort(order.begin(), order.end(), [](const FrameTimings* a, const FrameTimings* b) { return a->totalMs > b->totalMs; });
  std::printf("\nslowest frames:\n  %8s %6s %9s %9s %9s %9s %9s %9s\n", "frame", "area", "total", "engine", "queueing", "upload", "gpu", "triangles");
  for (size_t i = 0; i < std::min<size_t>(8, order.size()); ++i) {
    const FrameTimings& t = *order[i];
    std::printf("  %8u %6u %9.2f %9.2f %9.2f %9.2f %9.2f %9zu\n", t.frame, t.areaId, t.totalMs, t.simMs, t.render.submitMs, t.render.uploadMs, t.gpuWaitMs, t.triangles);
  }

  std::map<uint32_t, std::vector<double>> byArea;
  for (const FrameTimings& t : all)
    if (t.areaId != 0) byArea[t.areaId].push_back(t.totalMs);
  if (!byArea.empty()) {
    std::printf("\nper area:\n  %6s %8s %9s %9s %9s\n", "area", "frames", "median", "p95", "max");
    for (const auto& [area, v] : byArea) std::printf("  %6u %8zu %9.2f %9.2f %9.2f\n", area, v.size(), percentile(v, 0.5), percentile(v, 0.95), percentile(v, 1.0));
  }
  if (!csvPath.empty()) std::printf("\nCSV : %s\n", csvPath.c_str());
  return true;
}

void GameView::drawUi() {
  ImGui::SetNextWindowSize(ImVec2(420, 260), ImGuiCond_FirstUseEver);
  ImGui::Begin("Game view");
  if (!session_) {
    ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "%s", error_.c_str());
    ImGui::End();
    return;
  }
  ImGui::Text("frame %u", frame_);
  ImGui::Checkbox("Pause", &paused_);
  ImGui::SameLine();
  if (ImGui::Button("Step")) step(systemUptimeUs());
  const game::Perso* player = session_->persos().player();
  if (player) ImGui::Text("player: %.0f %.0f %.0f (state %d)", player->position[0], player->position[1], player->position[2], static_cast<int>(player->state));
  else ImGui::TextDisabled("no player (start menu, intro)");
  const game::CameraObject& cam = session_->camera().current();
  ImGui::Text("camera: mode %d, %.0f %.0f %.0f -> %.0f %.0f %.0f, fov %.0f", cam.mode, cam.pivotTarget[0], cam.pivotTarget[1], cam.pivotTarget[2], cam.aimTarget[0], cam.aimTarget[1], cam.aimTarget[2], cam.fov);
  ImGui::Text("game time: %u ms", session_->gameTimeMilliseconds());
  for (const SceneStats& s : sceneStats_) ImGui::Text("area %u: %zu objects, %zu triangles, %zu draws, %zu lit", s.areaId, s.objects, s.triangles, s.draws, s.lit);
  ImGui::Text("textures: %zu models in the pool", textures_ ? textures_->loadedModels() : 0);
  if (textures_ && !textures_->error().empty()) ImGui::TextColored(ImVec4(1, 0.6f, 0.3f, 1), "%s", textures_->error().c_str());
  const auto errors = session_->errors();
  if (!errors.empty()) ImGui::TextColored(ImVec4(1, 0.6f, 0.3f, 1), "%zu engine error(s): %s", errors.size(), errors.front().c_str());
  if (autoSlot_ < 0) ImGui::TextDisabled("arrows / Enter: start menu; Escape: pause");
  ImGui::End();
}

}  // namespace omikron::debug
