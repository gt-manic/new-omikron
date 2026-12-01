#include <doctest/doctest.h>

#include <bit>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/animation_math.h"
#include "game/character_update.h"
#include "game/game_session.h"
#include "game/head_aim.h"
#include "perso_fixture.h"

using namespace omikron;
using namespace omikron::game;

// Character heads (`SetCharacterHeadAim` (0x468b50), step 8 of `UpdateAllCharacters`) and the Cutscene state
// (`UpdateCutsceneSequence` (0x466e70)).

namespace {

float bitsToFloat(const std::string& hex) { return std::bit_cast<float>(static_cast<uint32_t>(std::stoul(hex, nullptr, 16))); }
uint32_t floatBits(float v) { return std::bit_cast<uint32_t>(v); }

std::vector<std::vector<std::string>> goldenRows(const char* kind) {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/head_aim_golden.tsv");
  REQUIRE(in.good());
  std::vector<std::vector<std::string>> rows;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string> cells;
    std::istringstream cs(line);
    std::string cell;
    while (std::getline(cs, cell, '\t')) cells.push_back(cell);
    if (cells[0] == kind) rows.push_back(std::move(cells));
  }
  return rows;
}

// A model with a head: Racine -> Buste -> Tete (a `Tete` node like the game's: `UTete`, `ViTete`...).
formats::ThreeDoModel headRig() {
  formats::ThreeDoModel m;
  formats::Node root;
  root.name = "URacine";
  root.trackId = 0;
  root.parent = -1;
  root.triangleCount = 4;
  root.firstChild = 1;
  formats::Node bust;
  bust.name = "UBuste";
  bust.trackId = 1;
  bust.parent = 0;
  bust.firstChild = 2;
  bust.restOffset[1] = -10.0f;
  formats::Node head;
  head.name = "UTete";
  head.trackId = 2;
  head.parent = 1;
  head.restOffset[1] = -8.0f;
  m.nodes = {root, bust, head};
  m.topNode = 0;
  return m;
}

}  // namespace

// The original machine code, executed: 454 `SetCharacterHeadAim` calls (arbitrary angles, limits, >= 180, negative, dt 0 to 16),
// bit for bit, and the three angles `BuildRotationMatrix` receives.
TEST_CASE("SetCharacterHeadAim: head angles match the original machine code bit for bit") {
  const auto rows = goldenRows("aim");
  REQUIRE(rows.size() > 400);
  for (const auto& r : rows) {
    Perso p;
    p.target = {bitsToFloat(r[1]), bitsToFloat(r[2]), bitsToFloat(r[3])};
    setCharacterHeadAim(p, bitsToFloat(r[4]), bitsToFloat(r[5]), bitsToFloat(r[6]));
    INFO("input ", r[1], " ", r[2], " target ", r[4], " ", r[5], " dt ", r[6]);
    CHECK(floatBits(p.target[0]) == std::stoul(r[7], nullptr, 16));
    CHECK(floatBits(p.target[1]) == std::stoul(r[8], nullptr, 16));
    CHECK(p.headMatrix == buildRotationMatrix(bitsToFloat(r[9]), bitsToFloat(r[10]), bitsToFloat(r[11])));
  }
}

// Step 8 of `UpdateAllCharacters` executed from 0x4687c8 to 0x4688dc: 405 cases (two in-game heads, arbitrary matrices and
// offsets, degenerate cases).
TEST_CASE("UpdateAllCharacters: look-at angles match the original machine code bit for bit") {
  const auto rows = goldenRows("look");
  REQUIRE(rows.size() > 400);
  for (const auto& r : rows) {
    Mat3 m;
    for (size_t k = 0; k < 9; ++k) m[k] = bitsToFloat(r[1 + k]);
    const formats::Vec3 head = {bitsToFloat(r[10]), bitsToFloat(r[11]), bitsToFloat(r[12])};
    const formats::Vec3 target = {bitsToFloat(r[13]), bitsToFloat(r[14]), bitsToFloat(r[15])};
    const HeadAimAngles a = headAimToward(m, head, target);
    INFO("head ", r[10], " ", r[11], " ", r[12], " target ", r[13], " ", r[14], " ", r[15]);
    CHECK(floatBits(a.angleX) == std::stoul(r[16], nullptr, 16));
    CHECK(floatBits(a.angleY) == std::stoul(r[17], nullptr, 16));
  }
}

