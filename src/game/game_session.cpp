#include "game/game_session.h"
#include "game/character_shadow.h"
#include "game/object_voices.h"
#include "game/key_names.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

#include "core/orig_addr.h"
#include "formats/ctl.h"
#include "formats/save_games.h"
#include "formats/scene_effects.h"
#include "game/effect_sprites.h"
#include "game/area_map.h"
#include "game/ui_hooks.h"
#include "game/ui_providers.h"
#include "render/day_cycle.h"
#include "render/projection.h"

namespace omikron::game {

// Scenario engine start modes.
class GameSession::StartHost : public ScenarioEngine::Host {
 public:
  explicit StartHost(GameSession& session) : session_(session) {}
  void seedScenarioStart() override { session_.seedScenario(true); }
  void loadScenarioStart() override { session_.seedScenario(false); }
  void swapActiveScene() override { session_.swapActiveScene(); }
  void loadScenarioFromSave(int id) override { session_.loadScenarioFromSave(id); }
  void loadPersoAnimBank() override { session_.loadExplorationBank(); }
  void loadDialogue(int index) override {
    if (auto e = session_.dialogue_.load(index)) session_.fail(e->message);
  }
  void endDialogue() override {
    session_.dialogue_.finish();
    session_.dispatchObjectTick();  // `HandleObjectTickEvent` of the `EndDialogue` command and of mode 3
  }
  // `StartScreenFlash(color, duration, 0)` (0x41e020): the 15-unit white flash after a save load and at the end of a cutscene.
  void startScreenFlash(uint32_t rgb, int duration) override { session_.fade_.startFlash(rgb, duration, 0); }

 private:
  GameSession& session_;
};

// What traffic object camera states (`PasserSystem`) ask of the player, camera and areas.
class GameSession::TrafficHost : public TrafficCameraHost {
 public:
  explicit TrafficHost(GameSession& session) : session_(session) {}
  Perso* player() override { return session_.persos_.player(); }
  int activeSceneIndex() override { return session_.persos_.activeSceneIndex; }
  int cameraMode() override { return session_.characterHost_.cameraMode(); }
  void setCameraMode(const CameraModeRequest& request) override { session_.characterHost_.setCameraMode(request); }
  void setScreenFadeMode(int fadeOut) override { session_.characterHost_.setScreenFadeMode(fadeOut); }
  // `SetPersoVisibility(perso, v)`: `SetPersoControlRenderEnabled(slot, v)` then `SetPersoControlHidden(slot, v == 0)`.
  void setPlayerVisible(bool visible) override {
    if (Perso* p = player(); p && p->control) {
      p->control->setRenderEnabled(visible);
      p->control->setHiddenArgument(!visible);
    }
  }
  // `RestoreObjectRendering(g_pPlayerPerso->+0x08, 8)` of `CallSliderToPosition` and `SeatPlayerInSlider`.
  void showPlayerModel() override {
    if (session_.persos_.activeSceneIndex >= 0) session_.persos_.setModelRenderSuppressed(session_.persos_.activeSceneIndex, false);
  }
  void offsetPlayerNode(const Vec3& delta) override {
    if (session_.persos_.activeSceneIndex >= 0) session_.persos_.offsetNode(session_.persos_.activeSceneIndex, delta);
  }
  // `SetObjectWorldMatrix(node, matrix)`: the root node's external matrix, applied to the ROOT node by `ApplyToObjectChildren`.
  void setPlayerNodeMatrix(const Mat3& matrix) override {
    const int slot = session_.persos_.activeSceneIndex;
    if (slot < 0) return;
    Perso& p = session_.persos_.at(slot);
    // The character's own matrix: the root node points at it again; another object's (the slider) is followed every frame (`updateCrowd`).
    if (&matrix == &p.worldMatrix)
      p.boundMatrix.reset();
    else
      p.boundMatrix = matrix;
    if (p.root >= 0) {
      SceneNode& root = session_.graph_.entryNodes(p.homeEntry).node(p.root);
      root.external = matrix;
      root.hasExternal = true;  // the node's matrix pointer is no longer null
    }
  }
  void movePlayerWithCollision() override {
    if (Perso* p = player()) {
      ObjectRef hitNode;
      Vec3 normal, hit;
      session_.physics_->moveCharacterWithCollision(*p, hitNode, normal, hit);
    }
  }
  void resetPositionInterpolation() override { session_.updater_.md.positionInterpolating = 0; }
  int switchSceneArea(int index, Vec3* position) override { return session_.switchSceneArea(index, position); }
  uint32_t activeSceneArea() override {
    const int e = session_.graph_.activeEntry();
    return e >= 0 ? session_.graph_.entry(e).areaId : PasserSystem::kCrowdScene;
  }
  uint32_t persoSceneArea(const Perso& p) override {
    return p.entry >= 0 && p.entry < 2 && session_.graph_.entry(p.entry).state != 0 ? session_.graph_.entry(p.entry).areaId : PasserSystem::kCrowdScene;
  }
  bool pathSceneActive() override {
    for (int i = 0; i < 2; ++i) {
      const SceneGraph::Entry& e = session_.graph_.entry(i);
      if (e.state != 0 && e.pathsLoaded) return true;
    }
    return false;
  }
  void dispatchObjectTick() override { session_.dispatchObjectTick(); }
  // `UpdatePersoList` (0x454bb0), object-under-player test: `PickObjectInBox` below the player; the hit object is "special"
  // if its name (object+0x10) starts with `X` or `OP` (word 0x504F).
  bool playerOnSpecialObject(const Vec3& position) override {
    CollisionQueries::InBox box;
    if (!session_.physics_->queries().pickObjectInBox(position[0], position[1], position[2], box)) return false;
    const ObjectView view = session_.physics_->world().view(box.node);
    if (!view.sn) return false;
    const std::string& name = view.sn->name;
    return (!name.empty() && name[0] == 'X') || name.rfind("OP", 0) == 0;
  }

 private:
  GameSession& session_;
};

// What the camera reads from and asks of the rest of the game.
class GameSession::SessionCameraHost : public CameraHost {
 public:
  explicit SessionCameraHost(GameSession& session) : session_(session) {}
  CameraPerso perso(int index) override {
    CameraPerso out;
    if (index < 0 || index >= PersoSystem::kCount) return out;
    const Perso& p = session_.persos_.at(index);
    out.valid = true;
    out.position = p.position;
    out.rotation = {p.rotX, p.yaw, p.rotZ};
    out.boundMax = p.boundMax;
    out.yaw = p.yaw;
    out.state = static_cast<int>(p.state);
    out.hasHead = p.parts[PartTete] >= 0;
    out.target = {p.target[0], p.target[1], p.target[2]};
    if (p.root >= 0) {
      const formats::Vec3 root = session_.graph_.entryNodes(p.homeEntry).position(p.root);
      out.rootPosition = {root[0], root[1], root[2]};
    }
    return out;
  }
  CameraPerso player() override {
    CameraPerso out;
    if (session_.persos_.activeSceneIndex >= 0) out = perso(session_.persos_.activeSceneIndex);
    return out;
  }
  // `ApplyToObjectChildren(Perso + 8)` (current pose into the nodes, then subtree world matrices), then the head node's render and
  // object positions and the root node's heading.
  CameraPersoNodes persoNodes(int index) override {
    CameraPersoNodes out;
    if (index < 0 || index >= PersoSystem::kCount) return out;
    Perso& p = session_.persos_.at(index);
    if (p.root < 0 || p.homeEntry < 0) return out;
    out.valid = true;
    session_.persos_.syncPose(p);
    const Mat3 world = session_.persos_.rootWorldRotation(index);
    out.rootHeading = static_cast<float>(std::atan2(static_cast<double>(-world[8]), static_cast<double>(-world[6])) * 57.29577951308232 - -90.0);
    if (p.parts[PartTete] >= 0) {
      SceneNodeTree& tree = session_.graph_.entryNodes(p.homeEntry);
      const SceneNode& head = tree.node(p.parts[PartTete]);
      out.headRenderPosition = {head.renderPosition[0], head.renderPosition[1], head.renderPosition[2]};
      const formats::Vec3 object = tree.position(p.parts[PartTete]);
      out.headObjectPosition = {object[0], object[1], object[2]};
    }
    return out;
  }
  // `GetSceneRecordAt(index)`: position of the scene object's main node and its placement angles.
  bool sceneObject(int index, CameraVec3& position, CameraVec3& rotation) override {
    if (!SceneObjects::valid(index) || session_.objects_.record(index).node < 0) return false;
    const formats::Vec3 at = session_.objects_.position(index);
    position = {at[0], at[1], at[2]};
    const formats::Vec3& angles = session_.objects_.record(index).rotation;
    rotation = {angles[0], angles[1], angles[2]};
    return true;
  }
  int activeSceneIndex() override { return session_.persos_.activeSceneIndex; }
  // `IsSceneEntryActiveByIndex` (0x419a70): the entry state byte (+0x6E) is 2 (in the chain).
  bool sceneEntryActive(int index) override { return index >= 0 && index < 2 && session_.graph_.entry(index).state == 2; }
  bool pickBelow(const CameraVec3& point, float& distance, bool& liquid) override {
    CollisionQueries::InBox box;
    if (!session_.physics_->queries().pickObjectInBox(point[0], point[1], point[2], box)) return false;
    distance = box.distance;
    liquid = (session_.physics_->world().view(box.node).flags() & 0x20000000u) != 0;
    return true;
  }
  bool intersectSegment(const CameraVec3& from, const CameraVec3& to, CameraVec3& hit, bool& liquid) override {
    CollisionQueries::Segment segment;
    if (!session_.physics_->queries().intersectSegmentObjects(from, to, segment)) return false;
    hit = segment.hit;
    liquid = (session_.physics_->world().view(segment.node).flags() & 0x20000000u) != 0;
    return true;
  }
  void armThumbnailRefresh() override { session_.thumbnailPending_ = true; }
  void completeCameraWait(int poolSlot) override {
    if (session_.cameraWaitTap) session_.cameraWaitTap(poolSlot);
    session_.loop_->scenario().completeCameraWait(poolSlot);
  }
  bool sceneCamera(CameraSceneState& state) override {
    const SceneCamera* camera = session_.graph_.activeSceneCamera();
    if (camera == nullptr) return false;
    state.position = camera->position;
    state.target = camera->target;
    state.roll = camera->roll;
    state.fov = camera->fov;
    return true;
  }
  bool duelActive() override { return session_.duel_.active(); }
  bool updateDuelCameraRig(CameraVec3& position, CameraVec3& target) override {
    session_.duel_.updateCameraRig();
    const Duel::CameraRig& rig = session_.duel_.cameraRig();
    position = rig.position;
    target = {rig.pivotX, rig.targetY, rig.targetZ};
    return true;
  }
  // Raw track point of a type 9 link: the shortkey (integer position, heading in degrees) `SwitchSceneArea` returned.
  bool rawTrackPoint(int ref, CameraVec3& position, int16_t& angle) override {
    if (ref < PasserSystem::kShortKeyRef || ref >= PasserSystem::kShortKeyRef + 0x10000) return false;
    const formats::SceneShortKey* key = session_.slots_.findShortKey(ref - PasserSystem::kShortKeyRef);
    if (key == nullptr) return false;
    position = {static_cast<float>(key->position[0]), static_cast<float>(key->position[1]), static_cast<float>(key->position[2])};
    angle = key->angle;
    return true;
  }
  bool objectWorldPosition(int ref, CameraVec3& position) override { return session_.passers_.objectPosition(ref, position); }
  bool objectAimDirection(int ref, CameraVec3& direction) override { return session_.passers_.objectDirection(ref, direction); }
  // `(g_pPlayerPerso->+0x08, 0x100, 8)`: bit 0x100 is node flag 0x08000000 (animated colors), set or cleared on the player
  // model's root and its whole subtree: underwater, the lit player takes the `ApplyAnimatedVertexColor` color wave.
  // Deviation: without a player nothing happens (the original would dereference `g_pPlayerPerso`).
  void setPlayerUnderwater(bool underwater) override {
    ORIG_ADDR(0x00437220);  // ApplyObjectRenderFlags
    ORIG_ADDR(0x004372d0);  // ClearObjectRenderFlags
    Perso* player = session_.persos_.player();
    if (player == nullptr || player->homeEntry < 0 || player->root < 0) return;
    SceneNodeTree& tree = session_.graph_.entryNodes(player->homeEntry);
    tree.walkSubtree(player->root, [&](int n) {
      if (underwater) tree.node(n).flags |= 0x08000000u;
      else tree.node(n).flags &= ~0x08000000u;
    });
  }

 private:
  GameSession& session_;
};

// What `ScanScenarioZones` asks of the camera: the `CameraFromSceneEntity` command.
class GameSession::ZoneHost : public ScenarioZones::Host {
 public:
  explicit ZoneHost(GameSession& session) : session_(session) {}
  void cameraFromSceneEntity(const ZoneRef& zone) override { session_.cameraFromZone(zone); }

 private:
  GameSession& session_;
};

// What combat asks of the session: camera (`SetCameraMode(0xE)` on entry), HUD, fades and the `SCPTDATA` scene (`fight.scx`
// on entry, `aventure.scx` on exit).
class GameSession::DuelHost : public Duel::Host {
 public:
  explicit DuelHost(GameSession& session) : session_(session) {}
  void startDuelCamera(const CameraModeRequest& request) override { session_.characterHost_.setCameraMode(request); }
  void initializeHud() override { session_.hud_->initializeGauges(); }
  void setScreenFadeMode(int fadeOut) override { session_.fade_.setMode(fadeOut); }
  void startDuelScene() override { session_.loadScptDataScene("fight.SCX"); }  // `StartFightScene`: `LoadScptDataScene("fight.scx")`
  void presentation(const char* what) override {
    if (std::string(what) == "LoadScptDataScene(aventure.scx)") session_.loadScptDataScene("aventure.SCX");
  }

 private:
  GameSession& session_;
};

// What the HUD asks of the rest of the game: clock, player stats, screen; what to draw goes to `hudDisplay` if any.
class GameSession::HudHost : public Hud::Host {
 public:
  explicit HudHost(GameSession& session) : session_(session) {}
  Hud::Screen screen() override {
    Hud::Screen s;
    const auto [width, height] = session_.logicalScreen();  // `g_dwScreenResolution` (the 4:3 frame in widescreen)
    s.width = static_cast<uint16_t>(width);
    s.height = static_cast<uint16_t>(height);
    s.viewportLeft = 0;  // `RenderGameFrame` resets the viewport to full screen at the start of each frame
    s.viewportRight = s.width;
    s.viewportHeight = s.height;
    s.viewportYOffset = 0;
    const Perso* player = session_.persos_.player();
    s.swimming = player != nullptr && player->state == PersoState::Swimming;
    return s;
  }
  uint32_t elapsedTime() override { return session_.world_.elapsedTime(); }
  int stat(int slot, int stat) override {
    const auto value = session_.tagCharacters_.getCharacterStat(slot == -1 ? session_.persos_.activeSceneIndex : slot, stat);
    return value.ok() ? value.value() : 0;
  }
  bool hasPlayer() override { return session_.persos_.player() != nullptr; }
  // With UI drawing on (`enableUiDrawing`) the HUD is queued on the frame's 2D list; `hudDisplay` also gets the description (tests).
  // Deviation (widescreen): gauges, their particles and the panels are anchored to their screen edge (`render::Ui2dAnchor`);
  // the centered swim bar stays in the 4:3 frame.
  void drawGauge(const Hud::GaugeView& v) override {
    if (session_.drawingHud()) {
      session_.hudList_.setAnchor(sideAnchor(v.side));
      hud_draw::drawGauge(screen(), v, *session_.hudResources_, session_.hudList_);
      session_.hudList_.setAnchor(render::Ui2dAnchor::Frame);
    }
    if (session_.hudDisplay) session_.hudDisplay->drawGauge(v);
  }
  void drawSwimTimer(const Hud::SwimTimerView& v) override {
    if (session_.drawingHud()) hud_draw::drawSwimTimer(screen(), v, *session_.hudResources_, session_.hudList_);
    if (session_.hudDisplay) session_.hudDisplay->drawSwimTimer(v);
  }
  void drawPanels(const Hud::PanelsView& v) override {
    if (session_.drawingHud()) {
      const size_t firstCall = session_.textCalls_.size();
      session_.hudList_.setAnchor(render::Ui2dAnchor::Left);
      hud_draw::drawPanels(screen(), v, *session_.hudResources_, session_.hudList_, session_.textHost(&session_.textCalls_));
      session_.hudList_.setAnchor(render::Ui2dAnchor::Frame);
      for (size_t i = firstCall; i < session_.textCalls_.size(); ++i) session_.textCalls_[i].anchor = render::Ui2dAnchor::Left;
    }
    if (session_.hudDisplay) session_.hudDisplay->drawPanels(v);
  }
  void drawParticle(const Hud::ParticleView& v) override {
    if (session_.drawingHud()) {
      session_.hudList_.setAnchor(sideAnchor(v.side));
      hud_draw::drawParticle(v, session_.hudList_);
      session_.hudList_.setAnchor(render::Ui2dAnchor::Frame);
    }
    if (session_.hudDisplay) session_.hudDisplay->drawParticle(v);
  }

 private:
  static render::Ui2dAnchor sideAnchor(int side) { return side == Hud::kLeft ? render::Ui2dAnchor::Left : render::Ui2dAnchor::Right; }
  GameSession& session_;
};

// The camera parts of `RenderGameFrame`: scenario camera opcodes and `UpdateCameraAudioSwitch`.
class GameSession::LoopHost : public GameLoop::Host {
 public:
  explicit LoopHost(GameSession& session) : session_(session) {}
  void cameraCut(const World::Listener::CameraCut& cut) override { session_.cameraCut(cut); }
  void cameraShake(float duration, int amplitude) override { session_.camera_->startShake(duration, amplitude); }
  bool presentation(uint16_t opcode, std::span<const int32_t> args, const vm::TagContext& ctx) override {
    // 0x89 `StopTagCutscene` (0x405ba0): `HandleObjectTickEvent`; open screens, including the shooting screen, get their end
    // function called.
    if (opcode == 0x89) session_.dispatchObjectTick();
    if (opcode == 0x5C) session_.displayTagMessage(args);
    if (opcode == 0x5E) session_.loadTagBitmap(args);
    if (opcode == 0x90) session_.startTagSpeechMorph(args, ctx);
    // 0x83 `StartTagMusicVolumeFade` (0x405a10): `FadeMusicVolumeTo(target, frames)`.
    if (opcode == 0x83 && args.size() >= 2) session_.audio_.fadeMusicTo(args[0], args[1]);
    // 0x7A `EnableTagPath` (0x405570) / 0x7B `DisableTagPath` (0x4055c0): `SetScenePathActiveById(id, 1 / 0)` on the active effect
    // bank; the interpreter only forwards them in the execution pass (`g_dwTagBlockActive` = 0).
    if ((opcode == 0x7A || opcode == 0x7B) && !args.empty()) session_.sceneEffects_.setPathActive(args[0], opcode == 0x7A);
    // 0x86 `RestoreTagMirrorNode` (0x405ad0) / 0x87 `SuspendTagMirrorNode` (0x405af0), outside the resume pass (guaranteed by the
    // interpreter): `SetMirrorNodeActive(1 / 0)`, the mirror node comes back or is set aside.
    if (opcode == 0x86 || opcode == 0x87) session_.graph_.setMirrorVisible(opcode == 0x86);
    // 0x96 `EnableTagRenderBackend1` (0x406050) / 0x97 `EnableTagRenderBackend0` (0x406070), outside the resume pass:
    // `SelectRenderBackend(1 / 0)`, grayscale or normal 3D rendering. The surface cache rebuild (`RebuildSurfaceCacheBackend1`
    // 0x42fe80 / `RebuildSurfaceCache` 0x42fc10) has no equivalent: the engine converts texels when drawing (`o3de.frag`).
    if (opcode == 0x96 || opcode == 0x97) session_.renderBackend_ = opcode == 0x96 ? 1 : 0;
    session_.tagFade(opcode, args, ctx);
    ++session_.presented_[opcode];  // the windowless engine renders nothing: it counts what a display host would receive
    return true;
  }
  bool insertBestTime(int character, int timeVariable, int page) override { return session_.insertBestTimeAndShowScores(character, timeVariable, page); }
  void updateProjectiles() override { session_.shooter_.updateProjectiles(); }
  bool cameraFollowEnabled() override { return session_.sliderDrive_->enabled(); }
  void updateCameraSystem() override { session_.sliderDrive_->update(session_.updater_.globals.dt); }
  void pollInput() override { session_.i2d_.pollInput(); }
  void updateObjectTimers() override { session_.i2d_.update(session_.world_.elapsedTime()); }
  void addFireProjectile(Perso* p) override {
    if (p != nullptr) session_.shooter_.fireProjectile(*p);
  }
  void updateCameraAudioSwitch() override {
    session_.camera_->updateAudioSwitch(session_.updater_.globals.dt);
    session_.camera_->advanceEnvironmentMap(session_.updater_.globals.dt);
  }
  void placeSky() override {
    const CameraSystem::Published& cam = session_.camera_->published();  // `g_adwGameCameraState`, copied by `UpdateCameraAudioSwitch`
    session_.graph_.placeSky({cam.position[0], cam.position[1], cam.position[2]}, session_.settings_.miscMeshFollow != 0);
  }
  void flush2DRenderList() override {
    session_.queueWorldLayers();
    session_.applyPageViewports();
    session_.drawTextMenu();
    session_.drawMessage();
    session_.renderShootScreen();
    session_.advanceFades();
    session_.runWeather();
    session_.applyFadeNoise();
  }
  void drawTimerText(const std::string& text) override { omikron::game::drawTimerText(text, session_.textHost(&session_.textCalls_)); }
  // `UpdateAreaSlotObjectColors` (0x41e7a0), the underwater camera part. Time-of-day colors are recomputed by the display.
  void updateAreaSlotObjectColors() override { session_.sceneUnderwater_ = session_.camera_->audioSwitchState() == 1; }

