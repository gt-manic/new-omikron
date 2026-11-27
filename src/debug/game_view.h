#pragma once

// The game view: runs `game::GameSession` at 30 fps and draws its scenes through the original's CPU pipeline
// (`render/cpu_pipeline`) and the GPU (`debug/o3de_renderer`) from the game camera, with the sky (`game/sky`) and, on top,
// the engine's 2D command list (`UiRenderer`). Metal (macOS) or Vulkan (Windows, Linux): `debug/gpu_shaders`.

#include <SDL3/SDL.h>

#include <array>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/frame_timing.h"
#include "core/game_files.h"
#include "core/session_record.h"
#include "debug/audio_output.h"
#include "debug/film_grain_renderer.h"
#include "debug/model_textures.h"
#include "debug/movie_player.h"
#include "debug/o3de_renderer.h"
#include "debug/ssao_renderer.h"
#include "debug/trace_inputs.h"
#include "debug/ui_renderer.h"
#include "game/game_session.h"
#include "game/input_flush.h"
#include "game/ui_scenes.h"
#include "render/draw_list.h"
#include "render/env_animation.h"
#include "render/scene_layer.h"

namespace omikron::debug {

class GameView {
 public:
  // `slot`: save to load at once (-1: the start menu opens, driven by arrows and Enter).
  // `skipIntro`: `g_bSkipIntro` (`NOFMV`), no `FLIS` video at startup or after the menu idle wait; otherwise intro videos play at
  // the end of `init`. `splash`: the `IMAGES\OMIKRON.BMP` title screen (five seconds) at the end of `init`, even with `skipIntro`.
  // Game time mode and the seed forced on every `srand`; call before `init`. Default: deterministic, no forced seed.
  void setTiming(FrameTiming::Mode mode, std::optional<uint32_t> seed);

  // Record the session into this directory (`--record`) or replay one (`--replay`); call before `init`. Replays work on temporary
  // copies of `GAMES` and `engine.ini`, so nothing of the user's is written. False (and `error`) if the directory is unreadable.
  void setRecordDirectory(std::filesystem::path directory) { recordDirectory_ = std::move(directory); }
  bool loadRecording(const std::filesystem::path& directory);

  bool init(SDL_GPUDevice* gpu, SDL_Window* window, const std::filesystem::path& gameDir, int slot, const std::string& saveFile = {}, bool skipIntro = true, bool splash = false);
  void shutdown();

  // `update` advances by real time (measured frame or fixed 1/30 s step); `advance` by a frame count (captures, deterministic mode).
  void update(float frameMs);
  void advance(uint32_t frames);

  void handleEvent(const SDL_Event& ev);
  void drawUi();
  void render(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, uint32_t width, uint32_t height);
  bool saveScreenshot(const std::string& bmpPath, uint32_t width, uint32_t height);
  // Save thumbnail (`CaptureSaveThumbnail`, 0x4331b0): when requested, `render` copies the world (before the UI) to a download
  // buffer; call this after submitting to wait for the GPU, shrink to 128 x 96 in 5-5-5 and hand it to the session. No-op otherwise.
  void finishThumbnail();
  bool ready() const { return session_ != nullptr; }
  // The player confirmed "Quit" in a game menu (`PostQuitMessage`).
  bool quitRequested() const { return (session_ != nullptr && session_->quitRequested()) || (movies_ != nullptr && movies_->quitRequested()); }
  // Scripted inputs (captures): logical mask held for `frames` frames from the save load; they replace the keyboard while any remain.
  void queueInput(uint32_t mask, uint32_t frames) { scripted_.emplace_back(mask, frames); }
  // Debug actions `delay` frames after the save load:
  // - `queueOpenScreen`: open I2D screen `id` (Sneak 9, slider 7, shop 0x1A, Multiplan 2...); the game scene replaces the menu's
  //   around frame 200.
  // - `queueSpeech` (`--speak`): make a character say a `MORPH` file (e.g. `03119E.3DM`); `slot` -1 = the player.
  // - `queueTagMessage` (`--tag-message`): `DisplayTagMessage(id)` (opcode 0x5C); a type 0x10 object shows its cutscene image.
  void queueTagMessage(int id, int delay) {
    tagMessageId_ = id;
    tagMessageDelay_ = delay;
  }
  void queueSpeech(int slot, std::string file, int delay) {
    speechSlot_ = slot;
    speechFile_ = std::move(file);
    speechDelay_ = delay;
    speechQueued_ = true;
  }
  void queueOpenScreen(int id, int delay = 50) {
    openScreen_ = id;
    openScreenDelay_ = delay;
  }
  void setForceNoise(bool on) { forceNoise_ = on; }  // diagnostic: screen noise stays on
  void setForceFadeNoise(bool on) { forceFadeNoise_ = on; }  // diagnostic: fight-log noise stays armed
  void setForceWeather(bool on) { forceWeather_ = on; }  // diagnostic: weather starts at once (0 -> 2, 200 particles)
  void setForceGrayscale(bool on) { forceGrayscale_ = on; }  // diagnostic: render backend 1 (grayscale, opcode 0x96) from frame 1
  void setForceFade(bool on) { forceFade_ = on; }    // diagnostic: curtain closes and a blue fade arms 150 frames after the load request
  const std::string& error() const { return error_; }
  // Replay a trace's inputs (keys, mouse, Escape) instead of the keyboard; call before the first frame. The trace drives the start
  // menu, so `--save` must name the matching `GAMES` and `init`'s `slot` must be -1.
  bool loadReplay(const std::string& tracePath);
  // Benchmark: `frames` frames (one engine step, then an off-screen `width` x `height` render waited on the GPU), per-phase ms;
  // summary on stdout, one line per frame in `csvPath` if not empty.
  bool bench(uint32_t frames, uint32_t width, uint32_t height, const std::string& csvPath);

