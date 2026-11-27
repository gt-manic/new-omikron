#include "debug/model_viewer.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include <spdlog/spdlog.h>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "core/game_models.h"
#include "game/animation_math.h"
#include "game/scene_graph.h"
#include "game/scene_slots.h"
#include "render/draw_list.h"
#include "render/scene_mesh.h"
#include "formats/animation.h"
#include "debug/gpu_shaders.h"
#include "debug/gpu_upload.h"

namespace omikron::debug {

namespace {

// Uniforms of `src/shaders/model.{vert,frag}` (std140).
struct VertexUniforms {
  float mvp[16];
  float lightDir[4];
  float params[4];
};
struct FragmentUniforms {
  float params[4];
};

std::string lower(const std::string& s) {
  std::string out = s;
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

constexpr float kDegToRad = 0.017453292519943295f;
constexpr float kFramesPerSecond = 30.0f;  // dt = 1.0 is 1/30 s

bool endsWithNoCase(const std::string& s, const std::string& suffix) {
  return s.size() >= suffix.size() && lower(s.substr(s.size() - suffix.size())) == suffix;
}

// Role of a `.ANI` animation type, for display only.
const char* kindLabel(uint32_t kind) {
  static const char* const labels[] = {
      "?",           "hit",          "hit",            "hit",            "hit (shot)",      "fall back",       "fall diag. A",
      "fall diag. B", "fall forward", "walk",           "run",            "idle",            "shoot",           "idle and back off",
      "activity: enter", "activity: loop", "activity: exit", "aim rest",     "aim",             "action state 0x17", "melee",
      "melee",       "melee",        "idle (0x17)",    "idle (0x18)",    "armed idle",      "?",               "?",
      "?",           "?",            "turn -90",       "turn +90",       "turn 180",        "side step",       "side step",
      "counted animation"};
  return kind < sizeof labels / sizeof labels[0] ? labels[kind] : "?";
}

}  // namespace

void ModelViewer::init(SDL_GPUDevice* gpu, SDL_Window* window, const std::filesystem::path& gameDir) {
  gpu_ = gpu;
  colorFormat_ = SDL_GetGPUSwapchainTextureFormat(gpu, window);
  if (gameDir.empty()) return;

  files_.emplace(gameDir);
  models_ = listThreeDoModels(*files_);
  if (const auto listing = files_->list("ANIMS"); listing.ok())
    for (const std::string& name : listing.value())
      if (endsWithNoCase(name, ".ani") || endsWithNoCase(name, ".3da") || endsWithNoCase(name, ".ctl")) animFiles_.push_back(name);

  pipelinesReady_ = createPipelines();
  if (!pipelinesReady_) error_ = std::string("Model viewer: 3D rendering: ") + SDL_GetError();
  else {
    std::string o3deError;
    o3deReady_ = o3de_.init(gpu, colorFormat_, SDL_GPU_TEXTUREFORMAT_D32_FLOAT, &o3deError);
    if (!o3deReady_) error_ = o3deError;
  }
}

bool ModelViewer::createPipelines() {
  vertexShader_ = createGpuShader(gpu_, "model_vs", SDL_GPU_SHADERSTAGE_VERTEX, {.uniformBuffers = 1});
  fragmentShader_ = createGpuShader(gpu_, "model_fs", SDL_GPU_SHADERSTAGE_FRAGMENT, {.samplers = 1, .uniformBuffers = 1});
  if (!vertexShader_ || !fragmentShader_) return false;

  SDL_GPUVertexBufferDescription bufferDesc{};
  bufferDesc.slot = 0;
  bufferDesc.pitch = sizeof(render::MeshVertex);
  bufferDesc.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;

  SDL_GPUVertexAttribute attributes[3]{};
  attributes[0].location = 0;
  attributes[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
  attributes[0].offset = offsetof(render::MeshVertex, position);
  attributes[1].location = 1;
  attributes[1].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
  attributes[1].offset = offsetof(render::MeshVertex, normal);
  attributes[2].location = 2;
  attributes[2].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
  attributes[2].offset = offsetof(render::MeshVertex, uv);

  SDL_GPUColorTargetDescription colorTarget{};
  colorTarget.format = colorFormat_;

  SDL_GPUGraphicsPipelineCreateInfo info{};
  info.vertex_shader = vertexShader_;
  info.fragment_shader = fragmentShader_;
  info.vertex_input_state.vertex_buffer_descriptions = &bufferDesc;
  info.vertex_input_state.num_vertex_buffers = 1;
  info.vertex_input_state.vertex_attributes = attributes;
  info.vertex_input_state.num_vertex_attributes = 3;
  info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
  info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
  info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
  info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
  info.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS;
  info.depth_stencil_state.enable_depth_test = true;
  info.depth_stencil_state.enable_depth_write = true;
  info.target_info.color_target_descriptions = &colorTarget;
  info.target_info.num_color_targets = 1;
  info.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
  info.target_info.has_depth_stencil_target = true;

  info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_BACK;
  pipelineCullBack_ = SDL_CreateGPUGraphicsPipeline(gpu_, &info);
  info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
  pipelineCullNone_ = SDL_CreateGPUGraphicsPipeline(gpu_, &info);

  SDL_GPUSamplerCreateInfo samplerInfo{};
  samplerInfo.min_filter = SDL_GPU_FILTER_NEAREST;
  samplerInfo.mag_filter = SDL_GPU_FILTER_NEAREST;
  samplerInfo.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
  samplerInfo.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
  samplerInfo.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
  samplerInfo.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
  sampler_ = SDL_CreateGPUSampler(gpu_, &samplerInfo);

  return pipelineCullBack_ && pipelineCullNone_ && sampler_;
}

void ModelViewer::releaseModel() {
  for (SDL_GPUTexture* t : textures_) SDL_ReleaseGPUTexture(gpu_, t);
  textures_.clear();
  if (vertexBuffer_) SDL_ReleaseGPUBuffer(gpu_, vertexBuffer_);
  vertexBuffer_ = nullptr;
  stopControl();
  for (SDL_GPUTexture* t : o3deTextures_) SDL_ReleaseGPUTexture(gpu_, t);
  o3deTextures_.clear();
  anim_.reset();
  tree_.reset();
  areaMode_ = false;
  model_.reset();
  decoded_.reset();
  mesh_ = render::ModelMesh{};
}

void ModelViewer::shutdown() {
  if (!gpu_) return;
  releaseModel();
  o3de_.shutdown();
  if (depth_) SDL_ReleaseGPUTexture(gpu_, depth_);
  if (sampler_) SDL_ReleaseGPUSampler(gpu_, sampler_);
  if (pipelineCullBack_) SDL_ReleaseGPUGraphicsPipeline(gpu_, pipelineCullBack_);
  if (pipelineCullNone_) SDL_ReleaseGPUGraphicsPipeline(gpu_, pipelineCullNone_);
  if (vertexShader_) SDL_ReleaseGPUShader(gpu_, vertexShader_);
  if (fragmentShader_) SDL_ReleaseGPUShader(gpu_, fragmentShader_);
  depth_ = nullptr;
  sampler_ = nullptr;
  pipelineCullBack_ = pipelineCullNone_ = nullptr;
  vertexShader_ = fragmentShader_ = nullptr;
}

void ModelViewer::select(const std::string& model) {
  const std::string wanted = lower(model);
  for (const std::string& m : models_) {
    if (lower(m) == wanted) {
      loadModel(m);
      return;
    }
  }
  error_ = "Model viewer: model not found: " + model;
}

void ModelViewer::setCamera(float yawDegrees, float pitchDegrees) {
  yaw_ = yawDegrees;
  pitch_ = std::clamp(pitchDegrees, -89.0f, 89.0f);
}

bool ModelViewer::selectArea(uint32_t areaId) {
  if (!files_) return false;
  game::GameSceneSource source(*files_);
  auto area = source.area(areaId);
  if (!area.ok() || area.value()->decor.empty()) {
    error_ = "Model viewer: area " + std::to_string(areaId) + " not found or without decor";
    return false;
  }
  loadModel("DECORS/" + area.value()->decor + ".3DO");
  if (!model_) return false;  // loadModel set the error
  areaId_ = areaId;
  areaMode_ = true;
  areaRenderByte_ = area.value()->renderByte;
  {
    const uint32_t sky = area.value()->dayColors[1];  // background (= fog) color of the second quarter, full day
    fogColor_[0] = static_cast<float>(sky & 0xff) / 255.0f;  // 0x00BBGGRR
    fogColor_[1] = static_cast<float>((sky >> 8) & 0xff) / 255.0f;
    fogColor_[2] = static_cast<float>((sky >> 16) & 0xff) / 255.0f;
    clipMeters_ = area.value()->clipDistance != 0 ? std::min<float>(200.0f, static_cast<float>(area.value()->clipDistance)) : 200.0f;
  }
  uploadO3deTextures();
  tree_.emplace(*model_);
  rebuildSceneMesh();
  spdlog::info("Model viewer: area {}: decor {}, {} nodes, {} triangles; bounds ({:.0f} {:.0f} {:.0f}) to ({:.0f} {:.0f} {:.0f})", areaId, area.value()->decor, model_->nodes.size(),
               mesh_.vertices.size() / 3, mesh_.boundsMin[0], mesh_.boundsMin[1], mesh_.boundsMin[2], mesh_.boundsMax[0], mesh_.boundsMax[1], mesh_.boundsMax[2]);
  if (!flyEyeSet_) {  // the orbit overview is the fly camera's starting point
    const float yaw = yaw_ * kDegToRad, pitch = pitch_ * kDegToRad;
    eye_[0] = target_[0] + std::cos(pitch) * std::sin(yaw) * distance_;
    eye_[1] = target_[1] + std::sin(pitch) * distance_;
    eye_[2] = target_[2] + std::cos(pitch) * std::cos(yaw) * distance_;
  }
  flyEyeSet_ = false;  // the requested position only applies to this area
  return true;
}

static glm::vec3 flyForward(float yawDegrees, float pitchDegrees);

// Original-renderer textures: ARGB 1555 like the original; palette entry 0 when black gives a transparent texel.
void ModelViewer::uploadO3deTextures() {
  for (SDL_GPUTexture* t : o3deTextures_) SDL_ReleaseGPUTexture(gpu_, t);
  o3deTextures_.clear();
  if (!decoded_) return;
  for (const formats::DecodedTexture& t : decoded_->textures) {
    const bool blackFirst = t.palette.size() >= 3 && t.palette[0] == 0 && t.palette[1] == 0 && t.palette[2] == 0;
    std::vector<uint8_t> rgba(t.indices.size() * 4);
    for (size_t i = 0; i < t.indices.size(); ++i) {
      const size_t p = static_cast<size_t>(t.indices[i]) * 3;
      if (p + 2 < t.palette.size()) {
        rgba[i * 4 + 0] = t.palette[p];
        rgba[i * 4 + 1] = t.palette[p + 1];
        rgba[i * 4 + 2] = t.palette[p + 2];
      }
      rgba[i * 4 + 3] = (blackFirst && t.indices[i] == 0) ? 0 : 255;
    }
    o3deTextures_.push_back(uploadRgbaTexture(gpu_, t.descriptor.width, t.descriptor.height, rgba));
  }
}

// One frame of the original renderer: the fly camera (viewer frame, Y up) becomes an original camera (Y down, forward = viewer
// -Z), the CPU pipeline projects the decor and the draws go to the GPU.
void ModelViewer::prepareO3de(uint32_t width, uint32_t height) {
  const glm::vec3 forward = flyForward(yaw_, pitch_);
  render::SceneView view;
  view.cameraPosition[0] = eye_[0];
  view.cameraPosition[1] = -eye_[1];
  view.cameraPosition[2] = -eye_[2];
  view.cameraTarget[0] = eye_[0] + forward.x * 1000.0f;
  view.cameraTarget[1] = -(eye_[1] + forward.y * 1000.0f);
  view.cameraTarget[2] = -(eye_[2] + forward.z * 1000.0f);
  view.fov = 80.0f;  // field of view of the named `.3DO` cameras (always 80)
  view.viewportWidth = static_cast<uint16_t>(std::min<uint32_t>(width, 65535));
  view.viewportHeight = static_cast<uint16_t>(std::min<uint32_t>(height, 65535));
  view.nearClip = 2.0f;
  view.setClipDistances(clipMeters_ * 39.37008f);
  render::PipelineSettings settings;
  settings.envMapAngle = envAngle_;
  const uint32_t gray = static_cast<uint32_t>(std::clamp(model_ ? model_->minBrightness : 0.0f, 0.0f, 1.0f) * 255.0f) & 0xFF;
  settings.colorMin = gray * 0x010101;
  settings.colorMax = 0x00FFFFFF;
  if (areaRenderByte_ == 1) {
    const uint32_t lo = static_cast<uint32_t>(dayValue_) & 0xFF, hi = (static_cast<uint32_t>(dayValue_) + 127) & 0xFF;
    settings.colorMin = lo * 0x010101;
    settings.colorMax = hi * 0x010101;
  }
  render::SceneRasterList list(view, settings);
  std::vector<uint16_t> pages(model_->textures.size());
  for (size_t i = 0; i < pages.size(); ++i) pages[i] = static_cast<uint16_t>(i & 0x3F);
  list.submitScene(*tree_, 0, *model_, pages);
  render::DrawListSettings dls;
  dls.screenWidth = static_cast<float>(width);
  const std::vector<render::DrawBatch> batches = render::buildDrawBatches(list, view, dls);
  O3deRenderer::Frame frame;
  frame.width = static_cast<float>(width);
  frame.height = static_cast<float>(height);
  frame.nearClip = view.nearClip;
  frame.farClip = view.farClip;
  frame.fogStart = view.nearBand;
  frame.fogEnd = view.farClip;
  std::copy(std::begin(fogColor_), std::end(fogColor_), std::begin(frame.fogColor));
  o3de_.upload(batches, frame);
  o3deStats_ = list.stats;
  o3deDraws_ = batches.size();
  o3deVertices_ = o3de_.vertexCount();
}

void ModelViewer::setFlyPosition(float x, float y, float z) {
  eye_[0] = x;
  eye_[1] = y;
  eye_[2] = z;
  flyEyeSet_ = true;
}

// Rebuilds the decor mesh from the node tree (a door moved by a script shows up elsewhere); topology is unchanged.
void ModelViewer::rebuildSceneMesh() {
  if (!model_ || !tree_) return;
  render::ModelMesh built = render::buildSceneMesh(*model_, *tree_);
  if (built.vertices.size() != mesh_.vertices.size()) return;
  std::copy(std::begin(mesh_.boundsMin), std::end(mesh_.boundsMin), std::begin(built.boundsMin));
  std::copy(std::begin(mesh_.boundsMax), std::end(mesh_.boundsMax), std::begin(built.boundsMax));
  mesh_ = std::move(built);
  if (vertexBuffer_ && !updateBuffer(gpu_, vertexBuffer_, mesh_.vertices.data(), mesh_.vertices.size() * sizeof(render::MeshVertex)))
    error_ = std::string("GPU: ") + SDL_GetError();
}

void ModelViewer::loadModel(const std::string& name) {
  releaseModel();
  selectedModel_ = name;
  error_.clear();

  const auto file = files_->read("MESHES/" + name);
  if (!file) {
    error_ = file.error();
    return;
  }
  auto parsed = formats::parseThreeDo(file.value());
  if (!parsed) {
    error_ = parsed.error();
    return;
  }
  const auto dt = files_->read("MESHES/" + name.substr(0, name.size() - 4) + ".3DT");
  if (!dt) {
    error_ = dt.error();
    return;
  }
  auto decoded = formats::decodeThreeDt(parsed.value().textures, dt.value());
  if (!decoded) {
    error_ = decoded.error();
    return;
  }
  model_ = std::move(parsed.value());
  decoded_ = std::move(decoded.value());
  mesh_ = render::buildRestPoseMesh(*model_);
  anim_.emplace(*model_);
  anim_->setOrientation(game::orientationMatrix(0, yawDegrees_, 0));
  resetRoot();

  if (!pipelinesReady_) return;
  if (!mesh_.vertices.empty()) {
    vertexBuffer_ = uploadBuffer(gpu_, SDL_GPU_BUFFERUSAGE_VERTEX, mesh_.vertices.data(),
                                 mesh_.vertices.size() * sizeof(render::MeshVertex));
    if (!vertexBuffer_) error_ = std::string("GPU: ") + SDL_GetError();
  }
  uploadTextures();
  frameCamera();
  if (bank_) anim_->play(*bank_);
  if (ctl_) startControl();
  repose();
}

void ModelViewer::uploadTextures() {
  for (SDL_GPUTexture* t : textures_) SDL_ReleaseGPUTexture(gpu_, t);
  textures_.clear();
  if (!decoded_) return;

  for (const formats::DecodedTexture& t : decoded_->textures) {
    std::vector<uint8_t> rgba(t.indices.size() * 4);
    for (size_t i = 0; i < t.indices.size(); ++i) {
      const size_t p = static_cast<size_t>(t.indices[i]) * 3;
      if (p + 2 < t.palette.size()) {
        rgba[i * 4 + 0] = t.palette[p];
        rgba[i * 4 + 1] = t.palette[p + 1];
        rgba[i * 4 + 2] = t.palette[p + 2];
      }
      rgba[i * 4 + 3] = (keyTransparency_ && t.indices[i] == 0) ? 0 : 255;
    }
    textures_.push_back(uploadRgbaTexture(gpu_, t.descriptor.width, t.descriptor.height, rgba));
  }
}

void ModelViewer::frameCamera() {
  float half[3];
  float diagonal = 0;
  for (int a = 0; a < 3; ++a) {
    target_[a] = 0.5f * (mesh_.boundsMin[a] + mesh_.boundsMax[a]);
    half[a] = 0.5f * (mesh_.boundsMax[a] - mesh_.boundsMin[a]);
    diagonal += half[a] * half[a];
  }
  radius_ = std::max(std::sqrt(diagonal), 1.0f);
  distance_ = radius_ * 2.4f;
}

void ModelViewer::loadAnimFile(const std::string& file) {
  stopControl();
  ctl_.reset();
  ani_.reset();
  bank3da_.reset();
  bank_ = nullptr;
  animFile_.clear();
  classIndex_ = animationIndex_ = 0;
  const auto bytes = files_->read("ANIMS/" + file);
  if (!bytes) {
    error_ = bytes.error();
    return;
  }
  if (endsWithNoCase(file, ".ctl")) {
    auto ctl = formats::parseCtl(bytes.value());
    if (!ctl) {
      error_ = file + " : " + ctl.error();
      return;
    }
    ctl_ = std::move(ctl.value());
  } else if (endsWithNoCase(file, ".3da")) {
    auto bank = formats::parse3da(bytes.value());
    if (!bank) {
      error_ = file + " : " + bank.error();
      return;
    }
    bank3da_ = std::move(bank.value());
    bank_ = &*bank3da_;
  } else {
    auto ani = formats::parseAni(bytes.value());
    if (!ani) {
      error_ = file + " : " + ani.error();
      return;
    }
    ani_ = std::move(ani.value());
  }
  animFile_ = file;
  error_.clear();
}

void ModelViewer::chooseAnimation(size_t classIndex, size_t animationIndex) {
  bank_ = nullptr;
  if (!ani_ || classIndex >= ani_->classes.size() || animationIndex >= ani_->classes[classIndex].animations.size()) return;
  classIndex_ = classIndex;
  animationIndex_ = animationIndex;
  const formats::AniAnimation& a = ani_->classes[classIndex].animations[animationIndex];
  if (a.hasBank) bank_ = &a.bank;
  startAnimation(bank_);
}

// Starts `bank`: blends from the current animation (`ConfigurePersoAnimation`) when blending is on and both banks have the same
// tracks, else sets it directly (`SetPersoMoveAnimation`).
void ModelViewer::startAnimation(const formats::AnimBank* bank) {
  if (!anim_ || !bank) {
    repose();
    return;
  }
  const formats::AnimBank* from = anim_->bank();
  if (fadeFrames_ > 0 && from && from != bank && from->tracks.size() == bank->tracks.size()) {
    const float frozen = std::clamp(anim_->time() - 1.0f, 1.0f, static_cast<float>(from->frameCount));
    anim_->configure(from, frozen, bank, 1.0f, static_cast<uint32_t>(fadeFrames_));
    anim_->setTime(1.0f);
  } else {
    anim_->play(*bank);
  }
  repose();
}

void ModelViewer::resetRoot() {
  rootPos_[0] = rootPos_[1] = rootPos_[2] = 0;
  if (anim_) anim_->pose().setOrigin({0, 0, 0});
}

// Adds one frame of root motion (engine frame) to the character position; the camera may follow.
void ModelViewer::applyRootDelta(const formats::Vec3& delta) {
  if (!rootMotion_ || !anim_) return;
  for (int a = 0; a < 3; ++a) rootPos_[a] += delta[a];
  anim_->pose().setOrigin({rootPos_[0], rootPos_[1], rootPos_[2]});
  if (followCamera_) {
    target_[0] += delta[0];
    target_[1] -= delta[1];  // to the Y-up frame
    target_[2] -= delta[2];
  }
}

void ModelViewer::clearAnimation() {
  stopControl();
  ctl_.reset();
  ani_.reset();
  bank3da_.reset();
  bank_ = nullptr;
  animFile_.clear();
  matchedNodes_ = 0;
  if (model_) {
    anim_.emplace(*model_);
    anim_->setOrientation(game::orientationMatrix(0, yawDegrees_, 0));
    resetRoot();
  }
  repose();
}

void ModelViewer::selectAnimation(const std::string& file, uint32_t classId, uint32_t animationId) {
  if (!files_) return;
  const std::string wanted = lower(file);
  for (const std::string& f : animFiles_) {
    if (lower(f) != wanted) continue;
    loadAnimFile(f);
    if (ctl_) {
      startControl();
      return;
    }
    if (bank3da_) {
      startAnimation(bank_);
      return;
    }
    if (!ani_) return;
    for (size_t c = 0; c < ani_->classes.size(); ++c) {
      if (ani_->classes[c].id != classId) continue;
      for (size_t a = 0; a < ani_->classes[c].animations.size(); ++a)
        if (ani_->classes[c].animations[a].id == animationId) {
          chooseAnimation(c, a);
          return;
        }
    }
    error_ = "Model viewer: animation not found: " + file + " class " + std::to_string(classId) + " id " + std::to_string(animationId);
    return;
  }
  error_ = "Model viewer: animation file not found: " + file;
}

void ModelViewer::startControl() {
  stopControl();
  if (!ctl_ || !model_) return;
  anim_.emplace(*model_);
  host_ = std::make_unique<game::PlacedCharacter>();
  host_->syncOrientation(*anim_);
  control_ = std::make_unique<game::CharacterControl>(*ctl_, *anim_, *host_);
  if (!control_->start(true)) {
    error_ = "Control: cannot start (\"start move not found\")";
    stopControl();
    return;
  }
  error_.clear();
  bank_ = nullptr;
  matchedNodes_ = 0;
  if (const int t = ctl_->firstTable(); t >= 0) {
    const formats::CtlRef start = ctl_->startMove(t);
    if (start.valid() && ctl_->move(start).bank >= 0) {
      const formats::AnimBank& bank = ctl_->banks[static_cast<size_t>(ctl_->move(start).bank)];
      for (const formats::Node& n : model_->nodes)
        if (n.trackId != formats::kAnimNoTrackId && bank.findTrack(n.trackId)) ++matchedNodes_;
    }
  }
  stepAccumulator_ = 0;
  resetRoot();
  repose();
}

void ModelViewer::stopControl() {
  control_.reset();
  host_.reset();
}

// Keyboard: Up / W walk (I2), Left / A (I0), Right / D (I1), Down / S (I3), Shift run (I11), Ctrl modifier (I10).
uint32_t ModelViewer::keyboardInput() const {
  if (ImGui::GetIO().WantCaptureKeyboard) return 0;
  const bool* keys = SDL_GetKeyboardState(nullptr);
  uint32_t mask = 0;
  if (keys[SDL_SCANCODE_UP] || keys[SDL_SCANCODE_W]) mask |= 1u << 2;
  if (keys[SDL_SCANCODE_LEFT] || keys[SDL_SCANCODE_A]) mask |= 1u << 0;
  if (keys[SDL_SCANCODE_RIGHT] || keys[SDL_SCANCODE_D]) mask |= 1u << 1;
  if (keys[SDL_SCANCODE_DOWN] || keys[SDL_SCANCODE_S]) mask |= 1u << 3;
  if (keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT]) mask |= 1u << 11;
  if (keys[SDL_SCANCODE_LCTRL] || keys[SDL_SCANCODE_RCTRL]) mask |= 1u << 10;
  return mask;
}

void ModelViewer::stepControl(uint32_t frames) {
  if (!control_ || !host_ || !anim_) return;
  for (uint32_t i = 0; i < frames; ++i) {
    const formats::Vec3 before = host_->nodeOffset;
    host_->device = uiInput_ | keyboardInput();
    host_->syncOrientation(*anim_);
    if (!control_->update()) {
      error_ = "Control: \"error in control engine\"";
      playing_ = false;
      return;
    }
    for (int a = 0; a < 3; ++a) rootPos_[a] = host_->nodeOffset[a];
    anim_->pose().setOrigin(host_->nodeOffset);
    if (followCamera_) {
      target_[0] += host_->nodeOffset[0] - before[0];
      target_[1] -= host_->nodeOffset[1] - before[1];
      target_[2] -= host_->nodeOffset[2] - before[2];
    }
  }
}

void ModelViewer::simulateControl(uint32_t inputMask, uint32_t frames) {
  if (!control_) return;
  uiInput_ = inputMask;
  stepControl(frames);
  playing_ = false;
  repose();
}

void ModelViewer::setAnimationFrame(float frame) {
  playing_ = false;
  if (anim_) anim_->seek(frame);
  repose();
}

void ModelViewer::advanceFrames(uint32_t frames) {
  if (!anim_ || !anim_->bank()) return;
  for (uint32_t i = 0; i < frames; ++i) applyRootDelta(anim_->tick(1.0f).delta);
  repose();
}

void ModelViewer::fadeTo(uint32_t animationId, uint32_t span, uint32_t steps) {
  if (!ani_ || !anim_) return;
  const formats::AniClass& cls = ani_->classes[std::min(classIndex_, ani_->classes.size() - 1)];
  for (size_t a = 0; a < cls.animations.size(); ++a)
    if (cls.animations[a].id == animationId && cls.animations[a].hasBank) {
      fadeFrames_ = static_cast<int>(span);
      chooseAnimation(classIndex_, a);
      playing_ = false;
      advanceFrames(steps);
      return;
    }
  error_ = "Model viewer: blend animation not found: id " + std::to_string(animationId);
}

// Fly camera view direction (Y up): opposite of the orbit offset for the same angles.
static glm::vec3 flyForward(float yawDegrees, float pitchDegrees) {
  const float yaw = yawDegrees * kDegToRad, pitch = pitchDegrees * kDegToRad;
  return -glm::vec3(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw));
}

void ModelViewer::moveFlyCamera(float seconds) {
  if (ImGui::GetIO().WantCaptureKeyboard) return;
  const bool* keys = SDL_GetKeyboardState(nullptr);
  const glm::vec3 forward = flyForward(yaw_, pitch_);
  const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0, 1, 0)));
  glm::vec3 move(0);
  if (keys[SDL_SCANCODE_W] || keys[SDL_SCANCODE_UP]) move += forward;
  if (keys[SDL_SCANCODE_S] || keys[SDL_SCANCODE_DOWN]) move -= forward;
  if (keys[SDL_SCANCODE_D] || keys[SDL_SCANCODE_RIGHT]) move += right;
  if (keys[SDL_SCANCODE_A] || keys[SDL_SCANCODE_LEFT]) move -= right;
  if (keys[SDL_SCANCODE_SPACE]) move.y += 1;
  if (keys[SDL_SCANCODE_LCTRL]) move.y -= 1;
  if (move == glm::vec3(0)) return;
  const float speed = radius_ * 0.1f * flySpeed_ * ((keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT]) ? 4.0f : 1.0f);
  move = glm::normalize(move) * speed * seconds;
  eye_[0] += move.x;
  eye_[1] += move.y;
  eye_[2] += move.z;
}

