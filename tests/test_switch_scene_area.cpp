#include <doctest/doctest.h>

#include <cstdlib>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>

#include "core/game_files.h"
#include "game/game_session.h"
#include "game/scene_slots.h"
#include "render/model_pages.h"
#include "render/world_scene.h"

using namespace omikron::game;
namespace render = omikron::render;

// `SwitchSceneArea` (0x40e630), area-change branch, checked against the decompilation on real game data: a save (the
// installation's, or the session 3 save when traces are available) is loaded, a destination in ANOTHER area is enabled, and
// `switchSceneArea` must load that area in place of both slots, reattach the player and switch.

namespace {

struct Loaded {
  std::unique_ptr<omikron::GameFiles> files;
  std::unique_ptr<GameSession> session;
  bool ran = false;
};

// A session with a loaded player: the first save slot whose loading yields an Active player.
Loaded loadPlayer() {
  Loaded out;
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (gameDir == nullptr) return out;
  out.files = std::make_unique<omikron::GameFiles>(gameDir);
  auto created = GameSession::create(*out.files);
  REQUIRE(created.ok());
  out.session = std::move(created.value());
  GameSession& g = *out.session;
  if (const char* traces = std::getenv("OMIKRON_ORACLE_TRACES")) {
    const std::filesystem::path save = std::filesystem::path(traces) / "Session 3" / "GAMES-session3";
    if (std::filesystem::exists(save)) g.setSaveFile(save);
  }
  g.start();
  for (int slot : {2, 1, 3, 4, 5}) {
    g.loop().scenario().pendingScenarioId = slot;
    for (int i = 0; i < 4; ++i) g.frame();
    if (g.persos().player() != nullptr) {
      out.ran = true;
      break;
    }
  }
  return out;
}

}  // namespace

