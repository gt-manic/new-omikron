// `new-omikron`: the game. One window, the engine (`game::GameSession`) at 30 fps (`core/frame_timing`), scenes drawn by the
// original pipeline and the UI by the 2D command list. Development viewers are in `omikron-viewer` (src/viewer_main.cpp).
//
// Keys: the game's bindings and mouse (captured while the debug panel is closed); Esc: pause; F11: fullscreen; F1: ImGui debug
// panel (hidden unless --debug). Quit from the game menu or by closing the window.
//
// Arguments:
//   --game-dir D: game install. Otherwise OMIKRON_GAME_DIR, the engine's own folder if it holds an install (not remembered), the
//     folder remembered in `engine.ini`, known install locations (`core/game_locator`), then a folder dialog; the result of the
//     last two is remembered in `engine.ini`. Holding Shift at launch asks for the folder again (not with --slot, --replay,
//     --screenshot, --bench or --frames).
//   --slot N: loads this save instead of the start menu; --save F: an `IAM\\GAMES` file instead of the install's.
//   --speak S F N: N frames after load, character S (-1: player) speaks F (a `MORPH` file, e.g. 03119E.3DM).
//   --tag-message ID N: N frames after load, `DisplayTagMessage(ID)` (opcode 0x5C): a type 0x10 `IAM\\OBJECT` (0x57 JONEKA diary,
//     0x59 a note, 0x67 a map) shows its cutscene image until a key is pressed.
//   --replay T: replays the inputs (keys, mouse, Esc) of trace T instead of the keyboard; the start menu is driven by the trace,
//     so --save must be the `GAMES` file it was recorded with and --slot is unused.
//   --record D: records the game into new folder D: per-frame `dt`, time, inputs and seed, plus copies of `GAMES` and `engine.ini`
//     (`core/session_record`). --replay D replays it on temporary copies and logs the first diverging frame. Diagnostic options
//     (--force-*, --speak...) are not recorded: pass them again on replay.
//   Timing: by default the original's (measured `dt`, 30 fps, seed from the system clock). --deterministic: `dt` = 1, virtual
//     clock, fixed seed; implied by --slot, --replay, --screenshot and --bench. --realtime: original timing with --slot.
//     --seed N: random seed in both modes (not on replay).
//   --hold M F: holds logical inputs M for F frames 1.5 s after load (bit 0x80000000: Esc; several --hold run in sequence).
//   --open-screen N: opens I2D screen N (9: Sneak, 7: slider...) one second after load (--open-screen-after F: F frames after
//     load; the game scene replaces the menu's around frame 200).
//   --frames N: quits after N drawn frames. --run-frames F: advances the engine F frames before the capture or benchmark.
//   --screenshot F.bmp: advances --run-frames frames, renders offscreen (1280 x 720) into F and quits.
//   --bench N [--bench-csv F.csv]: N frames (engine step then offscreen 1280 x 720 render, GPU-waited); prints per-phase times
//     (median, p95, max), slowest frames and areas; F.csv has one line per frame. Combines with --slot, --hold, --run-frames, --replay.
//   --force-noise: keeps the UI screen noise (grey dots and bands) on.
//   --force-fade: 150 frames after the load request, closes the curtain (`SetScreenFadeMode(1)`) and starts a 60-frame blue fade
//     (`BeginScreenColorFadeOverlay`).
//   --force-fade-noise: starts the combat log noise (`StartScreenFadeNoise`, 2 s) after load and each time it ends.
//   --play F [--loop]: plays install sound F (`.wav`, `.ADP` from `TRACKS` or `VOICEOFF`, `.3DM` from `MORPH`) without a window, then
//     quits (--loop: streams restart, Ctrl+C to stop).
//   NOFMV or --nofmv: as in the original (`g_bSkipIntro`), no `FLIS` video (no intro, no GAME after a minute idle in the menu).
//     Implied by --slot, --replay, --screenshot and --bench. During a video a key stops it, left Alt also skips the rest of the
//     intro. The title screen (`IMAGES\OMIKRON.BMP`, 5 s) follows, even with NOFMV; automatic modes skip it.
//   --fullscreen / --windowed: window state at launch. Otherwise the F11 state when the game last quit (`engine.ini`, written on
//     quit), except in automatic modes (--slot, --replay, --screenshot, --bench), which start windowed.
//   --debug: shows the debug panel at start. --game: accepted, no effect (old name of this mode).

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>  // on Windows, the WINDOWS-subsystem `WinMain` (no console) calling `main` with UTF-8 arguments
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "audio/adp_stream.h"
#include "audio/sound_device.h"
#include "core/game_files.h"
#include "core/game_locator.h"
#include "core/version.h"
#include "debug/app_log.h"
#include "debug/app_window.h"
#include "debug/audio_output.h"
#include "debug/game_dir_prompt.h"
#include "debug/game_view.h"
#include "debug/startup_modifier.h"
#include "game/engine_settings.h"
#include "formats/wav.h"