void ModelViewer::update(float frameMs) {
  if (areaMode_) {
    moveFlyCamera(frameMs * 0.001f);
    envAngle_ = std::fmod(envAngle_ + 2.0f * frameMs * 0.001f * kFramesPerSecond, 256.0f);
    return;
  }
  if (control_ && playing_ && model_) {
    // Fixed 1/30 s step (dt = 1): the original runs control once per game frame.
    stepAccumulator_ += frameMs * 0.001f * kFramesPerSecond * animSpeed_;
    uint32_t steps = 0;
    while (stepAccumulator_ >= 1.0f && steps < 5) {
      stepAccumulator_ -= 1.0f;
      ++steps;
    }
    if (steps) {
      stepControl(steps);
      repose();
    }
    return;
  }
  if (!playing_ || !anim_ || !anim_->bank() || !model_) return;
  const float dt = frameMs * 0.001f * kFramesPerSecond * animSpeed_;
  applyRootDelta(anim_->tick(dt).delta);
  repose();
}

// Recomputes and rewrites the vertices for the current pose (topology does not change between poses).
void ModelViewer::repose() {
  if (!model_ || !anim_) return;
  matchedNodes_ = 0;
  if (bank_)
    for (const formats::Node& n : model_->nodes)
      if (n.trackId != formats::kAnimNoTrackId && bank_->findTrack(n.trackId)) ++matchedNodes_;
  render::ModelMesh posed = render::buildPosedMesh(*model_, anim_->pose().bones());
  if (posed.vertices.size() != mesh_.vertices.size()) return;
  std::copy(std::begin(mesh_.boundsMin), std::end(mesh_.boundsMin), std::begin(posed.boundsMin));
  std::copy(std::begin(mesh_.boundsMax), std::end(mesh_.boundsMax), std::begin(posed.boundsMax));
  mesh_.vertices = std::move(posed.vertices);
  if (vertexBuffer_ && !mesh_.vertices.empty())
    updateBuffer(gpu_, vertexBuffer_, mesh_.vertices.data(), mesh_.vertices.size() * sizeof(render::MeshVertex));
}

