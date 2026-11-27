// Camera states of traffic objects (the slider): `UpdateTrafficObject`, `PerformSceneAreaTransition`,
// `UpdatePersoCollisionPlacement`, `AttachCameraToObject`, the slider branch of `ExecuteMdActionCommand`,
// `EnterSliderInterfaceMode`, `ExitSliderInterfaceMode` (camera object part) and the object surviving an area change. Needs game
// data (`OMIKRON_GAME_DIR`): paths of areas with sliders, the player bank `H1Avnt.CTL` (tables 0x3C and 0x3D) and banks
// `slf_112` / `slf_113`. The test host records camera requests and holds the current mode.

#include <doctest/doctest.h>

#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "core/game_random.h"
#include "formats/animation.h"
#include "formats/ctl.h"
#include "formats/iam_container.h"
#include "game/passers.h"
#include "game/scene_graph.h"
#include "game/slider_drive.h"

using namespace omikron;
using namespace omikron::game;
using Vec3 = formats::Vec3;

namespace {

// The drawn instance of the camera object (`RenderObjectInstances`), or null.
const PasserSystem::RenderInstance* cameraInstance(const std::vector<PasserSystem::RenderInstance>& list, const PasserSystem& ps) {
  const int slot = ps.cameraObjectIndex() >= 0 ? ps.traffic()[static_cast<size_t>(ps.cameraObjectIndex())].slot : -1;
  for (const PasserSystem::RenderInstance& r : list)
    if (r.slot == slot) return &r;
  return nullptr;
}

struct Request {
  int mode;
  float transition;
  int persoIndex, persoIndex2;
};

// Test host: a player placed somewhere, a camera whose requests are recorded.
struct TestHost : TrafficCameraHost {
  Perso player_;
  int active = 3;
  int mode = 0;
  std::vector<Request> requests;
  std::vector<int> fades;
  std::vector<bool> visibility;
  Vec3 nodeOffset = {0, 0, 0};
  int moves = 0;
  int switches = 0;
  bool special = false;
  bool pathActive = true;
  Vec3 areaPosition = {0, 0, 0};

  Perso* player() override { return &player_; }
  int activeSceneIndex() override { return active; }
  int cameraMode() override { return mode; }
  void setCameraMode(const CameraModeRequest& r) override {
    requests.push_back({r.mode, r.transitionDuration, r.persoIndex, r.persoIndex2});
    mode = r.mode;
  }
  void setScreenFadeMode(int fadeOut) override { fades.push_back(fadeOut); }
  void setPlayerVisible(bool v) override { visibility.push_back(v); }
  void offsetPlayerNode(const Vec3& d) override {
    for (size_t a = 0; a < 3; ++a) nodeOffset[a] += d[a];
  }
  void movePlayerWithCollision() override { ++moves; }
  int switchSceneArea(int id, Vec3* position) override {
    ++switches;
    if (position) *position = areaPosition;
    return 100 + id;
  }
  bool pathSceneActive() override { return pathActive; }
  bool playerOnSpecialObject(const Vec3&) override { return special; }
};

struct Area {
  uint32_t id;
  std::shared_ptr<formats::Area> data;
};

// Areas whose paths have sliders (traffic objects), loaded into a `PasserSystem`.
std::vector<Area> sliderAreas(const GameFiles& files) {
  std::vector<Area> out;
  GameSceneSource scenes(files);
  auto container = formats::IamContainer::parse(files.read("IAM/AREA").value());
  REQUIRE(container.ok());
  for (size_t id = 0; id < container.value().count(); ++id) {
    auto area = scenes.area(static_cast<uint32_t>(id));
    if (!area.ok() || area.value()->paths.empty() || area.value()->animBank.empty()) continue;
    auto opt = files.read("TRAJECTOIRES/" + area.value()->paths + ".OPT");
    if (!opt.ok()) continue;
    auto parsed = formats::parseOpt(opt.value());
    if (!parsed.ok() || parsed.value().slidersBegin >= parsed.value().nodes.size()) continue;
    out.push_back({static_cast<uint32_t>(id), area.value()});
  }
  return out;
}

struct World {
  GamePersoModelSource models;
  CollisionEntries entries;
  PasserSystem passers;
  GameRandom random{4242};
  TestHost host;
  CameraModeRequest descriptor;

  explicit World(const GameFiles& files) : models(files), passers(files, models, entries) {
    passers.random = &random;
    passers.camera = &host;
    passers.descriptor = &descriptor;
  }
  bool load(const GameFiles&, const Area& a) {
    if (!passers.loadAnimationBank(a.data->animBank + ".ANI")) return false;
    return passers.loadScenePaths(a.data->paths + ".OPT", a.id, *a.data);
  }
  void run(int frames) {
    for (int i = 0; i < frames; ++i) passers.update(1.0f);
  }
  // A position on a slider road segment.
  Vec3 spotOnSliderRoad(size_t nth) const {
    const formats::OptFile& opt = *passers.file();
    return opt.nodes[opt.slidersBegin + nth % (opt.nodes.size() - opt.slidersBegin)].position;
  }
};

const GameFiles* gameFiles() {
  static std::unique_ptr<GameFiles> files = [] {
    const char* dir = std::getenv("OMIKRON_GAME_DIR");
    return dir ? std::make_unique<GameFiles>(dir) : nullptr;
  }();
  return files.get();
}

// The player: a real movement graph (tables 0x3C and 0x3D) and a position.
void preparePlayer(Perso& p, const GameFiles& files, const Vec3& position) {
  auto bytes = files.read("ANIMS/H1Avnt.CTL");
  REQUIRE(bytes.ok());
  auto ctl = formats::parseCtl(bytes.value());
  REQUIRE(ctl.ok());
  p.ctl = std::make_shared<const formats::CtlFile>(std::move(ctl.value()));
  REQUIRE(p.ctl->findTable(0x3c) != nullptr);
  REQUIRE(p.ctl->findTable(0x3d) != nullptr);
  p.position = position;
  p.saved = position;
  p.state = PersoState::Active;
  p.boundMax = 20.0f;
}

}  // namespace