// `UpdateCutsceneSequence` executed in full: the image rectangle for seven screens and ten sizes (image fits, overflows in
// width, height, both), flag 1 and priority 3.
TEST_CASE("UpdateCutsceneSequence: cutscene image rectangle matches the original machine code") {
  const auto rows = goldenRows("rect");
  REQUIRE(rows.size() == 140);
  for (const auto& r : rows) {
    const int w = std::stoi(r[1]), h = std::stoi(r[2]), sw = std::stoi(r[3]), sh = std::stoi(r[4]);
    std::vector<int> rec;
    std::istringstream rs(r[5]);
    std::string v;
    while (std::getline(rs, v, ',')) rec.push_back(std::stoi(v));
    REQUIRE(rec.size() == 12);
    INFO("image ", w, " x ", h, " screen ", sw, " x ", sh);
    CHECK(rec[0] == 0);
    CHECK(rec[1] == 0);
    CHECK(rec[3] == w);
    CHECK(rec[4] == h);
    const render::Ui2dRect d = cutsceneRect(w, h, sw, sh);
    CHECK(d.left == rec[6]);
    CHECK(d.top == rec[7]);
    CHECK(d.right == rec[9]);
    CHECK(d.bottom == rec[10]);
    CHECK(r[6] == "1");
    CHECK(r[7] == "3");
  }
}

// A model's `Tete` node gets the character's head matrix (pointer `+0x144`: `syncPose` copies it); looking at a target resets
// its local rotation to identity and gives the `headAimToward` angles computed on the model nodes.
TEST_CASE("UpdateAllCharacters: head node follows the head matrix, look-at starts from the pose") {
  persotest::PersoWorld w;
  w.models.models["HEAD.3DO"] = std::make_shared<formats::ThreeDoModel>(headRig());
  for (int slot : {2, 3}) {
    REQUIRE(w.persos.load(slot, "HEAD.3DO", 0));
    w.persos.setPosition(slot, {slot == 2 ? 0.0f : 30.0f, 0, slot == 2 ? 0.0f : -200.0f}, slot == 2 ? 0.0f : 180.0f);
    REQUIRE(w.persos.attach(slot));
  }
  Perso& p = w.persos.at(2);
  REQUIRE(p.parts[PartTete] >= 0);
  REQUIRE(p.parts[PartBuste] >= 0);
  CharacterHost host;
  CharacterUpdater up(w.persos, host);
  p.state = PersoState::Idle;
  p.target = {20.0f, 350.0f, 0.0f};
  up.update();  // no target: the head returns toward zero
  CHECK(p.target[0] == 17.5f);
  CHECK(p.target[1] == doctest::Approx(351.25f));
  SceneNodeTree& nodes = w.persos.entryNodes(p.homeEntry);
  SceneNode& head = nodes.node(p.parts[PartTete]);
  CHECK(head.hasExternal);
  CHECK(head.external == p.headMatrix);
  p.headMatrix = orientationMatrix(5, 6, 7);  // a pointer: the copy follows the character's matrix
  w.persos.syncPose(p);
  CHECK(head.external == p.headMatrix);
  w.persos.clearPartMatrix(2, PartTete);  // `SetObjectWorldMatrix(head, 0)`: the copy stops
  w.persos.syncPose(p);
  CHECK_FALSE(head.hasExternal);

  // Looking at character 3: the head local rotation (pose included) is identity again, the angles are those computed on the nodes.
  p.anim->pose().setLocalMatrix(static_cast<size_t>(p.parts[PartTete] - nodes.sceneBase(p.scene)), orientationMatrix(30, 0, 0));
  p.lookAtTarget = 3;
  p.target = {0, 0, 0};
  PersoSystem::HeadLookPose look;
  REQUIRE(w.persos.prepareHeadLook(2, 3, look));
  CHECK(head.localRotation == kIdentity3);
  CHECK(p.anim->pose().localMatrices()[static_cast<size_t>(p.parts[PartTete] - nodes.sceneBase(p.scene))] == kIdentity3);
  const HeadAimAngles expected = headAimToward(look.headRotation, look.headPosition, look.targetHeadPosition);
  CHECK(look.targetHeadPosition[2] == doctest::Approx(-200.0f));
  up.update();
  Perso probe;
  setCharacterHeadAim(probe, expected.angleX, expected.angleY, 1.0f);
  CHECK(p.target[0] == probe.target[0]);
  CHECK(p.target[1] == probe.target[1]);
  CHECK(head.hasExternal);
  // The target is straight ahead (-Z) and 30 units right: the head turns (nonzero Y angle); at the same height X stays zero.
  CHECK(expected.angleX == doctest::Approx(0.0f).epsilon(1e-6));
  CHECK(expected.angleY != 0.0f);
  // Target without a head node (empty slot): nothing.
  p.lookAtTarget = 50;
  const auto before = p.target;
  CHECK_FALSE(w.persos.prepareHeadLook(2, 50, look));
  up.update();
  CHECK(p.target == before);
}