void ModelViewer::handleEvent(const SDL_Event& ev) {
  if (ImGui::GetIO().WantCaptureMouse) return;
  if (ev.type == SDL_EVENT_MOUSE_MOTION && (ev.motion.state & SDL_BUTTON_LMASK)) {
    if (areaMode_) {  // fly camera: look around (view = opposite of the orbit offset)
      yaw_ -= ev.motion.xrel * 0.2f;
      pitch_ = std::clamp(pitch_ - ev.motion.yrel * 0.2f, -89.0f, 89.0f);
    } else {
      yaw_ -= ev.motion.xrel * 0.4f;
      pitch_ = std::clamp(pitch_ + ev.motion.yrel * 0.4f, -89.0f, 89.0f);
    }
  } else if (ev.type == SDL_EVENT_MOUSE_WHEEL) {
    if (areaMode_)
      flySpeed_ = std::clamp(flySpeed_ * std::pow(1.2f, ev.wheel.y), 0.02f, 50.0f);
    else
      distance_ = std::clamp(distance_ * std::pow(0.9f, ev.wheel.y), radius_ * 0.2f, radius_ * 30.0f);
  }
}

void ModelViewer::ensureDepth(uint32_t width, uint32_t height) {
  if (depth_ && depthWidth_ == width && depthHeight_ == height) return;
  if (depth_) SDL_ReleaseGPUTexture(gpu_, depth_);
  SDL_GPUTextureCreateInfo info{};
  info.type = SDL_GPU_TEXTURETYPE_2D;
  info.format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
  info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
  info.width = width;
  info.height = height;
  info.layer_count_or_depth = 1;
  info.num_levels = 1;
  depth_ = SDL_CreateGPUTexture(gpu_, &info);
  depthWidth_ = width;
  depthHeight_ = height;
}