TEST_CASE("Slider: full cycle of call, arrival, wait, departure") {
  const GameFiles* files = gameFiles();
  if (!files) {
    MESSAGE("OMIKRON_GAME_DIR not set: test skipped");
    return;
  }
  const std::vector<Area> areas = sliderAreas(*files);
  REQUIRE(!areas.empty());
  size_t cycles = 0;
  for (const Area& area : areas) {
    INFO("area " << area.id << " " << area.data->paths);
    World w(*files);
    if (!w.load(*files, area)) continue;
    PasserSystem& ps = w.passers;
    if (ps.slideSkins().empty() || ps.traffic()[0].slot < 0 || !(ps.slots()[static_cast<size_t>(ps.traffic()[0].slot)].flags & PasserSystem::Active)) continue;
    REQUIRE(ps.traffic()[0].isSlider == 1);
    REQUIRE(!ps.hasCameraObject());
    w.host.player_.position = w.spotOnSliderRoad(0);
    // Without a camera object, the crowd scene must be the active scene.
    w.host.pathActive = false;
    CHECK(!ps.performSceneAreaTransition(w.spotOnSliderRoad(0)));
    w.host.pathActive = true;
    REQUIRE(ps.performSceneAreaTransition(w.spotOnSliderRoad(1)));
    CHECK(ps.cameraObjectIndex() == 0);
    CHECK(ps.cameraState() == PasserSystem::Called);
    CHECK(w.host.fades == std::vector<int>{1});
    CHECK(w.host.visibility == std::vector<bool>{true});
    const PasserSystem::Slot* slot = ps.cameraSlot();
    REQUIRE(slot != nullptr);
    CHECK((slot->flags & PasserSystem::Active) != 0);
    CHECK(slot->speed == 256.0f);
    CHECK(slot->pointIndex == 1);
    // It drives; the camera follows it (mode 8) until it is within 117 of the target, on a forward segment.
    int arrived = -1;
    for (int frame = 0; frame < 20000 && arrived < 0; ++frame) {
      w.run(1);
      if (ps.cameraState() == PasserSystem::Parked) arrived = frame;
    }
    REQUIRE(arrived >= 0);
    CHECK(w.host.requests.front().mode == 8);
    // On arrival: camera back to the player (mode 0, 60 frames), fade in, player hidden, slider waits.
    REQUIRE(w.host.requests.back().mode == 0);
    CHECK(w.host.requests.back().transition == 60.0f);
    CHECK(w.host.requests.back().persoIndex == 3);
    CHECK(w.host.fades.back() == 0);
    CHECK(w.host.visibility.back() == false);
    CHECK((ps.cameraSlot()->flags & PasserSystem::InstanceActive) != 0);
    CHECK(ps.collisionRecord() == -1);
    // Wait: 600 frames, then the slider rejoins the traffic.
    w.run(590);
    CHECK(ps.cameraState() == PasserSystem::Parked);
    w.run(20);
    CHECK(ps.cameraState() == PasserSystem::Free);
    CHECK(!ps.hasCameraObject());
    CHECK(ps.cameraObject() == nullptr);
    ++cycles;
  }
  CHECK(cycles >= 1);
  MESSAGE(cycles << " areas with an active slider");
}