 private:
  GameSession& session_;
};

void GameSession::ScreenHost::resumeGame() { session_.loop_->resumeGame(); }
void GameSession::ScreenHost::flushPendingBitmap() { session_.characterHost_.flushPendingI2DBitmap(); }
bool GameSession::ScreenHost::cinematicSceneActive() { return session_.loop_->scenario().cinematicSceneActive; }

// `InsertTagBestTimeAndShowScores` (0x405cd0). Operands: character, time variable, page (local variables already resolved by the
// interpreter). Character -1 is the active player; `GetCharacterStat` maps any slot outside 0..99 to id -1, the ACTIVE
// character's record; stat 6 is the name (record + 8, 32 bytes). `InsertSortedTagStat` inserts name and time, then
// `LoadI2DBitmap(0x24, page, -1)` pauses the player and opens the screen on the page (display only for pages 1 to 3).
bool GameSession::insertBestTimeAndShowScores(int character, int timeVariable, int page) {
  ORIG_ADDR(0x00405cd0);  // InsertTagBestTimeAndShowScores
  int slot = character == -1 ? persos_.activeSceneIndex : character;
  const int16_t id = slot >= 0 && slot < PersoSystem::kCount ? slots_.persoSlotIds[static_cast<size_t>(slot)] : int16_t{-1};
  const std::span<const uint8_t> record = persos_.ficheBytes(id);
  std::array<uint8_t, 32> name{};
  if (record.size() >= 8 + name.size()) std::memcpy(name.data(), record.data() + 8, name.size());
  const auto time = world_.scenario().getScenarioVariable(timeVariable);
  if (!time.ok()) {
    errors_.push_back("InsertTagBestTimeAndShowScores: variable " + std::to_string(timeVariable) + " out of state");
    return true;
  }
  settings_.insertBestTime(page, name, time.value());
  characterHost_.pauseForScreen(0x24, -1, page);
  return true;
}

// `LoadGameSlotsTable` (0x408a10): the 32-byte name of each of the 256 `IAM\GAMES` slots; slots the menu deleted are empty.
bool GameSession::MenuHost::loadSlotNames(std::array<std::string, StartMenu::kSlotCount>& names) {
  for (std::string& n : names) n.clear();
  std::filesystem::path path = session_.savePath_;
  if (path.empty()) {
    auto resolved = session_.files_.resolve("IAM/GAMES");
    if (!resolved.ok()) return false;
    path = resolved.value();
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  for (int i = 0; i < StartMenu::kSlotCount; ++i) {
    char raw[32] = {};
    if (!in.seekg(static_cast<std::streamoff>(formats::saveSlotOffset(i))) || !in.read(raw, sizeof raw)) break;
    if (cleared_.count(i) == 0) names[static_cast<size_t>(i)].assign(raw, strnlen(raw, sizeof raw));
  }
  for (const auto& [slot, name] : saved_) names[static_cast<size_t>(slot)] = name.substr(0, 0x20);
  return true;
}

// `LoadGameSlotsTable` (0x408a10), continued: date (+0x20), time (+0x24) and label (32 bytes at slot +0x6c) of the 256 slots.
// A slot the menu wrote since the file was opened keeps the game date and time at save; its label (part of the scenario
// state) is not rebuilt.
void GameSession::MenuHost::loadSlotDetails(std::array<SaveSlotDetails, StartMenu::kSlotCount>& details) {
  for (SaveSlotDetails& d : details) d = {};
  std::filesystem::path path = session_.savePath_;
  if (path.empty()) {
    auto resolved = session_.files_.resolve("IAM/GAMES");
    if (!resolved.ok()) return;
    path = resolved.value();
  }
  std::ifstream in(path, std::ios::binary);
  if (in) {
    for (int i = 0; i < StartMenu::kSlotCount; ++i) {
      const std::streamoff base = static_cast<std::streamoff>(formats::saveSlotOffset(i));
      int32_t clock[2] = {};
      char label[32] = {};
      if (!in.seekg(base + 0x20) || !in.read(reinterpret_cast<char*>(clock), sizeof clock)) break;
      if (!in.seekg(base + 0x6C) || !in.read(label, sizeof label)) break;
      details[static_cast<size_t>(i)] = {clock[0], clock[1], std::string(label, strnlen(label, sizeof label))};
    }
  }
  for (const auto& [slot, d] : savedDetails_) details[static_cast<size_t>(slot)] = d;
}

// `ResetPersoControlSlot` (0x45a9a0) and `SetPersoControlHidden` (0x45a870) on the player's control slot (pause and resume).
void GameSession::MenuHost::resetPlayerControl() {
  if (Perso* player = session_.persos_.player()) {
    if (CharacterControl* control = player->control.get()) control->resetControlSlot();
  }
}
void GameSession::MenuHost::applyInputBindings(int family) {
  ORIG_ADDR(0x0045bff0);  // ApplyInputBindings
  session_.characterHost_.applyInputBindings(family);
  resetPlayerControl();
}
void GameSession::MenuHost::setPlayerControlHidden(bool argument) {
  if (Perso* player = session_.persos_.player()) {
    if (CharacterControl* control = player->control.get()) control->setHiddenArgument(argument);
  }
}

// `ClearSaveSlot` (0x4090a0): with `enableSaveWriteBack` the slot name is cleared in `IAM\GAMES`; otherwise the deletion stays
// in memory (`cleared_`).
void GameSession::MenuHost::clearSlot(int slot) {
  if (slot < 0 || slot >= StartMenu::kSlotCount) return;
  if (session_.writeBackSaves_) {
    session_.editSaveFile("ClearSaveSlot", [slot](std::span<uint8_t> file) { return formats::clearSaveSlot(file, slot); });
    return;
  }
  cleared_.insert(slot);
  saved_.erase(slot);
  savedDetails_.erase(slot);
}

// `GetCharacterStat` (0x40b360) / `SetCharacterStat` (0x40b8d0) for the active character (`FetchCharacterStatValue` 0x42b1c0).
int GameSession::MenuHost::characterStat(int stat) {
  const auto value = session_.tagCharacters_.getCharacterStat(session_.persos_.activeSceneIndex, stat);
  return value.ok() ? value.value() : 0;
}
void GameSession::MenuHost::setCharacterStat(int stat, int value) { session_.tagCharacters_.setCharacterStat(session_.persos_.activeSceneIndex, stat, value); }

// `ExecuteScenarOpcode`, command AddZoneAndGetVariable (0x2A): `AddZoneToScene(0x19, active slot)` (the area's event script
// 0x19), then the value of scenario variable `IAM\GLOBAL` +0x48 (the advice cost).
int GameSession::MenuHost::addZoneAndGetVariable() {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode
  session_.screenCommands_.emplace_back(42, 0);
  session_.characterHost_.addZoneToScene(0x19);
  const auto value = session_.world_.scenario().getScenarioVariable(session_.global_->adviceVariable);
  if (!value.ok()) {
    session_.fail("AddZoneAndGetVariable: " + value.error());
    return 0;
  }
  return value.value();
}

// `ExecuteScenarOpcode`, command BuyObject (0x26) on list 2: the active character's rings (record +0xAE, stat 5) are compared
// to the cost as signed words: below the cost the command returns 0; otherwise they are debited and it returns 1 (status
// `args[1]` is not written).
bool GameSession::MenuHost::buyAdvice(int cost) {
  session_.screenCommands_.emplace_back(38, cost);
  return session_.payAdvice(cost);
}
bool GameSession::payAdvice(int cost) {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode
  const int16_t rings = static_cast<int16_t>(menuHost_.characterStat(5));
  if (rings < static_cast<int16_t>(cost)) return false;
  menuHost_.setCharacterStat(5, static_cast<int16_t>(rings - static_cast<int16_t>(cost)));
  return true;
}

// `SaveCurrentGameToSlot` (0x408ef0) called from the save screen (`SaveGameSlotByClassId` 0x47adb0,
// `ExecuteSaveGameSlotAction` 0x47ba30), then `DAT_009103c8 = 0` (the options screen has nothing left to save: the header was
// just written with the slot). Without `enableSaveWriteBack` the slot takes the save name (`g_dwSaveHeaderDefaults`) and
// the game date, in memory only.
void GameSession::MenuHost::saveToSlot(int slot) {
  if (slot < 0 || slot >= StartMenu::kSlotCount) return;
  const bool written = session_.saveCurrentGameToSlot(slot);
  session_.i2d_.options().clearDirty();
  if (session_.writeBackSaves_) {
    if (written) {
      cleared_.erase(slot);
      saved_.erase(slot);
      savedDetails_.erase(slot);
    }
    return;
  }
  cleared_.erase(slot);
  saved_[slot] = session_.saveName_;
  const int32_t unitsPerHour = session_.updater_.globals.gameTimeUnitsPerHour;
  savedDetails_[slot] = {static_cast<int32_t>(session_.gameClockTime()), formats::gameTimeHourOffset(session_.gameTimeMilliseconds(), static_cast<uint32_t>(unitsPerHour)), {}};  // `GetGameClockTime`, `GetGameTimeHourOffset`
}

// `ClearSaveSlotsByName` (0x409100). Without a file the original does nothing.
void GameSession::MenuHost::clearSlotsByName(const std::string& name) {
  if (session_.writeBackSaves_) {
    std::error_code ec;
    if (!std::filesystem::exists(session_.saveFilePath(), ec)) return;  // `LoadGameSlotsTable` returns 0
    session_.editSaveFile("ClearSaveSlotsByName", [&name](std::span<uint8_t> file) {
      auto cleared = formats::clearSaveSlotsByName(file, name);
      if (!cleared.ok()) return Result<bool>(omikron::fail(cleared.error()));
      return Result<bool>(true);
    });
    return;
  }
  std::array<std::string, StartMenu::kSlotCount> names;
  loadSlotNames(names);
  for (int i = 0; i < StartMenu::kSlotCount; ++i) {
    if (names[static_cast<size_t>(i)] == name) cleared_.insert(i);
  }
}

// `WriteSaveGameData` (0x408e70): called by `CreateNewSaveGame` when `LoadGameSlotsTable` finds no file: the current settings
// header and 256 empty slots.
void GameSession::MenuHost::createSaveFile() {
  session_.characterHost_.note("WriteSaveGameData (new game)");
  if (!session_.writeBackSaves_) return;
  auto file = formats::makeNewSaveFile(session_.settings_.toHeader());
  if (!file.ok()) {
    session_.fail("WriteSaveGameData: " + file.error());
    return;
  }
  if (auto written = formats::writeSaveFile(session_.saveFilePath(), file.value()); !written.ok()) session_.fail("WriteSaveGameData: " + written.error());
}

// `SetPendingScenarioId` (0x408fb0): `RunScenarMode` loads the save as soon as no scene context is waiting.
void GameSession::MenuHost::setPendingScenarioId(int slot) { session_.loop_->scenario().pendingScenarioId = slot; }

// `ConsumeCapturedKeyboardChar` (0x4397b0): the character typed since the last read (0: none).
char GameSession::MenuHost::consumeChar() {
  if (!capturing_) return 0;
  const char c = typed_;
  typed_ = 0;
  return c;
}

// Sneak scenario commands (`ExecuteScenarCommand` 0x4067d0) and the actions its buttons trigger. Object lists are those of
// `ObjectLists` (0 inventory, 1 chest, 2 advice log, 3 shop stock).
// SetObjectListContext: `g_pCurrentObjectList` = the list; GetObjectListCount: object count of the current list (status 3
// without a list); LoadActiveObjectRecord: the index must be in the list (status 3 otherwise), the object is loaded as a
// scene object for display.
void GameSession::ScreenHost::setObjectListContext(int list) {
  session_.currentObjectList_ = list;
  session_.screenCommands_.emplace_back(25, list);
}

ui::Host::Reply GameSession::ScreenHost::objectListCount() {
  session_.screenCommands_.emplace_back(29, 0);
  if (session_.currentObjectList_ < 0 || session_.currentObjectList_ >= ObjectLists::kCount) return {0, 3};
  return {session_.world_.objectLists().count(session_.currentObjectList_), 0};
}

ui::Host::Reply GameSession::ScreenHost::loadActiveObjectRecord(int index) {
  session_.screenCommands_.emplace_back(30, index);
  return session_.loadActiveObject(index);
}

// `RegisterZone` (0x4095d0).
int GameSession::registerZone(int objectId) {
  ORIG_ADDR(0x004095d0);  // RegisterZone
  for (size_t i = 0; i < slots_.objectSlotIds.size(); ++i) {
    if (slots_.objectSlotIds[i] == -1) {
      slots_.objectSlotIds[i] = static_cast<int16_t>(objectId);
      return static_cast<int>(i);
    }
  }
  return -1;
}

// `ExecuteScenarOpcode`, case LoadActiveObjectRecord (with `LoadObjectModel` 0x41c980, `BuildObjectModelFilename` 0x40baf0,
// `ResolveActiveObjectRecord` 0x42b2c0). For an object other than the active one, the old one is unloaded
// (`ClearInventorySlot`, `UnloadSceneObjectRecord`), the new one's long text (`+0x118`, 0x400 bytes) is copied into
// `DAT_004e6720` and, outside the advice list (2), it takes a slot (`RegisterZone`) and its model
// `MESHES\OBJETS\<name>.3DO` is loaded into a separate scene. Returns the active object's scene slot (-1: none), not the index.
ui::Host::Reply GameSession::loadActiveObject(int index) {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode
  if (currentObjectList_ < 0 || currentObjectList_ >= ObjectLists::kCount) return {0, 3};
  if (index < 0 || index >= world_.objectLists().count(currentObjectList_)) return {0, 3};
  const int id = world_.objectLists().slot(currentObjectList_, static_cast<size_t>(index));
  if (id != activeObjectId_) {
    unloadActiveObject();
    objectHeader(id);  // loads the catalog
    activeObjectDescription_ = id >= 0 && static_cast<size_t>(id) < objectMessages_.size() ? objectMessages_[static_cast<size_t>(id)].substr(0, 0x400) : std::string();
    if (currentObjectList_ != 2) {
      activeObjectSlot_ = registerZone(id);
      if (activeObjectSlot_ >= 0 && id >= 0 && static_cast<size_t>(id) < objectNames_.size()) {
        auto model = objectSource_.object(objectNames_[static_cast<size_t>(id)] + ".3DO");  // `BuildObjectModelFilename`: name and extension
        if (model.ok()) {
          uiScenes_.load(UiScenes::kObjectBase + activeObjectSlot_, model.value());
          // `LoadObjectModel`: first node lit and pinned, "tir" node detached (`DetachObjectFromParent` removes it from the head
          // nodes: the Waver beam is not drawn in the preview). `RegisterObjectLight`: no object model carries a light, so
          // objects keep their scene's minimum color (only `armure.3DO`, minimum brightness 0.039, comes out almost black).
          if (SceneNodeTree* tree = uiScenes_.tree(UiScenes::kObjectBase + activeObjectSlot_); tree != nullptr) {
            if (const int first = tree->sceneTop(0); first >= 0) {
              tree->node(first).lit = true;
              tree->node(first).flags |= 0x200000u;
            }
            if (const int muzzle = tree->find("tir", 0); muzzle >= 0) tree->detach(muzzle);
          }
        } else {
          fail("Object " + objectNames_[static_cast<size_t>(id)] + ": " + model.error());
        }
      }
    }
    activeObjectId_ = id;
  }
  return {activeObjectSlot_, 0};
}

void GameSession::unloadActiveObject() {
  if (activeObjectSlot_ < 0) return;
  uiScenes_.release(UiScenes::kObjectBase + activeObjectSlot_);  // `UnloadSceneObjectRecord`
  objects_.freeSlot(activeObjectSlot_);                          // `ClearInventorySlot`
  activeObjectSlot_ = -1;
}

// UI scenes of the draw hooks: the three rotating objects, the animated preview character, the active object
// (`ResolveActiveObjectRecord` reloads the list object's model when needed, like the scenario command), the world scene and
// the game camera.
void GameSession::fillSceneHooks(ui::UiHookState& hooks) {
  for (int k = 0; k < 3; ++k) hooks.cinematicScenes[static_cast<size_t>(k)] = uiScenes_.view(UiScenes::kSetek + k);
  hooks.animationScene = uiScenes_.view(UiScenes::kAnimation);
  hooks.resolveActiveObject = [this](int index) {
    if (index == -1) return -1;
    const ui::Host::Reply reply = loadActiveObject(index);
    return reply.status == 3 ? -1 : reply.value;
  };
  hooks.objectScene = [this](int slot) { return slot >= 0 && slot < SceneObjects::kCount ? uiScenes_.view(UiScenes::kObjectBase + slot) : ui::UiScene{}; };
  hooks.activeSceneHandle = graph_.activeEntry() >= 0 ? UiScenes::kActive : 0;
  hooks.gameCamera = gameCameraState();
}

// `g_adwGameCameraState` (0x90e120): the game camera (position, target, roll, field of view in degrees).
render::Ui2dSceneLayer::Camera GameSession::gameCameraState() {
  render::Ui2dSceneLayer::Camera camera;
  if (!camera_) return camera;
  // The camera shown (blended during a transition), as `CopyCameraState(&g_adwGameCameraState, shown)`
  const CameraSystem::Published& c = camera_->published();
  for (size_t k = 0; k < 3; ++k) {
    camera.position[k] = c.position[k];
    camera.target[k] = c.target[k];
  }
  camera.roll = c.roll;
  camera.fov = c.fov;
  return camera;
}

ui::Host::Reply GameSession::ScreenHost::objectField(int index) {
  // GetObjectField: the object's value (`wValue`).
  if (session_.currentObjectList_ < 0 || session_.currentObjectList_ >= ObjectLists::kCount) return {0, 3};
  ObjectLists& lists = session_.world_.objectLists();
  if (index < 0 || index >= lists.count(session_.currentObjectList_)) return {0, 3};
  const ObjectLists::Header* h = session_.objectHeader(lists.slot(session_.currentObjectList_, static_cast<size_t>(index)));
  return {h != nullptr ? h->value : 0, 1};
}

// `ExecuteScenarOpcode`, MoveObjectBetweenLists (case 0x24; jump table 0x407da4). `object` is an index in the CURRENT list;
// status 3 without a current list, stays the kind if the index is past the list.
// Kind 6 (remove from chest): status 2 if the object lacks flag 2 (movable), else it leaves the chest (list 1, whatever the
// current list). 7 (inventory to chest): status 2 for a type 1 object or a full chest, else it goes to the chest head and
// leaves the inventory. 8 (chest to inventory): status 2 if the inventory is full, else it goes to the inventory head (unless
// consumed: its effect applies, `RemoveObjectFromList`) and leaves the chest. 9: status 2 for a type 1 object (cannot be
// stored), else 1. 10: status 2 if flag 2 is ABSENT (cannot move), else 1. The table only has kinds 6 to 10
// (`CMP EAX,0x4 ; JA 0x00407c63`): any other kind returns 1 without writing, the status keeps the kind.
ui::Host::Reply GameSession::ScreenHost::moveObjectBetweenLists(int object, int kind) {
  session_.screenCommands_.emplace_back(36, object);
  if (session_.currentObjectList_ < 0 || session_.currentObjectList_ >= ObjectLists::kCount) return {0, 3};
  ObjectLists& lists = session_.world_.objectLists();
  if (object < 0 || object >= lists.count(session_.currentObjectList_)) return {0, kind};
  const ObjectLists::Header* h = session_.objectHeader(lists.slot(session_.currentObjectList_, static_cast<size_t>(object)));
  if (h == nullptr) return {0, 0};
  switch (kind) {
    case 6:
      if ((h->flags & 2) == 0) return {0, 2};
      lists.removeAt(1, object);
      return {0, 1};
    case 7:
      if (h->type == 1 || lists.full(1)) return {0, 2};
      lists.insert(1, h->id);
      lists.removeAt(0, object);
      return {0, 1};
    case 8:
      if (lists.full(0)) return {0, 2};
      if (lists.acceptsInsertion(0, *h)) lists.insert(0, h->id);
      lists.removeAt(1, object);
      return {0, 1};
    case 9: return {0, h->type != 1 ? 1 : 2};
    case 10: return {0, (h->flags & 2) != 0 ? 1 : 2};
    default: return {0, kind};
  }
}

// `ExecuteScenarOpcode`, IsObjectInList. Only list 3 (stock) answers: a weapon (types 2 to 6) already in the inventory or the
// chest gives status 2, everything else status 1.
ui::Host::Reply GameSession::ScreenHost::isObjectInList(int object) {
  session_.screenCommands_.emplace_back(41, object);
  if (session_.currentObjectList_ != 3) return {0, 3};
  ObjectLists& lists = session_.world_.objectLists();
  if (object < 0 || object >= lists.count(3)) return {0, 1};
  const ObjectLists::Header* h = session_.objectHeader(lists.slot(3, static_cast<size_t>(object)));
  if (h == nullptr || h->type < 2 || h->type > 6) return {0, 1};
  if (lists.find(0, h->id) == -1 && lists.find(1, h->id) == -1) return {0, 1};
  return {0, 2};
}

// `ExecuteScenarOpcode`, BuyObject. Refused (status 2) if the inventory is full or the money (stat 4) does not cover the price;
// otherwise the object enters the inventory (unless consumed: its effect applies) and the money drops by the price. The
// advice list (2) pays in stat 5 (`payAdvice`). The stock does not shrink.
ui::Host::Reply GameSession::ScreenHost::buyObject(int index) {
  session_.screenCommands_.emplace_back(38, index);
  if (session_.currentObjectList_ < 0) return {0, 3};
  // Advice cost (`ApplyAdviceCostPayment`): the original returns 0 / 1 without writing the status
  if (session_.currentObjectList_ == 2) return {0, session_.payAdvice(index) ? 1 : 2};
  ObjectLists& lists = session_.world_.objectLists();
  if (index < 0 || index >= lists.count(session_.currentObjectList_)) return {0, 0};
  const ObjectLists::Header* h = session_.objectHeader(lists.slot(session_.currentObjectList_, static_cast<size_t>(index)));
  if (h == nullptr) return {0, 2};
  const int money = characterStat(4);
  if (lists.full(0) || static_cast<int16_t>(h->value) > money) return {0, 2};
  if (lists.acceptsInsertion(0, *h)) lists.insert(0, h->id);
  session_.tagCharacters_.setCharacterStat(session_.persos_.activeSceneIndex, 4, money - static_cast<int16_t>(h->value));
  return {0, 1};
}

// `ExecuteScenarOpcode`, SellObject. Object `index` of the current list earns half its price (total capped at 65,535) and
// leaves the inventory.
ui::Host::Reply GameSession::ScreenHost::sellObject(int index) {
  session_.screenCommands_.emplace_back(39, index);
  if (session_.currentObjectList_ < 0) return {0, 3};
  ObjectLists& lists = session_.world_.objectLists();
  if (index < 0 || index >= lists.count(session_.currentObjectList_)) return {0, 0};
  const ObjectLists::Header* h = session_.objectHeader(lists.slot(session_.currentObjectList_, static_cast<size_t>(index)));
  const int gain = h == nullptr ? 0 : static_cast<int16_t>(h->value) / 2;
  session_.tagCharacters_.setCharacterStat(session_.persos_.activeSceneIndex, 4, std::min(characterStat(4) + gain, 0xFFFF));
  lists.removeAt(0, index);
  return {0, 1};
}

// `FetchCharacterStatValue` (0x42b1c0): the active character's stat.
int GameSession::ScreenHost::characterStat(int stat) {
  const auto value = session_.tagCharacters_.getCharacterStat(session_.persos_.activeSceneIndex, stat);
  return value.ok() ? value.value() : 0;
}

// `CountVisibleObjects` (0x40e8e0): the number of `IAM\GLOBAL` destinations whose address bit is set.
int GameSession::ScreenHost::countVisibleObjects() {
  int count = 0;
  for (const formats::GlobalDestination& d : session_.global_->destinations) {
    const auto enabled = session_.world_.scenario().isAddressEnabled(d.address);
    if (enabled.ok() && enabled.value()) ++count;
  }
  return count;
}

// `LoadScenarObjectImage` (0x478ef0): `GetObjectType` returns (for a type 0x10 object) `BuildBitmapFilename(name)` =
// "<name>.BMP" from the object's 10-byte name; the image is `Images\<name>.BMP`. `FreeScenarObjectImage` (0x478f70) drops it.
void GameSession::ScreenHost::loadScenarObjectImage(int index) {
  if (index == -1) return;
  ObjectLists& lists = session_.world_.objectLists();
  if (session_.currentObjectList_ < 0 || session_.currentObjectList_ >= ObjectLists::kCount || index < 0 || index >= lists.count(session_.currentObjectList_)) return;
  const int id = lists.slot(session_.currentObjectList_, static_cast<size_t>(index));
  if (session_.objectHeader(id) == nullptr) return;
  session_.objectImageId_ = id;
}
void GameSession::ScreenHost::freeScenarObjectImage() { session_.objectImageId_ = -1; }

// The screen's `UseObjectFromList` command and the `AttachObjectRecordToPersoRef(g_pPlayerPerso, record)` that follows status 1
// (`UseObjectAndAttach` 0x42b470).
ui::Host::Reply GameSession::ScreenHost::useObjectFromList(int index) {
  session_.screenCommands_.emplace_back(35, index);
  return session_.useObjectFromList(index);
}

void GameSession::ScreenHost::addZoneToScene(int zone, int slot) {
  session_.screenCommands_.emplace_back(43, zone);
  session_.characterHost_.addZoneToSceneForPerso(zone, slot);
}
void GameSession::ScreenHost::attachObjectToPlayer(int record) {
  Perso* player = session_.persos_.player();
  if (player == nullptr) return;  // the original follows `g_pPlayerPerso` unchecked
  session_.objects_.attach(*player, record);
}

// `CombineObjectPair` (0x42b4d0) / `TryCombineObjects` (0x42b520). `second` -1: the `TryCombineObjects(first)` question
// (`first | 0xFFFF0000`); otherwise `(first << 16) | second`. True when the command returns status 1.
bool GameSession::ScreenHost::combineObjects(int first, int second) {
  if (first == -1) return false;
  const uint32_t packed = second == -1 ? (static_cast<uint32_t>(first) | 0xffff0000u) : (static_cast<uint32_t>(first) << 16 | static_cast<uint32_t>(second));
  session_.screenCommands_.emplace_back(37, static_cast<int>(packed));
  return session_.combineObjects(packed).status == 1;
}

bool GameSession::ScreenHost::playerPosition(Vec3& out) {
  const Perso* player = session_.persos_.player();
  if (player == nullptr) return false;
  out = {player->position[0], player->position[1], player->position[2]};
  return true;
}

bool GameSession::ScreenHost::destinationPosition(int rank, Vec3& out) {
  formats::Vec3 position = {};
  if (session_.switchSceneArea(rank, &position) < 0) return false;
  out = {position[0], position[1], position[2]};
  return true;
}

// `LoadSceneBackgroundImage` (0x49d9e0), scene and file parts. `g_pActiveScene` is the head of the active scene chain
// (`SceneGraph::activeEntry`, named `MESHES\DECORS\<decor>.3DO`); the base name is what follows the last backslash, minus
// four characters; then `Images\<name>.bmp`, without color key.
// Deviation: without a player or scene the original reads uninitialized stack; here the name is empty and the page returns
// to the inventory.
std::string GameSession::ScreenHost::activeSceneBaseName() {
  if (session_.persos_.player() == nullptr) return {};
  const int entry = session_.graph_.activeEntry();
  if (entry < 0) return {};
  const std::string path = "MESHES\\DECORS\\" + session_.graph_.entry(entry).decor;
  const size_t slash = path.rfind('\\');
  if (slash == std::string::npos || path.size() < slash + 6) return {};
  return path.substr(slash + 1, path.size() - slash - 5);
}

int GameSession::ScreenHost::loadSceneBackgroundImage(const std::string& baseName) {
  std::string upper = baseName;
  for (char& c : upper) c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
  for (int i = 0; i < ui::kMapZoneCount; ++i) {
    if (upper != ui::kMapZones[i].name) continue;
    const int image = ui::kMapImageBase + ui::kMapZones[i].id;
    return session_.screenImage(image) ? image : 0;
  }
  return 0;  // a scene without a map: the original loads `Images\<name>.bmp` for any name; the game only ships the four cities
}

void GameSession::ScreenHost::freeSceneBackgroundImage(int image) {
  if (image > 0) session_.screenImages_.erase(image);
}

bool GameSession::ScreenHost::callSliderToPosition(const Vec3& target) { return session_.passers_.performSceneAreaTransition({target[0], target[1], target[2]}); }
int GameSession::ScreenHost::sceneAreaTransitionId() { return session_.passers_.areaTransitionId; }
void GameSession::ScreenHost::setSceneAreaTransitionId(int id) { session_.passers_.areaTransitionId = id; }

// `ExecuteScenarOpcode`, ClearActiveObjectSlot: a current list of value 0 becomes -1; the active object is unloaded.
void GameSession::ScreenHost::clearActiveObjectSlot() {
  session_.screenCommands_.emplace_back(26, 0);
  if (session_.currentObjectList_ == 0) session_.currentObjectList_ = -1;
  if (session_.activeObjectSlot_ >= 0) {  // `g_nScenarActiveObjectSlot != -1`: unloaded, `g_dwScenarActiveFileId` back to -1
    session_.unloadActiveObject();
    session_.activeObjectId_ = -1;
  }
}

bool GameSession::ScreenHost::startCameraFollow() { return session_.sliderDrive_->start(); }

void GameSession::ScreenHost::seatPlayerInSlider() {
  if (Perso* player = session_.persos_.player()) session_.passers_.attachCameraToObject(*player);
}

// `EnableCinematicScene` (0x409090): `g_dwCinematicSceneActive` = 1 (mode 1 reloads the cinematic scene next frame).
void GameSession::ScreenHost::enableCinematicScene() { session_.loop_->scenario().cinematicSceneActive = true; }
// `InitializeSneakDeviceScreen` (0x49b400, mode 0): `LoadObjectSceneFile` of `meshes\\objets\\setek.3do`, `anneau.3do` and
// `imager.3do`, each in its own scene; `ReleaseCinematicSceneResources` (0x49b610, mode 0) frees them. A missing file leaves
// the scene absent (`Load3DSceneFile` returns 0: the layer is not queued).
void GameSession::ScreenHost::loadCinematicScenes() {
  for (const auto& [handle, name] : {std::pair{UiScenes::kSetek, "setek.3DO"}, std::pair{UiScenes::kAnneau, "anneau.3DO"}, std::pair{UiScenes::kImager, "imager.3DO"}}) {
    auto model = session_.objectSource_.object(name);
    if (model.ok()) session_.uiScenes_.load(handle, model.value());
    else session_.fail(std::string("Scene ") + name + ": " + model.error());
  }
  session_.loadAnimationFile("F1AVNT.CTL");
}

// `LoadAnimationFile` (0x4778e0, with `FindStartTable` 0x46ad90, `FindFlaggedTrackValue` 0x47dd00,
// `ComputeAnimationFrameDisplacement` 0x4715b0). The player model is loaded a second time into a separate scene
// (`g_pAnimationSceneHandle`, root `g_pAnimationTrackData`); the bank of the first start-table animation with flag 0x20 is
// posed at frame 1.0: the pose the preview then rotates. Without a player or file, nothing.
void GameSession::loadAnimationFile(const std::string& name) {
  ORIG_ADDR(0x004778e0);  // LoadAnimationFile
  const Perso* player = persos_.player();
  if (player == nullptr || !player->model) return;
  auto bytes = files_.read("ANIMS/" + name);
  if (!bytes.ok()) {
    fail("ANIMS/" + name + ": " + bytes.error());
    return;
  }
  auto ctl = formats::parseCtl(bytes.value());
  if (!ctl.ok()) {
    fail("ANIMS/" + name + ": " + ctl.error());
    return;
  }
  const formats::AnimBank* bank = nullptr;
  for (const formats::CtlTable& table : ctl.value().tables) {
    if ((table.flags & 1) == 0) continue;
    for (const formats::CtlMove& move : table.moves) {
      if ((move.flags & 0x20) != 0 && move.bank >= 0) {
        bank = &ctl.value().banks[static_cast<size_t>(move.bank)];
        break;
      }
    }
    break;  // `FindStartTable`: the first start table only
  }
  uiScenes_.load(UiScenes::kAnimation, player->model);
  SceneNodeTree* tree = uiScenes_.tree(UiScenes::kAnimation);
  if (bank == nullptr || tree == nullptr) return;
  AnimationState anim(*player->model);
  anim.play(*bank);
  const std::vector<Mat3>& local = anim.pose().localMatrices();
  const int base = tree->sceneBase(0);
  for (size_t i = 0; i < local.size() && base + static_cast<int>(i) < static_cast<int>(tree->size()); ++i) tree->node(base + static_cast<int>(i)).localRotation = local[i];
}
void GameSession::ScreenHost::releaseCinematicScenes() {
  for (int handle : {UiScenes::kSetek, UiScenes::kAnneau, UiScenes::kImager, UiScenes::kAnimation}) session_.uiScenes_.release(handle);
}

// `GetTextLineByIndex(instance, buffer, line, -1)` then `InvokeTimerCallback(0, -1, buffer)`: the line of the Sneak string
// table (`IAM\\Sneak`) becomes the message titles show for 5 s.
void GameSession::ScreenHost::screenMessage(int screen, int line) {
  const ui::ScreenAsset* asset = ui::screenAsset(screen);
  if (asset == nullptr || asset->category == nullptr) {
    message(line);
    return;
  }
  session_.i2d_.showMessage(ui::textLineByIndex(session_.textObject(asset->category), line, -1));
}
void GameSession::ScreenHost::message(int line) { session_.i2d_.showMessage(ui::textLineByIndex(session_.textObject("Sneak"), line, -1)); }
// `GetObjectTypeCode`: type code of the current list's object (2 model, 4 text, 5 image, 3 without a list).
int GameSession::ScreenHost::objectTypeCode(int object) { return ui::getObjectTypeCode(session_.objectTextSource(), object); }

Result<std::unique_ptr<GameSession>> GameSession::create(const GameFiles& files) {
  auto startFile = files.read("IAM/START");
  if (!startFile.ok()) return omikron::fail("IAM/START: " + startFile.error());
  auto start = formats::ScenarioState::fromStartFile(startFile.value());
  if (!start.ok()) return omikron::fail("IAM/START: " + start.error());
  auto globalFile = files.read("IAM/GLOBAL");
  if (!globalFile.ok()) return omikron::fail("IAM/GLOBAL: " + globalFile.error());
  auto global = formats::parseGlobal(globalFile.value());
  if (!global.ok()) return omikron::fail("IAM/GLOBAL: " + global.error());
  return std::unique_ptr<GameSession>(new GameSession(files, std::move(start.value()), std::make_shared<formats::Global>(std::move(global.value()))));
}

GameSession::GameSession(const GameFiles& files, formats::ScenarioState start, std::shared_ptr<const formats::Global> global)
    : files_(files),
      audio_(files),
      global_(std::move(global)),
      sceneSource_(files),
      scxSource_(files),
      decorSource_(files),
      miscMeshSource_(files),
      modelSource_(files),
      objectSource_(files),
      world_(std::move(start)),
      vm_(world_),
      handlers_(&effects_),
      graph_(scxSource_, &handlers_),
      slots_(sceneSource_, world_.scenario(), vm_, &graph_),
      persos_(graph_, slots_, world_.scenario(), modelSource_),
      objects_(graph_, slots_, world_.scenario(), objectSource_),
      passers_(files, modelSource_, persos_.collisions),
      transitions_(vm_, slots_),
      updater_(persos_, characterHost_),
      tagCharacters_(files, slots_, graph_, persos_, updater_, world_.scenario()),
      dialogue_(files, slots_, graph_, persos_, updater_, vm_),
      speech_(files, persos_),
      i2d_(updater_.globals, screenHost_, &menuHost_, &menuHost_, &menuHost_),
      duel_(persos_, updater_, tagCharacters_, slots_, graph_, files, random_),
      shooter_(persos_, updater_, tagCharacters_, slots_, navMap_, passers_, objects_) {
  effects_.attach(graph_);
  effects_.attachPersos(persos_);
  effects_.attachEffects(sceneEffects_);
  effects_.attachAudio(audio_);
  graph_.setDecorSource(&decorSource_);
  graph_.setMiscMeshSource(&miscMeshSource_);
  graph_.setPersoHooks(&persos_);
  graph_.setPathHooks(&passers_);
  graph_.setObjectHooks(&objects_);
  duel_.endShooting = [this] { shooter_.endFightScene(); };
  characterHost_.dialogue = &dialogue_;
  characterHost_.screenOpened = [this](int id, int arg, int mode) { i2d_.open(id, arg, mode); };
  characterHost_.screenFade = [this](int fadeOut) { fade_.setMode(fadeOut); };
  characterHost_.objectTick = [this] { dispatchObjectTick(); };
  characterHost_.objectListContext = [this](int list) { screenHost_.setObjectListContext(list); };
  characterHost_.currentObjectList = [this](int list) { currentObjectList_ = list; };
  // `AddZoneToScene`: `GetPersoIdBySlot` and `GetInventorySlotItem` read the `SceneSlots` tables.
  graph_.persoId = [this](int32_t slot) -> int16_t { return slot >= 0 && static_cast<size_t>(slot) < slots_.persoSlotIds.size() ? slots_.persoSlotIds[static_cast<size_t>(slot)] : static_cast<int16_t>(-1); };
  graph_.inventoryItem = [this](int32_t slot) -> int16_t { return slot >= 0 && static_cast<size_t>(slot) < slots_.objectSlotIds.size() ? slots_.objectSlotIds[static_cast<size_t>(slot)] : static_cast<int16_t>(-1); };
  graph_.shopStock = [this](const formats::Area& area) {
    world_.objectLists().setStock(area.shopStock);
  };  // `LoadAreaResource`: `RecountObjectList(3, 0x10)`
  vm_.setRandom(&random_);  // opcode 0x78 (`SetTagVariableRandom`)
  passers_.random = &random_;
  passers_.miscMeshes = &miscMeshSource_;
  passers_.pickGround = [this](float x, float y, float z, Vec3& normal, float& distance) {
    CollisionQueries::InBox hit;
    if (!physics_->queries().pickObjectInBox(x, y, z, hit)) return false;
    normal = hit.normal;
    distance = hit.distance;
    return true;
  };
  navMap_.random = &navRandom_;
  navMap_.setHost(&navDoorHost_);
  navRandom_.game = &random_;
  graph_.mapLoader = [this](const std::string& file, uint32_t areaId) {
    const auto bytes = files_.read("MAP2D/" + file);
    if (!bytes.ok()) return fail(bytes.error());
    auto mpt = formats::parseMpt(bytes.value());
    if (!mpt.ok()) return fail("MAP2D/" + file + ": " + mpt.error());
    navMap_.load(std::move(mpt.value()), areaId);
    // `LoadMap2D` ends with `LoadRadarMap` (and starts with `FreeRadarMapFile`)
    radar_.load(file, [this](const std::string& path) { return files_.read(path); });
  };
  world_.attachScenes(&slots_);
  world_.attachTransitions(&transitions_);
  world_.attachCharacters(&tagCharacters_);
  tagCharacters_.attachObjects(&objects_);
  slots_.setGlobal(global_);
  startHost_ = std::make_unique<StartHost>(*this);
  loop_ = std::make_unique<GameLoop>(GameParts{world_, vm_, slots_, graph_, persos_, transitions_, zones_, updater_, characterHost_}, nullptr, startHost_.get());
  dialogue_.endCommand = [this] { loop_->scenario().endDialogue(); };  // scenario command `EndDialogue`
  // Async reads: game file sizes, area decors (`SceneGraph`) and the end-of-frame pump (`GameLoop`).
  asyncFiles_.fileSize = [this](const std::string& path) -> uint32_t {
    auto resolved = files_.resolve(path);
    if (!resolved.ok()) return 0;
    std::error_code ec;
    const auto size = std::filesystem::file_size(resolved.value(), ec);
    return ec ? 0 : static_cast<uint32_t>(size);
  };
  graph_.asyncFiles = &asyncFiles_;
  loop_->asyncFiles = &asyncFiles_;
  // `StartSecondaryAudioStream`: face and skeleton (`SpeechMorph`, on game time) and voice (`GameAudio`, `MORPH\<name>`, or the
  // path as is if it contains `\`).
  dialogue_.startSpeech = [this](int slot, const std::string& file) {
    const bool started = speech_.start(slot, file, world_.elapsedTime());
    audio_.startVoice(file.find('\\') != std::string::npos ? file : "MORPH\\" + file);
    return started;
  };
  dialogue_.clearMessage = [this] { message_.show("", world_.elapsedTime(), textHost(nullptr)); };  // `DisplayTextMessage("")` of `LoadDialogFile`
  dialogue_.subtitles = [this] { return engineSettings_.subtitles; };  // the "Subtitles" option ("Interface Enhancement" page)
  dialogue_.stopSpeech = [this] {  // `StopSecondaryAudioStream`
    speech_.stop();
    audio_.stopVoice();
  };
  dialogue_.screenSize = [this] {  // `g_dwScreenResolution`
    const TextScreen screen = textHost(nullptr).screen;
    return std::pair<int, int>{screen.width, screen.height};
  };
  dialogue_.measureText = [this](int x, int y, int right, int bottom, const std::string& text) {  // `ConfigureTextRenderer` measuring only (flag 0x40)
    TextRenderParams params;
    params.flags = 0x40;
    TextRenderState state;
    return configureTextRenderer(state, textHost(nullptr), x, y, right, bottom, text, &params);
  };
  loop_->scenario().mode = 0;  // before `RunScenarMode(0)`
  loop_->updateCrowd = [this](float dt) { updateCrowd(dt); };
  sceneEffects_.random.game = &random_;
  // `FindSceneResource(2, code)` (0x450fc0): the first loaded character whose model name (after `MESHES\\PERSOS\\`) starts
  // with these three letters (compared uppercase); its root node gives the position and local matrix (node+0x38) read by
  // `GetPathPoint(2)` and `ComputePathNodeOrientationMatrix(2)`.
  sceneEffects_.persoParent = [this](int code, EffectSystem::ParentFrame& out) {
    const char wanted[3] = {static_cast<char>(code >> 16), static_cast<char>(code >> 8), static_cast<char>(code)};
    for (int i = 0; i < PersoSystem::kCount; ++i) {
      const Perso& p = persos_.at(i);
      if (p.active == 0 || !p.model || p.homeEntry < 0 || p.root < 0 || p.model->path.size() < 7 + 3) continue;
      bool same = true;
      for (size_t k = 0; k < 3; ++k) same = same && std::toupper(static_cast<unsigned char>(p.model->path[7 + k])) == static_cast<unsigned char>(wanted[k]);
      if (!same) continue;
      const SceneNode& node = graph_.entryNodes(p.homeEntry).node(p.root);
      out.position = node.position;
      out.matrix = node.localRotation;
      return true;
    }
    return false;
  };
  loop_->updateEffects = [this](float dt) {
    // `SetObjectVoiceUpdateContext(g_pActiveScene, GetCameraPosition(g_pCurrentCamera), ...)` then `UpdateRegisteredObjectVoices`,
    // after `UpdateCameraAudioSwitch` and before paths and emitters. The listener is the CURRENT camera object's position
    // (+0x14), not the published state: they differ while a transition blends.
    const CameraVec3& current = camera_->current().pivotTarget;
    const std::array<float, 3> camera = {current[0], current[1], current[2]};
    sceneEffects_.updateVoices(dt, camera);
    sceneEffects_.update(dt);
    // `Update3DSoundVoices` then `Set3DListenerPosition` from the game camera state (`g_adwGameCameraState`: position +0x14,
    // target +0x20) while the game is active.
    if (updater_.globals.gameActive) {
      const CameraSystem::Published& cam = camera_->published();
      const std::array<float, 3> position = {cam.position[0], cam.position[1], cam.position[2]};
      const std::array<float, 3> target = {cam.target[0], cam.target[1], cam.target[2]};
      audio_.endFrame(&position, &target, dt);
    } else {
      audio_.endFrame(nullptr, nullptr, dt);
    }
  };
  // `UpdateObjectProximitySounds`: scene object position (`object+0x24`), the camera looking at the scene and the active scene's far
  // distance.
  sceneEffects_.objectPosition = [this](uint32_t areaId, int object, std::array<float, 3>& out) {
    const int index = graph_.findEntry(areaId);
    if (index < 0) return false;
    const SceneNodeTree& nodes = graph_.entry(index).nodes;
    if (object < 0 || static_cast<size_t>(object) >= nodes.sceneNodeCount(0)) return false;
    const formats::Vec3& p = nodes.node(nodes.sceneBase(0) + object).position;
    out = {p[0], p[1], p[2]};
    return true;
  };
  sceneEffects_.listener = [this](std::array<float, 3>& position, float& farClip) {
    if (updater_.globals.gameActive) {
      const CameraSystem::Published& cam = camera_->published();
      position = {cam.position[0], cam.position[1], cam.position[2]};
    } else if (const SceneCamera* scene = graph_.activeSceneCamera()) {
      position = {scene->position[0], scene->position[1], scene->position[2]};
    } else {
      return false;
    }
    const int active = graph_.activeEntry();
    if (active < 0) return false;
    if (sceneUnderwater_) {  // previous frame's `UpdateAreaSlotObjectColors`: camera underwater, 15 m
      farClip = render::kUnderwaterClipDistance;
      return true;
    }
  // `SetAreaSlotObjectSize` / `UpdateSceneClipDistances`: the area distance (0: the settings one) capped by
  // `g_nDefaultClipDistance`, in meters, then `x 39.37008`.
    const uint32_t fallback = settings_.clipDistance;
    const formats::Area* area = slots_.areaRecord(graph_.entry(active).areaId);
    uint32_t meters = area ? area->clipDistance : 0;
    if (meters == 0 || fallback < meters) meters = fallback;
    farClip = static_cast<float>(static_cast<double>(static_cast<float>(static_cast<int32_t>(meters))) * 39.37008);
    return true;
  };
  // Effect sounds: `FindRecordByShortId` in the scene's WAV table (the area, or the `SCPTDATA` scene), then `PlaySound3D`.
  sceneEffects_.playSound = [this](uint32_t scene, int16_t id, bool loop, const std::array<float, 3>* position, float minDistance, float maxDistance, uint32_t owner) {
    return audio_.play(audio_.soundById(scene, id), loop, position, minDistance, maxDistance, owner);
  };
  sceneEffects_.freeVoice = [this](int voice) { audio_.device().freeVoice(voice); };
  characterHost_.voicesPaused = [this](bool paused) { audio_.pauseVoices(paused); };  // `PauseAllVoices` / `ResumeAllVoices`
  characterHost_.musicVolumeTarget = [this](int32_t target) { audio_.setMusicVolumeTarget(target); };
    passers_.trafficSoundLoaded = [this] { audio_.loadTrafficSound(); };
  passers_.trafficSound = [this](PasserSystem::TrafficObject& t, const PasserSystem::Slot& s, int index) {
    audio_.updateTrafficSound(t.voice, {s.visual[0], s.visual[1], s.visual[2]}, {s.direction[0], s.direction[1], s.direction[2]}, s.width, (s.flags & PasserSystem::Contact) != 0,
                              passers_.frameDelta(), 0x20000u | static_cast<uint32_t>(index));
  };
  passers_.freeVoice = [this](int voice) { audio_.device().freeVoice(voice); };
  updater_.controller.playSound = [this](int16_t id) { audio_.play(audio_.soundById(GameAudio::kGlobalScene, id), false, nullptr, 0, 0, 0x657a00u); };
  passers_.footsteps = [this](const formats::AniAnimation* animation, float from, float to, const formats::Vec3& position) {
    audio_.playFootsteps(animation, from, to, {position[0], position[1], position[2]});
  };
  shooter_.footsteps = [this](const formats::AniAnimation* animation, float from, float to, const std::array<float, 3>& position) { audio_.playFootsteps(animation, from, to, position); };
    graph_.areaMusic = [this](int16_t track, int32_t mode) { playMusic(track, mode); };
  graph_.effectsLoaded = [this](uint32_t areaId, const std::string& file, const formats::Scx& scene) {
    audio_.loadSceneSounds(areaId, file, scene);  // `LoadSCXScene`: the WAV table sounds
    loadEffects(areaId, file, scene);
  };
  graph_.effectsUnloaded = [this](uint32_t areaId) {
    sceneEffects_.unload(areaId);
    audio_.releaseSceneSounds(areaId);  // `DestroyScene`: `FreeSoundRecord` for each sound
  };
  graph_.objectPathsActivated = [this](int32_t objectId) { sceneEffects_.activateObjectPaths(objectId); };
  // End of `ActivateTagAreaScene` (0x4030e0) and `LoadTagAreaScene` (0x4031e0). Same descriptor as 0x2E / 0x3B / 0x5A
  // (`TagCharacters::swapAndFrameCamera`): only the duration, easing and field +0x10 are rewritten.
  graph_.transitionCamera = [this](int32_t duration) {
    CameraModeRequest& d = updater_.globals.cameraDescriptor;
    d.transitionDuration = static_cast<float>(duration);
    d.easing = 1;
    d.field10 = -1;
    d.mode = 0xD;
    characterHost_.setCameraMode(d);
  };
  passers_.addZone = [this](int eventId) { characterHost_.addZoneToScene(eventId); };
  passers_.resolveObjectPersoSlot = [this](int classId) { return slots_.resolveObjectPersoSlot(classId); };  // `ExecuteScenarCommand(ResolveObjectPersoSlot)`
  dialogue_.controlledPersoIndex = [this] { return passers_.controlledPersoIndex(); };                      // `GetControlledPersoIndex`
  trafficHost_ = std::make_unique<TrafficHost>(*this);
  passers_.camera = trafficHost_.get();
  passers_.descriptor = &updater_.globals.cameraDescriptor;
  physics_ = std::make_unique<CharacterPhysics>(updater_, graph_, collisionWorld_);
  sliderDrive_ = std::make_unique<SliderDrive>(passers_, *trafficHost_);
  sliderDrive_->pick = [this](float x, float y, float z, SliderDrive::Ground& out) {
    CollisionQueries::InBox box;
    if (!physics_->queries().pickObjectInBox(x, y, z, box)) return false;
    out.distance = box.distance;
    const ObjectView view = physics_->world().view(box.node);
    out.name = view.sn ? view.sn->name : std::string();
    return true;
  };
  sliderDrive_->hidePlayerModel = [this](Perso& p) { persos_.setModelRenderSuppressed(persos_.indexOf(p), true); };
  sliderDrive_->scanZones = [this](Perso& p) { characterHost_.scanScenarioZones(p); };
  sliderDrive_->reassignScene = [this](Perso& p) { physics_->reassignSceneFromPick(p); };
  sliderDrive_->inputs = [this] { return updater_.globals.polledInput; };
  sliderDrive_->segment = [this](const SliderDrive::Vec3& from, const SliderDrive::Vec3& to, SliderDrive::Vec3& hit) {
    CollisionQueries::Segment segment;
    if (!physics_->queries().intersectSegmentObjects(from, to, segment)) return false;
    hit = segment.hit;
    return true;
  };
  // `SetMoveObjectOnPathCallback(MoveObjectOnPathWithCollision)` of `Initialize3DEngine`: an object moved on a path stops against
  // the player.
  effects_.attachPhysics(*physics_);
  effects_.meleeAttack = [this](int victim, int damage, const float* direction) { return shooter_.meleeAttack(victim, damage, direction); };
  cameraHost_ = std::make_unique<SessionCameraHost>(*this);
  camera_ = std::make_unique<CameraSystem>(*cameraHost_);
  characterHost_.attachCamera(camera_.get());
  loopHost_ = std::make_unique<LoopHost>(*this);
  loop_->setHost(loopHost_.get());
  zoneHost_ = std::make_unique<ZoneHost>(*this);
  zones_.setHost(zoneHost_.get());
  duelHost_ = std::make_unique<DuelHost>(*this);
  duel_.host = duelHost_.get();
  duel_.traceSegment = [this](const formats::Vec3& from, const formats::Vec3& to, formats::Vec3& hit) {
    CollisionQueries::Segment segment;
    if (!physics_->queries().intersectSegmentObjects(from, to, segment)) return false;
    hit = segment.hit;
    return true;
  };
  updater_.physics = physics_.get();
  updater_.duel = &duel_;
  characterHost_.setDuel(&duel_);
  world_.attachDuel(&duel_);
  world_.attachShooter(&shooter_);
  world_.gameTimeMs = [this] { return updater_.globals.gameTimeMs; };  // the scenario timer (0x6E to 0x73) counts game time
  characterHost_.shooterUpdate = [this](Perso& p) { shooter_.updatePlayer(p); };
  characterHost_.attackUpdate = [this](Perso& p, bool& requested) { shooter_.attackAnimationTick(p, requested); };
  shooter_.random.game = &random_;
  shooter_.readFile = [this](const std::string& path) { return files_.read(path); };
  // `SpawnScenarioObject`: the `IAM\GLOBAL` weapon table (`LookupScenarioObjectId`), the inventory (list 0) and `IAM\OBJECT` model names.
  shooter_.scenarioObjects.idAt = [this](int index) { return index >= 0 && index < 16 ? static_cast<int>(global_->objectIds[static_cast<size_t>(index)]) : -1; };
  shooter_.scenarioObjects.inventoryIndex = [this](int id) { return world_.objectLists().find(0, id); };
  shooter_.scenarioObjects.name = [this](int id) {
    objectHeader(id);  // loads the catalog
    return id >= 0 && static_cast<size_t>(id) < objectNames_.size() ? objectNames_[static_cast<size_t>(id)] : std::string();
  };
  shooter_.scenarioObjects.type = [this](int id) -> std::optional<int32_t> {
    const ObjectLists::Header* h = objectHeader(id);
    if (h == nullptr) return std::nullopt;
    return static_cast<int32_t>(static_cast<int16_t>(h->type));
  };
  shooter_.segmentBlocked = [this](const std::array<float, 3>& from, const std::array<float, 3>& to) {
    CollisionQueries::Segment segment;
    return physics_->queries().intersectSegmentObjects(from, to, segment, 1);
  };
  shooter_.segmentHit = [this](const std::array<float, 3>& from, const std::array<float, 3>& to, std::array<float, 3>& hit, ObjectRef* node) {
    CollisionQueries::Segment segment;
    if (!physics_->queries().intersectSegmentObjects(from, to, segment, 1)) return false;
    hit = segment.hit;
    if (node) *node = segment.node;
    return true;
  };
  shooter_.findActiveSceneNode = [this](const std::string& name) {
    const int active = graph_.activeEntry();
    if (active < 0) return ObjectRef{};
    SceneNodeTree& nodes = graph_.entryNodes(active);
    const int n = nodes.find(name, 0);
    return n < 0 ? ObjectRef{} : ObjectRef{&nodes, n, 0};
  };
  shooter_.cameraShake = [this](float duration, int amplitude) { camera_->startShake(duration, amplitude); };
  shooter_.fx = &sceneEffects_;
  shooter_.loadGlobalEffects = [this](const std::vector<uint8_t>& sfx) { loadGlobalEffects(sfx); };
  // `g_pActiveScene`: the area of the chain's active entry (which receives the global bank sprites).
  sceneEffects_.activeScene = [this](uint32_t& areaId) {
    const int active = graph_.activeEntry();
    if (active < 0) return false;
    areaId = graph_.entry(active).areaId;
    return true;
  };
  characterHost_.tryClimbLedge = [this](Perso& p) { return physics_->tryClimbLedge(p); };
  // Scene objects: target, approach, pickup and drop.
  characterHost_.nearestObject = [this](Perso& p, int& index, float& distance, float& scratch, int nearestId) { objects_.findNearest(p, index, distance, scratch, nearestId); };
  characterHost_.moveToward = [this](Perso& p, int record, int mode) {
    if (!SceneObjects::valid(record)) return 0;
    return physics_->moveTowardTarget(p, objects_.position(record), mode);
  };
  characterHost_.attachObject = [this](Perso& p, int record) { objects_.attach(p, record); };
  characterHost_.detachObject = [this](Perso& p, int mode) { objects_.detach(p, mode); };
  // `ReleaseSceneRecordCommand` (0x41c720): the held object enters the inventory (`UseInventoryItem`); the character no longer holds it.
  characterHost_.sliderExists = [this] { return passers_.hasCameraObject(); };
  characterHost_.sliderAnimate = [this](bool seated, float time) { passers_.animateCameraObject(seated, time); };
  characterHost_.putSinkFn = [this](Perso& p) {
    if (p.objectRecord < 0 || !objects_.useInventoryItem(p.objectRecord, world_.objectLists())) return false;
    p.objectRecord = -1;
    return true;
  };
  characterHost_.objectDescription = [this](int record) { showPickedObject(record); };
  characterHost_.textMessage = [this](int message) { showGlobalMessage(message); };
  characterHost_.clearMessage = [this] { message_.show("", world_.elapsedTime(), textHost(nullptr)); };  // `DisplayTextMessage("")` of the Sneak
  // Weather: `GetElapsedTime` clock, shelter (`IntersectSegmentObjects`) and events 0x17 / 0x18 (`AddZoneToScene`, like the player
  // handlers').
  weather_.random.game = &random_;
  weather_.host.elapsedTime = [this] { return world_.elapsedTime(); };
  weather_.host.shelter = [this](const formats::Vec3& from, const formats::Vec3& to) {
    CollisionQueries::Segment segment;
    return physics_->queries().intersectSegmentObjects(from, to, segment);
  };
  weather_.host.addZone = [this](int zone) { characterHost_.addZoneToScene(zone); };
  characterHost_.attachedObject = [this](Perso& p) { shooter_.spawnAttachedObject(p); };
  characterHost_.cutsceneSequence = [this](Perso& p) { updateCutscene(p); };
  // Movement object voices: `UpdateChildVoices` after `ApplyToObjectChildren` (pose copied into the nodes, world matrices
  // recomputed); attachment points of `GetObjectVoiceAttachment` (0x45b120): 1 Tete, 5 root node, 6 Brasg, 7 Brasd,
  // 8 Avantg, 9 Avantd, 10 Maing, 11 Maind, 12 to 17 Cuisseg to Piedd, others Buste.
  characterHost_.childVoices = [this](Perso& p) {
    if (!p.ctl || !p.control || !p.anim || p.root < 0) return;
    persos_.syncPose(p);
    persos_.entryNodes(p.homeEntry).applyTransforms(p.root);
    updateChildVoices(sceneEffects_, persos_.indexOf(p), *p.ctl, *p.control, p.anim->time());
  };
  sceneEffects_.voiceNode = [this](int slot, int node, std::array<float, 3>& out) {
    if (slot < 0 || slot >= PersoSystem::kCount) return false;
    const Perso& p = persos_.at(slot);
    if (p.root < 0) return false;
    int index = p.parts[PartBuste];
    switch (node) {
      case 1: index = p.parts[PartTete]; break;
      case 5: index = p.root; break;
      case 6: index = p.parts[PartBrasg]; break;
      case 7: index = p.parts[PartBrasd]; break;
      case 8: index = p.parts[PartAvantg]; break;
      case 9: index = p.parts[PartAvantd]; break;
      case 10: index = p.parts[PartMaing]; break;
      case 11: index = p.parts[PartMaind]; break;
      case 12: index = p.parts[PartCuisseg]; break;
      case 13: index = p.parts[PartCuissed]; break;
      case 14: index = p.parts[PartJambeg]; break;
      case 15: index = p.parts[PartJambed]; break;
      case 16: index = p.parts[PartPiedg]; break;
      case 17: index = p.parts[PartPiedd]; break;
      default: break;
    }
    if (index < 0) return false;
    persos_.syncPose(p);
    SceneNodeTree& nodes = persos_.entryNodes(p.homeEntry);
    nodes.applyTransforms(p.root);
    const formats::Vec3& position = nodes.node(index).renderPosition;  // node +0x2C: the animated pose (not `object+0x24`, the rest pose)
    out = {position[0], position[1], position[2]};
    return true;
  };
  sceneEffects_.voiceClip = [this](int slot) {
    const Perso& p = persos_.at(slot);
    return p.control ? p.control->clip() : formats::CtlRef{};
  };
  world_.objectLists().catalog = [this](int id) { return objectHeader(id); };
  world_.objectLists().applyModifiers = [this](const ObjectLists::Header& h) {
    if (persos_.activeSceneIndex >= 0) tagCharacters_.applyInventoryStatModifiers(persos_.activeSceneIndex, h.flags, h.type, h.statId, static_cast<int16_t>(h.effectAmount), static_cast<int16_t>(h.quantity));
  };
  // Slider: the branch of `ExecuteMdActionCommand`, `EnterSliderInterfaceMode` and `ExitSliderInterfaceMode` (the slider I2D
  // screen, `SetGlobalI2DBitmapSlot(7)`, is the Sneak in mode 1).
  characterHost_.boardSlider = [this](Perso& p) { return passers_.boardSlider(p); };
  // Talking to a passer: the next branch of `ExecuteMdActionCommand` (`FindNearbyPersoForInteraction`), then
  // `AddZoneToScene(0xD / 0xE, player slot)` (`GetPersoSlotIndex(g_pPlayerPerso)`).
  characterHost_.talkToPasser = [this](Perso& p) { return passers_.findNearbyPersoForInteraction(p); };
  passers_.talkZone = [this](int zone) {
    const Perso* player = persos_.player();
    characterHost_.addZoneToSceneForPerso(zone, player ? persos_.indexOf(*player) : -1);
  };
  characterHost_.enterSlider = [this](Perso&) {
    if (passers_.enterSlider()) return true;
    characterHost_.showError(passers_.lastCameraError().c_str());
    return false;
  };
  characterHost_.leaveSlider = [this](Perso& p) { leaveSlider(p); };
  physics_->instanceBody = [this](int id, CollisionEntries::Body& body) { return passers_.body(id, body); };
  physics_->switchSceneSlot = [this](int32_t areaId) { slots_.switchActiveSlot(areaId); };
  physics_->separateDuelists = [this](Perso& p) { duel_.separateOverlappingPersos(p); };
  duel_.clockFn = [this] { return world_.elapsedTime(); };
  duel_.scenarioLoadPersoAnimBank = [this] { loop_->scenario().loadPersoAnimBank(); };
  // HUD: main-thread random, gauges that animate when a player stat changes, the shooting screen, the health shooting shows.
  hudHost_ = std::make_unique<HudHost>(*this);
  hud_ = std::make_unique<Hud>(*hudHost_);
  hud_->random.game = &random_;
  characterHost_.attachHud(hud_.get());
  characterHost_.refreshShootValue = [this] {
    if (const auto health = shooter_.playerHealthForHud()) hud_->setShootHealth(*health);
  };
  shooter_.shootHealth = [this](int value) { hud_->setShootHealth(value); };
  shooter_.hudAmmo = [this](int value) { hud_->setAmmoCount(value); };
  shooter_.weaponChanged = [this] { weaponReload_ = true; };
  shooter_.shootScreen = [this](int bitmapId) {
    const bool present = i2d_.slotPresent(bitmapId);
    i2d_.open(bitmapId);  // `LoadI2DBitmap`: the screen instance (the class, `ActivateObjectInstance`)
    if (!present) {  // `InitializeShootMecaScreen` / `InitializeShootHumanScreen`: the first time the screen loads
      const auto [width, height] = logicalScreen();
      if (bitmapId == 0x21) {
        combatLog_.resetEntries();  // log history reset
        loadAnimationFile("MECA.CTL");  // the posed player character shown by element 0x004C41D8
        radar_.setupMecaScreen(width, height);
      } else {
        radar_.setupHumanScreen(width, height);
        weaponReload_ = false;  // `DAT_0090e104 = 0`, `INT_004eb818 = 0`: the previous weapon is no longer shown (its scene is not freed)
        uiScenes_.release(UiScenes::kShootWeapon);
        auto ring = objectSource_.object("anneau.3DO");  // `LoadObjectSceneFile("meshes\\objets\\anneau.3do")`
        if (ring.ok()) uiScenes_.load(UiScenes::kShootRing, ring.value());
        else fail(std::string("Scene anneau.3DO: ") + ring.error());
      }
      ui::System& ui = i2d_.ui();
      // `g_wRadarElementX/Y/Width/Height`: the first four words of the radar element
      if (const int radar = ui.elementAt(0x004c4388); radar >= 0) {
        ui::Element& e = ui.element(radar);
        e.x = radar_.element().x;
        e.y = radar_.element().y;
        e.w = radar_.element().width;
        e.h = radar_.element().height;
        if (bitmapId == 0x22) ui.setObjectRenderFlags(radar, 0x40000001u, false);  // `SetObjectRenderFlags(0x4c4388, 0x40000001, 0)`: shown
      }
    }
    shootScreenId_ = bitmapId;
    if (bitmapId == 0x22) hud_->initializeGauges();
  };
}

GameSession::~GameSession() = default;

// `DispatchObjectTick` (0x42a340): every open instance gets its end function called: the videophone and the shooting
// screen, which goes away.
void GameSession::dispatchObjectTick() {
  i2d_.dispatchObjectTick();
  if (shootScreenId_ == 0x22) {  // `ReleaseShootHumanScreen` (0x42e5a0): `ReleaseSceneHandle(INT_004eb818)` then `(INT_004eb618)`
    uiScenes_.release(UiScenes::kShootWeapon);
    uiScenes_.release(UiScenes::kShootRing);
  } else if (shootScreenId_ == 0x21) {
    uiScenes_.release(UiScenes::kAnimation);  // `ReleaseShootMecaScreen` (0x42e480): `UnloadAnimationFile`
  }
  shootScreenId_ = 0;
}

// `RenderUiElementWithStateCheck` (0x475ce0) and `RenderShootHealthGauge` (0x42e870), during `Flush2DRenderList`. The shooting
// screen (0x21 or 0x22) draws with its elements; if the player is Shooting or CombatComplete and the camera is not in mode 4,
// it draws nothing and sets `g_bGameActive` back to 1. Screen 0x22 draws `RenderShootHealthGauge`: the shooting health gauge
// particles draw from the `rand()` stream.
void GameSession::renderShootScreen() {
  shootDrawn_ = false;
  if (shootScreenId_ == 0) return;
  const Perso* player = persos_.player();
  if (player != nullptr && (player->state == PersoState::Shooting || player->state == PersoState::CombatComplete) && characterHost_.cameraMode() != 4) {
    updater_.globals.gameActive = true;
    return;
  }
  shootDrawn_ = true;  // page elements draw in `drawShootScreen`, in the original's order: gauge before radar
  if (shootScreenId_ == 0x22) {
    const bool hidden = hud_->drawMinimapBar(!radar_.hidden()) != 0;
    if (const int radar = i2d_.ui().elementAt(0x004c4388); radar >= 0) i2d_.ui().setObjectRenderFlags(radar, 0x40000001u, hidden);
  }
  // The mech screen draws the combat log every frame: the text provider of element `0x004C42B0` (`BuildCombatActionLogText`
  // 0x42e730) consumes the shot event and, for a hit player (3), arms the world noise. The text is drawn by `drawShootScreen`.
  if (shootScreenId_ == 0x21) combatLog_.consume(shooter_.combatActionState(), [this] { armFadeNoise(); });
}

// `RenderUiElementWithStateCheck` (0x475ce0) past its condition (`renderShootScreen`). Classes 0x004C4618 and 0x004C4578 are
// widgets, with no page or background, flags 0x20000008 / 0x40000800.
// Screen 0x22 hooks: weapon model (`ReloadSceneObjectForUi`, element 0x004C4460, with the held object's name), ammo
// (0x004C44A8), ring (0x004C43D0), ring count (0x004C4418), crosshair and gauge (0x004C44F0), radar (0x004C4388, shared by
// both screens). The gauge (which draws from `rand()`) and the radar flag were done by `renderShootScreen` during the frame;
// the screen is an `I2dScreens` instance (its timers run, it is drawn at its place in the pool).
// Screen 0x21 hooks: screen image (`meca.BMP`, 0x004C4190), the two "coordinates" (0x004C4220, 0x004C4268), the log
// (0x004C42B0), the Mecaflic (0x004C41D8), the health bar and its stem (0x004C42F8, 0x004C4340), the radar.
void GameSession::drawShootScreen(int screen) {
  ORIG_ADDR(0x00475ce0);  // RenderUiElementWithStateCheck
  if (!shootDrawn_ || !fonts_) return;
  ui::System& ui = i2d_.ui();
  const int cls = ui.classAt(screen == 0x21 ? 0x004c4578 : 0x004c4618);
  if (cls < 0) return;
  const auto [width, height] = logicalScreen();
  ui::UiDrawEnv env;
  env.frameDelta = frameDelta_;
  env.list = &uiList_;
  env.text.fonts = &*fonts_;
  env.text.screen = textHost(nullptr).screen;
  env.text.surface = &uiText_;
  env.text.timer1 = i2d_.timers().blink();
  env.text.maxWidth = ui.elementMaxWidth;  // `g_nUiElementMaxWidth`: one global for drawing and `AdjustUiElementWidthOnInput`
  env.timer2 = static_cast<uint8_t>(i2d_.timers().value(2));
  env.timer3 = static_cast<uint8_t>(i2d_.timers().value(3));
  env.timer4 = static_cast<int32_t>(i2d_.timers().value(4));
  env.instanceActive = false;  // the shooting screen gets no keys
  if (const ui::ScreenAsset* asset = ui::screenAsset(screen); asset != nullptr) {
    if (asset->category != nullptr) env.text.textObject = textObject(asset->category);
    // `instance + 0x38`: the screen image (`meca.BMP` for 0x21), cut by `DrawClippedQuad`
    if (asset->bitmap != nullptr) env.image = screen + 1;
  }
  // `QueryInventoryRecordByIndex` (0x42eb20), text provider of element 0x004C4460: `ExecuteScenarCommand(QueryInventoryRecord)`
  // subcommand 0 on the held object's record: the weapon's short description.
  env.text.providers[0x0042eb20] = [this](const ui::UiElementView&) {
    const Perso* player = persos_.player();
    if (player == nullptr || player->objectRecord < 0 || static_cast<size_t>(player->objectRecord) >= slots_.objectSlotIds.size()) return std::string();
    const int id = slots_.objectSlotIds[static_cast<size_t>(player->objectRecord)];
    objectHeader(id);  // loads the catalog
    return id >= 0 && static_cast<size_t>(id) < objectShortDescriptions_.size() ? objectShortDescriptions_[static_cast<size_t>(id)] : std::string();
  };
  env.text.providers[0x0042eb60] = [this](const ui::UiElementView&) { return Hud::recordCounterText(hud_->ammoCount()); };  // `FormatHudAmmoCounterText`
  env.text.providers[0x0042e6c0] = [this](const ui::UiElementView& view) {  // `FormatColorCommandString`: two player "coordinates"
    const Perso* player = persos_.player();
    return player != nullptr ? Hud::mecaCoordinateText(view.address == 0x004c4220, player->position[0], player->position[2]) : std::string();
  };
  // `BuildCombatActionLogText` (0x42e730, element 0x004C42B0): the shot event is consumed by `renderShootScreen`; what remains
  // is the text, one line of the screen text (`IAM\Meca`) per entry.
  env.text.providers[0x0042e730] = [this, &env](const ui::UiElementView&) {
    return combatLog_.text([&env](int line) { return ui::textLineByIndex(env.text.textObject, line, -1); });
  };
  env.preDraw = [&](uint32_t address, ui::UiElementView& element, ui::PagePosition page) {
    switch (address) {
      case 0x0042e870:  // `RenderShootHealthGauge`: the crosshair (the gauge is already in the HUD list)
        hud_draw::drawShootCrosshair(width, height, element.display.layer, uiList_);
        return;
      case 0x0042f000: {  // `RenderRadarMap`
        Radar::View view;
        if (const Perso* player = persos_.player()) {
          view.player = {player->position[0], player->position[1], player->position[2]};
          view.yaw = player->yaw;
        }
        // `g_pActiveScene` +0xE4 / +0xE8 and +0x19C / +0x19E: projection scale of the last world frame (game camera, screen viewport).
        const render::Ui2dSceneLayer::Camera camera = gameCameraState();
        render::SceneView scene;
        for (size_t k = 0; k < 3; ++k) {
          scene.cameraPosition[k] = camera.position[k];
          scene.cameraTarget[k] = camera.target[k];
        }
        scene.roll = camera.roll;
        scene.fov = camera.fov;
        scene.viewportWidth = static_cast<uint16_t>(width);
        scene.viewportHeight = static_cast<uint16_t>(height);
        const render::Projection projection = render::setupCameraProjection(scene);
        view.scaleX = projection.scaleX;
        view.scaleY = projection.scaleY;
        view.viewportWidth = scene.viewportWidth;
        view.viewportHeight = scene.viewportHeight;
        std::array<Radar::Contact, Radar::kSlots> contacts{};
        for (int i = 0; i < Radar::kSlots && i < PersoSystem::kCount; ++i) {
          const Perso& p = persos_.at(i);
          Radar::Contact& c = contacts[static_cast<size_t>(i)];
          c.sceneState = p.active;
          c.player = &p == persos_.player();
          c.state = static_cast<int32_t>(p.state);
          c.position = {p.position[0], p.position[1], p.position[2]};
        }
        radar_.render(view, contacts, uiList_);
        return;
      }
      case 0x0042e9e0:  // `UpdateHudRingsCounterText` (0x42e9e0): the element's static text becomes "{C}" and the ring count (stat 5)
        ringsText_ = Hud::ringsCounterText(menuHost_.characterStat(5));
        element.display.staticText = ringsText_.c_str();
        return;
      case 0x0042ea10:  // `ReloadSceneObjectForUi`: the weapon model
        drawShootWeapon(element, page, env);
        return;
      // `ComputeShootHealthBarBounds`: the health bar (0x004C42F8, 0x004C4340) rises from the bottom, height = health x 0x1B2 / 100,
      // top = 0x1C6 - height
      case 0x0042e670: {
        const Hud::BarBounds bar = hud_->computeBarBounds();
        for (uint32_t address : {0x004c42f8u, 0x004c4340u}) {
          if (const int index = ui.elementAt(address); index >= 0) {
            ui.element(index).y = bar.rest;
            ui.element(index).h = bar.fill;
          }
        }
        element.display.y = bar.rest;  // the element itself (0x004C42F8) draws with its new bounds
        element.display.h = bar.fill;
        return;
      }
      case 0x0042e600:  // `QueueAnimationTrackSprite`: the Mecaflic
        ui::drawMecaAnimationSprite(uiScenes_.view(UiScenes::kAnimation), element, page, env);
        return;
      case 0x0042e980:  // `QueueShootMecaOverlaySprite`: the ring
        ui::drawShootRingSprite(uiScenes_.view(UiScenes::kShootRing), element, page, env);
        return;
      default: {
        char name[32];
        std::snprintf(name, sizeof name, "preDraw 0x%08x", address);
        ++env.unported[name];
      }
    }
  };
  // Deviation (widescreen): each screen 0x22 element is anchored to the screen edge on its side of the 640 x 480 frame; the
  // crosshair stays centered. Screen 0x21 elements stay in the frame, where the cockpit (the `meca.BMP` background) is drawn.
  env.beginElement = [this, screen](const ui::UiElementView& element) {
    if (screen == 0x21) {
      uiList_.setAnchor(render::Ui2dAnchor::Frame);
      return;
    }
    switch (element.address) {
      case 0x004c4460: case 0x004c44a8: case 0x004c43d0: case 0x004c4418:  // weapon, ammo, ring and ring count
      case 0x004c42b0: case 0x004c41d8: case 0x004c42f8: case 0x004c4340:  // log, Mecaflic, health bar and its stem
        uiList_.setAnchor(render::Ui2dAnchor::Left);
        break;
      case 0x004c4388:  // radar
        uiList_.setAnchor(render::Ui2dAnchor::Right);
        break;
      default:
        uiList_.setAnchor(render::Ui2dAnchor::Frame);
    }
  };
  // Like `RenderUiElementSubtree`: the page background (`DrawUiNumber`: for screen 0x21 the cockpit and crosshair, 64 x 64
  // `meca.BMP` tiles from the class map; nothing for 0x22, which has no map), then the veil (`SetUiViewport`), in the 640 x 480
  // frame. The class hook (+0x0C) is null for both classes.
  uiList_.setAnchor(render::Ui2dAnchor::Frame);
  ui::drawPageBackground(ui, cls, env);
  ui::drawPageViewport(ui, cls, screen, env);
  const ui::PagePosition page = {ui.cls(cls).x, ui.cls(cls).y};
  for (int widget : ui.cls(cls).widgets) {
    if (widget < 0 || ui.getObjectSecondaryFlags(widget, 0x40000001u) != 0) continue;
    ui::drawWidgetElements(ui, cls, widget, page, env);
  }
  uiList_.setAnchor(render::Ui2dAnchor::Frame);
  ui.elementMaxWidth = env.text.maxWidth;
  for (const auto& [name, count] : env.unported) uiUnported_[name] += count;
}

// `ReloadSceneObjectForUi` (0x42ea10). When `DAT_0090e104` is 1: the previous weapon (its "tir" node put back first) is freed,
// the held object's model (`LoadObjectSceneFile` of its record's name) loaded into a separate scene, its first node gets flag
// 0x200000 and its "tir" node is detached (the muzzle is not drawn), then the flag drops. The model is framed at 25 units and
// turns with timer 4. Deviation: without a held record the original reads a null pointer; nothing is reloaded here.
void GameSession::drawShootWeapon(ui::UiElementView& element, ui::PagePosition page, ui::UiDrawEnv& env) {
  ORIG_ADDR(0x0042ea10);  // ReloadSceneObjectForUi
  if (weaponReload_) {
    uiScenes_.release(UiScenes::kShootWeapon);
    const Perso* player = persos_.player();
    if (player != nullptr && player->objectRecord >= 0 && static_cast<size_t>(player->objectRecord) < slots_.objectSlotIds.size()) {
      const int id = slots_.objectSlotIds[static_cast<size_t>(player->objectRecord)];
      if (id >= 0 && static_cast<size_t>(id) < objectNames_.size()) {
        auto model = objectSource_.object(objectNames_[static_cast<size_t>(id)] + ".3DO");
        if (model.ok()) {
          uiScenes_.load(UiScenes::kShootWeapon, model.value());
          if (SceneNodeTree* tree = uiScenes_.tree(UiScenes::kShootWeapon); tree != nullptr) {
            if (const int first = tree->sceneTop(0); first >= 0) tree->node(first).flags |= 0x200000u;  // `FindObjectByNameInTree(0, ...)`: the first node
            if (const int muzzle = tree->find("tir", 0); muzzle >= 0) tree->detach(muzzle);
          }
        } else {
          fail("Weapon " + objectNames_[static_cast<size_t>(id)] + ": " + model.error());
        }
      }
    }
    weaponReload_ = false;
  }
  if (!uiScenes_.loaded(UiScenes::kShootWeapon)) return;
  const ui::UiScene weapon = uiScenes_.view(UiScenes::kShootWeapon);
  const render::Ui2dSceneLayer::Camera camera = ui::calculateCameraFitDistance(weapon, 25.0f);
  ui::buildTimerAngleMatrix(weapon, env.timer4);
  ui::queueUiElementSprite(element, page, env, weapon.handle, camera);
}

// `ApplyScreenFadeNoise` (0x432f40) runs at the end of `RenderSceneLayerCommand` (0x4812e0, priority 1 layer: the world) on
// each 2D list flush: after the UI elements are queued (the combat log has already consumed the frame's event) and before the
// UI noise commands (`generateNoise`). It draws from the display `rand()` stream.
void GameSession::armFadeNoise() { fadeNoise_.start(world_.elapsedTime()); }

// `RenderSceneLayerCommand` (0x4812e0, its `RenderWeatherSnow` call) and `QueueSceneChainLayers` (0x479c20). World layers run in
// list order: the neighbour zone (`g_pActiveScene+0x17C`, priority 0) then the current one (priority 1); each whose `+0x50`
// byte has a 0x0E bit calls the weather with the view camera (`g_adwGameCameraState`). The bits come from the scene area's
// `renderMode`. Nothing without a layer (game inactive) or below detail level 2.
void GameSession::runWeather() {
  ORIG_ADDR(0x004812e0);  // RenderSceneLayerCommand
  weatherDrawing_.clear();
  if (worldLayers_ == 0 || settings_.detailLevel != 2) return;
  const std::vector<uint32_t>& chain = graph_.chain();
  const CameraSystem::Published& cam = camera_->published();
  const Perso* player = persos_.player();
  const int playerState = player != nullptr ? static_cast<int>(player->state) : -1;
  const auto layer = [&](uint32_t areaId) {
    uint8_t flags = 0;
    for (int k = 0; k < 2; ++k) {
      const SceneSlots::Slot& s = slots_.slot(k);
      if (s.areaId == areaId && s.area) flags = weatherLayerFlags(s.area->renderMode);
    }
    if ((flags & 0x0E) == 0) return;
    weatherDrawing_.push_back(weather_.run(flags, cam.position, cam.target, playerState));
    for (int k = 0; k < 2; ++k) {
      const SceneSlots::Slot& s = slots_.slot(k);
      if (s.areaId != areaId || !s.area) continue;
      const std::array<uint32_t, 4> day = {s.area->dayColors[0], s.area->dayColors[1], s.area->dayColors[2], s.area->dayColors[3]};
      // `RenderWeatherSnow` puts scene+0x150 (0x00BBGGRR) as is into the line vertex, read by `Render2DLine` as a D3DCOLOR: red and
      // blue are swapped in the original too.
      weatherDrawing_.back().fogColor = render::areaColors(day, s.area->renderByte, updater_.globals.gameTimeMs).fog;
    }
  };
  if (worldLayers_ > 1 && chain.size() > 1) layer(chain[1]);
  if (!chain.empty()) layer(chain[0]);
}

// Weather drawing (end of `RenderWeatherSnow` and `RenderSnowParticleBatch`, 0x481bf5 to 0x481cf5): each segment goes into
// camera space (`scene+0x11C`, translation `+0xEC`), must be in front at both ends (z >= 0), is clipped to the near plane
// (`ClipLineToNearPlane` 0x4751a0, 2.0), then projected (`ftol(x / z x scale)` + half width); all four coordinates must be
// on screen (bounds included). A rain streak is a Gouraud wireframe triangle (v0, v1, v1) via `Render2DPolygon`: a line from
// the scene clear color (head) to gray 0xC0C0C0. A flake is a copy (`BlitSurfaceToBackBuffer`, source color key) of the whole
// image into the square of half side |x1 - x0| / 2 around the first point, if it fits on screen. The original draws them right
// after the layer's scene and before any list command, bypassing the list: `Ui2dList::worldOverlay`. Rain is unverified
// (the head color is the stored value, bytes not swapped).
void GameSession::queueWeather(render::Ui2dList& list, int width, int height) {
  if (weatherDrawing_.empty()) return;
  const CameraSystem::Published& cam = camera_->published();
  render::SceneView view;
  for (int k = 0; k < 3; ++k) {
    view.cameraPosition[k] = cam.position[static_cast<size_t>(k)];
    view.cameraTarget[k] = cam.target[static_cast<size_t>(k)];
  }
  view.roll = cam.roll;
  view.fov = cam.fov > 1.0f ? cam.fov : 80.0f;
  view.viewportWidth = static_cast<uint16_t>(width);
  view.viewportHeight = static_cast<uint16_t>(height);
  view.nearClip = 2.0f;
  view.widescreen = engineSettings_.widescreen;  // world scene projection (deviation, `SceneView::widescreen`)
  const render::Projection pr = render::setupCameraProjection(view);
  // Camera space: computed on the x87 stack, stored as float (the original's locals).
  const auto toCamera = [&](const Weather::Point& p) {
    const Mat3& m = pr.view;
    return std::array<float, 3>{static_cast<float>(p[0] * m[0] + p[1] * m[3] + p[2] * m[6] + pr.translation[0]), static_cast<float>(p[0] * m[1] + p[1] * m[4] + p[2] * m[7] + pr.translation[1]),
                                static_cast<float>(p[0] * m[2] + p[1] * m[5] + p[2] * m[8] + pr.translation[2])};
  };
  // `ftol(x x (1 / z) x scale)` on the x87 stack.
  const auto screen = [](float v, float z, float scale) { return static_cast<int>(static_cast<double>(v) * (1.0 / static_cast<double>(z)) * scale); };
  // Both ends on screen, or false.
  const auto project = [&](const Weather::Point& a, const Weather::Point& b, int out[4]) {
    std::array<float, 3> p = toCamera(a), q = toCamera(b);
    if (p[2] < 0.0f || q[2] < 0.0f) return false;
    const float nearZ = view.nearClip;
    if (p[2] <= nearZ && q[2] <= nearZ) return false;
    if (p[2] <= nearZ || q[2] <= nearZ) {  // `ClipLineToNearPlane`: the end behind the plane slides onto it
      std::array<float, 3>& back = q[2] < nearZ ? q : p;
      const float dz = q[2] - p[2];
      const float t = dz != 0.0f ? (nearZ - p[2]) / dz : nearZ - p[2];
      back[0] = (q[0] - p[0]) * t + p[0];
      back[1] = (q[1] - p[1]) * t + p[1];
      back[2] = nearZ;
    }
    out[0] = screen(p[0], p[2], pr.scaleX) + static_cast<int>(pr.halfWidth);
    out[1] = screen(p[1], p[2], pr.scaleY) + static_cast<int>(pr.halfHeight);
    out[2] = screen(q[0], q[2], pr.scaleX) + static_cast<int>(pr.halfWidth);
    out[3] = screen(q[1], q[2], pr.scaleY) + static_cast<int>(pr.halfHeight);
    for (int i = 0; i < 4; ++i)
      if (out[i] < 0 || out[i] > ((i & 1) != 0 ? height : width)) return false;
    return true;
  };
  for (const Weather::Drawing& d : weatherDrawing_) {
    for (const Weather::Streak& s : d.streaks) {
      int v[4];
      if (!project(s.a, s.b, v)) continue;
      render::Ui2dLine line;
      line.v[0] = {v[0], v[1], d.fogColor};
      line.v[1] = {v[2], v[3], 0xC0C0C0u};
      line.flags = render::kUi2dGouraud;
      list.worldOverlay.emplace_back(line);
    }
    for (const Weather::Flake& f : d.flakes) {
      int v[4];
      if (!project(f.at, f.edge, v)) continue;
      const int half = std::abs(v[2] - v[0]) / 2;
      if (half > v[0] || half > v[1] || half > width - v[0] || half > height - v[1]) continue;
      const auto image = screenImage(d.sand ? kSandImage : kSnowImage);
      if (!image) continue;
      render::Ui2dBlit blit;
      blit.src = {0, 0, image->width, image->height};
      blit.dst = {v[0] - half, v[1] - half, v[0] + half, v[1] + half};
      blit.image = d.sand ? kSandImage : kSnowImage;
      blit.flags = 1;
      list.worldOverlay.emplace_back(blit);
    }
  }
}

void GameSession::applyFadeNoise() {
  const auto [width, height] = screenResolution();  // the noise touches the world: the whole screen
  worldShift_ = fadeNoise_.apply(world_.elapsedTime(), width, height, [this](uint32_t) { return uiRandom_.next(); });
}

// `UpdatePersoList` (crowd and traffic), then the matrix the player's root node points at when bound to the slider: it follows
// the slider (the original holds a pointer, not a snapshot).
void GameSession::updateCrowd(float dt) {
  passers_.displayShadows = settings_.characterRender != 0;  // `g_bCharacterRenderActive`
  passers_.update(dt);
  // The camera object may be the copy that survives the area (`kSavedCamera`, outside the traffic array): between freeing the
  // left area's crowd and the new area's taking over (async loading lasts several frames), the node points at the copy's
  // matrix, like `g_CameraSceneNode` in the original.
  if (Perso* player = persos_.player(); player != nullptr && player->boundMatrix) {
    if (const PasserSystem::Slot* cs = passers_.cameraSlot()) {
      player->boundMatrix = cs->matrix;
      if (player->root >= 0) graph_.entryNodes(player->homeEntry).node(player->root).external = *player->boundMatrix;
    }
  }
}

// `LoadSceneEffects` (0x41b4e0), after `LoadSCXScene`. The effect file name is the scene's with its second-to-last character
// turned into "f" (`Grid.SCX` -> `Grid.SfX`, case does not matter); if missing, the scene has no effects. Sprites are the
// scene table's (the `SPRn` blocks).
void GameSession::loadEffects(uint32_t areaId, const std::string& file, const formats::Scx& scene) {
  ORIG_ADDR(0x0041b4e0);  // LoadSceneEffects
  std::string sfx = file;
  if (sfx.size() < 2) return;
  sfx[sfx.size() - 2] = 'f';
  auto bytes = files_.read("SCPTDATA/" + sfx);
  if (!bytes.ok()) return;
  auto parsed = formats::parseSceneEffects(bytes.value());
  if (!parsed.ok()) {
    effectErrors_.push_back("SCPTDATA/" + sfx + ": " + parsed.error());
    return;
  }
  auto sprites = loadScxSprites(files_, file, scene);
  if (!sprites.ok()) {
    effectErrors_.push_back(sprites.error());
    return;
  }
  // Objects of the area's 3D scene (`BuildSceneSoundEmitters`: object flag 0x40000000 and the first four letters of its name,
  // little-endian word).
  std::vector<EffectSystem::SceneObjectKey> objects;
  if (const int index = graph_.findEntry(areaId); index >= 0) {
    const SceneNodeTree& nodes = graph_.entry(index).nodes;
    for (size_t i = 0; i < nodes.sceneNodeCount(0); ++i) {
      const SceneNode& node = nodes.node(static_cast<int>(nodes.sceneBase(0) + static_cast<int>(i)));
      EffectSystem::SceneObjectKey key;
      for (size_t k = 0; k < 4 && k < node.name.size(); ++k) key.nameKey |= static_cast<uint32_t>(static_cast<unsigned char>(node.name[k])) << (8 * k);
      key.emitter = (node.flags & 0x40000000u) != 0;
      objects.push_back(key);
    }
  }
  std::vector<int16_t> animationIds;  // `FindSoundEntryById` compares the 16-bit word of each scene animation's editor number
  for (const formats::ScxAnim& a : scene.anims) animationIds.push_back(static_cast<int16_t>(a.editorNumber & 0xFFFF));
  sceneEffects_.load(areaId, std::make_shared<const formats::SceneEffects>(std::move(parsed.value())), std::move(sprites.value()), settings_.windowMode, objects, animationIds);
}

// `InitializeTagSpawnScene` (0x4222d0), the global effect bank: `LoadScptDataScene(shoot2.scx)` gives the bank its sprites
// (the scene table), `ParseEffectFile(shoot2.sfx)` its effect slots.
void GameSession::loadGlobalEffects(const std::vector<uint8_t>& sfx) {
  ORIG_ADDR(0x004222d0);  // InitializeTagSpawnScene
  auto parsed = formats::parseSceneEffects(sfx);
  if (!parsed.ok()) {
    effectErrors_.push_back("shoot2.sfx: " + parsed.error());
    return;
  }
  std::vector<EffectSpriteModel> sprites;
  auto scx = files_.read("SCPTDATA/shoot2.SCX");
  if (scx.ok()) {
    auto scene = formats::parseScx(scx.value());
    if (scene.ok()) {
      auto loaded = loadScxSprites(files_, "shoot2.SCX", scene.value());
      if (loaded.ok()) sprites = std::move(loaded.value());
      else effectErrors_.push_back(loaded.error());
    } else {
      effectErrors_.push_back("shoot2.SCX: " + scene.error());
    }
  } else {
    effectErrors_.push_back("shoot2.SCX: " + scx.error());
  }
  sceneEffects_.setVoiceSprites(sprites);  // scene 0x930780 is now `shoot2.scx`
  if (auto global = scxSource_.scx("shoot2.SCX"); global.ok()) audio_.loadSceneSounds(GameAudio::kGlobalScene, "shoot2.SCX", *global.value());
  scptDataSprites_["shoot2.SCX"] = sprites;
  sceneEffects_.loadGlobal(std::make_shared<const formats::SceneEffects>(std::move(parsed.value())), std::move(sprites));
}

// `GetDoorPairState` (0x44a0f0). Both objects are looked up by id (+0x1A) in the scripted scene of the map area's entry (first
// match); one missing: 0; first busy (bits 0..3 of +0x1E): 0x40, second: 0xC0; first at rest (lock +0x5D null): 0x10 (open);
// else 0x30 if the second is at rest, 0.
int GameSession::NavDoorHost::doorPairState(int idA, int idB) {
  ORIG_ADDR(0x0044a0f0);  // GetDoorPairState
  const int entry = session_.graph_.findEntry(session_.navMap_.areaId());
  const formats::Scx* scene = entry >= 0 ? session_.graph_.entryScene(entry) : nullptr;
  if (scene == nullptr) return 0;
  const auto find = [&](int id) -> const formats::ScxObject* {
    for (const formats::ScxObject& o : scene->objects)
      if (o.id == static_cast<int16_t>(id)) return &o;
    return nullptr;
  };
  const formats::ScxObject* a = find(idA);
  if (a == nullptr) return 0;
  const formats::ScxObject* b = find(idB);
  if (b == nullptr) return 0;
  if ((a->flags & 0xF) != 0) return 0x40;
  if ((b->flags & 0xF) != 0) return 0xC0;
  if (a->lock == 0) return 0x10;
  return b->lock != 0 ? 0 : 0x30;
}

// `LoadScptDataScene` (0x41b5a0).
void GameSession::loadScptDataScene(const std::string& name) {
  ORIG_ADDR(0x0041b5a0);  // LoadScptDataScene
  auto it = scptDataSprites_.find(name);
  if (it == scptDataSprites_.end()) {
    std::vector<EffectSpriteModel> sprites;
    auto scx = files_.read("SCPTDATA/" + name);
    if (!scx.ok()) {
      effectErrors_.push_back(name + ": " + scx.error());
    } else if (auto scene = formats::parseScx(scx.value()); !scene.ok()) {
      effectErrors_.push_back(name + ": " + scene.error());
    } else if (auto loaded = loadScxSprites(files_, name, scene.value()); !loaded.ok()) {
      effectErrors_.push_back(loaded.error());
    } else {
      sprites = std::move(loaded.value());
    }
    it = scptDataSprites_.emplace(name, std::move(sprites)).first;
  }
  sceneEffects_.setVoiceSprites(it->second);
  // Scene 0x930780 replaced: its sounds too (`LoadSCXScene` of the new one, `DestroyScene` of the old one).
  if (auto scene = scxSource_.scx(name); scene.ok()) audio_.loadSceneSounds(GameAudio::kGlobalScene, name, *scene.value());
}

// `ExecuteScenarOpcode`, command UseObjectFromList. Consumables (bit 1): their effect applies to the active character
// (`ApplyInventoryStatModifiers`), the entry leaves the inventory (list 0, whatever the current list) and the status is 2.
// Others: a scene object slot is taken (`RegisterZone`), the model `<name>.3DO` is loaded into the active slot's area
// (`LoadObjectModel(slot, name, g_dwSceneSlotRecordId[active])`), the entry leaves list 0, the value is the slot, the status 1
// and `g_dwTagScriptEndRequested` is set (the end of the next mode 2 script restarts the movement of the player holding an
// object, `EndTagScriptBlock`). The caller (`UseObjectAndAttach` 0x42b470) puts the object in the player's hand.
// Deviation: the original checks neither a negative index nor a full slot table (-1: it writes out of the table); here
// status 2, nothing removed.
ui::Host::Reply GameSession::useObjectFromList(int index) {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode
  if (currentObjectList_ < 0 || currentObjectList_ >= ObjectLists::kCount) return {0, 3};
  ObjectLists& lists = world_.objectLists();
  if (index < 0 || index >= lists.count(currentObjectList_)) return {0, 2};
  const int id = lists.slot(currentObjectList_, static_cast<size_t>(index));
  const ObjectLists::Header* h = objectHeader(id);
  if (h == nullptr) return {0, 2};
  if ((h->flags & 1) != 0) {
    lists.applyModifiers(*h);
    lists.removeAt(0, index);
    return {0, 2};
  }
  const uint32_t areaId = slots_.slot(slots_.activeSlot).areaId;
  const int record = objects_.spawnInArea(id, objectNames_[static_cast<size_t>(id)] + ".3DO", areaId);
  if (record < 0) {
    fail("UseObjectFromList: object " + std::to_string(id) + " could not be loaded into area " + std::to_string(areaId));
    return {0, 2};
  }
  lists.removeAt(0, index);
  vm_.endRequested = true;
  return {record, 1};
}

// `ExecuteScenarOpcode`, command CombineObjects (0x25), with `FindScenarioObjectByPair` 0x409650, `RemoveObjectById` 0x409e50
// and `InsertObjectEntry` 0x409cb0. The low word is the second object's index in the current list, the high word the first's,
// or 0xFFFF for the `TryCombineObjects` question: is the object the sacred bowl (`IAM\GLOBAL` +0x40)? Yes: status 1 and the
// next combination happens in the bowl; no: status 2, by hand. Otherwise the pair of both ids (either order) is looked up in
// the `IAM\GLOBAL` table; if it exists and its state equals the mode set by the question (a spell recipe only in the bowl, a
// physical combination only by hand), both objects leave the current list, the result enters at its head, status 1 and the
// mode becomes -1. Otherwise status 2, mode unchanged.
// Deviation: the original reads an out-of-list index unchecked; here status 2.
ui::Host::Reply GameSession::combineObjects(uint32_t packed) {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode
  if (currentObjectList_ < 0 || currentObjectList_ >= ObjectLists::kCount) return {0, 3};
  ObjectLists& lists = world_.objectLists();
  const int second = static_cast<int16_t>(packed & 0xffff);
  const int first = static_cast<int16_t>(packed >> 16);
  if (second < 0 || second >= lists.count(currentObjectList_)) return {0, 2};
  const int16_t secondId = lists.slot(currentObjectList_, static_cast<size_t>(second));
  if (first == -1) {
    const bool bowl = static_cast<uint16_t>(secondId) == static_cast<uint16_t>(global_->specialObject);
    combineInBowl_ = bowl ? 1 : 0;
    return {0, bowl ? 1 : 2};
  }
  if (first < 0 || first >= lists.count(currentObjectList_)) return {0, 2};
  const int16_t firstId = lists.slot(currentObjectList_, static_cast<size_t>(first));
  const formats::GlobalPair* pair = findScenarioObjectByPair(secondId, firstId);
  if (pair == nullptr || pair->state != combineInBowl_) return {0, 2};
  lists.remove(currentObjectList_, secondId);  // `RemoveObjectById`
  lists.remove(currentObjectList_, firstId);
  lists.insert(currentObjectList_, pair->result);
  combineInBowl_ = -1;
  return {0, 1};
}

// `FindScenarioObjectByPair` (0x409650): the first `IAM\GLOBAL` pair (+0x0C, +0x1A) made of `a` and `b` in either order; nullptr if none.
const formats::GlobalPair* GameSession::findScenarioObjectByPair(int a, int b) const {
  ORIG_ADDR(0x00409650);  // FindScenarioObjectByPair
  for (const formats::GlobalPair& p : global_->pairs) {
    if ((p.idA == a && p.idB == b) || (p.idA == b && p.idB == a)) return &p;
  }
  return nullptr;
}

const ui::TextObject* GameSession::textObject(const std::string& category) {
  auto found = textObjects_.find(category);
  if (found == textObjects_.end()) {
    ui::TextObject object;
    if (auto bytes = files_.read("IAM/" + category); bytes.ok()) object.data = bytes.value();
    found = textObjects_.emplace(category, std::move(object)).first;
  }
  return &found->second;
}

// What `GetObjectName`, `GetObjectField` and `GetVisibleObjectName` read (0x4067d0 / 0x40e540; see `game/ui_object_text`).
// The original's 0x38-byte entries are rebuilt from `IAM\OBJECT`: short description (+0x00), then the header (type +0x22,
// flags +0x24, value +0x2A, quantity +0x2C). `g_pActiveScenario` is the active character's record (state + 0x3C).
ui::ObjectTextSource GameSession::objectTextSource() {
  ui::ObjectTextSource source;
  source.list = currentObjectList_;
  if (source.list >= 0 && source.list < ObjectLists::kCount) source.count = world_.objectLists().count(source.list);
  source.entry = [this](int index) {
    ui::ObjectEntry entry;
    const int id = world_.objectLists().slot(currentObjectList_, static_cast<size_t>(index));
    if (const ObjectLists::Header* h = objectHeader(id); h != nullptr) {
      entry.shortDescription = objectShortDescriptions_[static_cast<size_t>(id)];
      entry.type = static_cast<int16_t>(h->type);
      entry.flags = static_cast<int16_t>(h->flags);
      entry.quantity = static_cast<int16_t>(h->quantity);
      entry.value = static_cast<int16_t>(h->value);
    }
    return entry;
  };
  source.ammo = [this](int type) {
    const auto record = world_.scenario().activePersoRecord();
    const size_t at = 0x100 + static_cast<size_t>(type) * 2;
    return at + 1 < record.size() ? static_cast<int>(static_cast<int16_t>(record[at] | record[at + 1] << 8)) : 0;
  };
  source.visibleName = [this](int rank) -> std::optional<std::string> {
    for (const formats::GlobalDestination& d : global_->destinations) {
      const auto enabled = world_.scenario().isAddressEnabled(d.address);
      if (!enabled.ok() || !enabled.value()) continue;
      if (rank-- == 0) return d.labelRaw;
    }
    return std::nullopt;
  };
  return source;
}

// Header of object `id` in `IAM\OBJECT` (the first 0x518 bytes of each 0x800 block: `parseObjectCatalog`), loaded on first request.
const ObjectLists::Header* GameSession::objectHeader(int id) {
  if (!objectCatalogLoaded_) {
    objectCatalogLoaded_ = true;
    auto bytes = files_.read("IAM/OBJECT");
    if (!bytes.ok()) {
      fail("IAM/OBJECT: " + bytes.error());
    } else if (auto catalog = formats::parseObjectCatalog(bytes.value()); !catalog.ok()) {
      fail("IAM/OBJECT: " + catalog.error());
    } else {
      for (const formats::ObjectRecord& r : catalog.value()) {
        ObjectLists::Header h;
        h.id = r.id;
        h.type = r.type;
        h.flags = r.flags;
        h.statId = r.statId;
        h.effectAmount = r.effectAmount;
        h.value = r.value;
        h.quantity = r.quantity;
        objectHeaders_.push_back(h);
        objectNames_.push_back(r.name);
        objectShortDescriptions_.push_back(r.shortDescriptionRaw);
        objectMessages_.push_back(r.longDescriptionRaw);
        objectTypes_.push_back(r.type);
      }
    }
  }
  return id >= 0 && static_cast<size_t>(id) < objectHeaders_.size() ? &objectHeaders_[static_cast<size_t>(id)] : nullptr;
}

GameLoop::Host& GameSession::cameraLoopHost() { return *loopHost_; }

// Text screen: `IAM\GAMES` resolution (`g_dwScreenResolution`), windowed mode and the 13 fonts (loaded on first request;
// without them layout draws nothing).
// Frame UI: `LoadHudResources` (HUD images and strings) is read on activation; the width of `jauge1.bmp` sets the gauge
// texture offset (`g_nHudGaugeWidth`).
void GameSession::enableUiDrawing(bool on) {
  uiDrawing_ = on;
  if (on && !hudResources_) {
    hudResources_ = hud_draw::loadResources(files_);
    hud_->setGaugeImageWidth(hudResources_->gaugeWidth);
  }
}

TextLayoutHost GameSession::textHost(std::vector<TextCall>* calls) {
  if (!fonts_) {
    if (auto loaded = FontSet::load(files_); loaded.ok()) {
      fonts_ = std::move(loaded.value());
      // "Vector Rune Font": outlines of the rune font, which the game does not read; missing or unreadable, the option has no
      // effect. Used for 'I' (`MENUINTR.FNT`, drawn from the TTF) and 'S' (`SNEAK.FNT`, the same alphabet drawn differently).
      if (auto ttf = files_.read("FONTS/OMIKRON.TTF"); ttf.ok()) {
        const std::shared_ptr<const VectorFont> runes = VectorFont::parse(ttf.value());
        fonts_->setVectorFont('I', runes);
        fonts_->setVectorFont('S', runes);
      }
    }
  }
  TextLayoutHost host;
  host.fonts = fonts_ ? &*fonts_ : nullptr;
  std::tie(host.screen.width, host.screen.height) = logicalScreen();  // `g_dwScreenResolution` (the 4:3 frame in widescreen)
  host.screen.windowed = settings_.windowMode != 0;
  if (fonts_) {  // "Font Scaling" and "Vector Rune Font": entries are rebuilt in place, only when one of them changes
    fonts_->setScale(engineSettings_.fontScaling ? fontScaleForScreen(host.screen.width, host.screen.height) : 1.0);
    fonts_->setVectorGlyphs(engineSettings_.vectorRuneFont);
  }
  host.calls = calls;
  if (uiDrawing_ && calls != nullptr) host.surface = &uiText_;
  return host;
}

// `DisplayTagMessage` (0x404590). `LoadADPAnimation` plays the jingle (`GameAudio::startVoice`, name kept in `messageJingle()`).
// Id -1 does nothing. While shooting (`Shooting` and `CombatComplete`) the text is centered (`{C}` prefix). Jingle names
// `ZVOT...` and `ZVOP...` are replaced by `JINGOFF3.ADP`. A cutscene still already present AND coming from this function
// (`g_nCutsceneImageFromMessage`) is freed and the player goes back to Active; a type 0x10 object loads `IMAGES\<name>.BMP`
// (`BuildBitmapFilename`) and puts the player in Cutscene WITHOUT saving his previous state (`Perso+0x198` keeps what someone
// else put there: the state `UpdateCutsceneSequence` will restore).
// Deviation: the original writes to `g_pPlayerPerso` unchecked; nothing here without a player. After a cutscene ends the
// pointer and flag stay set (see `updateCutscene`), so the original frees an already freed image a second time
// (`FreeLoadedImage` no longer finds it and writes at address 0x104); the engine logs an error and carries on.
void GameSession::displayTagMessage(std::span<const int32_t> args) {
  ORIG_ADDR(0x00404590);  // DisplayTagMessage
  if (args.empty() || args[0] == -1) return;
  objectHeader(args[0]);  // loads the catalog
  const size_t id = static_cast<size_t>(static_cast<uint32_t>(args[0]));
  if (id >= objectMessages_.size()) return;
  const Perso* player = persos_.player();
  std::string text = objectMessages_[id];
  if (player != nullptr && (player->state == PersoState::Shooting || player->state == PersoState::CombatComplete)) text = "{C}" + text;
  messageJingle_ = objectNames_[id] + ".ADP";
  messageImage_.clear();
  messageVoiced_ = false;
  Perso* const playerPerso = persos_.player();
  if (cutscene_.present && cutscene_.fromMessage) {
    if (cutscene_.freed) fail("DisplayTagMessage: cutscene image " + cutscene_.name + " already freed by UpdateCutsceneSequence; the original frees it twice");
    screenImages_.erase(cutsceneImageId());  // `FreeLoadedImage(g_pCutsceneImage)`
    cutscene_ = {};
    if (playerPerso != nullptr) playerPerso->state = PersoState::Active;
  }
  if (objectTypes_[id] == 0x10) {
    messageImage_ = objectNames_[id];  // `BuildBitmapFilename` then `IMAGES\%s`
    // `LoadImageFile` (decoded on first draw), `g_nCutsceneImageFromMessage = 1`
    cutscene_ = {static_cast<int>(id), objectNames_[id], true, false, true};
    screenImages_.erase(cutsceneImageId());
    if (playerPerso != nullptr) playerPerso->state = PersoState::Cutscene;
  } else if (messageJingle_.size() > 4) {
    if (messageJingle_.rfind("ZVOT", 0) == 0 || messageJingle_.rfind("ZVOP", 0) == 0) messageJingle_ = "JINGOFF3.ADP";
    audio_.startVoice("VOICEOFF\\" + messageJingle_);  // `LoadADPAnimation` (0x41b200): `VOICEOFF\%s`, the secondary stream (22,080 Hz mono)
    // "Subtitles" option: a voice is a `VOICEOFF` file that is not a `JINGOFF...` jingle; most objects have none.
    messageVoiced_ = messageJingle_.rfind("JINGOFF", 0) != 0 && files_.resolve("VOICEOFF\\" + messageJingle_).ok();
  }
  message_.show(text, world_.elapsedTime(), textHost(nullptr));
}

// `LoadTagBitmap` (0x4048d0), `LoadCutsceneImage` (0x41dfa0) and `SuspendGameInput` (0x468f20); format `%06lx.BMP` at
// 0x4c088c. The interpreter has already resolved the argument (variable if bit 0x4000), set context bit 0x10 and skipped the
// resume pass. The name is the lowercase hex id on at least 6 digits (-1: `ffffffff`). Without a player, nothing
// (`LoadCutsceneImage` returns 0). Otherwise the image replaces `g_pCutsceneImage` WITHOUT freeing the previous one or
// touching `g_nCutsceneImageFromMessage` (a `DisplayTagMessage` image still present will be freed by the next
// `DisplayTagMessage`... under this new pointer), then `SuspendGameInput`: the driver loses its inputs
// (`SetPersoControlHidden(., 0)`, `SetPersoControlInputEnabled(., 0)`), the repeat counter restarts at 0, the character's
// state goes to `Perso+0x198` and it enters Cutscene (10), `g_dwInputButtonMask` receives the frame's inputs, then those and
// new keys are cleared, `g_bGameActive` = 0. `g_wCutsceneInputSuspended` = 1 is read by nobody: not ported.
void GameSession::loadTagBitmap(std::span<const int32_t> args) {
  ORIG_ADDR(0x004048d0);  // LoadTagBitmap
  ORIG_ADDR(0x0041dfa0);  // LoadCutsceneImage
  ORIG_ADDR(0x00468f20);  // SuspendGameInput
  if (args.empty()) return;
  Perso* player = persos_.player();
  if (player == nullptr) return;
  char name[16];
  std::snprintf(name, sizeof name, "%06x", static_cast<unsigned>(static_cast<uint32_t>(args[0])));
  screenImages_.erase(cutsceneImageId());
  cutscene_ = {kTagBitmapObject + (tagBitmapSerial_++ & 0x3FFF), name, true, false, cutscene_.fromMessage};  // `LoadImageFile("IMAGES\%06lx.BMP")` (decoded on first draw)
  screenImages_.erase(cutsceneImageId());
  CharacterGlobals& g = updater_.globals;
  if (player->control) {
    player->control->setHiddenArgument(false);
    player->control->setInputEnabled(false);
  }
  updater_.inputRepeatCounter = 0;  // `ResetInputRepeat`
  ++g.inputFlushes;                 // `FlushInputBuffers`
  player->prevState = player->state;
  player->state = PersoState::Cutscene;
  g.inputButtonMask = g.polledInput;
  g.polledInput = 0;
  g.keyTransitions = 0;
  g.gameActive = false;
}

render::Ui2dRect cutsceneRect(int width, int height, int screenWidth, int screenHeight) {
  if (screenWidth >= width && screenHeight >= height) return {0, 0, screenWidth, screenHeight};
  const auto ftol = [](double v) {  // `__ftol` (0x4115a0): truncation toward zero (64-bit FISTP, low word kept)
    // The integer indefinite 0x8000000000000000: its low word
    if (!std::isfinite(v) || v >= 9223372036854775808.0 || v < -9223372036854775808.0) return int32_t{0};
    return static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint64_t>(static_cast<int64_t>(v))));
  };
  const float w = static_cast<float>(width);
  const double byWidth = static_cast<double>(screenWidth) / static_cast<double>(w);
  const float byHeight = static_cast<float>(static_cast<double>(screenHeight) / static_cast<double>(height));
  const double k = byWidth > static_cast<double>(byHeight) ? static_cast<double>(byHeight) : byWidth;
  const int32_t kw = ftol(k * static_cast<double>(w));
  const int32_t kh = ftol(k * static_cast<double>(height));
  return {(screenWidth - kw) / 2, (screenHeight - kh) / 2, (kw + screenWidth) / 2, (kh + screenHeight) / 2};
}

