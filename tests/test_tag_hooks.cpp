#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <vector>

#include "core/game_files.h"
#include "formats/iam_objects.h"
#include "game/game_session.h"

using namespace omikron;
using namespace omikron::game;

// Hooks on a real session: opcodes `0x7A` / `0x7B` (effect paths of the active bank), `0x46` (not counted as no-op when the
// screen opens), the scenario command `DisplayTextMessage` (`IAM\GLOBAL` message objects) and `SpawnAttachedScenarioObject` (`MDGUN`).

namespace {

struct Played {
  std::unique_ptr<GameFiles> files;
  std::unique_ptr<GameSession> session;
  bool ready = false;
  int slot = -1;  // the loaded slot
  Played() {
    const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
    if (!gameDir) return;
    files = std::make_unique<GameFiles>(gameDir);
    for (int slot : {2, 1, 3, 4, 5, 0, 6, 7}) {
      auto created = GameSession::create(*files);
      if (!created.ok()) return;
      session = std::move(created.value());
      session->start();
      session->loadSaveNow(slot);
      for (int i = 0; i < 2; ++i) session->frame(1.0f);
      if (session->persos().player() != nullptr && session->errors().empty()) {
        ready = true;
        this->slot = slot;
        return;
      }
    }
  }
};

void push16(std::vector<uint8_t>& code, int16_t v) {
  code.push_back(static_cast<uint8_t>(v & 0xFF));
  code.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

// Runs one opcode on the session VM in the execute pass (as `corpus support` does).
void runOpcode(GameSession& g, uint8_t opcode, std::initializer_list<int16_t> operands) {
  std::vector<uint8_t> code = {opcode};
  for (int16_t v : operands) push16(code, v);
  code.push_back(0x03);
  vm::TagVm& machine = g.vm();
  vm::TagContext* ctx = machine.createContext(0, code, 0);
  REQUIRE(ctx != nullptr);
  ctx->state = vm::kTagStateRunning;
  ctx->cursor = 0;
  ctx->mode = 2;
  machine.activeScriptDepth = 1;
  REQUIRE(machine.step(*ctx, vm::TagPass::Execute).ok());
  machine.freeContext(ctx);
}

const EffectSystem::PathInfo* pathById(const std::vector<EffectSystem::PathInfo>& paths, int id) {
  for (const auto& p : paths)
    if (p.id == id) return &p;
  return nullptr;
}

}  // namespace

// EnableTagPath (0x405570) / DisableTagPath (0x4055c0): `SetScenePathActiveById` on the active effect bank.
// Start menu: the vortex area (`grid.sfx`) is active, its paths 6 to 9 wait for the `Wait5sec` object (frame 217).
TEST_CASE("Opcodes 0x7A / 0x7B: an effect path of the active bank turns on and off") {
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
  g.frame(1.0f);
  EffectSystem& fx = g.sceneEffects();
  uint32_t area = 0;
  REQUIRE(fx.activeScene);
  REQUIRE(fx.activeScene(area));
  REQUIRE_FALSE(fx.paths(area).empty());
  // An inactive path whose id no active path carries (the original takes the first path with that id).
  const auto paths = fx.paths(area);
  int id = -1;
  for (const auto& c : paths) {
    if (!c.active && pathById(paths, c.id) == &c) {
      id = c.id;
      break;
    }
  }
  REQUIRE(id != -1);
  const auto unsupportedBefore = g.world().unsupported();
  runOpcode(g, 0x7A, {static_cast<int16_t>(id)});
  CHECK(pathById(fx.paths(area), id)->active);
  runOpcode(g, 0x7B, {static_cast<int16_t>(id)});
  CHECK_FALSE(pathById(fx.paths(area), id)->active);
  runOpcode(g, 0x7B, {-1});  // -1: nothing (the original looks none up)
  CHECK(g.world().unsupported() == unsupportedBefore);
  CHECK(g.errors().empty());
}

// `corpus support` classification: a screen the host opens is not counted among no-op opcodes.
TEST_CASE("Opcode 0x46: an opened screen is not counted as no-op") {
  Played p;
  if (!p.ready) {
    MESSAGE("OMIKRON_GAME_DIR not set or no playable slot: test skipped");
    return;
  }
  GameSession& g = *p.session;
  runOpcode(g, 0x46, {0x09, -1, -1});  // the Sneak
  CHECK(g.i2d().modelled());
  CHECK(g.world().unsupported().count(0x46) == 0);
}

// EnableTagRenderBackend1 (0x406050) / EnableTagRenderBackend0 (0x406070): `SelectRenderBackend(1 / 0)`, grayscale 3D rendering;
// `ResetEngineAndReloadAdventureScene` (called by `SwapActiveScene` when a save loads) returns to backend 0.
TEST_CASE("Opcodes 0x96 / 0x97: grayscale render backend") {
  Played p;
  if (!p.ready) {
    MESSAGE("OMIKRON_GAME_DIR not set or no playable slot: test skipped");
    return;
  }
  GameSession& g = *p.session;
  CHECK(g.renderBackend() == 0);
  runOpcode(g, 0x96, {});
  CHECK(g.renderBackend() == 1);
  runOpcode(g, 0x96, {});
  CHECK(g.renderBackend() == 1);
  runOpcode(g, 0x97, {});
  CHECK(g.renderBackend() == 0);
  CHECK(g.world().unsupported().count(0x96) == 0);
  CHECK(g.world().unsupported().count(0x97) == 0);
  runOpcode(g, 0x96, {});
  REQUIRE(g.renderBackend() == 1);
  g.loadSaveNow(p.slot);
  CHECK(g.renderBackend() == 0);
}

// ExecuteScenarOpcode (0x4067d0), DisplayTextMessage command: long text of `IAM\GLOBAL` message object `n`, in white, with
// the `JINGOFF2.ADP` jingle.
TEST_CASE("DisplayTextMessage: IAM\\GLOBAL message objects (MDPUTSNK, gesture 0x96)") {
  Played p;
  if (!p.ready) {
    MESSAGE("OMIKRON_GAME_DIR not set or no playable slot: test skipped");
    return;
  }
  GameSession& g = *p.session;
  const auto bytes = p.files->read("IAM/OBJECT");
  REQUIRE(bytes.ok());
  const auto catalog = formats::parseObjectCatalog(bytes.value());
  REQUIRE(catalog.ok());
  for (int n = 0; n < 3; ++n) {
    const int id = g.global().messageObjects[static_cast<size_t>(n)];
    REQUIRE(id >= 0);
    REQUIRE(static_cast<size_t>(id) < catalog.value().size());
    g.characterHost().displayTextMessage(n);  // the hook the handlers call
    REQUIRE(g.message().active());
    CHECK(g.message().text() == "{I255000000}" + catalog.value()[static_cast<size_t>(id)].longDescriptionRaw);
    CHECK(g.messageJingle() == "JINGOFF2.ADP");
    MESSAGE("message object " << n << ": " << id << " " << catalog.value()[static_cast<size_t>(id)].name << " \""
                               << catalog.value()[static_cast<size_t>(id)].longDescriptionRaw << "\"");
  }
  CHECK(g.characterHost().unsupported().count("DisplayTextMessage") == 0);
}

// SpawnAttachedScenarioObject (0x46b740): with no weapon in the inventory nothing is created, but the call is no longer just logged.
TEST_CASE("MDGUN: SpawnAttachedScenarioObject goes through shooting") {
  Played p;
  if (!p.ready) {
    MESSAGE("OMIKRON_GAME_DIR not set or no playable slot: test skipped");
    return;
  }
  GameSession& g = *p.session;
  Perso& player = *g.persos().player();
  const int before = player.objectRecord;
  g.characterHost().spawnAttachedObject(player);
  CHECK(g.characterHost().unsupported().count("SpawnAttachedScenarioObject") == 0);
  CHECK(g.errors().empty());
  MESSAGE("held object: " << before << " -> " << player.objectRecord);
}