void ModelViewer::render(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, uint32_t width,
                         uint32_t height) {
  ensureDepth(width, height);
  const bool useO3de = areaMode_ && o3deMode_ && o3deReady_ && model_ && tree_ && !model_->textures.empty();
  if (useO3de) prepareO3de(width, height);

  SDL_GPUColorTargetInfo color{};
  color.texture = target;
  color.clear_color = useO3de ? SDL_FColor{fogColor_[0], fogColor_[1], fogColor_[2], 1.0f} : SDL_FColor{0.08f, 0.08f, 0.12f, 1.0f};
  color.load_op = SDL_GPU_LOADOP_CLEAR;
  color.store_op = SDL_GPU_STOREOP_STORE;
  SDL_GPUDepthStencilTargetInfo depth{};
  depth.texture = depth_;
  depth.clear_depth = useO3de ? 0.0f : 1.0f;  // the original renderer writes 1 / W and compares GREATER
  depth.load_op = SDL_GPU_LOADOP_CLEAR;
  depth.store_op = SDL_GPU_STOREOP_DONT_CARE;
  depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
  depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
  SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &color, 1, &depth);

  if (useO3de) {
    o3de_.draw(cmd, pass, o3deTextures_);
  } else if (pipelinesReady_ && model_ && vertexBuffer_ && !mesh_.batches.empty()) {
    const float yaw = yaw_ * kDegToRad, pitch = pitch_ * kDegToRad;
    const glm::vec3 target3(target_[0], target_[1], target_[2]);
    const glm::vec3 offset(std::cos(pitch) * std::sin(yaw), std::sin(pitch),
                           std::cos(pitch) * std::cos(yaw));
    glm::vec3 eye = target3 + offset * distance_;
    glm::mat4 view = glm::lookAtRH(eye, target3, glm::vec3(0, 1, 0));
    const float aspect = static_cast<float>(width) / static_cast<float>(std::max(height, 1u));
    float nearPlane = std::max(radius_ * 0.01f, 0.05f), farPlane = distance_ + radius_ * 20.0f;
    if (areaMode_) {  // fly camera: decors are large (thousands of units)
      eye = glm::vec3(eye_[0], eye_[1], eye_[2]);
      view = glm::lookAtRH(eye, eye + flyForward(yaw_, pitch_), glm::vec3(0, 1, 0));
      nearPlane = std::max(radius_ * 0.0005f, 0.5f);
      farPlane = radius_ * 4.0f;
    }
    const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(45.0f), aspect, nearPlane, farPlane);
    const glm::mat4 mvp = proj * view;

    VertexUniforms vu{};
    std::memcpy(vu.mvp, glm::value_ptr(mvp), sizeof(vu.mvp));
    vu.lightDir[0] = offset.x;  // headlight: follows the camera
    vu.lightDir[1] = offset.y;
    vu.lightDir[2] = offset.z;
    vu.params[0] = useMinBrightness_ ? model_->minBrightness : 0.35f;
    FragmentUniforms fu{};
    fu.params[0] = keyTransparency_ ? 1.0f : 0.0f;

    SDL_GPUBufferBinding vb{};
    vb.buffer = vertexBuffer_;
    SDL_GPUGraphicsPipeline* bound = nullptr;
    for (const render::MeshBatch& batch : mesh_.batches) {
      if (batch.texture >= textures_.size() || !textures_[batch.texture]) continue;
      SDL_GPUGraphicsPipeline* wanted =
          (cullBackFaces_ && !batch.doubleSided) ? pipelineCullBack_ : pipelineCullNone_;
      if (wanted != bound) {
        SDL_BindGPUGraphicsPipeline(pass, wanted);
        SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
        bound = wanted;
      }
      SDL_PushGPUVertexUniformData(cmd, 0, &vu, sizeof(vu));
      SDL_PushGPUFragmentUniformData(cmd, 0, &fu, sizeof(fu));
      SDL_GPUTextureSamplerBinding sb{};
      sb.texture = textures_[batch.texture];
      sb.sampler = sampler_;
      SDL_BindGPUFragmentSamplers(pass, 0, &sb, 1);
      SDL_DrawGPUPrimitives(pass, batch.vertexCount, 1, batch.firstVertex, 0);
    }
  }
  SDL_EndGPURenderPass(pass);
}