// `UpdateCutsceneSequence` (0x466e70). Without screen 0x1F (`FindPoolSlotById`) and with a new key (`g_dwKeyTransitionFlags`:
// with no screen open the mask is null, so a HELD key counts), the image is freed (`FreeLoadedImage`; the pointer and
// `g_nCutsceneImageFromMessage` stay set), `g_dwInputButtonMask` and the repeat counter are reset (`FlushInputBuffers`:
// nothing to flush), the driver gets its inputs back (`SetPersoControlHidden(., 1)`, `SetPersoControlInputEnabled(., 1)`,
// `ResetPersoControlSlot`) and the character its previous state; `g_bGameActive` goes back to 1 unless that state is
// ScriptPause. `g_wCutsceneInputSuspended` (0x90ef2c) reset to 0 is read by nobody: not ported. Otherwise the image is
// copied (priority 3, source color key) from (0, 0, width, height) to the whole screen (`g_dwScreenResolution`) if it fits,
// else scaled and centered (`cutsceneRect`). Scenario zones are scanned in both cases.
void GameSession::updateCutscene(Perso& p) {
  ORIG_ADDR(0x00466e70);  // UpdateCutsceneSequence
  CharacterGlobals& g = updater_.globals;
  if (!i2d_.slotPresent(0x1F) && g.keyTransitions != 0) {
    if (cutscene_.present && !cutscene_.freed) {
      cutscene_.freed = true;
      screenImages_.erase(cutsceneImageId());
    }
    g.inputButtonMask = 0;
    updater_.inputRepeatCounter = 0;
    if (p.control) {
      p.control->setHiddenArgument(true);
      p.control->setInputEnabled(true);
      p.control->resetControlSlot();
    }
    p.state = p.prevState;
    if (p.prevState != PersoState::ScriptPause) g.gameActive = true;
  } else if (const auto image = cutscene_.present && !cutscene_.freed ? screenImage(cutsceneImageId()) : nullptr) {
    const auto [sw, sh] = logicalScreen();
    render::Ui2dBlit blit;
    blit.src = {0, 0, image->width, image->height};
    blit.dst = cutsceneRect(image->width, image->height, sw, sh);
    blit.image = cutsceneImageId();
    blit.flags = 1;
    hudList_.queueBlit(blit, 3);
  }
  characterHost_.scanScenarioZones(p);
}