TEST_CASE("SwitchSceneArea: area change loads the destination in place of both slots and reattaches the player") {
  Loaded l = loadPlayer();
  if (!l.ran) {
    MESSAGE("OMIKRON_GAME_DIR not set or no loadable save: area change skipped");
    return;
  }
  GameSession& g = *l.session;
  REQUIRE(g.errors().empty());
  Perso* player = g.persos().player();
  REQUIRE(player != nullptr);
  const int playerSlot = g.persos().activeSceneIndex;
  const uint32_t startArea = g.slots().slot(g.slots().activeSlot).areaId;

  // First destination in another area whose shortkey exists in its area (`IAM\AREA`); its rank among enabled destinations is
  // what `SwitchSceneArea` counts.
  const auto& destinations = g.global().destinations;
  int rank = -1, wanted = -1;
  for (size_t i = 0; i < destinations.size() && wanted < 0; ++i) {
    // Area 0 is the intro: its entry script loads another within frames.
    if (destinations[i].area == static_cast<int16_t>(startArea) || destinations[i].area < 1) continue;
    wanted = static_cast<int>(i);
  }
  REQUIRE(wanted >= 0);
  g.world().scenario().setAddressEnabled(destinations[static_cast<size_t>(wanted)].address, true);
  rank = 0;
  for (int i = 0; i < wanted; ++i) {
    const auto enabled = g.world().scenario().isAddressEnabled(destinations[static_cast<size_t>(i)].address);
    if (enabled.ok() && enabled.value()) ++rank;
  }
  const uint32_t destinationArea = static_cast<uint32_t>(destinations[static_cast<size_t>(wanted)].area);
  const auto controlBefore = player->ctl;

  // State the area change must undo: another area in the inactive slot (neighbour), a stray tag context in the pool, active
  // scenario blocks.
  uint32_t otherArea = kNoArea;
  for (const auto& d : destinations) {
    if (d.area >= 1 && static_cast<uint32_t>(d.area) != startArea && static_cast<uint32_t>(d.area) != destinationArea) {
      otherArea = static_cast<uint32_t>(d.area);
      break;
    }
  }
  REQUIRE(otherArea != kNoArea);
  REQUIRE_FALSE(g.slots().loadArea(otherArea, 1).has_value());
  for (int guard = 0; guard < 16; ++guard) {
    const auto done = g.slots().loadSlotAsync(1);
    REQUIRE(done.ok());
    if (done.value()) break;
  }
  REQUIRE(g.graph().findEntry(otherArea) >= 0);
  const std::vector<uint8_t> code(16, 0);
  const omikron::vm::TagContext* stray = g.vm().createContext(5, code, 0);  // a scene no slot owns: only `ClearTagContextPool` removes it
  REQUIRE(stray != nullptr);
  // Found by scene, not by address: a context created by the destination load can reuse the freed context's address.
  const auto strayContexts = [&g] {
    size_t n = 0;
    for (size_t i = 0; i < omikron::vm::kTagPoolSize; ++i) {
      const omikron::vm::TagContext* c = g.vm().context(i);
      n += c != nullptr && c->sceneSlot == 5;
    }
    return n;
  };
  REQUIRE(strayContexts() == 1);
  g.zones().blocks.activeCount = 3;
  g.vm().activeScriptDepth = 2;

  Vec3 position = {};
  const int record = g.switchSceneArea(rank, &position);
  CHECK(g.errors().empty());
  // The destination area is in the active slot, the other slot is empty, loading is done.
  CHECK(g.slots().slot(g.slots().activeSlot).areaId == destinationArea);
  CHECK(g.slots().slot(1 - g.slots().activeSlot).areaId == kNoArea);
  CHECK(g.slots().loadStep == 0);
  CHECK(g.slots().activeSlot == 0);
  CHECK(g.slots().previousAreaId == static_cast<int32_t>(destinationArea));
  // The destination's shortkey exists in the newly loaded area: the lookup happens after loading.
  CHECK(record >= PasserSystem::kShortKeyRef);
  // The neighbour area, the stray context and the scenario blocks are gone.
  CHECK(g.graph().findEntry(otherArea) < 0);
  CHECK(strayContexts() == 0);
  CHECK(g.zones().blocks.activeCount == 0);
  CHECK(g.vm().activeScriptDepth == 0);
  // The player stays the player, attached to the chain head, in state 7 (CameraFollow) with the same previous state, no
  // script, its driver restarted.
  player = g.persos().player();
  REQUIRE(player != nullptr);
  CHECK(g.persos().activeSceneIndex == playerSlot);
  CHECK(player->state == PersoState::CameraFollow);
  CHECK(player->prevState == PersoState::CameraFollow);
  CHECK(player->active == 2);
  CHECK(player->root >= 0);
  CHECK(player->entry >= 0);
  CHECK(g.graph().entry(player->entry).areaId == destinationArea);
  CHECK(player->control != nullptr);
  CHECK(player->ctl == controlBefore);
  // The scene chain holds only the new area; the starting area's tag contexts are gone.
  CHECK(g.graph().chain().size() == 1);
  CHECK(g.graph().chain().front() == destinationArea);
  CHECK(g.graph().findEntry(startArea) < 0);
  // A second request for a destination in the SAME area loads nothing: player, slots and previous area stay, the lookup
  // returns the same shortkey.
  const int playerEntry = g.persos().player()->entry;
  const uint32_t chain = g.graph().chain().front();
  Vec3 again = {};
  CHECK(g.switchSceneArea(rank, &again) == record);
  CHECK(again == position);
  CHECK(g.slots().slot(g.slots().activeSlot).areaId == destinationArea);
  CHECK(g.slots().slot(1 - g.slots().activeSlot).areaId == kNoArea);
  CHECK(g.persos().player()->entry == playerEntry);
  CHECK(g.graph().chain().front() == chain);
  CHECK(g.errors().empty());
  // The game keeps running without errors, the player in state 7 until something returns it to Active.
  for (int i = 0; i < 5; ++i) g.frame();
  CHECK(g.errors().empty());
  CHECK(g.persos().player() != nullptr);
}