namespace {

// Options that moved to omikron-viewer.
bool isViewerOption(const char* arg) {
  static const char* const kViewer[] = {"--model", "--texture", "--yaw", "--pitch", "--anim", "--anim-class", "--anim-id", "--anim-frame", "--walk-frames", "--fade-id", "--fade-frames",
                                        "--fade-steps", "--ctl-input", "--ctl-frames", "--area", "--eye"};
  for (const char* v : kViewer)
    if (std::strcmp(arg, v) == 0) return true;
  return false;
}

// `--play`: plays a game sound or stream to the end.
int playSound(const std::filesystem::path& gameDir, const std::string& name, bool loop) {
  const omikron::GameFiles files(gameDir);
  auto bytes = files.read(name);
  if (!bytes.ok()) {
    spdlog::error("Play: {}: {}", name, bytes.error());
    return 1;
  }
  omikron::audio::SoundDevice device;
  omikron::debug::AudioOutput output;
  if (!output.open(device)) return 1;
  std::string lower = name;
  std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  uint16_t index = omikron::audio::SoundDevice::kNone;
  if (lower.size() > 4 && lower.substr(lower.size() - 4) == ".wav") {
    auto wav = omikron::formats::parseWav(bytes.value());
    if (!wav.ok()) {
      spdlog::error("Play: {}: {}", name, wav.error());
      return 1;
    }
    spdlog::info("Play: {}: PCM {} Hz, {} channel(s), {} bits, {} bytes", name, wav.value().samplesPerSec, wav.value().channels, wav.value().bitsPerSample, wav.value().data.size());
    index = device.createBuffer(wav.value());
    device.play(index, loop, true);
  } else {
    const bool music = lower.rfind("tracks", 0) == 0;
    auto stream = omikron::audio::AdpStream::open(std::make_shared<const std::vector<uint8_t>>(std::move(bytes.value())), music ? omikron::audio::AdpStream::kMusic : omikron::audio::AdpStream::kVoice);
    if (!stream.ok()) {
      spdlog::error("Play: {}: {}", name, stream.error());
      return 1;
    }
    spdlog::info("Play: {}: {} stream, mode {}, {} Hz output", name, music ? "music" : "voice", stream.value().mode(), stream.value().outputRate());
    index = device.createStream(std::move(stream.value()), loop);
    device.play(index, true, true);
  }
  while (device.isPlaying(index) && !device.streamEnded(index)) SDL_Delay(50);
  SDL_Delay(300);  // let SDL drain its buffer
  output.close();
  return 0;
}

// Remembers the install folder in `engine.ini`, keeping the other settings.
void rememberGameDir(const std::filesystem::path& settingsFile, const std::filesystem::path& gameDir) {
  auto settings = omikron::game::loadEngineSettings(settingsFile);
  if (settingsFile.empty() || !settings.ok()) return;
  settings.value().gameDir = omikron::pathToUtf8(gameDir);
  std::string error;
  if (!omikron::game::saveEngineSettings(settingsFile, settings.value(), &error)) spdlog::warn("Game folder: {}", error);
}

// Remembers the window state (F11) in `engine.ini` for the next launch, keeping the other settings.
void rememberFullscreen(const std::filesystem::path& settingsFile, bool fullscreen) {
  auto settings = omikron::game::loadEngineSettings(settingsFile);
  if (settingsFile.empty() || !settings.ok() || settings.value().fullscreen == fullscreen) return;
  settings.value().fullscreen = fullscreen;
  std::string error;
  if (!omikron::game::saveEngineSettings(settingsFile, settings.value(), &error)) spdlog::warn("Fullscreen: {}", error);
}

// The install folder without asking: the one in `engine.ini` if still valid, else the first known install (remembered); empty if none.
std::filesystem::path locateGameDir(const std::filesystem::path& settingsFile) {
  if (auto settings = omikron::game::loadEngineSettings(settingsFile); settings.ok() && !settings.value().gameDir.empty()) {
    const std::filesystem::path remembered = omikron::pathFromUtf8(settings.value().gameDir);
    if (omikron::isGameInstall(remembered)) return remembered;
    spdlog::warn("Game folder: {} (engine.ini) no longer holds an install", settings.value().gameDir);
  }
  const std::vector<std::filesystem::path> found = omikron::knownGameInstalls();
  if (found.empty()) return {};
  spdlog::info("Game folder: {} (found)", omikron::pathToUtf8(found.front()));
  rememberGameDir(settingsFile, found.front());
  return found.front();
}

}  // namespace