// End of `ExecuteMdGetObjectCommand` (0x46b380) and `ExecuteScenarOpcode` case QueryInventoryRecord. The object is that of
// slot `record` (`GetInventorySlotItem`, -1 outside 0..49); the text is the short description (`strcpy` from record +0x18),
// without the shooting `{C}`.
void GameSession::showPickedObject(int record) {
  ORIG_ADDR(0x0046b380);  // ExecuteMdGetObjectCommand
  const int id = record >= 0 && static_cast<size_t>(record) < slots_.objectSlotIds.size() ? slots_.objectSlotIds[static_cast<size_t>(record)] : -1;
  objectHeader(id);  // loads the catalog
  if (id < 0 || static_cast<size_t>(id) >= objectShortDescriptions_.size()) return;
  message_.show(objectShortDescriptions_[static_cast<size_t>(id)], world_.elapsedTime(), textHost(nullptr));
  messageJingle_ = objectNames_[static_cast<size_t>(id)] + ".ADP";
  messageVoiced_ = false;  // the picked object's name is information: always shown
  audio_.startVoice("VOICEOFF\\" + messageJingle_);  // `LoadADPAnimation`
}

// `ExecuteScenarOpcode`, command DisplayTextMessage (0x407a1b to 0x407a5d). The object is word `n` of the `IAM\GLOBAL` message
// objects (+0x42 of the resource, `g_szModelPathBuffer._104_4_`), the text `{I255000000}%s` of its long description (+0x118
// of the `IAM\OBJECT` record), then `LoadADPAnimation("JINGOFF2.ADP")`. Deviation: outside 0..2 the original reads past the
// array; nothing here.
void GameSession::showGlobalMessage(int message) {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode
  if (message < 0 || static_cast<size_t>(message) >= global_->messageObjects.size()) return;
  const int id = global_->messageObjects[static_cast<size_t>(message)];
  objectHeader(id);  // loads the catalog
  if (id < 0 || static_cast<size_t>(id) >= objectMessages_.size()) return;
  message_.show("{I255000000}" + objectMessages_[static_cast<size_t>(id)], world_.elapsedTime(), textHost(nullptr));
  messageJingle_ = "JINGOFF2.ADP";
  messageVoiced_ = false;
  audio_.startVoice("VOICEOFF\\" + messageJingle_);  // `LoadADPAnimation` (0x41b200): `VOICEOFF\%s`
}