bool ModelViewer::saveScreenshot(const std::string& bmpPath, uint32_t width, uint32_t height) {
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

  bool ok = false;
  if (void* pixels = SDL_MapGPUTransferBuffer(gpu_, download, false)) {
    const SDL_PixelFormat fmt = (colorFormat_ == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM)
                                    ? SDL_PIXELFORMAT_ARGB8888
                                    : SDL_PIXELFORMAT_ABGR8888;
    SDL_Surface* surface = SDL_CreateSurfaceFrom(static_cast<int>(width), static_cast<int>(height),
                                                 fmt, pixels, static_cast<int>(width * 4));
    if (surface) {
      ok = SDL_SaveBMP(surface, bmpPath.c_str());
      SDL_DestroySurface(surface);
    }
    SDL_UnmapGPUTransferBuffer(gpu_, download);
  }
  SDL_ReleaseGPUTransferBuffer(gpu_, download);
  SDL_ReleaseGPUTexture(gpu_, offscreen);
  return ok;
}

void ModelViewer::drawUi() {
  ImGui::SetNextWindowSize(ImVec2(520, 520), ImGuiCond_FirstUseEver);
  ImGui::Begin("3DO Geometry");

  if (!files_) {
    ImGui::TextWrapped("Game installation not set (--game-dir or OMIKRON_GAME_DIR).");
    ImGui::End();
    return;
  }
  if (!error_.empty()) ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", error_.c_str());

  {
    static int areaInput = 0;
    ImGui::SetNextItemWidth(120);
    ImGui::InputInt("Area (0-258)", &areaInput);
    ImGui::SameLine();
    if (ImGui::Button("Load decor")) selectArea(static_cast<uint32_t>(std::clamp(areaInput, 0, 258)));
  }
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##filtre", "filter", filter_, sizeof(filter_));
  ImGui::BeginChild("liste", ImVec2(0, 160), ImGuiChildFlags_Borders);
  const std::string needle = lower(filter_);
  for (const std::string& m : models_) {
    if (!needle.empty() && lower(m).find(needle) == std::string::npos) continue;
    if (ImGui::Selectable(m.c_str(), m == selectedModel_)) loadModel(m);
  }
  ImGui::EndChild();

  if (model_) {
    ImGui::Text("%zu nodes, %zu vertices, %zu triangles, %zu quads, %zu textures", model_->nodes.size(),
                model_->vertices.size(), model_->triangles.size(), model_->quads.size(),
                model_->textures.size());
    ImGui::Text("drawn: %zu triangles (%u skipped: no texture or linked vertex missing)",
                mesh_.vertices.size() / 3, mesh_.skippedTriangles);
    ImGui::Text("model minimum brightness: %.2f", model_->minBrightness);

    ImGui::Checkbox("Cull back faces (except double-sided nodes)", &cullBackFaces_);
    ImGui::Checkbox("Lighting floor = model minimum brightness", &useMinBrightness_);
    if (ImGui::Checkbox("Palette index 0 transparent (guess)", &keyTransparency_)) {
      uploadTextures();
    }
    if (ImGui::Button("Recenter camera")) frameCamera();
    ImGui::SameLine();
    if (areaMode_ && o3deReady_) {
      ImGui::Checkbox("Original renderer (CPU pipeline, fog)", &o3deMode_);
      if (o3deMode_) {
        ImGui::Text("%zu of %zu objects visible, %zu triangles, %zu draws, %zu vertices", o3deStats_.objectsVisible, o3deStats_.objectsConsidered, o3deStats_.trianglesQueued, o3deDraws_, o3deVertices_);
        ImGui::SliderFloat("Distance (m)", &clipMeters_, 25.0f, 200.0f);
        if (areaRenderByte_ == 1) ImGui::SliderInt("Time of day (gray v)", &dayValue_, 0, 255);
        ImGui::ColorEdit3("Background / fog", fogColor_);
      }
    }
    if (areaMode_)
      ImGui::TextDisabled("area %u: ZQSD/WASD + Space/Ctrl (Shift: fast), drag: look, wheel: speed", areaId_);
    else
      ImGui::TextDisabled("drag: rotate, wheel: zoom");
    drawAnimationUi();
  }
  ImGui::End();
}