// `UpdatePersoList`, then the player's root node bound to the slider: between freeing the old area's crowd (`FreePersoControl`)
// and the new area's crowd taking over, the camera object is the `g_CameraSceneNode` copy (`kSavedCamera`, outside the traffic
// array). Indexing traffic with it (40) crashed the engine.
TEST_CASE("updateCrowd: player bound to the slider follows the camera object copy during an area change") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  const char* traces = std::getenv("OMIKRON_ORACLE_TRACES");
  if (gameDir == nullptr || traces == nullptr) {
    MESSAGE("OMIKRON_GAME_DIR or OMIKRON_ORACLE_TRACES not set: test skipped");
    return;
  }
  // Slot 12: Anekbah street (area 0), with its sliders.
  const std::filesystem::path save = std::filesystem::path(traces) / "Session 5" / "GAMES";
  if (!std::filesystem::exists(save)) {
    MESSAGE("session 5 save missing: test skipped");
    return;
  }
  omikron::GameFiles files(gameDir);
  auto created = GameSession::create(files);
  REQUIRE(created.ok());
  GameSession& g = *created.value();
  g.setSaveFile(save);
  g.start();
  PasserSystem& ps = g.passers();
  int slider = -1;
  bool requested = false;
  for (int frame = 0; frame < 900 && slider < 0; ++frame) {
    if (!requested) requested = g.loadSlotFromStartMenu(12);  // like `--slot 12`
    g.frame();
    if (!requested || g.persos().player() == nullptr || g.slots().slot(g.slots().activeSlot).areaId != 0) continue;
    for (int i = 0; i < PasserSystem::kTrafficCount && slider < 0; ++i) {
      const auto& t = ps.traffic()[static_cast<size_t>(i)];
      if (t.isSlider == 1 && t.slot >= 0) slider = i;
    }
  }
  REQUIRE(slider >= 0);
  ps.setCameraObject(slider);
  ps.freePersoControl();  // the area's crowd is freed, the camera object survives as a copy
  REQUIRE(ps.cameraObjectIndex() == PasserSystem::kSavedCamera);
  const PasserSystem::Slot* saved = ps.cameraSlot();
  REQUIRE(saved != nullptr);
  Perso* player = g.persos().player();
  REQUIRE(player != nullptr);
  Mat3 marker{};
  marker.fill(7.0f);
  player->boundMatrix = marker;  // bound to the slider (`SetObjectWorldMatrix(root, GetObjectMatrix(slider))`)
  g.frame();
  player = g.persos().player();
  REQUIRE(player != nullptr);
  REQUIRE(ps.cameraObjectIndex() == PasserSystem::kSavedCamera);
  REQUIRE(player->boundMatrix.has_value());
  CHECK(*player->boundMatrix == ps.cameraSlot()->matrix);
  // The copy is drawn (attached to the active scene) with the copied slot's model, position and matrix.
  const auto hosted = ps.hostedInstances(g.graph().entry(g.graph().activeEntry()).areaId, true, [](uint32_t) { return true; });
  REQUIRE(hosted.size() == 1);
  const auto inst = std::optional<PasserSystem::RenderInstance>(hosted.front());
  CHECK(inst->slot == PasserSystem::kSlotCount);
  CHECK(inst->skin != nullptr);
  CHECK(inst->skin->tree != nullptr);
  CHECK(inst->model >= 0);
  CHECK(inst->matrix == &ps.cameraSlot()->matrix);
  CHECK(inst->position == ps.cameraSlot()->localPosition);
  ps.setInstanceSeen(inst->slot, true);  // rendering marks the instance seen: the copy, not a traffic slot
  CHECK(ps.cameraSlot()->seen);

  // Active scene render with the camera above and behind the copy: the slider is drawn (its triangles go away without a camera
  // object).
  render::ModelPages pages(files);
  GameSceneSource source(files);
  const int active = g.graph().activeEntry();
  REQUIRE(active >= 0);
  auto area = source.area(g.graph().entry(active).areaId);
  REQUIRE(area.ok());
  const Vec3 at = ps.cameraSlot()->localPosition;
  render::SceneView view;
  const float eye[3] = {at[0] + 300.0f, at[1] - 300.0f, at[2] + 300.0f};
  for (int k = 0; k < 3; ++k) {
    view.cameraPosition[k] = eye[k];
    view.cameraTarget[k] = at[static_cast<size_t>(k)];
  }
  view.fov = 80.0f;
  render::DrawListSettings dls;
  dls.screenWidth = 1280;
  const auto triangles = [&] {
    const render::WorldEntryFrame w = render::buildWorldEntryFrame(g, active, *area.value(), view, dls, render::EnvironmentAnimation{}, [&](const omikron::formats::ThreeDoModel& m) { return pages.materials(m); });
    REQUIRE(w.ok);
    size_t n = 0;
    for (const auto& b : w.batches) n += b.vertices.size() / 3;
    return n;
  };
  const size_t withSlider = triangles();
  ps.setCameraObject(-1);
  const size_t without = triangles();
  MESSAGE("active scene triangles: " << withSlider << " with the slider copy, " << without << " without");
  CHECK(withSlider > without);
  CHECK(g.errors().empty());
}