// `RenderGameFrame` (0x4200f0), the text menu panel (0x4208aa to 0x4208e3): when the game is not suspended and
// `g_nTextMenuActive` is set, `DrawTextMenuPanel(0, g_nTextMenuBaseY, g_nTextMenuSelectedItem, height - 1,
// g_dwTextMenuDisplayState)`, before the message. Background and arrows go into the HUD list (cleared every frame), the text
// into the text surface like the message.
// `StartTagSpeechMorph` (0x405e30). The character is that of the context scene's object (`FindObjectInScene`); the name is
// `%06x.3dm` of the opcode's 24 bits (word 1, low byte of word 2, high byte of word 2 as the most significant). The character
// enters SceneReinit as in `StartPersoSpeechMorph` and comes back when the speech ends (`ReinitCharacterSceneState`).
void GameSession::startTagSpeechMorph(std::span<const int32_t> args, const vm::TagContext& ctx) {
  ORIG_ADDR(0x00405e30);  // StartTagSpeechMorph
  if (args.size() < 3) return;
  const formats::SceneSpawn* spawn = slots_.findSpawn(ctx.sceneSlot, static_cast<int16_t>(args[0]));
  if (spawn == nullptr || spawn->slot < 0 || spawn->slot >= PersoSystem::kCount) return;
  const uint32_t id = (((static_cast<uint32_t>(args[2]) >> 8) & 0xFF) << 24) | ((static_cast<uint32_t>(args[2]) & 0xFF) << 16) | (static_cast<uint32_t>(args[1]) & 0xFFFF);
  char name[32];
  std::snprintf(name, sizeof(name), "%06x.3dm", id);
  dialogue_.startSpeechMorph(spawn->slot, name);
}