TEST_CASE("Slider: board, enter, drive to a destination, sit, get off") {
  const GameFiles* files = gameFiles();
  if (!files) {
    MESSAGE("OMIKRON_GAME_DIR not set: test skipped");
    return;
  }
  const std::vector<Area> areas = sliderAreas(*files);
  size_t rides = 0;
  for (const Area& area : areas) {
    INFO("area " << area.id << " " << area.data->paths);
    World w(*files);
    if (!w.load(*files, area)) continue;
    PasserSystem& ps = w.passers;
    if (ps.slideSkins().empty() || ps.traffic()[0].slot < 0 || !(ps.slots()[static_cast<size_t>(ps.traffic()[0].slot)].flags & PasserSystem::Active)) continue;
    Perso& player = w.host.player_;
    preparePlayer(player, *files, w.spotOnSliderRoad(0));
    REQUIRE(ps.performSceneAreaTransition(w.spotOnSliderRoad(1)));
    for (int frame = 0; frame < 20000 && ps.cameraState() != PasserSystem::Parked; ++frame) w.run(1);
    REQUIRE(ps.cameraState() == PasserSystem::Parked);

    // Boarding: the slider must be in front of the player (dot of player -> slider with its matrix first axis is positive)
    // within 157.48.
    const PasserSystem::Slot* slot = ps.cameraSlot();
    const Vec3 axis = {slot->matrix[0], slot->matrix[1], slot->matrix[2]};
    const auto standAt = [&](float along) {
      player.position = {slot->visual[0] - axis[0] * along, slot->visual[1] + 33.149605f - axis[1] * along, slot->visual[2] - axis[2] * along};
    };
    standAt(80.0f);
    player.state = PersoState::Shooting;
    CHECK(!ps.boardSlider(player));  // a shooting player does not board
    player.state = PersoState::Active;
    standAt(400.0f);
    CHECK(!ps.boardSlider(player));  // too far
    standAt(-80.0f);
    CHECK(!ps.boardSlider(player));  // other side: negative dot product
    ps.setInstanceActive(false);
    standAt(80.0f);
    CHECK(!ps.boardSlider(player));  // the slider is not waiting
    ps.setInstanceActive(true);
    // Before boarding, the slider is drawn with its object 2 and the block's LOD chain.
    const PasserSystem::Skin* skin = ps.cameraSlot()->skin;
    REQUIRE(skin != nullptr);
    REQUIRE(skin->objects >= 2);
    {
      const auto list = ps.renderInstances();
      const PasserSystem::RenderInstance* r = cameraInstance(list, ps);
      REQUIRE(r != nullptr);
      CHECK(r->model == skin->roots[1]);
      CHECK(r->lodChain);
    }
    const size_t requestsBefore = w.host.requests.size();
    REQUIRE(ps.boardSlider(player));
    CHECK(ps.cameraState() == PasserSystem::DoorOpen);
    CHECK(player.state == PersoState::GotoMovement);
    CHECK(player.clamp > 1e38f);
    CHECK(w.host.requests.size() == requestsBefore + 1);
    CHECK(w.host.requests.back().mode == 9);
    CHECK(w.host.requests.back().transition == 60.0f);
    CHECK(w.host.requests.back().persoIndex == PasserSystem::kObjectRef);
    CHECK(ps.cameraSlot()->cameraModel);  // `MarkObjectAsCameraTarget`
    // Player on board: the slider stays drawn with block object 1 (the most detailed) and no LOD chain.
    {
      const auto list = ps.renderInstances();
      const PasserSystem::RenderInstance* r = cameraInstance(list, ps);
      REQUIRE(r != nullptr);
      CHECK(r->model == skin->roots[0]);
      CHECK(!r->lodChain);
    }
    // Boarding (`UpdateObjectAnimation`, GotoMovement state): the slider instance takes bank `slf_112` at the player's time.
    // `RenderObjectInstances` matches tracks by node id minus `g_nAnimationTrackIdOffset` (zero without LOD chain); bank ids are
    // the model's minus 2, so `SlPorteG` (#4) gets track #4 `SlPorteZG`, the left hinge, the only rotating track (closed at
    // frame 12, open about 65 degrees from 24 to 54, closed again at 72); the player climbs between frames 24 and 56.
    {
      ps.animateCameraObject(false, 36.0f);
      const PasserSystem::Slot* cs = ps.cameraSlot();
      const auto list = ps.renderInstances();
      const PasserSystem::RenderInstance* r = cameraInstance(list, ps);
      REQUIRE(r != nullptr);
      REQUIRE(r->animation != nullptr);
      CHECK(r->animation->frameCount == 72);
      CHECK(r->time == 36.0f);
      CHECK(cs->localPosition[1] < cs->visual[1]);
      const auto openAngle = [&](const formats::AnimTrack& t, size_t key) {
        const formats::Quat& a = t.rotationKeys.front();
        const formats::Quat& b = t.rotationKeys[std::min(key, t.rotationKeys.size() - 1)];
        const double dot = std::fabs(static_cast<double>(a[0]) * b[0] + static_cast<double>(a[1]) * b[1] + static_cast<double>(a[2]) * b[2] + static_cast<double>(a[3]) * b[3]);
        return 2.0 * std::acos(std::min(1.0, dot)) * 57.29577951308232;
      };
      std::string opened;
      skin->tree->walkSubtree(skin->roots[0], [&](int i) {
        const auto g = skin->tree->geometry(i);
        const formats::AnimTrack* t = g.source ? r->animation->findTrack(g.source->trackId) : nullptr;
        if (t && !t->rotationKeys.empty() && openAngle(*t, 36) > 45.0) opened += g.source->name;
      });
      CHECK(opened == "SlPorteG");
      const formats::AnimTrack* hinge = r->animation->findTrack(4);
      REQUIRE(hinge != nullptr);
      CHECK(hinge->name == "SlPorteZG");
      CHECK(openAngle(*hinge, 12) < 1.0);   // door still closed as the player approaches
      CHECK(openAngle(*hinge, 24) > 45.0);  // open before he climbs
      CHECK(openAngle(*hinge, 72) < 1.0);   // closed again at the end of boarding
    }
    // Other states return: the camera follows the object.
    w.run(5);
    CHECK(ps.cameraState() == PasserSystem::DoorOpen);
    CHECK(ps.cameraFollowObject() == ps.cameraObjectIndex());

    // Entering the slider screen: state 3 goes to 4; twice is an error.
    REQUIRE(ps.enterSlider());
    CHECK(ps.cameraState() == PasserSystem::Boarded);
    CHECK(!ps.enterSlider());
    CHECK(ps.lastCameraError() == "slider is not in open mode !");

    // A destination: only from state 4. The slider drives with the player (state 6), who is carried along.
    ps.areaTransitionId = 7;
    const Vec3 before = player.position;
    REQUIRE(ps.performSceneAreaTransition(w.spotOnSliderRoad(2)));
    CHECK(ps.cameraState() == PasserSystem::Driving);
    int seated = -1;
    for (int frame = 0; frame < 20000 && seated < 0; ++frame) {
      w.run(1);
      if (ps.cameraState() == PasserSystem::Seated) seated = frame;
    }
    REQUIRE(seated >= 0);
    // Arrived: the player is seated in the slider (PathMove), the camera changes area (mode 10 with area 7's record and the
    // slider).
    CHECK(player.state == PersoState::PathMove);
    CHECK(player.prevState == PersoState::PathMove);
    CHECK(w.host.switches >= 1);
    REQUIRE(w.host.requests.back().mode == 10);
    CHECK(w.host.requests.back().persoIndex == 107);
    CHECK(w.host.requests.back().persoIndex2 == PasserSystem::kObjectRef);
    CHECK(w.host.moves >= 1);
    CHECK(std::fabs(player.position[0] - before[0]) + std::fabs(player.position[2] - before[2]) > 0.0f);
    // States 4 and 5 are inert.
    const Vec3 seatedAt = player.position;
    w.run(30);
    CHECK(ps.cameraState() == PasserSystem::Seated);
    CHECK(player.position == seatedAt);

    // Getting off: state 5 goes to 7 (camera target toggled back); twice is an error.
    const bool modelBefore = ps.cameraSlot()->cameraModel;
    REQUIRE(ps.exitSliderCamera(player));
    CHECK(ps.cameraState() == PasserSystem::Leaving);
    CHECK(ps.cameraSlot()->cameraModel != modelBefore);
    {
      const auto list = ps.renderInstances();
      const PasserSystem::RenderInstance* r = cameraInstance(list, ps);
      REQUIRE(r != nullptr);
      CHECK(r->model == skin->roots[ps.cameraSlot()->cameraModel ? 0 : 1]);
      CHECK(r->lodChain == !ps.cameraSlot()->cameraModel);
    }
    // State 7: while the camera follows the slider (bit 0x200) and the player is near or facing it, it stays.
    ps.markCameraFollow(true);
    player.position = {ps.cameraSlot()->visual[0] + 100.0f, 0, ps.cameraSlot()->visual[2]};
    w.run(5);
    CHECK(ps.cameraState() == PasserSystem::Leaving);
    CHECK((ps.cameraSlot()->flags & PasserSystem::InstanceActive) != 0);
    // The player walks away (beyond 300) with his back turned: the slider is put back where `followPosition` says and vanishes.
    ps.followPosition = {1000.0f, 2000.0f, 3000.0f};
    const int object = ps.cameraObjectIndex();
    player.position = {ps.cameraSlot()->visual[0] + 1000.0f, 0, ps.cameraSlot()->visual[2]};
    player.yaw = 90.0f;  // sin = 1: sin * dx - dz * cos > 0 for dx > 0
    w.run(1);
    CHECK(!ps.hasCameraObject());
    const PasserSystem::TrafficObject& t = ps.traffic()[static_cast<size_t>(object)];
    CHECK(t.state == PasserSystem::Free);
    const PasserSystem::Slot& s = ps.slots()[static_cast<size_t>(t.slot)];
    CHECK(s.visual == Vec3{1000.0f, 2000.0f, 3000.0f});
    CHECK((s.flags & PasserSystem::CameraMarked) == 0);
    CHECK((s.flags & PasserSystem::InstanceActive) == 0);
    ++rides;
  }
  CHECK(rides >= 1);
  MESSAGE(rides << " slider rides");
}