void ModelViewer::drawControlUi() {
  ImGui::Text("%zu groups, %zu banks, %zu combat profiles", ctl_->tables.size(), ctl_->banks.size(), ctl_->profiles.size());
  if (!control_) {
    ImGui::TextWrapped("Pick a model whose skeleton matches this graph (for example PERSOS/KAI_FN.3DO for H1Avnt.CTL).");
    return;
  }
  const formats::CtlRef clip = control_->clip();
  if (clip.valid()) {
    const formats::CtlMove& mv = ctl_->move(clip);
    ImGui::Text("move: %s  (group %s)", mv.name.empty() ? "<transition>" : mv.name.c_str(), ctl_->tables[static_cast<size_t>(clip.table)].name.c_str());
    ImGui::Text("frame %.0f / %.0f; slot flags %02X; repeated %u times", control_->time(), control_->length(), control_->flags, control_->repeatCount());
    if (anim_ && anim_->blending()) ImGui::Text("blend: %.0f / %.0f frames", anim_->time(), anim_->blend().span);
  }
  std::string queue;
  for (uint32_t a : control_->queue()) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%X ", a);
    queue += buf;
  }
  ImGui::Text("action queue: %s", queue.c_str());

  if (ImGui::Button(playing_ ? "Pause" : "Play")) playing_ = !playing_;
  ImGui::SameLine();
  ImGui::SetNextItemWidth(120);
  ImGui::SliderFloat("speed", &animSpeed_, 0.1f, 3.0f, "%.1f");
  ImGui::SameLine();
  if (ImGui::Button("Restart")) startControl();
  ImGui::Checkbox("camera follows", &followCamera_);

  static const char* const kLabels[14] = {"I0 left", "I1 right", "I2 walk", "I3", "I4 hit A", "I5 hit B", "I6 hit C", "I7 hit D", "I8", "I9", "I10 modif.", "I11 run", "I12", "I13"};
  ImGui::TextDisabled("keyboard: arrows / WASD, Shift = run, Ctrl = modifier");
  for (int k = 0; k < 14; ++k) {
    bool on = (uiInput_ >> k) & 1u;
    if (ImGui::Checkbox(kLabels[k], &on)) uiInput_ = on ? (uiInput_ | (1u << k)) : (uiInput_ & ~(1u << k));
    if (k % 4 != 3 && k != 13) ImGui::SameLine();
  }
  if (host_) {
    ImGui::Text("heading %.1f°; position x %.1f  z %.1f; %zu messages", host_->yaw, host_->position[0], host_->position[2], host_->messages.size());
    if (!host_->messages.empty()) ImGui::TextDisabled("last message: %s", host_->messages.back().c_str());
  }
  if (ImGui::Button("Back to center")) {
    if (host_) {
      host_->position = {0, 0, 0};
      host_->nodeOffset = {0, 0, 0};
    }
    resetRoot();
    frameCamera();
    repose();
  }
}