// Cutscene state on a real session: `DisplayTagMessage` of a type 0x10 object (the `JONEKA` newspaper), the image copied to
// the screen until a new key arrives, then the end.
TEST_CASE("DisplayTagMessage / UpdateCutsceneSequence: a newspaper image ends on the first key") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: test skipped");
    return;
  }
  const GameFiles files(gameDir);
  std::unique_ptr<GameSession> session;
  for (int slot : {2, 1, 3, 4, 5, 0, 6, 7}) {
    auto created = GameSession::create(files);
    REQUIRE(created.ok());
    session = std::move(created.value());
    session->start();
    session->loadSaveNow(slot);
    for (int i = 0; i < 2; ++i) session->frame(1.0f);
    if (session->persos().player() != nullptr && session->errors().empty()) break;
    session.reset();
  }
  REQUIRE(session != nullptr);
  GameSession& g = *session;
  Perso& player = *g.persos().player();
  REQUIRE(player.state == PersoState::Active);
  player.prevState = PersoState::Active;
  CharacterGlobals& globals = g.characters().globals;

  const int32_t journal[] = {0x57};  // `JONEKA`, "Omikron News - 11 Nadim 7216", 386 x 290
  g.displayTagMessage(journal);
  CHECK(player.state == PersoState::Cutscene);
  CHECK(g.cutsceneImage().present);
  CHECK(g.cutsceneImage().name == "JONEKA");
  CHECK(g.messageImage() == "JONEKA");

  g.enableUiDrawing(true);
  globals.polledInput = 0;
  g.frame(1.0f);
  CHECK(player.state == PersoState::Cutscene);
  g.buildUiFrame();
  const render::Ui2dBlit* found = nullptr;
  int priority = -1;
  for (const render::Ui2dList::Command* c : g.uiList().ordered()) {
    if (const auto* b = std::get_if<render::Ui2dBlit>(&c->payload); b && b->image == g.cutsceneImageId()) found = b, priority = c->priority;
  }
  REQUIRE(found != nullptr);
  CHECK(priority == 3);
  CHECK(found->flags == 1);
  CHECK(found->src.right == 386);
  CHECK(found->src.bottom == 290);
  CHECK(found->dst.left == 0);
  CHECK(found->dst.top == 0);
  const auto [sw, sh] = std::pair{found->dst.right, found->dst.bottom};
  CHECK(sw > 0);
  CHECK(sh > 0);

  // A key (with no screen open the mask is zero, so a held key counts): the image is freed, the player gets its previous state
  // back, the game resumes.
  globals.gameActive = false;
  globals.polledInput = 0x10;
  g.frame(1.0f);
  CHECK(player.state == PersoState::Active);
  CHECK(globals.gameActive);
  CHECK(globals.inputButtonMask == 0);
  CHECK(g.cutsceneImage().freed);
  CHECK(g.cutsceneImage().present);  // the original keeps the pointer and the flag

  // A second message: the original frees the image a second time (error logged), the player goes back to Active.
  const size_t errors = g.errors().size();
  const int firstImage = g.cutsceneImageId();
  const int32_t other[] = {0x59};  // `TABNOTE`
  g.displayTagMessage(other);
  CHECK(g.errors().size() == errors + 1);
  CHECK(player.state == PersoState::Cutscene);
  CHECK(g.cutsceneImage().name == "TABNOTE");
  CHECK(g.cutsceneImageId() != firstImage);  // a new image id: host texture caches do not show the old newspaper
  CHECK_FALSE(g.cutsceneImage().freed);
}