TEST_CASE("Slider: state 7 without camera follow returns the slider to traffic") {
  const GameFiles* files = gameFiles();
  if (!files) {
    MESSAGE("OMIKRON_GAME_DIR not set: test skipped");
    return;
  }
  const std::vector<Area> areas = sliderAreas(*files);
  REQUIRE(!areas.empty());
  World w(*files);
  REQUIRE(w.load(*files, areas.front()));
  PasserSystem& ps = w.passers;
  REQUIRE(ps.traffic()[0].slot >= 0);
  preparePlayer(w.host.player_, *files, w.spotOnSliderRoad(0));
  REQUIRE(ps.performSceneAreaTransition(w.spotOnSliderRoad(1)));
  ps.setCameraState(PasserSystem::Leaving);
  ps.markCameraFollow(false);
  w.run(1);
  CHECK(ps.traffic()[0].state == PasserSystem::Free);
  CHECK(!ps.hasCameraObject());
}

TEST_CASE("Slider: states 1 and 7 extend the traffic camera follow") {
  const GameFiles* files = gameFiles();
  if (!files) {
    MESSAGE("OMIKRON_GAME_DIR not set: test skipped");
    return;
  }
  const std::vector<Area> areas = sliderAreas(*files);
  REQUIRE(!areas.empty());
  World w(*files);
  REQUIRE(w.load(*files, areas.front()));
  PasserSystem& ps = w.passers;
  preparePlayer(w.host.player_, *files, w.spotOnSliderRoad(0));
  REQUIRE(ps.performSceneAreaTransition(w.spotOnSliderRoad(1)));
  // State 3: the camera follows the object; states 4 and 5 renew the 90-frame follow countdown, which would otherwise expire.
  ps.setCameraState(PasserSystem::DoorOpen);
  w.run(200);
  CHECK(ps.cameraState() == PasserSystem::DoorOpen);
  CHECK(ps.cameraFollowObject() == 0);
  for (const int state : {static_cast<int>(PasserSystem::Boarded), static_cast<int>(PasserSystem::Seated)}) {
    ps.setCameraState(state);
    w.run(200);
    CHECK(ps.cameraState() == state);
    CHECK(ps.cameraFollowObject() == 0);
  }
  // Without them (state 0 forced) the follow ends after 90 frames.
  ps.setCameraState(PasserSystem::Free);
  w.run(95);
  CHECK(ps.cameraFollowObject() == -1);
}