void ModelViewer::drawAnimationUi() {
  if (!ImGui::CollapsingHeader("Animation", ImGuiTreeNodeFlags_DefaultOpen)) return;

  ImGui::SetNextItemWidth(-1);
  if (ImGui::BeginCombo("##fichier", animFile_.empty() ? "(none)" : animFile_.c_str())) {
    if (ImGui::Selectable("(none)", animFile_.empty())) clearAnimation();
    for (const std::string& f : animFiles_)
      if (ImGui::Selectable(f.c_str(), f == animFile_)) {
        loadAnimFile(f);
        if (ctl_) startControl();
        if (bank3da_) startAnimation(bank_);
        if (ani_ && !ani_->classes.empty()) {
          size_t c = 0;
          while (c + 1 < ani_->classes.size() && ani_->classes[c].animations.empty()) ++c;
          chooseAnimation(c, 0);
        }
      }
    ImGui::EndCombo();
  }

  if (ctl_) {
    drawControlUi();
    return;
  }

  if (ani_) {
    const formats::AniClass& cls = ani_->classes[std::min(classIndex_, ani_->classes.size() - 1)];
    if (ImGui::BeginCombo("class", ("class " + std::to_string(cls.id)).c_str())) {
      for (size_t c = 0; c < ani_->classes.size(); ++c)
        if (ImGui::Selectable(("class " + std::to_string(ani_->classes[c].id) + " (" + std::to_string(ani_->classes[c].animations.size()) +
                               " animations)").c_str(), c == classIndex_))
          chooseAnimation(c, 0);
      ImGui::EndCombo();
    }
    ImGui::BeginChild("animations", ImVec2(0, 110), ImGuiChildFlags_Borders);
    for (size_t a = 0; a < cls.animations.size(); ++a) {
      const formats::AniAnimation& an = cls.animations[a];
      char label[160];
      std::snprintf(label, sizeof label, "type %02X %-18s id %-2u %s%3u frames %s", an.kind, kindLabel(an.kind), an.id,
                    an.hasBank ? "" : "(no bank) ", an.hasBank ? an.bank.frameCount : 0u, an.name.c_str());
      if (ImGui::Selectable(label, a == animationIndex_)) chooseAnimation(classIndex_, a);
    }
    ImGui::EndChild();
  }

  if (bank_ && anim_) {
    ImGui::Text("%u frames, %zu tracks; %zu of %zu model nodes have a track", bank_->frameCount, bank_->tracks.size(), matchedNodes_,
                model_ ? model_->nodes.size() : size_t{0});
    if (ImGui::Button(playing_ ? "Pause" : "Play")) playing_ = !playing_;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    ImGui::SliderFloat("speed", &animSpeed_, 0.1f, 3.0f, "%.1f");
    float time = anim_->time();
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderFloat("##image", &time, 1.0f, static_cast<float>(std::max(bank_->frameCount, 2u)), "frame %.1f")) {
      playing_ = false;
      anim_->seek(time);
      repose();
    }
    if (anim_->blending())
      ImGui::Text("blend: %.0f %%, %.0f / %.0f frames", 100.0f * anim_->time() / anim_->blend().span, anim_->time(), anim_->blend().span);

    ImGui::SetNextItemWidth(120);
    ImGui::SliderInt("blend (frames)", &fadeFrames_, 0, 12);
    ImGui::SameLine();
    ImGui::TextDisabled("0: cut; 5: original value");
    ImGui::Checkbox("root motion", &rootMotion_);
    ImGui::SameLine();
    ImGui::Checkbox("camera follows", &followCamera_);
    ImGui::SetNextItemWidth(160);
    if (ImGui::SliderFloat("heading", &yawDegrees_, 0.0f, 360.0f, "%.0f°")) anim_->setOrientation(game::orientationMatrix(0, yawDegrees_, 0));
    ImGui::SameLine();
    if (ImGui::Button("Back to center")) {
      resetRoot();
      frameCamera();
      repose();
    }
    ImGui::Text("position: x %.1f  y %.1f  z %.1f (engine frame)", rootPos_[0], rootPos_[1], rootPos_[2]);
  }
}

}  // namespace omikron::debug