int main(int argc, char** argv) {
  const bool shiftAtLaunch = omikron::debug::systemShiftDown();  // before window and GPU creation: Shift may be released by then
  int maxFrames = -1, benchFrames = 0, gameSlot = -1, runFrames = 0, openScreen = -1, openScreenDelay = 50, speakSlot = -1, speakDelay = 0, tagMessageId = -1, tagMessageDelay = 0, screenshotSequence = 0;
  bool noFmv = false, debugPanel = false, forceNoise = false, forceFade = false, forceFadeNoise = false, forceWeather = false, forceGrayscale = false, deterministic = false, realtime = false;
  std::optional<uint32_t> seed;
  std::filesystem::path gameDir;
  std::string screenshot, replayTrace, recordDir, benchCsv, saveFile, speakFile;
  std::vector<std::pair<unsigned, unsigned>> gameInputs;
  omikron::debug::initGameLog("new-omikron.log");
  if (const char* env = SDL_getenv("OMIKRON_GAME_DIR"); env && *env) gameDir = omikron::pathFromUtf8(env);
  std::string playFile;
  bool playLoop = false;
  std::optional<bool> fullscreenArg;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--play") == 0 && i + 1 < argc) playFile = argv[i + 1];
    if (std::strcmp(argv[i], "--loop") == 0) playLoop = true;
    if (isViewerOption(argv[i])) {
      spdlog::warn("{}: viewer option, pass it to omikron-viewer", argv[i]);
      continue;
    }
    if (std::strcmp(argv[i], "NOFMV") == 0 || std::strcmp(argv[i], "--nofmv") == 0) noFmv = true;  // as `WinMain` does
    if (std::strcmp(argv[i], "--debug") == 0) debugPanel = true;
    if (std::strcmp(argv[i], "--fullscreen") == 0) fullscreenArg = true;
    if (std::strcmp(argv[i], "--windowed") == 0) fullscreenArg = false;
    if (std::strcmp(argv[i], "--deterministic") == 0) deterministic = true;
    if (std::strcmp(argv[i], "--realtime") == 0) realtime = true;
    if (std::strcmp(argv[i], "--force-noise") == 0) forceNoise = true;
    if (std::strcmp(argv[i], "--force-fade") == 0) forceFade = true;
    if (std::strcmp(argv[i], "--force-weather") == 0) forceWeather = true;
    if (std::strcmp(argv[i], "--force-grayscale") == 0) forceGrayscale = true;
    if (std::strcmp(argv[i], "--force-fade-noise") == 0) forceFadeNoise = true;
    if (i + 1 >= argc) continue;
    if (std::strcmp(argv[i], "--frames") == 0) maxFrames = std::atoi(argv[i + 1]);
    if (std::strcmp(argv[i], "--game-dir") == 0) gameDir = omikron::pathFromUtf8(argv[i + 1]);
    if (std::strcmp(argv[i], "--hold") == 0 && i + 2 < argc) gameInputs.emplace_back(static_cast<unsigned>(std::strtoul(argv[i + 1], nullptr, 0)), static_cast<unsigned>(std::atoi(argv[i + 2])));
    if (std::strcmp(argv[i], "--tag-message") == 0 && i + 2 < argc) {
      tagMessageId = static_cast<int>(std::strtol(argv[i + 1], nullptr, 0));
      tagMessageDelay = std::atoi(argv[i + 2]);
    }
    if (std::strcmp(argv[i], "--speak") == 0 && i + 3 < argc) {
      speakSlot = std::atoi(argv[i + 1]);
      speakFile = argv[i + 2];
      speakDelay = std::atoi(argv[i + 3]);
    }
    if (std::strcmp(argv[i], "--open-screen") == 0) openScreen = std::atoi(argv[i + 1]);
    if (std::strcmp(argv[i], "--open-screen-after") == 0) openScreenDelay = std::atoi(argv[i + 1]);
    if (std::strcmp(argv[i], "--save") == 0) saveFile = argv[i + 1];
    if (std::strcmp(argv[i], "--seed") == 0) seed = static_cast<uint32_t>(std::strtoul(argv[i + 1], nullptr, 0));
    if (std::strcmp(argv[i], "--slot") == 0) gameSlot = std::atoi(argv[i + 1]);
    if (std::strcmp(argv[i], "--run-frames") == 0) runFrames = std::atoi(argv[i + 1]);
    if (std::strcmp(argv[i], "--screenshot") == 0) screenshot = argv[i + 1];
    if (std::strcmp(argv[i], "--screenshot-sequence") == 0) screenshotSequence = std::atoi(argv[i + 1]);  // last N frames too
    if (std::strcmp(argv[i], "--record") == 0) recordDir = argv[i + 1];
    if (std::strcmp(argv[i], "--replay") == 0) replayTrace = argv[i + 1];
    if (std::strcmp(argv[i], "--bench") == 0) benchFrames = std::atoi(argv[i + 1]);
    if (std::strcmp(argv[i], "--bench-csv") == 0) benchCsv = argv[i + 1];
  }

  spdlog::info("new-omikron {}", omikron::engineVersion());
  const std::filesystem::path settingsFile = omikron::debug::preferencesDir().empty() ? std::filesystem::path() : omikron::debug::preferencesDir() / "engine.ini";
  if (gameDir.empty()) {
    // Next to the executable (or the AppImage / `.app` bundle): a copy placed in the game folder plays that game, and is not
    // remembered, so that it does not change which game a copy elsewhere opens.
    const char* basePath = SDL_GetBasePath();
    const char* appImage = SDL_getenv("APPIMAGE");
    const auto local = omikron::gameInstallNextToExecutable(basePath ? omikron::pathFromUtf8(basePath) : std::filesystem::path(),
                                                            appImage && *appImage ? omikron::pathFromUtf8(appImage) : std::filesystem::path());
    if (local) {
      gameDir = *local;
      spdlog::info("Game folder: {} (next to the executable)", omikron::pathToUtf8(gameDir));
    }
  }
  if (gameDir.empty()) gameDir = locateGameDir(settingsFile);
  if (!playFile.empty()) return playSound(gameDir, playFile, playLoop);
  const bool automatic = gameSlot >= 0 || !replayTrace.empty() || !screenshot.empty() || benchFrames > 0;  // no videos or dialogs
  omikron::debug::AppWindow app;
  if (!app.init("Omikron - The Nomad Soul", 1280, 960)) {
    if (!automatic) omikron::debug::showFatalError(nullptr, (std::string("The game window could not be created.\n\n") + SDL_GetError()).c_str());
    return 1;
  }
  const bool changeGameDir = !automatic && maxFrames < 0 && (shiftAtLaunch || omikron::debug::startupShiftDown(app.gpu, app.window));
  if (!automatic && (gameDir.empty() || changeGameDir)) {
    const std::filesystem::path chosen = omikron::debug::promptGameDir(app.window, gameDir);
    SDL_FlushEvents(SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP);  // Shift and dialog keys must not stop the intro video
    if (!chosen.empty()) {
      gameDir = chosen;
      spdlog::info("Game folder: {} (chosen)", omikron::pathToUtf8(gameDir));
      rememberGameDir(settingsFile, gameDir);
    } else if (gameDir.empty()) {
      spdlog::info("Game folder: none chosen, exiting");
      app.shutdown();
      return 0;
    } else {
      spdlog::info("Game folder: {} (kept)", omikron::pathToUtf8(gameDir));
    }
  }

  // Fullscreen after the folder dialog (a modal dialog over a fullscreen window is unreliable, a separate Space on macOS).
  bool fullscreen = fullscreenArg.value_or(false);
  if (!fullscreenArg && !automatic) {
    if (auto settings = omikron::game::loadEngineSettings(settingsFile); settings.ok()) fullscreen = settings.value().fullscreen;
  }
  if (fullscreen) {
    SDL_SetWindowFullscreen(app.window, true);
    SDL_SyncWindow(app.window);
    spdlog::info("Window: fullscreen");
  }

  // Traces, captures and benchmarks only make sense at `dt` = 1; `--slot` too unless --realtime.
  const bool offline = !replayTrace.empty() || !screenshot.empty() || benchFrames > 0;
  if (realtime && (offline || deterministic)) spdlog::warn("--realtime: no effect with --deterministic, --replay, --screenshot or --bench");
  if (seed && !replayTrace.empty()) spdlog::warn("--seed: no effect on replay, the trace's seed is used");
  const bool fixedStep = deterministic || offline || (gameSlot >= 0 && !realtime);
  omikron::debug::GameView game;
  game.setTiming(fixedStep ? omikron::FrameTiming::Mode::Deterministic : omikron::FrameTiming::Mode::Original, replayTrace.empty() ? seed : std::nullopt);
  const bool recorded = !replayTrace.empty() && omikron::SessionRecording::isRecording(omikron::pathFromUtf8(replayTrace));
  if (recorded && !game.loadRecording(omikron::pathFromUtf8(replayTrace))) {
    spdlog::error("Replay: {}", game.error());
    app.shutdown();
    return 1;
  }
  if (recorded && (!saveFile.empty() || gameSlot >= 0)) spdlog::warn("--save, --slot: no effect, the recording's are used");
  if (!recordDir.empty() && !replayTrace.empty()) spdlog::warn("--record: no effect with --replay");
  else if (!recordDir.empty()) game.setRecordDirectory(omikron::pathFromUtf8(recordDir));
  if (!game.init(app.gpu, app.window, gameDir, gameSlot, saveFile, noFmv || automatic, !automatic)) {
    spdlog::error("Game: {}", game.error());
    if (!automatic) omikron::debug::showFatalError(app.window, (std::string("The game could not start.\n\n") + game.error()).c_str());
    app.shutdown();
    return 1;
  }
  if (!replayTrace.empty() && !recorded && !game.loadReplay(replayTrace)) {
    spdlog::error("Replay: {}", game.error());
    game.shutdown();
    app.shutdown();
    return 1;
  }
  for (const auto& [mask, frames] : gameInputs) game.queueInput(mask, frames);
  if (openScreen >= 0) game.queueOpenScreen(openScreen, openScreenDelay);
  if (!speakFile.empty()) game.queueSpeech(speakSlot, speakFile, speakDelay);
  if (tagMessageId >= 0) game.queueTagMessage(tagMessageId, tagMessageDelay);
  game.setForceNoise(forceNoise);
  game.setForceFade(forceFade);
  game.setForceWeather(forceWeather);
  game.setForceGrayscale(forceGrayscale);
  game.setForceFadeNoise(forceFadeNoise);
  if (!debugPanel) app.imgui.toggle();  // hidden by default

  if (!screenshot.empty() || benchFrames > 0) {
    const int sequence = benchFrames > 0 ? 0 : std::clamp(screenshotSequence, 0, std::max(runFrames, 0));
    game.advance(static_cast<uint32_t>(std::max(runFrames, 0) - sequence));
    // A sequence draws every frame (so frame-to-frame state like light fades follows) and writes it next to the capture.
    const std::string stem = screenshot.size() > 4 && screenshot.ends_with(".bmp") ? screenshot.substr(0, screenshot.size() - 4) : screenshot;
    for (int k = sequence - 1; k >= 1; --k) {
      game.advance(1);
      game.saveScreenshot(stem + "_" + std::to_string(runFrames - k) + ".bmp", 1280, 720);
    }
    if (sequence > 0) game.advance(1);
    const bool bench = benchFrames > 0;
    const bool ok = bench ? game.bench(static_cast<uint32_t>(benchFrames), 1280, 720, benchCsv) : game.saveScreenshot(screenshot, 1280, 720);
    if (bench) spdlog::info("Bench: {}", ok ? "done" : "failed");
    else spdlog::info("Screenshot {}: {}", screenshot, ok ? "written" : SDL_GetError());
    game.shutdown();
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
      game.handleEvent(ev);
      if (ev.type == SDL_EVENT_QUIT) running = false;
      if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
        if (ev.key.key == SDLK_F1) app.imgui.toggle();
        if (ev.key.key == SDLK_F11) SDL_SetWindowFullscreen(app.window, (SDL_GetWindowFlags(app.window) & SDL_WINDOW_FULLSCREEN) == 0);
      }
    }
    if (game.quitRequested()) running = false;  // menu "Quit", confirmed

    const Uint64 now = SDL_GetPerformanceCounter();
    const float frameMs = static_cast<float>(static_cast<double>(now - last) * 1000.0 / freq);
    last = now;

    // Game mouse (DirectInput, hidden cursor): relative mode while focused and the debug panel is closed.
    const bool captureMouse = !app.imgui.visible() && (SDL_GetWindowFlags(app.window) & SDL_WINDOW_INPUT_FOCUS) != 0;
    if (captureMouse != SDL_GetWindowRelativeMouseMode(app.window)) SDL_SetWindowRelativeMouseMode(app.window, captureMouse);
    game.update(frameMs);
    app.imgui.newFrame(frameMs);
    if (app.imgui.visible()) game.drawUi();

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(app.gpu);
    SDL_GPUTexture* swapchain = nullptr;
    Uint32 width = 0, height = 0;
    if (SDL_WaitAndAcquireGPUSwapchainTexture(cmd, app.window, &swapchain, &width, &height) && swapchain) {
      app.imgui.prepare(cmd);  // ImGui buffer copies: before any render pass
      game.render(cmd, swapchain, width, height);

      SDL_GPUColorTargetInfo target{};
      target.texture = swapchain;
      target.load_op = SDL_GPU_LOADOP_LOAD;  // ImGui draws over the game
      target.store_op = SDL_GPU_STOREOP_STORE;
      SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &target, 1, nullptr);
      app.imgui.draw(cmd, pass);
      SDL_EndGPURenderPass(pass);
    } else {
      // Minimized: still end the ImGui frame begun by newFrame().
      app.imgui.skip();
    }
    SDL_SubmitGPUCommandBuffer(cmd);
    game.finishThumbnail();  // save thumbnail requested by the camera, read back once the GPU is done

    if (maxFrames >= 0 && ++frame >= maxFrames) running = false;
  }

  game.shutdown();  // the session may have rewritten `engine.ini` (options): read it again before adding the window state
  if (!automatic) rememberFullscreen(settingsFile, (SDL_GetWindowFlags(app.window) & SDL_WINDOW_FULLSCREEN) != 0);
  app.shutdown();
  return 0;
}