TEST_CASE("Slider: camera object survives an area change") {
  const GameFiles* files = gameFiles();
  if (!files) {
    MESSAGE("OMIKRON_GAME_DIR not set: test skipped");
    return;
  }
  const std::vector<Area> areas = sliderAreas(*files);
  REQUIRE(areas.size() >= 2);
  World w(*files);
  REQUIRE(w.load(*files, areas[0]));
  PasserSystem& ps = w.passers;
  preparePlayer(w.host.player_, *files, w.spotOnSliderRoad(0));
  REQUIRE(ps.performSceneAreaTransition(w.spotOnSliderRoad(1)));
  ps.setCameraState(PasserSystem::Seated);
  ps.markCameraFollow(true);
  ps.setInstanceActive(true);
  const float radius = ps.cameraSlot()->radius;
  // Next area: the camera object is copied when the traffic is freed (`g_CameraSceneNode`), then taken over by object 0 of
  // the new traffic, state and marks kept.
  REQUIRE(w.load(*files, areas[1]));
  REQUIRE(ps.hasCameraObject());
  CHECK(ps.cameraObjectIndex() == 0);
  CHECK(ps.cameraState() == PasserSystem::Seated);
  const PasserSystem::Slot* slot = ps.cameraSlot();
  REQUIRE(slot != nullptr);
  CHECK((slot->flags & PasserSystem::CameraMarked) != 0);  // only this bit is kept, with "slot taken" (then `BuildPathObjects` activates it)
  CHECK((slot->flags & PasserSystem::InstanceActive) == 0);
  CHECK((slot->flags & PasserSystem::InUse) != 0);
  CHECK(slot->radius == radius);
  CHECK(!slot->cameraModel);  // camera-followed: object 2 with its chain, no toggle (`TEST AH,0x2` / `JNZ` at 0x4545fd)
  CHECK(ps.traffic()[0].isSlider == 1);
  CHECK(ps.followPosition == slot->visual);
  // The static copy and its collision entry are gone.
  CollisionEntries::Body body;
  CHECK(!ps.body(PasserSystem::kInstanceBase + PasserSystem::kSlotCount, body));
  CHECK(ps.listFaults == 0);
  w.run(300);
  CHECK(ps.listFaults == 0);
  // A destination from state 5: refused (only state 4 accepts).
  CHECK(!ps.performSceneAreaTransition(w.spotOnSliderRoad(2)));
}

TEST_CASE("Slider: without traffic in the new area, the player is dropped at the destination") {
  const GameFiles* files = gameFiles();
  if (!files) {
    MESSAGE("OMIKRON_GAME_DIR not set: test skipped");
    return;
  }
  const std::vector<Area> areas = sliderAreas(*files);
  REQUIRE(!areas.empty());
  // An area with paths but no slider: no traffic.
  GameSceneSource scenes(*files);
  auto container = formats::IamContainer::parse(files->read("IAM/AREA").value());
  REQUIRE(container.ok());
  std::shared_ptr<formats::Area> plain;
  uint32_t plainId = 0;
  for (size_t id = 0; id < container.value().count() && !plain; ++id) {
    auto area = scenes.area(static_cast<uint32_t>(id));
    if (!area.ok() || area.value()->paths.empty() || area.value()->animBank.empty()) continue;
    auto opt = files->read("TRAJECTOIRES/" + area.value()->paths + ".OPT");
    if (!opt.ok()) continue;
    auto parsed = formats::parseOpt(opt.value());
    if (parsed.ok() && parsed.value().slidersBegin >= parsed.value().nodes.size()) {
      plain = area.value();
      plainId = static_cast<uint32_t>(id);
    }
  }
  if (!plain) {
    MESSAGE("every area has sliders: test skipped");
    return;
  }
  World w(*files);
  REQUIRE(w.load(*files, areas.front()));
  PasserSystem& ps = w.passers;
  Perso& player = w.host.player_;
  preparePlayer(player, *files, w.spotOnSliderRoad(0));
  REQUIRE(ps.performSceneAreaTransition(w.spotOnSliderRoad(1)));
  ps.setCameraState(PasserSystem::Seated);
  REQUIRE(w.load(*files, Area{plainId, plain}));
  CHECK(ps.cameraObjectIndex() == PasserSystem::kSavedCamera);
  CHECK(ps.cameraState() == PasserSystem::Seated);
  // The static copy is a collision body (its own entry, `DAT_00537800`).
  CollisionEntries::Body body;
  CHECK(ps.body(PasserSystem::kInstanceBase + PasserSystem::kSlotCount, body));
  CHECK(body.radius > 0.0f);
  player.state = PersoState::PathMove;
  player.velocity = {1, 2, 3};
  w.host.visibility.clear();
  w.host.mode = 8;
  const Vec3 target = {1234.0f, 56.0f, -789.0f};
  REQUIRE(ps.performSceneAreaTransition(target));
  CHECK(!ps.hasCameraObject());
  CHECK(player.position == Vec3{1234.0f, 56.0f - 20.0f, -789.0f});  // destination height minus the capsule top
  CHECK(player.saved == player.position);
  CHECK(player.clamp > 1e38f);
  CHECK(player.state == PersoState::Active);
  CHECK(player.prevState == PersoState::Active);
  CHECK(player.velocity == Vec3{0, 0, 0});
  CHECK(player.needsUpdate == 1);
  CHECK(w.host.moves == 1);
  CHECK(w.host.nodeOffset[0] != 0.0f);
  // Camera back to the player (mode 0, no transition), fade in, player hidden.
  REQUIRE(!w.host.requests.empty());
  CHECK(w.host.requests.back().mode == 0);
  CHECK(w.host.requests.back().transition == 0.0f);
  CHECK(w.host.fades.back() == 0);
  REQUIRE(!w.host.visibility.empty());
  CHECK(w.host.visibility.back() == false);
  // No camera object and no traffic: nothing to do.
  CHECK(!ps.performSceneAreaTransition(target));
}