 private:
  struct RenderTimings {
    double prepMs = 0;    // characters and sky prepared for rendering
    double submitMs = 0;  // `SceneRasterList`: transform, light, clip, queue
    double batchMs = 0;   // `buildDrawBatches`: bucket sort, draw-list vertices
    double uploadMs = 0;  // clip-space conversion and GPU upload (`O3deRenderer::upload`)
    double encodeMs = 0;  // render pass (texture binds and draws)
  };
  struct FrameTimings {
    uint32_t frame = 0, areaId = 0;
    double simMs = 0, renderCpuMs = 0, gpuWaitMs = 0, totalMs = 0;
    RenderTimings render;
    size_t objects = 0, triangles = 0, draws = 0;
  };
  bool benchFrame(uint32_t width, uint32_t height, FrameTimings& out);
  struct SceneStats {
    uint32_t areaId = 0;
    size_t objects = 0, triangles = 0, draws = 0, lit = 0;
  };
  bool prepareEntry(int entryIndex, const render::SceneView& view, const render::DrawListSettings& settings, float frameWidth, float frameHeight, O3deRenderer& renderer, std::array<float, 3>* fogColor, SceneStats* stats);
  void prepareSceneLayers(uint32_t width, uint32_t height);
  void step(uint64_t uptimeUs);
  uint32_t inputMask() const;
  // Mouse buttons as `PollInputDevices` sees them: bit k if the button bound to action k of the current family is down
  // (`mouseBindings`, `DIMOFS_BUTTON0` .. 3 = 0x0C .. 0x0F).
  uint32_t mouseButtonMask() const;
  // `GetFirstPressedButton(&code, deviceMask)` (0x43e360), read live (false during a replay: the original reads devices, not the trace).
  bool firstPressedButton(int deviceMask, uint32_t& code);
  bool liveFirstPressedButton(int deviceMask, uint32_t& code) const;
  void typeCharacter(char c);
  FrameDigest digest();
  bool startRecording();
  bool prepareReplayFiles();
  void checkReplay();
  void ensureDepth(uint32_t width, uint32_t height);
  void ensureNoiseTextures(uint32_t width, uint32_t height);
  int supersampleFactor(uint32_t width, uint32_t height) const;
  bool ensureSupersampleTargets(uint32_t width, uint32_t height, int factor);
  void resolveSupersample(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, uint32_t width, uint32_t height);
  int msaaSamples(uint32_t worldWidth, uint32_t worldHeight) const;
  bool msaaSupported(int samples) const;
  bool ensureMsaaTargets(uint32_t worldWidth, uint32_t worldHeight, int samples, bool linearDepth);