// `RenderGameFrame` step 20 (`UpdateMusicStream`): the speech stream frame is applied to the speaking character, and the
// voice stops (`g_nSecondaryAudioStopped`) 2 frames after the last frame: the character (SceneReinit) then returns to its
// previous state, which resumes its idle script if it loops forever (see `SpeechMorph::finished`).
FrameClock::Speech GameSession::speechClock() const {
  const uint32_t now = world_.clock.get(world_.elapsedMs);
  return {speech_.playing(now), speech_.position(now)};
}

void GameSession::updateSpeech() {
  if (!speech_.active()) return;
  const uint32_t now = world_.elapsedTime();
  // `RenderGameFrame`: `UpdateMusicStream(g_bDisableBodyMotion, head)`, head being node `Perso+0x10` of the dialogue character
  // if it looks at someone (`Perso+0x190 != -1`), else null. The stream then leaves the head alone.
  uint32_t excluded = SpeechMorph::kNoTrack;
  if (const int index = dialogue_.characterSlot(); index >= 0 && index < PersoSystem::kCount) {
    const Perso& p = persos_.at(index);
    if (p.lookAtTarget != -1 && p.root >= 0 && p.parts[PartTete] >= 0) {
      const SceneNodeTree::Geometry head = persos_.entryNodes(p.homeEntry).geometry(p.parts[PartTete]);
      if (head.source) excluded = head.source->trackId;
    }
  }
  speech_.setExcludedTrack(excluded);
  speech_.update(now);
  if (speech_.finished(now)) updater_.globals.speechStopped = true;
}

void GameSession::drawTextMenu() {
  if (updater_.globals.gameplaySuspended) return;
  const TextMenu& menu = dialogue_.textMenu();
  if (!menu.active || dialogue_.lineHidden()) return;  // deviation: a voiced line without subtitles ("Subtitles" option)
  const TextLayoutHost host = textHost(&textCalls_);
  drawTextMenuPanel(menu, 0, menu.baseY, menu.selectedItem, host.screen.height - 1, static_cast<uint8_t>(menu.displayState), world_.elapsedTime(), host, hudList_);
}

// The part of `RenderGameFrame` that draws the text message (game not suspended): except when the player is in `ScriptPause`.
void GameSession::drawMessage() {
  if (updater_.globals.gameplaySuspended) return;
  const Perso* player = persos_.player();
  // Deviation, "Subtitles" off: a voiced message (`messageVoiced_`) is not drawn; its deadline runs as if it were.
  const bool visible = engineSettings_.subtitles || !messageVoiced_;
  message_.frame(world_.elapsedTime(), player != nullptr && player->state == PersoState::ScriptPause, textHost(&textCalls_), visible);
}

// End of `SetTagCameraEntity` (0x404940), `WaitTagCameraEntity` (0x404af0) and `SetTagCameraSceneWait` (0x405630). The scene
// record is copied into the scenario camera state (0x4e6c40), the global descriptor gets the indices, duration, easing, scene
// slot and end command, then `SetCameraMode(0xC)`. 0x7E: the character index is a pointer to the address record
// (`FindSceneRecordByShortKey`), read by type 9 linked shots (`BindCameraToRawTrackPosition`): it gets
// `kShortKeyRef + address id`, like the `SwitchSceneArea` track point (0 if missing, as in the original).
void GameSession::cameraCut(const World::Listener::CameraCut& cut) {
  if (cut.entity == nullptr) return;
  scenarioCameraState_ = cameraStateFromRecord(*cut.entity);
  CameraModeRequest& d = updater_.globals.cameraDescriptor;
  d.state = &scenarioCameraState_;
  switch (cut.opcode) {
    case 0x7E: {
      const formats::SceneShortKey* key = slots_.findShortKey(cut.sceneRecord);
      d.persoIndex = key ? PasserSystem::kShortKeyRef + key->addressId : 0;
      d.persoIndex2 = d.persoIndex;
      d.endCommand = cut.endCommand;
      d.field10 = cut.sceneSlot;
      d.transitionDuration = static_cast<float>(cut.duration);
      d.easing = 1;
      break;
    }
    default:  // 0x5F and 0x60
      d.persoIndex = d.persoIndex2 = persos_.activeSceneIndex;
      d.transitionDuration = static_cast<float>(cut.duration);
      d.easing = cut.easing;
      d.endCommand = cut.endCommand;
      d.field10 = cut.sceneSlot;
      break;
  }
  d.mode = kCameraCustomState;
  characterHost_.setCameraMode(d);
}

// `ExecuteScenarOpcode`, command 8 CameraFromSceneEntity. Same record copy as the camera opcodes, without transition
// (duration 0; easing and end command keep their initial values); the scene slot is the active slot.
void GameSession::cameraFromZone(const ZoneRef& zone) {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode
  if (zone.zone == nullptr || zone.zone->reserved == -1) return;
  const formats::CameraRecord* entity = slots_.findCameraEntity(zone.zone->reserved);
  if (entity == nullptr) {  // the original would dereference a null pointer
    fail("CameraFromSceneEntity: camera entity " + std::to_string(zone.zone->reserved) + " not found");
    return;
  }
  scenarioCameraState_ = cameraStateFromRecord(*entity);
  CameraModeRequest& d = updater_.globals.cameraDescriptor;
  d.state = &scenarioCameraState_;
  d.persoIndex = d.persoIndex2 = persos_.activeSceneIndex;
  d.transitionDuration = 0;
  d.field10 = slots_.activeSlot;
  d.mode = kCameraCustomState;
  characterHost_.setCameraMode(d);
}

// `ExecuteScenarOpcode`, command LoadPersoAnimBank: `LoadPersoAnimBank(GetActiveSceneIndex(),
// BuildPersoControlFilename(GetPersoIdBySlot(...), 0))`: the player's exploration graph (bank 0 of his record).
void GameSession::loadExplorationBank() {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode
  if (persos_.activeSceneIndex < 0) return;
  if (auto e = tagCharacters_.loadAnimBank(persos_.activeSceneIndex, 0)) fail("LoadPersoAnimBank: " + e->message);
}

// `ExitSliderInterfaceMode` (0x46b890), after switching to Active. While looking for the ground the landing triggers no
// reaction (`fallReaction`); the player driver is reset; the camera object enters state 7 (`PasserSystem::exitSliderCamera`);
// the player faces the Z axis of his node matrix (`atan2(m[8], m[6])` in degrees, plus 180); the camera returns to the
// player (mode 0, 60-frame fade) unless already in mode 0 or 0x11.
void GameSession::leaveSlider(Perso& p) {
  ORIG_ADDR(0x0046b890);  // ExitSliderInterfaceMode
  updater_.globals.fallReaction = true;
  physics_->settleAfterMove(p, nullptr);
  updater_.globals.fallReaction = false;
  if (p.control) p.control->resetControlSlot();
  if (!passers_.exitSliderCamera(p)) {
    characterHost_.showError(passers_.lastCameraError().c_str());
    return;
  }
  const int slot = persos_.indexOf(p);
  const Mat3 rotation = persos_.rootWorldRotation(slot);
  p.yaw = static_cast<float>(std::atan2(static_cast<double>(rotation[8]), static_cast<double>(rotation[6])) * 57.29577951308232 - -180.0);
  trafficHost_->setPlayerNodeMatrix(p.worldMatrix);
  if (persos_.player()) {
    const int mode = characterHost_.cameraMode();
    if (mode != 0 && mode != 0x11) {
      CameraModeRequest& d = updater_.globals.cameraDescriptor;
      d.persoIndex = d.persoIndex2 = persos_.activeSceneIndex;
      d.transitionDuration = 60.0f;
      d.easing = 1;
      d.updateSource = 1;
      d.field10 = -1;
      d.mode = 0;
      characterHost_.setCameraMode(d);
    }
  }
}

void GameSession::syncCollisionWorld() {
  collisionWorld_.clear();
  for (const uint32_t area : graph_.chain()) {
    const int entry = graph_.findEntry(area);
    if (entry >= 0 && graph_.entry(entry).hasNodes) collisionWorld_.addScene(&graph_.entryNodes(entry));
  }
}

bool GameSession::rightStickAimActive() {
  if (!engineSettings_.rightStickAiming || updater_.globals.gameplaySuspended || characterHost_.inputConfigIndex() != 2) return false;
  const Perso* player = persos_.player();
  return player != nullptr && player->control && (player->control->flags & CharacterControl::kMouseLook) != 0;
}

// `MainLoop` (0x439310) and `UpdateFrameClock` (0x41f740). At the start of the iteration Escape opens the pause unless the game
// is suspended; the frame `dt` is the one the previous iteration's end computed, null if the game was then suspended (a pause
// opened at frame N gives a normal `dt` at N and null from N + 1; a pause closed at frame M gives a normal `dt` from M + 1).
void GameSession::frame(float dt) {
  hudList_.clear();
  // Start button (deviation, see `setStartButton`): only the press counts, so the Start that opens the pause does not close it.
  const bool startPressed = startButton_ && !startButtonBefore_;
  startButtonBefore_ = startButton_;
  const bool startMenu = i2d_.slotPresent(0x1D);
  // Menus read `g_dwPolledInputState` transitions: the press frame is enough
  if (startMenu && startPressed) updater_.globals.polledInput |= 0x10;
  const bool startOpensPause = startPressed && !startMenu && !(updater_.globals.gameplaySuspended && i2d_.resumePause());
  if ((updater_.globals.escapeDown || startOpensPause) && !updater_.globals.gameplaySuspended) i2d_.open(0x1F);
  const float used = zeroNextDelta_ ? 0.0f : dt;
  lastDelta_ = used;
  frameDelta_ = dt;
  textCalls_.clear();
  if (uiDrawing_) {  // `ClearTextSurface`: the text surface is cleared every frame
    const TextScreen screen = textHost(nullptr).screen;
    if (uiText_.width != screen.width || uiText_.height != screen.height) uiText_ = TextSurface(screen.width, screen.height);
    else std::fill(uiText_.pixels.begin(), uiText_.pixels.end(), 0u);
  }
  syncCollisionWorld();
  audio_.updateVolumes(used, settings_.soundVolume, settings_.cdVolume, settings_.voiceVolume);  // `UpdateAudioVolumes(0)`, at the start of `RenderGameFrame`
  updateStartMenuIdle(used);
  loop_->frame(used);
  updateSpeech();
  zeroNextDelta_ = updater_.globals.gameplaySuspended;
}

std::filesystem::path GameSession::settingsFile() const {
  if (!savePath_.empty()) return savePath_;
  auto resolved = files_.resolve("IAM/GAMES");
  return resolved.ok() ? resolved.value() : std::filesystem::path();
}

std::filesystem::path GameSession::saveFilePath() const {
  if (!savePath_.empty()) return savePath_;
  if (auto resolved = files_.resolve("IAM/GAMES"); resolved.ok()) return resolved.value();
  if (auto directory = files_.resolve("IAM"); directory.ok()) return directory.value() / "GAMES";
  return files_.root() / "IAM" / "GAMES";
}

// `LoadFileToMemory("IAM\\GAMES")`, the edit, `OpenDataFile(.., 2)` + `WriteToSaveFile(.., 0x8035A8)`: the whole file is reread
// on every write, as in the original.
bool GameSession::editSaveFile(const char* what, const std::function<Result<bool>(std::span<uint8_t>)>& edit) {
  const std::filesystem::path path = saveFilePath();
  auto bytes = formats::readSaveFile(path);
  if (!bytes.ok()) {
    fail(std::string(what) + ": " + bytes.error());
    return false;
  }
  if (auto done = edit(bytes.value()); !done.ok()) {
    fail(std::string(what) + ": " + done.error());
    return false;
  }
  if (auto written = formats::writeSaveFile(path, bytes.value()); !written.ok()) {
    fail(std::string(what) + ": " + written.error());
    return false;
  }
  return true;
}

// `CreateNewSaveGame` (0x47a2b0), the name copy: the typed string, null byte included (`strlen + 1`), copied to the start of
// `g_dwSaveHeaderDefaults`; the following bytes keep their old value (loaded game's or a previous entry's name) and go into
// the slot as is.
void GameSession::setSaveHeaderName(const std::string& name) {
  saveName_ = name;
  const size_t n = std::min(name.size() + 1, saveHeaderDefaults_.size());
  std::memcpy(saveHeaderDefaults_.data(), name.c_str(), n);
}

// `SaveCurrentGameToSlot` (0x408ef0). The slot receives `g_dwSaveHeaderDefaults`, `GetGameClockTime`, `GetGameTimeHourOffset`,
// the scenario state (`SaveScenarioState`: area and linked scene of the active slot, player pose) and the thumbnail; the
// header receives the current settings.
bool GameSession::saveCurrentGameToSlot(int slot) {
  ORIG_ADDR(0x00408ef0);  // SaveCurrentGameToSlot
  if (slot < 0 || slot >= formats::kSaveSlotCount) return false;
  formats::SavePose pose;
  if (persos_.activeSceneIndex >= 0 && persos_.activeSceneIndex < PersoSystem::kCount) {
    const Perso& player = persos_.at(persos_.activeSceneIndex);
    pose = {true, player.position[0], player.position[1], player.position[2], player.yaw};  // `GetPersoPosition(GetActiveSceneIndex())`
  }
  const SceneSlots::Slot& active = slots_.slot(slots_.activeSlot);
  const std::array<uint8_t, formats::kScenarioStateSize> state = world_.scenario().serializeForSave(static_cast<int16_t>(active.areaId), static_cast<int16_t>(active.linkedSceneId), pose);
  std::array<uint8_t, formats::kSaveThumbnailSize> thumbnail;
  for (size_t i = 0; i < saveThumbnail_.size(); ++i) {  // the 0x1800 words copied, two 16-bit pixels each, little-endian
    thumbnail[2 * i] = static_cast<uint8_t>(saveThumbnail_[i] & 0xFF);
    thumbnail[2 * i + 1] = static_cast<uint8_t>(saveThumbnail_[i] >> 8);
  }
  formats::SaveSlotImage image;
  image.name = saveHeaderDefaults_;
  image.clockTime = gameClockTime();
  image.subHour = static_cast<uint32_t>(formats::gameTimeHourOffset(gameTimeMilliseconds(), static_cast<uint32_t>(updater_.globals.gameTimeUnitsPerHour)));
  image.state = state;
  image.thumbnail = thumbnail;
  if (!writeBackSaves_) return true;
  const std::vector<uint8_t> header = settings_.toHeader();
  return editSaveFile("SaveCurrentGameToSlot", [&](std::span<uint8_t> file) { return formats::writeSaveSlot(file, slot, header, image); });
}

// `SaveGamesDataBase` (0x4092a0). File present: read whole, its first 0xDA8 bytes replaced by the settings, all rewritten;
// file absent: a new file (header and 256 empty slots). Deviation: a present but unreadable or too short file is not
// overwritten (the original would overflow its buffer).
void GameSession::MenuHost::saveSettings() {
  ORIG_ADDR(0x004092a0);  // SaveGamesDataBase
  savedSettings.push_back(session_.settings_.toHeader());
  if (!session_.writeBackSettings_) return;
  if (std::string error; !session_.engineSettingsPath_.empty() && !saveEngineSettings(session_.engineSettingsPath_, session_.engineSettings_, &error)) session_.fail(error);  // the engine's separate file
  const std::filesystem::path path = session_.saveFilePath();
  std::error_code ec;
  const std::vector<uint8_t>& header = savedSettings.back();
  if (!std::filesystem::exists(path, ec)) {
    auto file = formats::makeNewSaveFile(header);
    if (!file.ok()) {
      session_.fail("SaveGamesDataBase: " + file.error());
      return;
    }
    if (auto written = formats::writeSaveFile(path, file.value()); !written.ok()) session_.fail("SaveGamesDataBase: " + written.error());
    return;
  }
  session_.editSaveFile("SaveGamesDataBase", [&header](std::span<uint8_t> file) { return formats::replaceSaveHeader(file, header); });
}

// `LoadSaveGame` (0x409200), the settings header. Without a readable file the `InitializeSaveDefaults` (0x41f4c0) values stay
// (the original then writes a new file).
void GameSession::loadSettings() {
  ORIG_ADDR(0x00409200);  // LoadSaveGame
  const std::filesystem::path path = settingsFile();
  settings_ = GameSettings{};
  if (!path.empty()) {
    std::ifstream in(path, std::ios::binary);
    std::vector<uint8_t> header(GameSettings::kHeaderSize);
    if (in && in.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()))) {
      if (auto parsed = GameSettings::fromHeader(header); parsed.ok()) settings_ = std::move(parsed.value());
    }
  }
  engineSettings_ = EngineSettings{};
  if (auto engine = loadEngineSettings(engineSettingsPath_); engine.ok()) engineSettings_ = engine.value();
  else fail(engine.error());
  applySettings();
  graph_.setDisplayMode(settings_.windowMode);  // `InitializeRenderer(g_dwGameSettings._1_1_)`: read once, before the first decor
}

void GameSession::windowFullscreenChanged(bool fullscreen) {
  engineSettings_.fullscreen = fullscreen;
  i2d_.options().refreshFullscreen();
  if (!writeBackSettings_ || engineSettingsPath_.empty()) return;
  auto stored = loadEngineSettings(engineSettingsPath_);
  if (!stored.ok() || stored.value().fullscreen == fullscreen) return;
  stored.value().fullscreen = fullscreen;  // the other keys as saved: unsaved changes of the page stay unsaved
  if (std::string error; !saveEngineSettings(engineSettingsPath_, stored.value(), &error)) fail(error);
}

// Settings to the systems that read them: fight difficulty and duel camera orbit, shooting difficulty, street activity
// (passer spacing), mouse.
void GameSession::applySettings() {
  duel_.difficulty = settings_.fightDifficulty;
  duel_.cameraOrbitOption = settings_.duelOrbit != 0;
  shooter_.shootDifficulty = settings_.shootDifficulty;
  passers_.trafficSetting = settings_.streetActivity;
  updater_.controller.mouse.turnSensitivityPercent = settings_.turnSensitivity;
  updater_.controller.mouse.pitchSpeed = settings_.pitchSpeed;
  updater_.controller.mouse.invertPitch = settings_.pitchInvert != 0;
}

// `RunScenarMode(0)` (0x408410), called by `Initialize3DEngine` outside demo mode.
void GameSession::start() {
  ORIG_ADDR(0x0041fa00);  // Initialize3DEngine
  loadSettings();
  loadScptDataScene("aventure.SCX");  // `GameStartup` (0x439470)
  loop_->scenario().run(0);
  // `ResetGameTimerState`: `Initialize3DEngine` does it right after `RunScenarMode(0)`; otherwise the timer would expire on the
  // first tick
  world_.timer().reset();
}

void GameSession::playStartupMovies(bool splash) {
  if (moviePlayer_ != nullptr) game::playStartupMovies(*moviePlayer_, skipIntro_, introMoviePlayed_, splash);
}

// `RenderGameFrame` (0x4200f0), the start menu idle wait. Not a "demo mode" (`g_bViewerMode` is the `viewer` config key): the
// main menu page left 1,800 units (one minute at 30 fps) without input clears the screen twice (`g_pClearBackSurfaceFn`,
// `PresentFrame`), closes the menu (`ProcessPoolSlot(0x1d)`), tears the game down (`RunScenarMode(3)`: `SwapActiveScene`),
// replays `FLIS\GAME.mpg` (a key stops it), reloads `aventure.scx` and restarts the scenario (`RunScenarMode(2)`:
// `LoadScenarioStart`, whose script reopens the menu). The `WM_USER` messages to the frame window have no equivalent.
void GameSession::updateStartMenuIdle(float dt) {
  const bool onMainPage = i2d_.slotClassAddress(0x1D) == 0x004cf218;
  if (!startMenuIdle_.update(onMainPage, updater_.globals.polledInput, dt)) return;
  i2d_.processSlotNow(0x1D);
  loop_->scenario().run(3);
  if (moviePlayer_ != nullptr && !skipIntro_) moviePlayer_->play("FLIS/GAME.mpg", MoviePoll::StopOnly, introMoviePlayed_, true);
  startButtonBefore_ = true;  // see `startButtonBefore_`: the Start that stopped the video does not count
  loadScptDataScene("aventure.SCX");
  loop_->scenario().run(2);
}

// `SeedScenarioStart` (0x40e170) and `LoadScenarioStart` (0x40e060), identical except the start: `SeedScenarioStart` seeds the
// random (`srand(GetElapsedTime())`) and rereads `IAM\GLOBAL` (`LoadGlobalGameData`). Both: `ResetObjectSlotIdTable`
// (`SceneSlots::reset`), character ids to -1, `ClearTagContextPool`, `ResetSceneObjectTagContexts`, empty scene slots, fresh
// state buffer copied from `IAM\START`, `InitializeScenario`, active slot scene context, game clock (`SetGameClockTime(0x34)`,
// `SetGameTimeMilliseconds(2000000)`).
void GameSession::seedScenario(bool first) {
  ORIG_ADDR(0x0040e170);  // SeedScenarioStart
  if (first) random_.srand(world_.elapsedTime());
  slots_.reset();  // character ids, context pool, slots, active slot, "previous area"
  zones_.blocks.reset();
  vm_.activeScriptDepth = 0;
  const auto startFile = files_.read("IAM/START");
  if (!startFile.ok()) {
    fail("IAM/START: " + startFile.error());
    return;
  }
  auto start = formats::ScenarioState::fromStartFile(startFile.value());
  if (!start.ok()) {
    fail("IAM/START: " + start.error());
    return;
  }
  world_.scenario() = std::move(start.value());
  updater_.globals.gameClockTime = 0x34;  // `SetGameClockTime(0x34)`
  updater_.globals.gameTimeMs = 2000000;  // `SetGameTimeMilliseconds(2000000)`
  updater_.globals.gameClockAccum = 0.0f;
  initializeScenario();
  vm_.sceneSlotTagContext = slots_.slot(slots_.activeSlot).areaContext;
}

