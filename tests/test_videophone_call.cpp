#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <vector>

#include "core/game_files.h"
#include "formats/iam_container.h"
#include "formats/iam_dialog.h"
#include "game/game_session.h"

using namespace omikron;
using namespace omikron::game;

// A videophone call as scene scripts write it (scene 39 @0x207: `ShowTagI2DBitmap 0, -1, -1` then `LoadTagDialog 235`),
// run by the VM of a real session.

namespace {

struct Played {
  std::unique_ptr<GameFiles> files;
  std::unique_ptr<GameSession> session;
  bool ready = false;
  int slot = -1;
  Played() {
    const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
    if (!gameDir) return;
    files = std::make_unique<GameFiles>(gameDir);
    for (int candidate : {2, 1, 3, 4, 5, 0, 6, 7}) {
      slot = candidate;
      auto created = GameSession::create(*files);
      if (!created.ok()) return;
      session = std::move(created.value());
      session->start();
      session->loadSaveNow(slot);
      for (int i = 0; i < 2; ++i) session->frame(1.0f);
      if (session->persos().player() != nullptr && session->errors().empty() && session->world().scenario().activePersoId() != -1) {
        ready = true;
        return;
      }
    }
  }
};

void push16(std::vector<uint8_t>& code, int16_t v) {
  code.push_back(static_cast<uint8_t>(v & 0xFF));
  code.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

}  // namespace

// ShowTagI2DBitmap (0x403860) sets wait state 6 BEFORE `SetGlobalI2DBitmapSlot`; opening the videophone
// (`InitializeSneakDeviceScreen` mode 2) immediately calls `FlushPendingI2DBitmap`, which puts the context back to state 1:
// the script goes on to the dialogue without waiting for the screen to close.
TEST_CASE("Videophone: ShowTagI2DBitmap 0 does not block the script, the next dialogue starts") {
  Played p;
  if (!p.ready) {
    MESSAGE("OMIKRON_GAME_DIR not set or no playable slot: game data test skipped");
    return;
  }
  GameSession& g = *p.session;
  // A dialogue whose owner is in the active area (in the game, the call script places the speaker or activates its area first).
  const auto bytes = p.files->read("IAM/DIALOG");
  REQUIRE(bytes.ok());
  auto container = formats::IamContainer::parse(bytes.value());
  REQUIRE(container.ok());
  int16_t dialog = -1;
  for (size_t i = 0; i < container.value().count() && dialog < 0; ++i) {
    auto record = container.value().record(i);
    if (!record.ok()) continue;
    auto parsed = formats::parseDialog(record.value());
    if (!parsed.ok()) continue;
    const auto owner = g.slots().resolvePersoSlot(parsed.value().ownerTagId, g.slots().slot(g.slots().activeSlot).areaId);
    if (owner.ok() && owner.value() >= 0 && owner.value() < PersoSystem::kCount) dialog = static_cast<int16_t>(i);
  }
  REQUIRE(dialog >= 0);

  std::vector<uint8_t> code = {0x46};
  for (int16_t v : {int16_t{0}, int16_t{-1}, int16_t{-1}}) push16(code, v);
  code.push_back(0x3D);
  push16(code, dialog);
  code.push_back(0x03);
  vm::TagVm& machine = g.vm();
  vm::TagContext* ctx = machine.createContext(0, code, 0);
  REQUIRE(ctx != nullptr);
  ctx->state = vm::kTagStateRunning;
  ctx->cursor = 0;
  ctx->mode = 2;
  machine.activeScriptDepth = 1;

  auto stepped = machine.step(*ctx, vm::TagPass::Execute);
  REQUIRE(stepped.ok());
  CHECK(g.i2d().modelled());
  CHECK(g.persos().player()->state == PersoState::ScriptPause);
  CHECK(ctx->state == vm::kTagStateRunning);  // woken by `FlushPendingI2DBitmap`, not overwritten by wait 6

  // The script goes on: `LoadTagDialog`, then the next frames show the line.
  stepped = machine.step(*ctx, vm::TagPass::Execute);
  REQUIRE(stepped.ok());
  for (int i = 0; i < 3; ++i) g.frame(1.0f);
  for (const auto& e : g.errors()) MESSAGE(e);
  CHECK(g.errors().empty());
  CHECK(g.scenario().mode == 3);  // dialogue running
  CHECK(g.dialogue().active());
  CHECK(g.dialogue().textMenu().active);
  CHECK(g.i2d().modelled());  // the window stays open until the dialogue ends

  // ResetEngineAndReloadAdventureScene (0x4193e0, start of `SwapActiveScene`): loading a game during the call closes the
  // videophone (player in script pause: `DispatchObjectTick`, then the close timer), hides the text panel and the bottom
  // message, and stops the countdown.
  g.showGlobalMessage(0);
  REQUIRE(g.message().active());
  g.world().timer().flags = 0x100;  // a running countdown
  g.loadSaveNow(p.slot);
  CHECK_FALSE(g.dialogue().textMenu().active);
  CHECK_FALSE(g.message().active());
  CHECK(g.world().timer().flags == 1);
  // The first `DispatchObjectTick` resumes play and arms the close timer (100 ms); the second (a screen is open) waits for it:
  // the window goes in the following frames.
  CHECK(g.i2d().slotPresent(0x00));
  for (int i = 0; i < 6; ++i) {
    g.world().elapsedMs += 34;  // system time, normally advanced by the host
    g.frame(1.0f);
  }
  CHECK_FALSE(g.i2d().slotPresent(0x00));
}