TEST_CASE("Slider: nearest point and placement on the segment") {
  const GameFiles* files = gameFiles();
  if (!files) {
    MESSAGE("OMIKRON_GAME_DIR not set: test skipped");
    return;
  }
  const std::vector<Area> areas = sliderAreas(*files);
  size_t placed = 0;
  size_t swapped = 0;
  for (const Area& area : areas) {
    INFO("area " << area.id);
    World w(*files);
    if (!w.load(*files, area)) continue;
    PasserSystem& ps = w.passers;
    if (ps.traffic()[0].slot < 0 || !(ps.slots()[static_cast<size_t>(ps.traffic()[0].slot)].flags & PasserSystem::Active)) continue;
    preparePlayer(w.host.player_, *files, w.spotOnSliderRoad(0));
    const formats::OptFile& opt = *ps.file();
    for (size_t n = 0; n < opt.nodes.size() - opt.slidersBegin; ++n) {
      World v(*files);
      REQUIRE(v.load(*files, area));
      preparePlayer(v.host.player_, *files, v.spotOnSliderRoad(n));
      PasserSystem& p = v.passers;
      const int slotBefore = p.traffic()[0].slot;
      if (!p.performSceneAreaTransition(v.spotOnSliderRoad(n))) continue;
      REQUIRE(p.cameraObjectIndex() == 0);
      const PasserSystem::Slot* s = p.cameraSlot();
      REQUIRE(s != nullptr);
      CHECK((s->flags & PasserSystem::Active) != 0);
      CHECK((s->flags & PasserSystem::Backward) == 0);
      CHECK(std::isfinite(s->visual[0]));
      CHECK(std::isfinite(s->position[0]));
      CHECK(p.listFaults == 0);
      if (p.traffic()[0].slot == slotBefore) {
        ++placed;
        // Placed on the segment: at its start, on its first point, before the target node.
        CHECK(s->pointIndex == 1);
        const formats::OptNode& node = opt.nodes[static_cast<size_t>(s->node)];
        CHECK(s->position == node.position);
        CHECK(s->from == node.position);
        CHECK(p.nodeHead(s->node) == s->listNode);
      } else {
        ++swapped;
        // Swapped with the car that held it: the car took its slot.
        bool exchanged = false;
        for (int i = 1; i < PasserSystem::kTrafficCount; ++i) exchanged = exchanged || p.traffic()[static_cast<size_t>(i)].slot == slotBefore;
        CHECK(exchanged);
        CHECK(s->owner == 0);
        CHECK(p.slots()[static_cast<size_t>(slotBefore)].owner != 0);
      }
      v.run(120);
      CHECK(p.listFaults == 0);
    }
  }
  MESSAGE(placed << " placements on the segment, " << swapped << " slot swaps");
  CHECK(placed + swapped >= 1);
}

TEST_CASE("Slider: player on a special object slows the approaching vehicle") {
  const GameFiles* files = gameFiles();
  if (!files) {
    MESSAGE("OMIKRON_GAME_DIR not set: test skipped");
    return;
  }
  const std::vector<Area> areas = sliderAreas(*files);
  REQUIRE(!areas.empty());
  // Two identical worlds, one with the player on a special object and a vehicle driving at full speed towards him: its speed
  // never exceeds the one without special object, and drops to 256 at the lowest.
  World a(*files), b(*files);
  REQUIRE(a.load(*files, areas.front()));
  REQUIRE(b.load(*files, areas.front()));
  const PasserSystem::Slot& car = a.passers.slots()[static_cast<size_t>(a.passers.traffic()[1].slot)];
  a.host.player_.position = car.visual;
  b.host.player_.position = car.visual;
  a.host.special = true;
  float maxA = 0, maxB = 0;
  for (int i = 0; i < 600; ++i) {
    a.run(1);
    b.run(1);
    maxA = std::max(maxA, a.passers.slots()[static_cast<size_t>(a.passers.traffic()[1].slot)].width);
    maxB = std::max(maxB, b.passers.slots()[static_cast<size_t>(b.passers.traffic()[1].slot)].width);
    CHECK(std::isfinite(a.passers.slots()[static_cast<size_t>(a.passers.traffic()[1].slot)].width));
  }
  CHECK(maxA <= maxB);
  CHECK(a.passers.onSpecialObject);
}

TEST_CASE("Slider: a car at the target spot swaps its slot with the slider") {
  const GameFiles* files = gameFiles();
  if (!files) {
    MESSAGE("OMIKRON_GAME_DIR not set: test skipped");
    return;
  }
  const std::vector<Area> areas = sliderAreas(*files);
  size_t swaps = 0;
  for (const Area& area : areas) {
    INFO("area " << area.id);
    World probe(*files);
    if (!probe.load(*files, area)) continue;
    const formats::OptFile& opt = *probe.passers.file();
    for (size_t n = opt.slidersBegin; n < opt.nodes.size() && swaps < 3 * areas.size(); ++n) {
      const formats::OptNode& node = opt.nodes[n];
      if (static_cast<int8_t>(node.pointCount) < 2) continue;
      World w(*files);
      REQUIRE(w.load(*files, area));
      PasserSystem& ps = w.passers;
      if (ps.traffic()[0].slot < 0 || ps.traffic()[2].slot < 0 || !(ps.slots()[static_cast<size_t>(ps.traffic()[0].slot)].flags & PasserSystem::Active)) continue;
      preparePlayer(w.host.player_, *files, node.position);
      // Car 2 is placed at the segment start, on the first point; the target is on the second segment: the nearest point is the
      // second (index 1), not yet passed by the car.
      const int carSlot = ps.traffic()[2].slot;
      PasserSystem::Slot& car = const_cast<PasserSystem::Slot&>(ps.slots()[static_cast<size_t>(carSlot)]);
      car.visual = node.position;
      car.node = static_cast<int>(n);
      car.pointIndex = 1;
      const formats::Vec3& s0 = opt.points[static_cast<size_t>(node.firstPoint)].vector;
      const formats::Vec3& s1 = opt.points[static_cast<size_t>(node.firstPoint) + 1].vector;
      const Vec3 target = {node.position[0] + s0[0] + 0.5f * s1[0], node.position[1] + s0[1] + 0.5f * s1[1], node.position[2] + s0[2] + 0.5f * s1[2]};
      const int sliderSlot = ps.traffic()[0].slot;
      if (!ps.performSceneAreaTransition(target)) continue;
      if (ps.traffic()[0].slot != carSlot) continue;  // another segment was closer: nothing to check here
      ++swaps;
      // The slider took the car's slot and vice versa; each keeps its model.
      CHECK(ps.traffic()[2].slot == sliderSlot);
      CHECK(ps.slots()[static_cast<size_t>(carSlot)].owner == 0);
      CHECK(ps.slots()[static_cast<size_t>(sliderSlot)].owner == 2);
      CHECK(ps.cameraObjectIndex() == 0);
      CHECK(ps.cameraState() == PasserSystem::Called);
      CHECK(ps.slots()[static_cast<size_t>(carSlot)].speed == 256.0f);
      CHECK(ps.slots()[static_cast<size_t>(carSlot)].collisionIndex >= 0);
      CHECK(ps.slots()[static_cast<size_t>(sliderSlot)].collisionIndex >= 0);
      CHECK(ps.listFaults == 0);  // the swap leaves the lists alone: each keeps its slot's link
    }
  }
  MESSAGE(swaps << " slot swaps");
  CHECK(swaps >= 1);
}

