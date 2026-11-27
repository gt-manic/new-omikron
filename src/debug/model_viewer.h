#pragma once

// `.3DO` geometry viewer (developer tool): textured model with an orbit camera, to check the loaders. Its own mesh path is
// not the original renderer (no CPU projection, lighting or buckets); area mode can switch to the engine's CPU pipeline.

#include <SDL3/SDL.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/animation.h"
#include "formats/ctl.h"
#include "formats/three_do.h"
#include "formats/three_dt.h"
#include "game/animation_state.h"
#include "game/character_control.h"
#include "game/placed_character.h"
#include "game/scene_nodes.h"
#include "debug/o3de_renderer.h"
#include "render/cpu_pipeline.h"
#include "render/model_mesh.h"

namespace omikron::debug {

class ModelViewer {
 public:
  void init(SDL_GPUDevice* gpu, SDL_Window* window, const std::filesystem::path& gameDir);
  void shutdown();

  // Command-line selection: model like `PERSOS/KIL3_FN.3DO`.
  void select(const std::string& model);
  void setCamera(float yawDegrees, float pitchDegrees);
  // Decor of an area (`IAM\AREA`) as a `SceneNodeTree`, meshed by `render::buildSceneMesh` like the game, with a fly camera
  // (ZQSD / WASD, Space / Ctrl, Shift: fast; left drag: look; wheel: speed). False if the area does not exist.
  bool selectArea(uint32_t areaId);
  // Fly camera position (viewer frame, Y up); orientation from `setCamera`.
  void setFlyPosition(float x, float y, float z);
  // Command line: file in `ANIMS\` (`policier.ani`, `SLF_112.3DA`), class and animation id (ignored for a `.3DA`);
  // `setAnimationFrame` shows one frame and stops playback.
  void selectAnimation(const std::string& file, uint32_t classId, uint32_t animationId);
  void setAnimationFrame(float frame);
  // Command line: blends to `animationId` of the same class over `span` frames, then advances `steps` frames (playback stopped).
  void fadeTo(uint32_t animationId, uint32_t span, uint32_t steps);
  void advanceFrames(uint32_t frames);
  // Command line, with a `.CTL` chosen by `selectAnimation`: runs `frames` control frames with these logical inputs held (bits 0..13).
  void simulateControl(uint32_t inputMask, uint32_t frames);

  // Once per frame, before `drawUi()`.
  void update(float frameMs);

  void handleEvent(const SDL_Event& ev);

  // Between ImGui::NewFrame() and ImGui::Render().
  void drawUi();

  // Clears color and depth and draws the model: first pass of the frame, before ImGui.
  void render(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, uint32_t width, uint32_t height);

  // Renders off-screen (without ImGui) to a BMP.
  bool saveScreenshot(const std::string& bmpPath, uint32_t width, uint32_t height);

 private:
  bool createPipelines();
  void releaseModel();
  void loadModel(const std::string& model);
  void uploadTextures();
  void frameCamera();
  void rebuildSceneMesh();
  void uploadO3deTextures();
  void prepareO3de(uint32_t width, uint32_t height);
  void moveFlyCamera(float seconds);
  void ensureDepth(uint32_t width, uint32_t height);
  void loadAnimFile(const std::string& file);
  void chooseAnimation(size_t classIndex, size_t animationIndex);
  void clearAnimation();
  void repose();
  void resetRoot();
  void drawAnimationUi();

  SDL_GPUDevice* gpu_ = nullptr;
  SDL_GPUTextureFormat colorFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
  std::optional<GameFiles> files_;
  std::vector<std::string> models_;
  std::string selectedModel_;
  std::string error_;
  char filter_[64] = "";

  bool pipelinesReady_ = false;
  SDL_GPUShader* vertexShader_ = nullptr;
  SDL_GPUShader* fragmentShader_ = nullptr;
  SDL_GPUGraphicsPipeline* pipelineCullBack_ = nullptr;
  SDL_GPUGraphicsPipeline* pipelineCullNone_ = nullptr;
  SDL_GPUSampler* sampler_ = nullptr;
  SDL_GPUTexture* depth_ = nullptr;
  uint32_t depthWidth_ = 0, depthHeight_ = 0;