  SDL_GPUDevice* gpu_ = nullptr;
  SDL_Window* window_ = nullptr;
  SDL_GPUTextureFormat colorFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
  std::optional<GameFiles> files_;
  std::unique_ptr<game::GameSession> session_;
  std::unique_ptr<WindowMoviePlayer> movies_;  // `FLIS` videos (`game/intro_movies`)
  AudioOutput audio_;  // sound output fed by the session's sound device (closed before it)
  std::unique_ptr<ModelTextures> textures_;
  std::array<O3deRenderer, 2> renderers_;
  std::deque<O3deRenderer> layerRenderers_;  // the frame's UI 3D scenes, one renderer each, created on demand
  struct PreparedLayer {
    const render::Ui2dSceneLayer* layer = nullptr;
    const UiRenderer::Segment* segment = nullptr;
    std::vector<O3deRenderer*> renderers;
    struct {
      int x = 0, y = 0, w = 0, h = 0;
    } scissor;
  };
  std::vector<PreparedLayer> preparedLayers_;
  UiRenderer ui_;
  std::map<uint32_t, std::shared_ptr<formats::Area>> areas_;
  std::unique_ptr<game::GameSceneSource> areaSource_;
  SDL_GPUTexture* depth_ = nullptr;
  uint32_t depthWidth_ = 0, depthHeight_ = 0;
  // Supersampled world (`EngineSettings::supersampling`): enlarged color and depth, plus the 2x step of a 4x downsample.
  SDL_GPUTexture* worldHi_ = nullptr;
  SDL_GPUTexture* worldMid_ = nullptr;
  SDL_GPUTexture* depthHi_ = nullptr;
  uint32_t supersampleWidth_ = 0, supersampleHeight_ = 0;
  int supersampleFactor_ = 1;
  // World MSAA (`EngineSettings::msaa`): multisampled color, depth and, with SSAO, view depth at world-pass size; resolved into
  // the target (or `worldHi_` when supersampled) and `linearDepth_`.
  SDL_GPUTexture* colorMs_ = nullptr;
  SDL_GPUTexture* depthMs_ = nullptr;
  SDL_GPUTexture* linearDepthMs_ = nullptr;
  uint32_t msaaWidth_ = 0, msaaHeight_ = 0;
  int msaaSamples_ = 1;
  // SSAO (`EngineSettings::ambientOcclusion`): world-pass view depth, active scene projection, and the effect.
  SsaoRenderer ssao_;
  bool ssaoReady_ = false;
  SDL_GPUTexture* linearDepth_ = nullptr;
  uint32_t linearDepthWidth_ = 0, linearDepthHeight_ = 0;
  SsaoRenderer::View ssaoView_;
  bool ensureLinearDepth(uint32_t width, uint32_t height);
  // Film grain (`EngineSettings::filmGrain`): the world is drawn into `canvas_`, copied to `scratch_`, redrawn with grain before the UI.
  FilmGrainRenderer filmGrain_;
  bool filmGrainReady_ = false;
  // UI screen noise alters what is already drawn: the frame goes to copyable `canvas_`, copied to `scratch_` at each noise
  // boundary, then onto the target.
  SDL_GPUTexture* canvas_ = nullptr;
  SDL_GPUTexture* scratch_ = nullptr;
  uint32_t noiseTexturesWidth_ = 0, noiseTexturesHeight_ = 0;
  SDL_GPUTransferBuffer* thumbnailDownload_ = nullptr;  // world copy that `finishThumbnail` shrinks
  uint32_t thumbnailWidth_ = 0, thumbnailHeight_ = 0, thumbnailCapacity_ = 0;
  bool thumbnailCopied_ = false;
  SDL_GPUTexture* benchTarget_ = nullptr;  // `bench` off-screen target
  uint32_t benchWidth_ = 0, benchHeight_ = 0;
  RenderTimings renderTimings_;
  std::unique_ptr<TraceInputs> replay_;
  uint32_t replayPolled_ = 0;  // last input state read from the trace (held until the next record)
  const TraceInputFrame* replayRands_ = nullptr;  // trace frame whose `rand()` values are served (only during the engine step)
  std::vector<bool> replayRandUsed_;
  bool renderersReady_ = false;

  std::vector<std::pair<uint32_t, uint32_t>> scripted_;
  size_t scriptedIndex_ = 0;
  uint32_t scriptedUsed_ = 0;
  uint32_t loadedFrame_ = 0;
  int autoSlot_ = -1;
  bool started_ = false;
  int openScreen_ = -1;
  int tagMessageId_ = -1, tagMessageDelay_ = 0;
  bool speechQueued_ = false;
  int speechSlot_ = -1;
  int speechDelay_ = 0;
  std::string speechFile_;
  int openScreenDelay_ = 50;
  bool forceNoise_ = false, forceFade_ = false, forceFadeNoise_ = false, forceWeather_ = false, forceGrayscale_ = false;
  // The original's render backend 1 (`GameSession::renderBackend`), or forced by `--force-grayscale`.
  bool grayscale() const { return forceGrayscale_ || (session_ && session_->renderBackend() == 1); }
  uint32_t frame_ = 0;
  std::filesystem::path recordDirectory_;
  std::filesystem::path engineSettingsFile_;
  std::optional<SessionRecorder> recorder_;
  bool recordFailed_ = false;
  std::vector<char> pendingChars_;       // typed since the last frame, for recording
  std::optional<SessionRecording> recording_;
  std::filesystem::path recordingDirectory_, replayFiles_;  // replayed directory; temporary copies
  RecordedFrame input_;                  // current frame's inputs
  uint32_t replayIdentical_ = 0;         // frames identical to the recording
  bool replayDiverged_ = false;
  FrameTiming timing_;
  std::optional<uint32_t> seed_;
  struct {  // Original mode: measured clock, for the log summary
    uint64_t firstUs = 0, lastUs = 0;
    uint32_t frames = 0;
    double sum = 0;
    float minimum = 0, maximum = 0;
  } measured_;
  bool paused_ = false;
  bool escapeDown_ = false;
  game::HeldInputFilter heldFilter_;  // actions held at the last `FlushInputBuffers`, ignored until released
  float mouseX_ = 0, mouseY_ = 0;  // unread mouse motion (relative `GetDeviceState` accumulates until read)
  bool suspended_ = false;  // `g_nGameplaySuspended` at the end of the previous frame (log)
  static constexpr uint32_t kScriptedEscape = 0x80000000u;  // Escape, in a `queueInput` mask
  render::EnvironmentAnimation env_, shownEnv_;  // color wave and texture scroll; values the last render got
  std::string error_;

  // What the last frame drew.
  std::vector<SceneStats> sceneStats_;
  float clearColor_[3] = {0.1f, 0.1f, 0.15f};
};

}  // namespace omikron::debug