TEST_CASE("Slider: taken over in the new area without camera follow, it carries object 1") {
  const GameFiles* files = gameFiles();
  if (!files) {
    MESSAGE("OMIKRON_GAME_DIR not set: test skipped");
    return;
  }
  const std::vector<Area> areas = sliderAreas(*files);
  REQUIRE(areas.size() >= 2);
  World w(*files);
  REQUIRE(w.load(*files, areas[0]));
  PasserSystem& ps = w.passers;
  preparePlayer(w.host.player_, *files, w.spotOnSliderRoad(0));
  REQUIRE(ps.performSceneAreaTransition(w.spotOnSliderRoad(1)));
  ps.setCameraState(PasserSystem::Seated);
  ps.markCameraFollow(false);
  REQUIRE(w.load(*files, areas[1]));
  REQUIRE(ps.hasCameraObject());
  const PasserSystem::Slot* slot = ps.cameraSlot();
  REQUIRE(slot != nullptr);
  // `CreateTrafficObject`: object 2 of the new area's block, then the `MarkObjectAsCameraTarget` toggle (slot without bit 0x200).
  CHECK(slot->cameraModel);
  const auto list = ps.renderInstances();
  const PasserSystem::RenderInstance* r = cameraInstance(list, ps);
  REQUIRE(r != nullptr);
  CHECK(r->model == slot->skin->roots[0]);
  CHECK(!r->lodChain);
}