TEST_CASE("Manual driving: slider stays drawn through the Anekbah -> Qalisar tunnel") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  const char* traces = std::getenv("OMIKRON_ORACLE_TRACES");
  if (gameDir == nullptr || traces == nullptr) {
    MESSAGE("OMIKRON_GAME_DIR or OMIKRON_ORACLE_TRACES not set: test skipped");
    return;
  }
  const std::filesystem::path save = std::filesystem::path(traces) / "Session 5" / "GAMES";
  if (!std::filesystem::exists(save)) {
    MESSAGE("session 5 save missing: test skipped");
    return;
  }
  omikron::GameFiles files(gameDir);
  auto created = GameSession::create(files);
  REQUIRE(created.ok());
  GameSession& g = *created.value();
  g.setSaveFile(save);
  g.start();
  PasserSystem& ps = g.passers();
  int slider = -1;
  bool requested = false;
  for (int frame = 0; frame < 900 && slider < 0; ++frame) {
    if (!requested) requested = g.loadSlotFromStartMenu(12);
    g.frame();
    if (!requested || g.persos().player() == nullptr || g.slots().slot(g.slots().activeSlot).areaId != 0) continue;
    for (int i = 0; i < PasserSystem::kTrafficCount && slider < 0; ++i) {
      const auto& t = ps.traffic()[static_cast<size_t>(i)];
      if (t.isSlider == 1 && t.slot >= 0) slider = i;
    }
  }
  REQUIRE(slider >= 0);
  ps.setCameraObject(slider);
  SliderDrive& drive = g.sliderDrive();
  REQUIRE(drive.start());
  SliderDrive::State& st = drive.state();
  const char* sx = std::getenv("OMIKRON_TUNNEL_X");
  st.posX = sx ? static_cast<float>(std::atof(sx)) : 5800.0f;
  st.posZ = -9470.0f;
  st.yaw = 270.0f;  // toward +X
  drive.inputs = [] { return 4u; };  // forward
  render::ModelPages pages(files);
  GameSceneSource source(files);
  int hidden = 0;
  std::string last;
  for (int frame = 0; frame < 2500; ++frame) {
    g.frame();
    // Like `GameView::prepareScenes`: chain entries, last first, each seen by the published camera.
    const PasserSystem::Slot* cs = ps.cameraSlot();
    if (cs == nullptr) {
      MESSAGE("frame " << frame << ": no camera object left");
      break;
    }
    const_cast<PasserSystem::Slot*>(cs)->seen = false;
    const Vec3 at = cs->localPosition;
    std::string chainText;
    int submitted = 0;
    for (auto it = g.graph().chain().rbegin(); it != g.graph().chain().rend(); ++it) {
      int e = -1;
      for (int i = 0; i < 2; ++i)
        if (g.graph().entry(i).state != 0 && g.graph().entry(i).areaId == *it) e = i;
      chainText += std::to_string(*it) + (e < 0 ? "?" : "") + " ";
      if (e < 0 || !g.graph().entry(e).hasNodes) continue;
      auto area = source.area(*it);
      if (!area.ok()) continue;
      render::SceneView view;
      for (int k = 0; k < 3; ++k) {
        view.cameraPosition[k] = at[static_cast<size_t>(k)] + (k == 0 ? -300.0f : k == 1 ? -200.0f : 0.0f);  // behind and above the slider (no game camera is published without a window)
        view.cameraTarget[k] = at[static_cast<size_t>(k)];
      }
      view.fov = 80.0f;
      render::DrawListSettings dls;
      dls.screenWidth = 1280;
      const render::WorldEntryFrame w = render::buildWorldEntryFrame(g, e, *area.value(), view, dls, render::EnvironmentAnimation{}, [&](const omikron::formats::ThreeDoModel& m) { return pages.materials(m); });
      if (!w.ok) continue;
      // How many times this scene submits the camera object: with the crowd (crowd scene, instance not attached elsewhere) or
      // among the instances attached to the scene.
      const int camSlot = ps.cameraObjectIndex() == PasserSystem::kSavedCamera ? PasserSystem::kSlotCount : ps.traffic()[static_cast<size_t>(ps.cameraObjectIndex())].slot;
      const auto loaded = [&](uint32_t a) { return g.graph().findEntry(a) >= 0; };
      for (const auto& inst : ps.hostedInstances(*it, e == g.graph().activeEntry(), loaded)) submitted += inst.slot == camSlot;
      if (g.graph().entry(e).pathsLoaded)
        for (const auto& inst : ps.renderInstances()) submitted += inst.slot == camSlot;
    }
    cs = ps.cameraSlot();
    std::ostringstream line;
    line << "cam " << ps.cameraObjectIndex() << " seen " << cs->seen << " submitted " << submitted << " chain " << chainText << "active " << g.graph().activeEntry() << " entries";
    for (int i = 0; i < 2; ++i) line << " [" << g.graph().entry(i).areaId << " s" << int(g.graph().entry(i).state) << " p" << g.graph().entry(i).pathsLoaded << " n" << g.graph().entry(i).hasNodes << "]";
    if (!cs->seen || submitted != 1) ++hidden;
    if (line.str() != last || !cs->seen) MESSAGE("frame " << frame << " x " << st.posX << " z " << st.posZ << " v " << st.speed << ": " << line.str());
    last = line.str();
    if (st.posX > 10400.0f) break;
  }
  CHECK(hidden == 0);
}