// `InitializeScenario` (0x40db00). Writes `linked[current area] = ctx+0x588` and loads the start area into slot 0
// (`LoadAreaResource`, whose nine `LoadSceneSlotAsync` steps finish here at once: the file wait is always over at startup,
// and the entry context exists before the first frame). The active character (`+0x14C` != -1: save load, never in
// `IAM\START`) is created afterwards.
void GameSession::initializeScenario() {
  ORIG_ADDR(0x0040db00);  // InitializeScenario
  formats::ScenarioState& state = world_.scenario();
  world_.objectLists().recount(0, 0x12);  // `RecountObjectList` of the three lists carried by the scenario state
  world_.objectLists().recount(1, 0x100);
  world_.objectLists().recount(2, 9);
  const int16_t area = state.currentArea();
  state.setAreaScene(area, state.linkedScene());
  if (auto e = slots_.loadArea(static_cast<uint32_t>(area), 0)) {
    fail("InitializeScenario: area " + std::to_string(area) + ": " + e->message);
    return;
  }
  for (int guard = 0; guard < 16; ++guard) {
    const auto done = slots_.loadSlotAsync(0);
    if (!done.ok()) {
      fail("InitializeScenario: " + done.error());
      return;
    }
    if (done.value()) break;
  }
  if (state.activePersoId() != -1) createActivePlayer();
}

// `InitializeScenario` (0x40db00), active character part. The first free character slot receives the record id; the model is
// the record's `<model>.3DO`, loaded into the scene of the active slot's area; the position is the state's (meters x 256 ->
// `x 100 / 256 x 0.39370078 - 1`, heading `x 360 / 4096`); then the record's `<control>.CTL` bank,
// `LoadAndActivateSceneByIndex` (the character becomes the player and gets his driver), the Active states
// (`SetPersoStateAndClearScript` / `SetPersoPreviousState`) and the camera (`InitCameraForPerso`, mode 0). The area music,
// if any, starts first.
void GameSession::createActivePlayer() {
  ORIG_ADDR(0x0040db00);  // InitializeScenario
  const formats::ScenarioState& state = world_.scenario();
  const int16_t id = state.activePersoId();
  if (const SceneSlots::Slot& active = slots_.slot(slots_.activeSlot); active.area && active.area->music != 0) {
    slots_.hooks().playAreaMusic(active.area->music);
    slots_.musicTrack = active.area->music;
  }
  int slot = -1;
  for (int i = 0; i < PersoSystem::kCount; ++i) {
    if (slots_.persoSlotIds[static_cast<size_t>(i)] == -1) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    fail("InitializeScenario: no free character slot");
    return;
  }
  slots_.persoSlotIds[static_cast<size_t>(slot)] = id;
  const formats::ScenePerso* fiche = persos_.findFicheConst(id);
  if (fiche == nullptr) {
    fail("InitializeScenario: character record " + std::to_string(id) + " not found");
    return;
  }
  const uint32_t areaId = slots_.slot(slots_.activeSlot).areaId;
  const int entry = areaId == kNoArea ? -1 : graph_.findEntry(areaId);
  if (!persos_.load(slot, fiche->model + ".3DO", entry)) {
    fail("InitializeScenario: model " + fiche->model + ".3DO not found");
    return;
  }
  const formats::Vec3 position = {static_cast<float>(state.positionRaw(0) * 100) * 0.00390625f * 0.39370078f - 1.0f, static_cast<float>(state.positionRaw(1) * 100) * 0.00390625f * 0.39370078f - 1.0f,
                                  static_cast<float>(state.positionRaw(2) * 100) * 0.00390625f * 0.39370078f - 1.0f};
  persos_.setPosition(slot, position, static_cast<float>(state.angleRaw()) * 0.087890625f);
  persos_.attach(slot);
  auto ctlFile = files_.read("ANIMS/" + fiche->controlBank[0] + ".CTL");
  if (!ctlFile.ok()) {
    fail("InitializeScenario: ANIMS/" + fiche->controlBank[0] + ".CTL: " + ctlFile.error());
    return;
  }
  auto ctl = formats::parseCtl(ctlFile.value());
  if (!ctl.ok()) {
    fail("InitializeScenario: ANIMS/" + fiche->controlBank[0] + ".CTL: " + ctl.error());
    return;
  }
  persos_.activate(slot);
  if (!updater_.startControl(slot, std::make_shared<formats::CtlFile>(std::move(ctl.value())))) fail("InitializeScenario: move graph of " + fiche->controlBank[0] + " has no start move");
  // `g_pPlayerController` stays null: only `InitializePlayerController` (shooting scenes) sets it, so `IsPlayerJumpActive` is
  // always 1 (landing reaction for every fall).
  persos_.at(slot).state = PersoState::Active;      // `SetPersoStateAndClearScript(slot, 1)`
  persos_.at(slot).prevState = PersoState::Active;  // `SetPersoPreviousState(slot, 1)`
  tagCharacters_.initCameraForPerso(slot);  // `InitCameraForPerso` (0x41ddb0): mode 0 around the character, no transition
}

// `LoadScenarioFromSave` (0x408fc0): `SwapActiveScene`, slot read (name, clock, state), then `InitializeScenario`. The slot
// comes from `RunScenarMode` (`g_nPendingScenarioId`).
void GameSession::loadScenarioFromSave(int slot) {
  ORIG_ADDR(0x00408fc0);  // LoadScenarioFromSave
  swapActiveScene();
  std::filesystem::path path = savePath_;
  if (path.empty()) {
    auto resolved = files_.resolve("IAM/GAMES");
    if (!resolved.ok()) {
      fail("IAM/GAMES: " + resolved.error());
      return;
    }
    path = resolved.value();
  }
  std::ifstream in(path, std::ios::binary);
  std::vector<uint8_t> bytes(formats::kSaveSlotUsedSize);
  if (slot < 0 || slot >= formats::kSaveSlotCount || !in.seekg(static_cast<std::streamoff>(formats::saveSlotOffset(slot))) || !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
    fail("IAM/GAMES: slot " + std::to_string(slot) + " unreadable");
    return;
  }
  auto parsed = formats::parseSaveSlot(bytes);
  if (!parsed.ok()) {
    fail(parsed.error());
    return;
  }
  auto state = formats::ScenarioState::fromBuffer(parsed.value().state);
  if (!state.ok()) {
    fail("Save slot " + std::to_string(slot) + ": " + state.error());
    return;
  }
  saveName_ = parsed.value().name;
  saveHeaderDefaults_ = parsed.value().rawName;  // the eight words, bytes after the null included
  updater_.globals.gameClockTime = parsed.value().clockTime;  // `SetGameClockTime`
  updater_.globals.gameTimeMs = parsed.value().subHour;       // `SetGameTimeMilliseconds` (also resets the accumulator)
  updater_.globals.gameClockAccum = 0.0f;
  world_.scenario() = std::move(state.value());
  initializeScenario();
  vm_.sceneSlotTagContext = slots_.slot(slots_.activeSlot).areaContext;
}

// `SwitchSceneArea` (0x40e630). Destination `index` is the `index`-th `IAM\GLOBAL` destination whose address bit is set; when
// its area is not the active slot's it is loaded (`loadDestinationArea`); its shortkey is looked up in the area records of
// both slots. Returns `kShortKeyRef + address id` (the word the camera descriptor keeps instead of the record pointer) and
// the shortkey position, or -1.
int GameSession::switchSceneArea(int index, Vec3* position) {
  ORIG_ADDR(0x0040e630);  // SwitchSceneArea
  const std::vector<formats::GlobalDestination>& destinations = global_->destinations;
  int remaining = index;
  const formats::GlobalDestination* destination = nullptr;
  for (const formats::GlobalDestination& d : destinations) {
    const auto enabled = world_.scenario().isAddressEnabled(d.address);
    if (!enabled.ok() || !enabled.value()) continue;
    if (remaining == 0) {
      destination = &d;
      break;
    }
    --remaining;
  }
  if (destination == nullptr) return -1;
  if (slots_.slot(slots_.activeSlot).areaId != static_cast<uint32_t>(destination->area)) loadDestinationArea(static_cast<uint32_t>(destination->area));
  const formats::SceneShortKey* key = slots_.findShortKey(destination->address);
  if (key == nullptr) return -1;
  if (position) *position = {static_cast<float>(key->position[0]), static_cast<float>(key->position[1]), static_cast<float>(key->position[2])};
  return PasserSystem::kShortKeyRef + key->addressId;
}

// `SwitchSceneArea` (0x40e630), area-change branch (with `LoadAndActivateSceneByIndex`, `DetachPersoFromAreaScene`,
// `AttachPersoToAreaScene`, `LoadAreaResource`, `ReleaseSceneSlotResources`, `LoadSceneSlotAsync`,
// `SetPersoStateAndClearScript`). In order: the player is deactivated (`LoadAndActivateSceneByIndex(-1)`) and detached from
// the area scene; both slots are freed (inactive first: tag contexts, characters, objects, scene graph); the context pool and
// scenario block slots are cleared; the area is loaded into slot 0 (`LoadAreaResource` returns after a single
// `LoadSceneSlotAsync` round, which goes as far as file loads allow: here all at once); the player is reactivated (new driver
// slot: his `.CTL` graph restarts), without a scene entry, linked to the chain head, his root node pointing at the slider
// camera object's matrix; he enters state 7 (CameraFollow, previous state 7, script freed); the active slot is set to 1, then
// `SwitchSceneSlot(his entry's area id)` switches to slot 0.
// Not ported: word `+0x54` of the camera object's render instance, reset to 0 before teardown (the instance-scene link is
// not modeled). Deviation: the player model, which `entryFreed` loses with the last freed pool, is recreated in the chain head
// (`PersoSystem::reinstallModel`); the original keeps it in its own scene.
void GameSession::loadDestinationArea(uint32_t areaId) {
  ORIG_ADDR(0x0040e630);  // SwitchSceneArea
  const int player = persos_.activeSceneIndex;
  persos_.activate(-1);
  if (player >= 0) persos_.detachFromScene(player);
  slots_.release(1 - slots_.activeSlot);
  slots_.release(slots_.activeSlot);
  vm_.clearPool();             // `ClearTagContextPool`
  zones_.blocks.reset();       // `ResetSceneObjectTagContexts`
  vm_.activeScriptDepth = 0;
  slots_.activeSlot = 0;
  if (auto e = slots_.loadArea(areaId, 0)) {
    fail("SwitchSceneArea: area " + std::to_string(areaId) + ": " + e->message);
    return;
  }
  const auto loaded = slots_.loadSlotAsync(0);  // the single `LoadSceneSlotAsync` round of `LoadAreaResource`
  if (!loaded.ok()) {
    fail("SwitchSceneArea: " + loaded.error());
    return;
  }
  int entryArea = static_cast<int>(areaId);
  if (player >= 0) {
    Perso& p = persos_.at(player);
    persos_.reinstallModel(player);
    persos_.activate(player);
    if (p.ctl && !updater_.startControl(player, p.ctl)) fail("SwitchSceneArea: the player's move graph has no start move");
    p.entry = -1;  // `Perso+0x19C = 0`
    persos_.attach(player);
    if (const PasserSystem::Slot* camera = passers_.cameraSlot()) trafficHost_->setPlayerNodeMatrix(camera->matrix);  // `SetObjectWorldMatrix(node, GetObjectMatrix(GetCameraObject()))`
    p.state = PersoState::CameraFollow;  // `SetPersoStateAndClearScript(player, 7)`
    persos_.resetScript(player);
    p.prevState = PersoState::CameraFollow;  // `SetPersoPreviousState(player, 7)`
    if (p.entry >= 0) entryArea = static_cast<int>(graph_.entry(p.entry).areaId);
  }
  slots_.activeSlot = 1;
  slots_.switchActiveSlot(entryArea);  // `ExecuteScenarCommand(SwitchSceneSlot, player entry->nId)`
}

// `PlayMusicTrack` (0x41e110), `StopMusicStream` (0x42c1b0, the queue reset), `LoadMusicStreamFile` (0x42bfd0, async branch).
// An async read's stream starts in the callback (`LaunchMusicStreamFromPath`: `ResetAsyncFileSystem` then
// `StartMusicStream`); a successful queueing resets the mode to 0.
// Deviation: volumes are updated at call time, as in the original, but the stream reads the file only in the callback.
void GameSession::playMusic(int16_t track, int32_t mode) {
  if (asyncFiles_.fileType() == AsyncFiles::kTypeAdp) asyncFiles_.reset();  // a music still being read (`g_pMusicFileBuffer` not null)
  if (asyncFiles_.mode() == 0) {
    audio_.playMusicTrack(track, mode);
    return;
  }
  if (!audio_.beginMusicTrack(track, mode)) return;
  char name[32];
  std::snprintf(name, sizeof name, "TRACKS\\%d.ADP", track);
  if (asyncFiles_.queueFile(name, [this, track, mode] {
        asyncFiles_.reset();
        audio_.startMusicStream(track, mode);
      }))
    asyncFiles_.setChunkSize(0);
}

// `ResetEngineAndReloadAdventureScene` (0x4193e0; only caller `SwapActiveScene` 0x40e279). Adventure key bindings (family 0),
// then by player state: end the duel (DuelAI, `Duel::abortForSceneReload`), `StopCameraFollow` (CameraFollow) or
// `DispatchObjectTick` (ScriptPause, DeathHandled). Then: `StopCameraFollow`, end shooting if the combat array exists
// (`EndFightScene(1)`), `DispatchObjectTick` if a UI screen is open, voice stopped, `InitializeCameraSystem`, no camera object
// (`SetCameraObject(0)`), `FreePersoControl` (crowd), `ResetScreenFadeStates`, timer stopped (`g_dwTimerStateFlags = 1`); the
// I2D slot, the action request, the text panel and the bottom message drop, and the async read queue is cleared
// (`ResetAsyncFileSystem`). `StopMusicStream` has no effect here (already done by the caller's `PlayMusicTrack(0, 1)`).
// `SelectRenderBackend(0)`: normal rendering returns.
void GameSession::resetEngineAndReloadAdventureScene() {
  ORIG_ADDR(0x004193e0);  // ResetEngineAndReloadAdventureScene
  menuHost_.applyInputBindings(0);
  if (const Perso* player = persos_.player()) {
    switch (player->state) {
      case PersoState::DuelAI:
        duel_.abortForSceneReload();
        break;
      case PersoState::CameraFollow:
        sliderDrive_->stop();  // `StopCameraFollow`
        break;
      case PersoState::ScriptPause:
      case PersoState::DeathHandled:
        dispatchObjectTick();
        break;
      default:
        break;
    }
  }
  sliderDrive_->stop();                                          // `StopCameraFollow`
  if (shooter_.combatArrayAllocated()) duel_.endFightScene(1);  // `g_pCombatSystemContext` not null
  if (i2d_.modelled()) dispatchObjectTick();                     // `CountActiveObjects() != 0`
  updater_.globals.speechStopped = true;                         // `StopSecondaryAudioStream`
  speech_.stop();
  audio_.stopVoice();
  // `InitializeCameraSystem` (0x413970): the four camera objects, the transition and the global descriptor start over
  camera_->initialize();
  updater_.globals.cameraDescriptor.reset();
  passers_.setCameraObject(-1);  // `SetCameraObject(0)` @ 0x00438250
  passers_.freePersoControl();
  fade_.reset();  // `ResetScreenFadeStates` (0x451da0)
  world_.timer().reset();
  updater_.globals.i2dBitmapSlot = -1;
  updater_.globals.persoActionRequest = 0;
  dialogue_.hideTextMenu();
  message_.clear();
  asyncFiles_.reset();
  renderBackend_ = 0;  // `SelectRenderBackend(0)`
}

// `SwapActiveScene` (0x40e260, with `FindObjectInScene` 0x40d6a0, `LookupSceneRecordById` 0x40a3c0, `DetachMeshRecordFromPerso`
// 0x41a140, `UnloadPersoScene` 0x41ad60, `UnloadSceneObjects` 0x40a200, `UnloadScenePersos` 0x40bec0, `LoadSceneResource`
// 0x40c120). Music stopped, `ResetEngineAndReloadAdventureScene`. The active character's spawn in the active slot's scene
// loses its slot if it designates the player: otherwise `UnloadScenePersos`, called later once there is no player
// (`LoadAndActivateSceneByIndex(-1)`), would unload that slot a second time; the record is reread from disk on the next load,
// so the write does not survive teardown. The held object (its placement looked up by record slot in the active area, then
// its linked scene) is dropped: mode 0 (back to its placement) if bit 1 of its 2-bit field is set, since `UnloadSceneObjects`
// then frees those placements; otherwise mode 1 (the record is freed). Without a placement, `UnloadPersoScene` returns the
// object to its scene (mode 0, inline). Then the player is unloaded and frees his slot, and both scene slots are torn down
// (inactive first).
void GameSession::swapActiveScene() {
  ORIG_ADDR(0x0040e260);  // SwapActiveScene
  playMusic(0, 1);  // `PlayMusicTrack(0, 1)`: the music stops (a track < 2 starts nothing)
  slots_.musicTrack = -1;
  resetEngineAndReloadAdventureScene();
  const int player = persos_.activeSceneIndex;
  formats::SceneSpawn* spawn = slots_.findSpawn(slots_.activeSlot, world_.scenario().activePersoId());  // `FindObjectInScene(g_nActiveSceneSlot, g_pActiveScenario+0x110)`
  if (spawn != nullptr && spawn->slot == player) spawn->slot = -1;
  if (player >= 0 && player < PersoSystem::kCount) {
    objects_.dropForSceneSwap(persos_.at(player), slots_.slot(slots_.activeSlot).areaId);
    persos_.unload(player);
    slots_.persoSlotIds[static_cast<size_t>(player)] = -1;
  }
  persos_.activate(-1);
  updater_.controller.controlled = nullptr;
  slots_.release(1 - slots_.activeSlot);
  slots_.release(slots_.activeSlot);
}

std::vector<std::string> GameSession::errors() const {
  std::vector<std::string> all = errors_;
  for (const std::string& e : effectErrors_) all.push_back(e);
  for (const std::string& e : loop_->errors()) all.push_back(e);
  for (const std::string& e : graph_.errors()) all.push_back(e);
  for (const std::string& e : persos_.errors()) all.push_back(e);
  for (const std::string& e : physics_->errors()) all.push_back(e);
  for (const std::string& e : objects_.errors()) all.push_back(e);
  return all;
}


// A screen's UI image (`I2D\bitmaps\<image>`, `LoadI2DBitmap` 0x429bb0 -> `LoadImageFile`): decoded once, the color key
// (black) turned into alpha. Id = screen id + 1.
std::shared_ptr<const formats::Bitmap> GameSession::screenImage(int imageId) {
  const auto found = screenImages_.find(imageId);
  if (found != screenImages_.end()) return found->second;
  std::shared_ptr<const formats::Bitmap> out;
  if (imageId >= ui::kMapImageBase && imageId < ui::kMapImageBase + ui::kMapZoneCount) {  // a city map: `Images\<city>.bmp`, no color key
    std::string name = ui::kMapZones[imageId - ui::kMapImageBase].name;
    for (char& c : name) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    if (auto bytes = files_.read("Images/" + name + ".bmp"); bytes.ok()) {
      if (auto bmp = formats::parseBmp(bytes.value()); bmp.ok()) out = std::make_shared<formats::Bitmap>(std::move(bmp.value()));
    }
    screenImages_[imageId] = out;
    return out;
  }
  // `LoadImageFile("IMAGES\\<name>.BMP")` of `DisplayTagMessage`; copied with source color key
  if (imageId >= kCutsceneImageBase && imageId - kCutsceneImageBase == cutscene_.object) {
    if (auto bytes = files_.read("IMAGES/" + cutscene_.name + ".BMP"); bytes.ok()) {
      if (auto bmp = formats::parseBmp(bytes.value()); bmp.ok()) {
        auto keyed = std::make_shared<formats::Bitmap>(std::move(bmp.value()));
        for (uint32_t& px : keyed->pixels) px = formats::colorKeyed(px);
        out = keyed;
      }
    }
    if (!out) fail("UpdateCutsceneSequence: image IMAGES\\" + cutscene_.name + ".BMP unreadable");
    screenImages_[imageId] = out;
    return out;
  }
  if (imageId >= ui::kObjectImageBase) {  // an object image: `Images\\<name>.BMP`, no color key
    const size_t id = static_cast<size_t>(imageId - ui::kObjectImageBase);
    objectHeader(static_cast<int>(id));
    if (id < objectNames_.size()) {
      if (auto bytes = files_.read("Images/" + objectNames_[id] + ".BMP"); bytes.ok()) {
        if (auto bmp = formats::parseBmp(bytes.value()); bmp.ok()) out = std::make_shared<formats::Bitmap>(std::move(bmp.value()));
      }
    }
    screenImages_[imageId] = out;
    return out;
  }
  if (imageId >= ui::kThumbnailImageBase && imageId < ui::kThumbnailImageBase + StartMenu::kSlotCount) {
    out = loadSlotThumbnail(imageId - ui::kThumbnailImageBase);
    screenImages_[imageId] = out;
    return out;
  }
  const ui::ScreenAsset* asset = imageId >= hud_draw::kImageGauge1 ? nullptr : ui::screenAsset(imageId - 1);
  // `LoadImageFile("IMAGES\\TURNCD.BMP")` of `Initialize3DEngine`; color key (`QueueSurfaceBlitCommand(..., 1, 0xF)`)
  if (imageId == kTurnCdImage) {
    if (auto bytes = files_.read("IMAGES/turncd.bmp"); bytes.ok()) {
      if (auto bmp = formats::parseBmp(bytes.value()); bmp.ok()) {
        auto keyed = std::make_shared<formats::Bitmap>(std::move(bmp.value()));
        for (uint32_t& px : keyed->pixels) px = formats::colorKeyed(px);
        out = keyed;
      }
    }
    screenImages_[imageId] = out;
    return out;
  }
  // `LoadImageFile("Images\\snow.bmp")` / `sand.bmp` on the first weather pass; color key (`KEYSRC`)
  if (imageId == kSnowImage || imageId == kSandImage) {
    if (auto bytes = files_.read(imageId == kSnowImage ? "Images/snow.bmp" : "Images/sand.bmp"); bytes.ok()) {
      if (auto bmp = formats::parseBmp(bytes.value()); bmp.ok()) {
        auto keyed = std::make_shared<formats::Bitmap>(std::move(bmp.value()));
        for (uint32_t& px : keyed->pixels) px = formats::colorKeyed(px);
        out = keyed;
      }
    }
    screenImages_[imageId] = out;
    return out;
  }
  const char* hudImage = imageId == hud_draw::kImageGauge1 ? "jauge1.bmp" : imageId == hud_draw::kImageGauge2 ? "jauge2.bmp" : imageId == hud_draw::kImageGaugeG ? "jaugeg.bmp" : nullptr;
  if (hudImage != nullptr || (asset != nullptr && asset->bitmap != nullptr)) {
    const std::string path = hudImage != nullptr ? std::string("Images/") + hudImage : std::string("I2D/bitmaps/") + asset->bitmap;
    if (auto bytes = files_.read(path); bytes.ok()) {
      if (auto bmp = formats::parseBmp(bytes.value()); bmp.ok()) {
        auto keyed = std::make_shared<formats::Bitmap>(std::move(bmp.value()));
        for (uint32_t& px : keyed->pixels) px = formats::colorKeyed(px);
        out = keyed;
      }
    }
  }
  screenImages_[imageId] = out;
  return out;
}

// 128 x 96 thumbnail of an `IAM\GAMES` slot (`LoadSaveSlotPreview` 0x408d70 -> `RenderSaveSlotPreview` 0x4330a0): 0x3000 5-5-5
// pixels at slot +0x2028, expanded to 8 bits per channel. Null without a file (or for a slot not written).
std::shared_ptr<const formats::Bitmap> GameSession::loadSlotThumbnail(int slot) {
  std::filesystem::path path = savePath_;
  if (path.empty()) {
    auto resolved = files_.resolve("IAM/GAMES");
    if (!resolved.ok()) return nullptr;
    path = resolved.value();
  }
  std::ifstream in(path, std::ios::binary);
  std::vector<uint8_t> raw(0x6000);
  if (!in || !in.seekg(static_cast<std::streamoff>(formats::saveSlotOffset(slot) + 0x2028)) || !in.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()))) return nullptr;
  auto bmp = std::make_shared<formats::Bitmap>();
  bmp->width = 128;
  bmp->height = 96;
  bmp->pixels.resize(0x3000);
  for (size_t i = 0; i < 0x3000; ++i) {
    const uint32_t v = raw[i * 2] | uint32_t{raw[i * 2 + 1]} << 8;
    const uint32_t r = (v >> 10) & 31, g = (v >> 5) & 31, b = v & 31;
    bmp->pixels[i] = 0xFF000000u | ((b << 3 | b >> 2) << 16) | ((g << 3 | g >> 2) << 8) | (r << 3 | r >> 2);
  }
  return bmp;
}

// Screen fade opcodes (`BeginTagScreenColorFade` 0x405180, `BeginTagScreenFlash` 0x405240, `EnableTagScreenFade` 0x405a90,
// `DisableTagScreenFade` 0x405ab0), forwarded only in the execution pass. 0x76: color fade (color, duration, delay), 0x77:
// flash; both turn red (0xFF0000) when the context is that of the last type 0 zone (`BYTE_004c012c` = `lastZoneSlot`: the
// "damage" context of `AddZoneToScene`). 0x84 closes the bars, 0x85 reopens them.
void GameSession::tagFade(uint16_t opcode, std::span<const int32_t> args, const vm::TagContext& ctx) {
  ORIG_ADDR(0x00405180);  // BeginTagScreenColorFade
  switch (opcode) {
    case 0x76:
    case 0x77: {
      if (args.size() < 3) return;
      uint32_t color = static_cast<uint32_t>(args[0]);
      if (vm_.lastZoneSlot == ctx.poolSlot) color = 0xFF0000;
      if (opcode == 0x76)
        fade_.beginColorFade(color, args[1], args[2]);
      else
        fade_.startFlash(color, args[1], args[2]);
      break;
    }
    case 0x84:
      fade_.setMode(1);
      break;
    case 0x85:
      fade_.setMode(0);
      break;
    default:
      break;
  }
}

// `Flush2DRenderList` (0x428b00). With `param_1` set (the `RenderGameFrame` call) and a player neither in `ScriptPause` nor
// `DeathHandled`, `RenderScreenFadeOverlays` queues the fades before anything else: they advance here, once per game frame,
// by the frame `dt` (null while paused). The quads are kept for `buildUiFrame`, which re-adds them on every draw.
void GameSession::advanceFades() {
  ORIG_ADDR(0x00428b00);  // Flush2DRenderList
  fadeOverlays_.clear();
  const Perso* player = persos_.player();
  if (player == nullptr || player->state == PersoState::ScriptPause || player->state == PersoState::DeathHandled) return;
  const auto [width, height] = logicalScreen();
  fadeOverlays_ = fade_.render(lastDelta_, width, height);
}