TEST_CASE("Slider: manual driving (Manual button): start, accelerate, turn, brake, get off") {
  const GameFiles* files = gameFiles();
  if (!files) {
    MESSAGE("OMIKRON_GAME_DIR not set: test skipped");
    return;
  }
  const std::vector<Area> areas = sliderAreas(*files);
  size_t drives = 0;
  for (const Area& area : areas) {
    INFO("area " << area.id << " " << area.data->paths);
    World w(*files);
    if (!w.load(*files, area)) continue;
    PasserSystem& ps = w.passers;
    if (ps.slideSkins().empty() || ps.traffic()[0].slot < 0 || !(ps.slots()[static_cast<size_t>(ps.traffic()[0].slot)].flags & PasserSystem::Active)) continue;
    Perso& player = w.host.player_;
    preparePlayer(player, *files, w.spotOnSliderRoad(0));
    REQUIRE(ps.performSceneAreaTransition(w.spotOnSliderRoad(1)));
    for (int frame = 0; frame < 20000 && ps.cameraState() != PasserSystem::Parked; ++frame) w.run(1);
    REQUIRE(ps.cameraState() == PasserSystem::Parked);
    const PasserSystem::Slot* slot = ps.cameraSlot();
    const Vec3 axis = {slot->matrix[0], slot->matrix[1], slot->matrix[2]};
    player.position = {slot->visual[0] - axis[0] * 80.0f, slot->visual[1] + 33.149605f - axis[1] * 80.0f, slot->visual[2] - axis[2] * 80.0f};
    REQUIRE(ps.boardSlider(player));
    REQUIRE(ps.enterSlider());
    player.state = PersoState::CameraFollow;  // `EnterSliderInterfaceMode`: slider screen, player paused

    SliderDrive drive(ps, w.host);
    uint32_t keys = 0;
    int hidden = 0;
    drive.inputs = [&] { return keys; };
    drive.hidePlayerModel = [&](Perso&) { ++hidden; };
    const bool modelBefore = ps.cameraSlot()->cameraModel;
    const Vec3 start = ps.cameraSlot()->visual;
    REQUIRE(drive.start());
    CHECK(drive.enabled());
    CHECK(hidden == 1);
    CHECK(ps.cameraState() == PasserSystem::DoorOpen);
    CHECK(drive.state().savedInstanceState == PasserSystem::Boarded);
    CHECK(drive.state().savedPlayerState == PersoState::CameraFollow);
    CHECK(ps.cameraSlot()->cameraModel != modelBefore);
    CHECK((ps.cameraSlot()->flags & PasserSystem::CameraMarked) != 0);
    CHECK(ps.followPosition == start);
    CHECK(drive.state().posX == start[0]);
    CHECK(drive.state().followY == start[1]);
    // Flat ground 100 below the start, all lane (name starting with "X"): `UpdateAutoCamera` corrects nothing, no sidewalk ("O")
    // or passer; no wall (`segment` unset).
    const float ground = start[1] + 100.0f;
    drive.pick = [&](float, float y, float, SliderDrive::Ground& g) {
      g.distance = ground - y;
      g.name = "Xroute";
      return true;
    };

    // Accelerate (4): speed rises to its limit (quadratic drag), the vehicle moves along -(sin yaw, cos yaw), player and camera
    // object follow, the camera follows the object (mode 8).
    keys = 4;
    for (int frame = 0; frame < 120; ++frame) {
      drive.update(1.0f);
      w.run(1);
    }
    const SliderDrive::State& s = drive.state();
    CHECK(s.speed > 30.0f);
    CHECK(s.speed < 45.0f);
    CHECK(std::fabs(s.followY - (ground - 30.75f)) < 0.5f);  // moving, flight height settles 30.75 above the ground
    const double moved = std::hypot(static_cast<double>(s.posX) - start[0], static_cast<double>(s.posZ) - start[2]);
    CHECK(moved > 500.0);
    const double along = -((s.posX - start[0]) * std::sin(s.yaw * 0.017453292519943295) + (s.posZ - start[2]) * std::cos(s.yaw * 0.017453292519943295));
    CHECK(along == doctest::Approx(moved).epsilon(0.01));
    const PasserSystem::Slot* cs = ps.cameraSlot();
    CHECK(cs->visual == Vec3{s.posX, s.followY + 33.149605f, s.posZ});
    CHECK(cs->localPosition == Vec3{s.posX, s.followY, s.posZ});
    CHECK(std::hypot(cs->direction[0], cs->direction[2]) == doctest::Approx(196.85039));
    CHECK(player.position == Vec3{s.posX, s.followY + 10.0f, s.posZ});
    CHECK(ps.cameraState() == PasserSystem::DoorOpen);
    REQUIRE(!w.host.requests.empty());
    CHECK(w.host.requests.back().mode == 8);
    CHECK(w.host.requests.back().persoIndex == PasserSystem::kObjectRef + ps.cameraObjectIndex());

    // Turning right (2) while moving: yaw turns, roll leans up to 11 degrees; released, it goes back to 0.
    const float yaw0 = s.yaw;
    keys = 4 | 2;
    for (int frame = 0; frame < 20; ++frame) drive.update(1.0f);
    CHECK(s.yaw != yaw0);
    CHECK(s.roll == 11.0f);
    keys = 4;
    for (int frame = 0; frame < 20; ++frame) drive.update(1.0f);
    CHECK(s.roll == 0.0f);

    // Back (0x20) at full speed: nothing.
    keys = 0x20;
    drive.update(1.0f);
    CHECK(drive.enabled());

    // Lanes (`UpdateAutoCamera`): only a 150-wide band on each side of the path is lane, the rest is off-lane ("M"); steering
    // right, the vehicle is held near the band.
    {
      const double a0 = s.yaw * 0.017453292519943295;
      const double fx = -std::sin(a0), fz = -std::cos(a0);
      const double x0 = s.posX, z0 = s.posZ;
      const auto lateral = [&](double x, double z) { return (x - x0) * fz - (z - z0) * fx; };
      drive.pick = [&](float x, float y, float z, SliderDrive::Ground& g) {
        g.distance = ground - y;
        g.name = std::fabs(lateral(x, z)) < 150.0 ? "Xroute" : "Mtrottoir";
        return true;
      };
      keys = 4 | 2;
      double worst = 0.0;
      bool corrected = false;
      for (int frame = 0; frame < 120; ++frame) {
        drive.update(1.0f);
        worst = std::max(worst, std::fabs(lateral(s.posX, s.posZ)));
        corrected = corrected || s.autoOffX != 0.0f || s.autoOffZ != 0.0f;
      }
      MESSAGE("lane: max lateral offset " << worst << ", speed " << s.speed);
      CHECK(corrected);
      CHECK(worst < 250.0);
    }
    // Walls (`ComputeCameraObstruction`): a flat wall 400 ahead, perpendicular to motion; the vehicle does not cross it.
    {
      drive.pick = [&](float, float y, float, SliderDrive::Ground& g) {
        g.distance = ground - y;
        g.name = "Xroute";
        return true;
      };
      const double a0 = s.yaw * 0.017453292519943295;
      const double nx = -std::sin(a0), nz = -std::cos(a0);
      const double wx = s.posX + nx * 400.0, wz = s.posZ + nz * 400.0;
      const auto side = [&](double x, double z) { return (x - wx) * nx + (z - wz) * nz; };
      size_t traced = 0;
      drive.segment = [&](const Vec3& a, const Vec3& b, Vec3& hit) {
        ++traced;
        const double da = side(a[0], a[2]), db = side(b[0], b[2]);
        if ((da < 0.0) == (db < 0.0)) return false;
        const double t = da / (da - db);
        hit = {static_cast<float>(a[0] + (b[0] - a[0]) * t), a[1], static_cast<float>(a[2] + (b[2] - a[2]) * t)};
        return true;
      };
      keys = 4;
      double deepest = -1e9;
      for (int frame = 0; frame < 150; ++frame) {
        drive.update(1.0f);
        deepest = std::max(deepest, side(s.posX, s.posZ));
      }
      MESSAGE("wall: max depth past the wall " << deepest << ", speed " << s.speed << ", segments " << traced);
      CHECK(traced > 0);
      CHECK(deepest < 0.0);
      drive.segment = nullptr;
    }

    // Brake (8) to a stop, then get off.
    keys = 8;
    for (int frame = 0; frame < 400 && std::fabs(s.speed) >= 10.0f; ++frame) drive.update(1.0f);
    REQUIRE(std::fabs(s.speed) < 10.0f);
    const size_t before = w.host.requests.size();
    keys = 0x20;
    drive.update(1.0f);
    CHECK(!drive.enabled());
    CHECK(s.speed == 0.0f);
    CHECK(ps.cameraSlot()->visual[1] == doctest::Approx(ground));  // vehicle on the ground (`UpdateCameraFollow` runs once more after, without effect on it)
    CHECK(player.state == PersoState::PathMove);  // `SeatPlayerInSlider`: track 0x3D (getting out of the vehicle)
    CHECK(ps.cameraState() == PasserSystem::Leaving);
    CHECK(ps.cameraSlot()->cameraModel == modelBefore);
    REQUIRE(w.host.requests.size() > before);
    CHECK(w.host.requests.back().mode == 0x11);
    CHECK(w.host.requests.back().transition == 60.0f);
    CHECK(w.host.requests.back().persoIndex == w.host.active);
    ++drives;
    break;
  }
  CHECK(drives == 1);
}