  std::optional<formats::ThreeDoModel> model_;
  std::optional<formats::ThreeDt> decoded_;
  render::ModelMesh mesh_;
  SDL_GPUBuffer* vertexBuffer_ = nullptr;
  std::vector<SDL_GPUTexture*> textures_;

  // Loaded animation file, chosen bank, current pose (local matrices persist across frames).
  std::vector<std::string> animFiles_;
  std::string animFile_;
  std::optional<formats::AniFile> ani_;
  std::optional<formats::AnimBank> bank3da_;
  const formats::AnimBank* bank_ = nullptr;
  size_t classIndex_ = 0, animationIndex_ = 0;
  std::optional<game::AnimationState> anim_;
  bool playing_ = true;
  float animSpeed_ = 1.0f;
  int fadeFrames_ = 5;       // blend on animation change (0: cut); 5 is the original's default
  size_t matchedNodes_ = 0;  // model nodes with a track in the bank
  // Root motion: accumulated character displacement (engine frame, Y down) and heading (degrees).
  bool rootMotion_ = true;
  bool followCamera_ = false;
  float yawDegrees_ = 0.0f;
  float rootPos_[3] = {0, 0, 0};
  // Driven by a `.CTL` move graph (`game::CharacterControl`).
  std::optional<formats::CtlFile> ctl_;
  std::unique_ptr<game::PlacedCharacter> host_;
  std::unique_ptr<game::CharacterControl> control_;
  float stepAccumulator_ = 0;
  uint32_t uiInput_ = 0;  // logical inputs ticked in the UI
  void startControl();
  void stopControl();
  void stepControl(uint32_t frames);
  uint32_t keyboardInput() const;
  void drawControlUi();
  void startAnimation(const formats::AnimBank* bank);
  void applyRootDelta(const formats::Vec3& delta);

  // Area mode: the decor is a node scene, the camera flies.
  uint32_t areaId_ = 0;
  bool areaMode_ = false;
  std::optional<game::SceneNodeTree> tree_;
  // Original renderer (CPU pipeline `render/cpu_pipeline`, draws `render/draw_list`) instead of the viewer mesh.
  O3deRenderer o3de_;
  bool o3deReady_ = false;
  bool o3deMode_ = true;
  std::vector<SDL_GPUTexture*> o3deTextures_;       // one RGBA texture per descriptor (buckets cite the index, up to 63)
  int areaRenderByte_ = 0;                          // `Area::renderByte`: 1 = color floor and ceiling follow the time of day
  int dayValue_ = 99;                               // gray v (minimum); v + 127 (maximum) when `areaRenderByte_` = 1
  float fogColor_[3] = {0.55f, 0.6f, 0.7f};         // scene+0x150
  float envAngle_ = 0;                              // `g_flEnvMapAngle`: +2 per frame at 30 fps, mod 256; animated color wave (water)
  float clipMeters_ = 200.0f;                       // "Clipping Distance" option, 200 m (`UpdateSceneClipDistances`)
  render::SceneRasterList::Stats o3deStats_;
  size_t o3deDraws_ = 0, o3deVertices_ = 0;
  float eye_[3] = {0, 0, 0};  // fly camera
  float flySpeed_ = 1.0f;     // times the base speed (a tenth of the scene radius per second)
  bool flyEyeSet_ = false;

  // Orbit camera around the model center.
  float yaw_ = 20.0f, pitch_ = 10.0f;  // degrees; yaw 0 faces the model front
  float distance_ = 5.0f;
  float target_[3] = {0, 0, 0};
  float radius_ = 1.0f;

  bool cullBackFaces_ = true;       // double-sided nodes are never culled
  bool keyTransparency_ = false;    // guess: palette index 0 is transparent
  bool useMinBrightness_ = true;    // lighting floor = model minimum brightness
};

}  // namespace omikron::debug