// `SetUiViewport` (0x476290). Drawing each open page (same cases as `drawInstance`) sets `g_bGameActive` to 1 when it has flag
// 0x40000800; nothing resets it before the next pause. So in an open shop, with the player paused, `UpdateObjectProximitySounds`
// keeps spawning object effects with the game camera.
void GameSession::applyPageViewports() {
  ORIG_ADDR(0x00476290);  // SetUiViewport
  i2d_.forEachInstance([&](const ui::Instance& instance) {
    if (instance.state != 2 || instance.cls < 0 || instance.hidden) return;
    const ui::ScreenAsset* asset = ui::screenAsset(instance.screen);
    const bool both = instance.bothPages || (asset != nullptr && (asset->flags74 & 0x08000000u) != 0);
    if (both && instance.cls == instance.prevCls) return;
    if (i2d_.ui().getRenderFlagBits(i2d_.ui().cls(instance.cls), 0x40000800u) != 0) updater_.globals.gameActive = true;
  });
}

// `QueueSceneChainLayers` (0x479c20), called by `RenderGameFrame` when `g_bGameActive` is set: before the UI screens
// (`UpdatePrimarySceneObjectSlots`, which may set `g_bGameActive` to 1 for the next frame), so with the previous frame's value.
// The neighbour zone (the next scene in the chain) is queued at priority 0 if it exists, the current zone at priority 1.
void GameSession::queueWorldLayers() {
  worldLayers_ = 0;
  if (!updater_.globals.gameActive || graph_.chain().empty()) return;
  worldLayers_ = graph_.chain().size() > 1 ? 2 : 1;
}

// `RenderGameFrame` (0x4200f0), the loading logo (0x4202e8-0x42035c; the record holds integers, the decompiler sees floats).
// While `g_dwShowTurnCdOverlay` (`AreaTransition::turnCdOverlay`: set by opcode 0x2F when the neighbour area load is accepted,
// cleared on the frame it ends) is 1, `g_pTurnCdSurface` is copied with source color key at priority 15: source (0, 0, width,
// height) from `GetSurfaceDesc`, destination (W - 8 - width, H - 8 - height, W - 8, H - 8) of `g_dwScreenResolution`.
// Deviation (widescreen): glued to the right screen edge like the right HUD; the "Loading Logo" option
// (`EngineSettings::loadingLogo`) can hide it.
void GameSession::queueTurnCdLogo() {
  ORIG_ADDR(0x004200f0);  // RenderGameFrame
  const auto image = screenImage(kTurnCdImage);
  if (!image) return;
  const auto [sw, sh] = logicalScreen();
  render::Ui2dBlit blit;
  blit.src = {0, 0, image->width, image->height};
  blit.dst = {sw - 8 - image->width, sh - 8 - image->height, sw - 8, sh - 8};
  blit.image = kTurnCdImage;
  blit.flags = 1;
  uiList_.setAnchor(render::Ui2dAnchor::Right);
  uiList_.queueBlit(blit, 15);
  uiList_.setAnchor(render::Ui2dAnchor::Frame);
}

// `Flush2DRenderList`, the preparation part: the frame list. First copies of the text the frame drew (message, timer: text
// priority), then the open I2D screens, then screen fades (`advanceFades`) and noise commands (`generateNoise`). Not yet: the
// world 3D scenes as commands (the display host draws them first); timers 1 and 2 are those of `I2dScreens`.
void GameSession::buildUiFrame() {
  uiList_.clear();
  // Queued by `RenderGameFrame` right after `RunScenarMode(1)`, before the world scenes: the first node of the list
  if (transitions_.turnCdOverlay && engineSettings_.loadingLogo) queueTurnCdLogo();
  if (worldLayers_ > 1) uiList_.queueWorldLayer(0);  // `QueueSceneChainLayers`: neighbour zone, then current zone, before everything else
  if (worldLayers_ > 0) uiList_.queueWorldLayer(1);
  {
    const auto [width, height] = screenResolution();  // weather follows the world scene: the whole screen
    queueWeather(uiList_, width, height);
  }
  uiList_.worldShift = worldShift_;  // the combat log noise: after the world, before the rest of the list
  uiUnported_.clear();
  cloudBitmap_.reset();
  for (const TextCall& c : textCalls_) {
    if (!c.blit) continue;
    render::Ui2dTextBlit blit;
    blit.src = blit.dst = {c.blit->left, c.blit->top, c.blit->right, c.blit->bottom};
    blit.flags = 1;
    uiList_.setAnchor(c.anchor);
    uiList_.queueTextBlit(blit, static_cast<int>(c.priority));
  }
  for (const render::Ui2dList::Command* c : hudList_.insertionOrder()) {  // the HUD, queued during the frame
    uiList_.setAnchor(c->anchor);
    if (const auto* q = std::get_if<render::Ui2dQuad>(&c->payload)) uiList_.queueQuad(*q, c->priority);
    else if (const auto* b = std::get_if<render::Ui2dBlit>(&c->payload)) uiList_.queueBlit(*b, c->priority);
    else if (const auto* t = std::get_if<render::Ui2dTriangle>(&c->payload)) uiList_.queueTriangle(*t, c->priority);
  }
  uiList_.setAnchor(render::Ui2dAnchor::Frame);
  textHost(nullptr);  // loads the fonts
  const ui::ObjectTextSource objectSource = objectTextSource();
  i2d_.forEachInstance([&](const ui::Instance& instance) {
    // `UpdatePrimarySceneObjectSlots` (0x475a00): each non-null state slot whose `GetInstanceRenderFlags(..., 0x40000001)` is
    // null (+0x74 bit 0: not hidden) calls its render function, in slot order.
    if (instance.state != 2 || instance.cls < 0 || instance.hidden) return;
    if (instance.screen == 0x21 || instance.screen == 0x22) {  // `RenderUiElementWithStateCheck`: the shooting screen and its hooks
      drawShootScreen(instance.screen);
      return;
    }
    const ui::ScreenAsset* asset = ui::screenAsset(instance.screen);
    ui::UiDrawEnv env;
    env.frameDelta = frameDelta_;
    env.list = &uiList_;
    env.text.fonts = fonts_ ? &*fonts_ : nullptr;
    if (env.text.fonts == nullptr) return;
    env.text.screen = textHost(nullptr).screen;
    env.text.surface = &uiText_;
    env.text.timer1 = i2d_.timers().blink();  // `GetTimerSlot(1)` +0x18: the `UpdateObjectTimers` blink timer
    // `g_nUiElementMaxWidth` (0x6a5090): text scrolling, set by up / down (`AdjustUiElementWidthOnInput`) and bounded by drawing
    // (`BuildUiElementRenderParams`); one global in the original, shared here between `ui::System` and each instance's draw env.
    env.text.maxWidth = i2d_.ui().elementMaxWidth;
    env.timer2 = static_cast<uint8_t>(i2d_.timers().value(2));
    env.timer3 = static_cast<uint8_t>(i2d_.timers().value(3));  // `GetTimerSlot(3)` +0x18: spark alpha
    env.timer4 = static_cast<int32_t>(i2d_.timers().value(4));  // `GetTimerSlot(4)` +0x18: rotating object angle
    env.instanceActive = instance.active;
    env.emitter = &uiEmitter_;
    env.particleRand = [this] { return uiRandom_.next(); };  // `GetTimerSlot(2)` +0x18 (low byte): frame pulse
    if (asset != nullptr && asset->bitmap != nullptr) env.image = instance.screen + 1;
    if (asset != nullptr && asset->category != nullptr) env.text.textObject = textObject(asset->category);
    // Element text providers (by original function address): the save list (`FormatSaveSlotListText`) and the footer byte
    // (`CopyStartMenuFooterChar`: `DAT_0065799c`, never written).
    const bool overwritePage = instance.cls == i2d_.ui().classAt(0x004cf3b8);
    env.text.providers[0x0047bc30] = [&, overwritePage](const ui::UiElementView&) {
      const ui::TextObject* object = env.text.textObject;
      return formatSaveSlotListText(i2d_.startMenu().slotListView(instance.screen, overwritePage, updater_.globals.gameTimeUnitsPerHour, [object](int line) { return ui::textLineByIndex(object, line, -1); }));
    };
    env.text.providers[0x0047be50] = [](const ui::UiElementView&) { return std::string(); };
    env.text.providers[0x0049e090] = [this](const ui::UiElementView&) {  // `FormatSneakClockText`
      return ui::formatSneakClockText(gameClockTime(), gameTimeMilliseconds(), updater_.globals.gameTimeUnitsPerHour);
    };
    env.text.providers[0x004aef10] = [this, &env](const ui::UiElementView& view) {  // `FormatCharacterStatText`
      return ui::formatCharacterStatText(ui::copyUiElementDisplayText(env.text.textObject, view), menuHost_.characterStat(4));
    };
    env.text.providers[0x004af5d0] = [this, &env, &instance](const ui::UiElementView&) {  // `GetMenuEntryHelpText`
      const int widget = i2d_.ui().widgetAt(0x004e3fe0);
      int listIndex = 0;
      if (widget >= 0) {
        const ui::Widget& w = i2d_.ui().widget(widget);
        if (w.index >= 0 && w.index < static_cast<int>(w.elements.size())) listIndex = i2d_.ui().element(w.elements[static_cast<size_t>(w.index)]).listIndex;  // `GetSelectedListEntry`: `+0x3c`
      }
      const int line = ui::menuEntryHelpLine(instance.mode, i2d_.ui().cls(instance.cls).address == 0x004e4108, i2d_.freezeTimerArmed(), i2d_.closeTimerArmed(), listIndex);
      return line < 0 ? std::string() : ui::textLineByIndex(env.text.textObject, line, -1);
    };
    // `CopyMenuDisplayText` (0x4af5a0): text of the highlighted entry of list 0x004e3fe0 (`g_wMenuSelectionIndex`)
    env.text.providers[0x004af5a0] = [this, &env](const ui::UiElementView&) {
      const int widget = i2d_.ui().widgetAt(0x004e3fe0);
      const int selection = i2d_.selection();
      if (widget < 0) return std::string();
      const auto& elements = i2d_.ui().widget(widget).elements;
      if (selection < 0 || selection >= static_cast<int>(elements.size())) return std::string();
      return ui::copyUiElementDisplayText(env.text.textObject, ui::elementView(i2d_.ui(), elements[static_cast<size_t>(selection)]));
    };
    // `CopyLiftSelectedFloorText` (0x4b01c0): text of the highlighted floor (element `PTR_PTR_004e5064[DAT_004e505a]` of list
    // 0x004e5058)
    env.text.providers[0x004b01c0] = [this, &env](const ui::UiElementView&) {
      const int widget = i2d_.ui().widgetAt(0x004e5058);
      if (widget < 0) return std::string();
      const ui::Widget& list = i2d_.ui().widget(widget);
      if (list.index < 0 || list.index >= static_cast<int>(list.elements.size())) return std::string();
      return ui::copyUiElementDisplayText(env.text.textObject, ui::elementView(i2d_.ui(), list.elements[static_cast<size_t>(list.index)]));
    };
    // Object names: list lines of the Sneak, shops and Multiplan, and the titles of these screens.
    ui::ObjectTextScreen objectScreen;
    objectScreen.ui = &i2d_.ui();
    objectScreen.cls = instance.cls;
    objectScreen.mode = instance.mode;
    objectScreen.text = env.text.textObject;
    objectScreen.messageArmed = i2d_.messageArmed();
    objectScreen.message = i2d_.message();
    objectScreen.source = &objectSource;
    objectScreen.characterStat = [this](int stat) { return menuHost_.characterStat(stat); };
    env.text.providers[0x0042aa00] = [&objectSource](const ui::UiElementView& view) {  // `CopyObjectDisplayName`
      std::string name;
      ui::copyObjectDisplayName(objectSource, view.listIndex, view.f30, name);
      return name;
    };
    env.text.providers[0x0049dc20] = [&objectScreen](const ui::UiElementView&) { return ui::formatUiElementDisplayText(objectScreen); };
    env.text.providers[0x004aee30] = [&objectScreen](const ui::UiElementView&) { return ui::formatShopTitleText(objectScreen); };
    env.text.providers[0x004aef60] = [&objectScreen](const ui::UiElementView& view) { return ui::formatSelectedObjectValue(objectScreen, view); };
    env.text.providers[0x004aefd0] = [&objectScreen](const ui::UiElementView&) { return ui::displaySelectedObjectName(objectScreen); };
    env.text.providers[0x004b0b60] = [&objectScreen](const ui::UiElementView&) { return ui::formatMultiplanTitleText(objectScreen); };
    env.text.providers[0x004b0c30] = [&objectScreen](const ui::UiElementView&) { return ui::copySelectedObjectName(objectScreen); };
    // Save screen advice: advice count of list 0x004e2af0 (`DAT_004e2b08`), the active character's rings, the cost read on list entry.
    const int adviceWidget = i2d_.ui().widgetAt(0x004e2af0);
    const int adviceCount = adviceWidget < 0 ? 0 : i2d_.ui().widget(adviceWidget).total;
    env.text.providers[0x004ae290] = [this, &env, adviceCount](const ui::UiElementView& view) {
      return ui::formatAdviceRingsText(env.text.textObject, view, adviceCount, menuHost_.characterStat(5));
    };
    env.text.providers[0x004ae340] = [this, &env, adviceCount](const ui::UiElementView& view) {
      return ui::formatAdviceCostText(env.text.textObject, view, adviceCount, i2d_.startMenu().adviceCost());
    };
    // Pre-draw hooks (`element + 0x14`) of the start menu and the save screen.
    ui::UiHookState hooks;
    {
      const StartMenu& menu = i2d_.startMenu();
      hooks.ui = &i2d_.ui();
      hooks.screen = instance.screen;
      hooks.selected = menu.selected();
      hooks.window = menu.window();
      hooks.uniqueNames = menu.nameCount();
      hooks.maxIndex = menu.maxIndex();
      hooks.cursor = menu.cursor();
      hooks.typedName = menu.newName();
      const int current = i2d_.ui().cls(instance.cls).current;
      hooks.buttonsFocused = current >= 0 && static_cast<size_t>(current) < i2d_.ui().cls(instance.cls).widgets.size() && i2d_.ui().cls(instance.cls).widgets[static_cast<size_t>(current)] == i2d_.ui().widgetAt(0x004cea98);
      hooks.textLine = [object = env.text.textObject](int line) { return ui::textLineByIndex(object, line, -1); };
      hooks.entryText = [&](int index) {
        SlotListView view = menu.slotListView(instance.screen, false, updater_.globals.gameTimeUnitsPerHour, hooks.textLine);
        view.selected = index;
        return formatUiListEntryText(view);
      };
      if (const int slot = menu.previewSlot(); slot >= 0) hooks.thumbnailImage = ui::kThumbnailImageBase + slot;
    }
    {  // Sneak, shops and Multiplan
      const ui::System& ui = i2d_.ui();
      hooks.instanceClass = ui.cls(instance.cls).address;
      if (const int list = ui.widgetAt(0x004de6f0); list >= 0) {
        if (const int selected = ui.selectedElement(list); selected >= 0) hooks.selectedListElement = ui.element(selected).address;
      }
      hooks.highlightMode = i2d_.sneak().highlightMode();
      hooks.highlighted = i2d_.sneak().highlightedObjects();
      hooks.objectDescription = activeObjectDescription_;
      if (objectImageId_ >= 0) {  // the global surface `DAT_006a5094`
        const auto image = screenImage(ui::kObjectImageBase + objectImageId_);
        if (image) {
          hooks.objectImage = ui::kObjectImageBase + objectImageId_;
          hooks.objectImageWidth = image->width;
          hooks.objectImageHeight = image->height;
        }
      }
      hooks.instanceMode = instance.mode;  // best times ranking (`DrawSceneTimerPage`)
      hooks.settings = &settings_;
      hooks.messageActive = i2d_.messageArmed();
      hooks.messageText = i2d_.message();
      hooks.playerPose = [this](float& x, float& z, float& yaw) {  // the slider map
        const Perso* player = persos_.player();
        if (player == nullptr) return false;
        x = player->position[0];
        z = player->position[2];
        yaw = player->yaw;
        return true;
      };
      hooks.destinationCount = [this] { return screenHost_.countVisibleObjects(); };
      hooks.destinationName = [this](int rank) {
        int remaining = rank;
        for (const formats::GlobalDestination& d : global_->destinations) {
          const auto enabled = world_.scenario().isAddressEnabled(d.address);
          if (!enabled.ok() || !enabled.value()) continue;
          if (remaining-- == 0) return d.labelRaw;
        }
        return std::string();
      };
      hooks.destinationPosition = [this](int rank, std::array<float, 3>& position) { return screenHost_.destinationPosition(rank, position); };
      hooks.imageSize = [this](int image) {
        const auto bitmap = screenImage(image);
        return bitmap ? std::pair<int, int>{bitmap->width, bitmap->height} : std::pair<int, int>{0, 0};
      };
      hooks.objectTypeCode = [this](int index) { return screenHost_.objectTypeCode(index); };
      hooks.characterStat = [this](int stat) { return menuHost_.characterStat(stat); };
      hooks.characterStatText = [this](int stat) { return tagCharacters_.characterStatText(persos_.activeSceneIndex, stat); };
      fillSceneHooks(hooks);
    }
    if (instance.screen == 0x23) {  // the options screen (`RenderUiElementText`)
      const OptionsScreen& options = i2d_.options();
      hooks.optionWord = [&options](int option, int word) { return options.flatWord(option, word); };
      hooks.optionDeviceMode = options.deviceMode();
      hooks.optionSoftwareEntry = kSoftwareRenderEntries > 0;
      hooks.displayModes = [&options](int option) { return options.displayNames(option); };
      hooks.keyName = [host = KeyNameHost{}](int kind, uint32_t code) { return keyNameFromScanCode(kind, code, host); };
    }
    env.cloudOverlay = [&] {  // `RenderCloudOverlay`: the cloud image, then `QueueCloudOverlayCommand(0)`
      if (!clouds_ && !cloudsFailed_) {
        auto bytes = files_.read("IMAGES/cloud.bmp");
        auto loaded = bytes.ok() ? CloudOverlay::load(bytes.value()) : Result<CloudOverlay>(Error{bytes.error()});
        if (loaded.ok()) clouds_ = std::make_unique<CloudOverlay>(std::move(loaded.value()));
        else cloudsFailed_ = true;
      }
      if (!clouds_) return;
      // Deviation (widescreen): the menu cloud background covers the whole screen. The surface is widened on both sides of the
      // 4:3 frame in the bars' proportion (the ripples and the wrapping texture extend the clouds seamlessly) and copied from
      // one screen edge to the other (anchored left: `placeInFrame` neither shifts nor clips it).
      const int left = uiFrameLeft(), frameWidth = logicalScreen().first;
      clouds_->setMargin(left > 0 && frameWidth > 0 ? (left * CloudOverlay::kWidth + frameWidth / 2) / frameWidth : 0);
      clouds_->render();
      auto bitmap = std::make_shared<formats::Bitmap>();
      bitmap->width = clouds_->width();
      bitmap->height = CloudOverlay::kHeight;
      bitmap->pixels = clouds_->rgba();
      cloudBitmap_ = std::move(bitmap);
      if (clouds_->margin() > 0) {
        const render::Ui2dAnchor anchor = uiList_.anchor();
        uiList_.setAnchor(render::Ui2dAnchor::Left);
        uiList_.queueCloud(screenResolution().first, env.text.screen.height & 0xFFFF, 0, clouds_->width());
        uiList_.setAnchor(anchor);
      } else {
        uiList_.queueCloud(env.text.screen.width & 0xFFFF, env.text.screen.height & 0xFFFF, 0);
      }
    };
    env.preDraw = [&](uint32_t address, ui::UiElementView& element, ui::PagePosition page) {
      if (ui::runPreDrawHook(address, element, page, env, hooks)) return;
      char name[32];
      std::snprintf(name, sizeof name, "preDraw 0x%08x", address);
      ++env.unported[name];
    };
    ui::drawInstance(i2d_.ui(), instance, env);
    i2d_.ui().elementMaxWidth = env.text.maxWidth;
    for (const auto& [name, count] : env.unported) uiUnported_[name] += count;
  });
  // `RenderScreenFadeOverlays`: last, like the original, which queues them at the start of the flush
  for (const ScreenFade::Overlay& overlay : fadeOverlays_) uiList_.queueQuad(overlay.quad, overlay.priority);
  // Widescreen: the 4:3 frame in the middle (noise is drawn afterwards, on the whole screen)
  uiList_.placeInFrame(uiFrameLeft(), logicalScreen().first);
  // Deviation (widescreen): the soul transfer vortex (area 118, GRID decor) is a tunnel modeled for the 4:3 field; widened, the
  // black beyond its edge shows. The world stays Hor+ (the central 4:3 frame is exactly the original image) and two black
  // bars hide the sides, right after the world layer (priority 1: chained behind its head). Same in mech first-person
  // shooting (screen 0x21 drawn): the `meca.BMP` cockpit and its HUD are made for 4:3.
  constexpr uint32_t kSoulTransferArea = 118;
  const bool mecaCockpit = shootScreenId_ == 0x21 && shootDrawn_;
  if (const int left = uiFrameLeft(); left > 0 && worldLayers_ > 0 && (graph_.chain().front() == kSoulTransferArea || mecaCockpit)) {
    const auto [width, height] = screenResolution();
    for (const auto& [x0, x1] : {std::pair{0, left}, std::pair{left + logicalScreen().first, width}}) {
      render::Ui2dQuad bar;
      bar.v[0] = {x0, 0, 0};
      bar.v[1] = {x1, 0, 0};
      bar.v[2] = {x1, height, 0};
      bar.v[3] = {x0, height, 0};
      uiList_.queueQuad(bar, 1);
    }
  }
  generateNoise();
}

// `Render2DUiNoiseOverlay` (0x481090) -> `RenderScreenNoiseOverlay` (0x432940): the noise of each noise command in the list,
// drawn in execution order. Deviation: it advances once per game frame (the original runs it on every `Flush2DRenderList`),
// so a frame drawn several times by the display host keeps its noise; it draws from the display `rand()` stream
// (`uiRandom_`) rather than the simulation one, which the display host must not touch between frames.
void GameSession::generateNoise() {
  const std::vector<render::Ui2dRect> rects = uiList_.noiseRects();
  if (rects.empty()) return;
  const uint64_t frame = loop_->frames();
  const auto same = [&] {
    if (rects.size() != noiseRects_.size()) return false;
    for (size_t i = 0; i < rects.size(); ++i)
      if (rects[i].left != noiseRects_[i].left || rects[i].top != noiseRects_[i].top || rects[i].right != noiseRects_[i].right || rects[i].bottom != noiseRects_[i].bottom) return false;
    return true;
  };
  if (frame != noiseFrame_ || !same()) {
    noiseFrame_ = frame;
    noiseRects_ = rects;
    noiseEffects_.clear();
    const auto [width, height] = screenResolution();  // rectangles are placed in the whole screen (`Ui2dList::placeInFrame`)
    for (const render::Ui2dRect& r : rects) noiseEffects_.push_back(noise_.render(r.left, r.top, r.right, r.bottom, width, height, [this](uint32_t) { return uiRandom_.next(); }));
  }
  size_t next = 0;
  uiList_.generateNoise([&](const render::Ui2dRect&) { return next < noiseEffects_.size() ? noiseEffects_[next++] : nullptr; });
}

std::pair<int, int> GameSession::screenResolution() const {  // `g_dwScreenResolution`: width (low word), height (high word)
  if (settings_.screenWidth != 0 && settings_.screenHeight != 0) return {settings_.screenWidth, settings_.screenHeight};
  return {640, 480};
}

std::pair<int, int> GameSession::logicalScreen() const {
  const auto [width, height] = screenResolution();
  if (engineSettings_.widescreen && width * 3 > height * 4) return {height * 4 / 3, height};  // widescreen: the full-height 4:3 frame
  return {width, height};
}

int GameSession::uiFrameLeft() const { return (screenResolution().first - logicalScreen().first) / 2; }

namespace {

// Fixed shots where a script parks the player outside the 4:3 frame (area, scene camera tag); the only case found in the
// scripts. 210 / 4104 (Jenna's building lobby): the player waits at address 620 while the lift goes up (zone 7) and comes
// back down empty (zone 18).
struct ParkedPlayerShot {
  uint32_t area;
  int32_t camera;
};
constexpr ParkedPlayerShot kParkedPlayerShots[] = {{210, 4104}};

}  // namespace

bool GameSession::playerOutsideOriginalFrame() const {
  if (uiFrameLeft() <= 0 || !camera_ || graph_.chain().empty()) return false;
  const uint32_t area = graph_.chain().front();
  const CameraObject& shot = camera_->current();
  if (shot.mode != kCameraCustomState || camera_->transition().active != 0) return false;
  if (std::none_of(std::begin(kParkedPlayerShots), std::end(kParkedPlayerShots), [&](const ParkedPlayerShot& s) { return s.area == area && s.camera == shot.field08; })) return false;
  const int slot = persos_.activeSceneIndex;
  if (slot < 0) return false;
  const CameraSystem::Published& cam = camera_->published();
  render::SceneView view;
  for (size_t k = 0; k < 3; ++k) {
    view.cameraPosition[k] = cam.position[k];
    view.cameraTarget[k] = cam.target[k];
  }
  view.roll = cam.roll;
  view.fov = cam.fov > 1.0f ? cam.fov : 80.0f;
  view.viewportWidth = 640;
  view.viewportHeight = 480;
  const render::Projection pr = render::setupCameraProjection(view);
  // Body center in camera space, widened by half a span: outside the frame if entirely past the left or right edge, or behind the camera.
  constexpr float kHalfWidth = 24.0f;  // inches
  const Vec3& p = persos_.at(slot).position;
  const Mat3& m = pr.view;
  const float x = p[0] * m[0] + p[1] * m[3] + p[2] * m[6] + pr.translation[0];
  const float z = p[0] * m[2] + p[1] * m[5] + p[2] * m[8] + pr.translation[2];
  if (z <= 0) return z < -kHalfWidth;
  return (std::fabs(x) - kHalfWidth) * pr.scaleX > z * pr.halfWidth;
}

void GameSession::buildCharacterShadows() {
  passers_.loadShadowMesh();  // `InitShadowScene` loads the shadow scene at engine startup
  CharacterShadowContext ctx;
  ctx.persos = &persos_;
  ctx.queries = physics_ ? &physics_->queries() : nullptr;
  ctx.shadowTree = passers_.shadowTree();
  ctx.shadowRoot = passers_.shadowRoot();
  ctx.detailLevel = settings_.detailLevel;
  ctx.characterRender = settings_.characterRender != 0;
  ctx.hidePlayer = playerOutsideOriginalFrame();
  ctx.duelOpponent = updater_.activeDuelPerso;
  game::buildCharacterShadows(ctx, insertedPolygons_);
}

}  // namespace omikron::game