// Opcode 0x5E `LoadTagBitmap` on a real session: `IMAGES\000012.BMP` (`%06lx.BMP`), `SuspendGameInput` (Cutscene state, previous
// state saved, driver without input, keys cleared, game inactive), the image copied to the screen, then the end on the first key
// (`UpdateCutsceneSequence`). Four area scripts use it (`corpus scripts --sites 0x5e`): area 56 @0x787 (image 18), area 76
// @0x2b12 and @0x2b1e (images 32 and 33), area 98 @0x14e3 (image 20, then `DisplayTagMessage` 522 shown over it).
TEST_CASE("LoadTagBitmap (0x5E): cutscene image by id ends on the first key") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: test skipped");
    return;
  }
  const GameFiles files(gameDir);
  std::unique_ptr<GameSession> session;
  for (int slot : {2, 1, 3, 4, 5, 0, 6, 7}) {
    auto created = GameSession::create(files);
    REQUIRE(created.ok());
    session = std::move(created.value());
    session->start();
    session->loadSaveNow(slot);
    for (int i = 0; i < 2; ++i) session->frame(1.0f);
    if (session->persos().player() != nullptr && session->errors().empty()) break;
    session.reset();
  }
  REQUIRE(session != nullptr);
  GameSession& g = *session;
  Perso& player = *g.persos().player();
  REQUIRE(player.state == PersoState::Active);
  CharacterGlobals& globals = g.characters().globals;
  globals.polledInput = 0x4;
  globals.keyTransitions = 0x4;
  globals.gameActive = true;

  const int32_t id[] = {0x12};
  g.loadTagBitmap(id);
  CHECK(player.state == PersoState::Cutscene);
  CHECK(player.prevState == PersoState::Active);
  CHECK(g.cutsceneImage().present);
  CHECK(g.cutsceneImage().name == "000012");
  CHECK_FALSE(g.cutsceneImage().fromMessage);
  CHECK(globals.inputButtonMask == 0x4);  // `g_dwInputButtonMask = g_dwPolledInputState`
  CHECK(globals.polledInput == 0);
  CHECK(globals.keyTransitions == 0);
  CHECK_FALSE(globals.gameActive);
  REQUIRE(player.control != nullptr);
  CHECK((player.control->flags & CharacterControl::kInputEnabled) == 0);

  g.enableUiDrawing(true);
  globals.polledInput = 0;
  g.frame(1.0f);
  CHECK(player.state == PersoState::Cutscene);
  g.buildUiFrame();
  const render::Ui2dBlit* found = nullptr;
  for (const render::Ui2dList::Command* c : g.uiList().ordered()) {
    if (const auto* b = std::get_if<render::Ui2dBlit>(&c->payload); b && b->image == g.cutsceneImageId()) found = b;
  }
  REQUIRE(found != nullptr);  // the image exists and is drawn
  CHECK(found->src.right > 0);
  CHECK(found->src.bottom > 0);

  globals.polledInput = 0x10;
  g.frame(1.0f);
  CHECK(player.state == PersoState::Active);
  CHECK(globals.gameActive);
  CHECK((player.control->flags & CharacterControl::kInputEnabled) != 0);
  CHECK(g.cutsceneImage().freed);

  // A second image: a new key (host texture caches), named after the id; -1 gives `ffffffff`.
  const int firstImage = g.cutsceneImageId();
  const int32_t other[] = {0x21};
  g.loadTagBitmap(other);
  CHECK(g.cutsceneImage().name == "000021");
  CHECK(g.cutsceneImageId() != firstImage);
  CHECK_FALSE(g.cutsceneImage().freed);
  const int32_t none[] = {-1};
  g.loadTagBitmap(none);
  CHECK(g.cutsceneImage().name == "ffffffff");
}

// End of `UpdateCutsceneSequence` against the machine code (`end` rows without screen 0x1F): the restored state,
// `g_bGameActive` (unchanged when the previous state is ScriptPause), the key mask.
TEST_CASE("UpdateCutsceneSequence: the end matches the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: test skipped");
    return;
  }
  const GameFiles files(gameDir);
  auto created = GameSession::create(files);
  REQUIRE(created.ok());
  GameSession& g = *created.value();
  g.start();
  for (int i = 0; i < 2; ++i) g.frame(1.0f);
  const int slot = 40;
  Perso& p = g.persos().at(slot);
  size_t checked = 0;
  for (const auto& r : goldenRows("end")) {
    if (r[3] != "0") continue;  // screen 0x1F present: drawing (see the rectangle case)
    p.state = PersoState::Cutscene;
    p.prevState = static_cast<PersoState>(std::stoi(r[1]));
    CharacterGlobals& globals = g.characters().globals;
    globals.keyTransitions = static_cast<uint32_t>(std::stoul(r[2], nullptr, 16));
    globals.inputButtonMask = 0x203F;
    globals.gameActive = false;
    g.updateCutscene(p);
    INFO("previous state ", r[1], " keys ", r[2]);
    CHECK(static_cast<int>(p.state) == std::stoi(r[4]));
    CHECK(globals.gameActive == (r[5] == "1"));
    CHECK(globals.inputButtonMask == std::stoul(r[6], nullptr, 16));
    CHECK(static_cast<int>(p.prevState) == std::stoi(r[7]));
    CHECK((r[8].find("FreeLoadedImage") != std::string::npos) == (globals.keyTransitions != 0));
    ++checked;
  }
  CHECK(checked == 18);
}
