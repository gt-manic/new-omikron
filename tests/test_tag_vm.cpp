#include <doctest/doctest.h>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "vm/tag_interpreter.h"

using namespace omikron;
using namespace omikron::vm;

namespace {

using Bytes = std::vector<uint8_t>;

struct Call {
  uint16_t opcode;
  std::vector<int32_t> args;
  uint8_t flagsAtCall;
};

struct VmHost : TagHost {
  std::map<int32_t, int32_t> vars;
  std::vector<Call> calls;
  bool rewind = false;
  int released = 0, persoActions = 0, freed = 0, activations = 0;
  int mode = 1;
  uint32_t now = 0;

  Result<int32_t> getVariable(int32_t i) override { return vars[i]; }
  bool setVariable(int32_t i, int32_t v) override {
    vars[i] = v;
    return true;
  }
  Result<TagWorldResult> world(const TagWorldCall& c) override {
    calls.push_back({c.opcode, std::vector<int32_t>(c.args.begin(), c.args.begin() + c.argCount), c.ctx.flags});
    return TagWorldResult{rewind};
  }
  void releaseSceneSlotRef(uint8_t) override { ++released; }
  void maybeTriggerPersoAction() override { ++persoActions; }
  void contextFreed(const TagContext&) override { ++freed; }
  int scenarioMode() override { return mode; }
  uint32_t elapsedTime() override { return now; }
  void activateSceneObject(int32_t, int32_t, int32_t, int32_t) override { ++activations; }
};

constexpr uint8_t END = 0x03;

}  // namespace

TEST_CASE("TagVm pool: create, free and look up contexts") {
  VmHost host;
  TagVm vm(host);
  const Bytes code = {END};
  TagContext* a = vm.createContext(2, code, 0);
  TagContext* b = vm.createContext(3, code, 0);
  REQUIRE((a && b));
  CHECK(a->poolSlot == 0);
  CHECK(b->poolSlot == 1);
  CHECK(a->sceneSlot == 2);
  CHECK(a->state == kTagStateStopped);
  CHECK(a->tagId == -1);
  CHECK(a->depth == 0);
  CHECK(a->mode == 0);
  CHECK(a->paramCount == 0);
  CHECK(vm.contextCount() == 2);
  CHECK(vm.context(1) == b);

  vm.freeContext(a);
  CHECK(vm.contextCount() == 1);
  TagContext* c = vm.createContext(5, code, 0);  // reuses the first free slot
  CHECK(c->poolSlot == 0);

  vm.freeContextsOfScene(3);
  CHECK(vm.context(1) == nullptr);
  CHECK(vm.contextCount() == 1);

  for (int i = 0; i < 31; ++i) REQUIRE(vm.createContext(7, code, 0) != nullptr);
  CHECK(vm.contextCount() == 32);
  CHECK(vm.createContext(7, code, 0) == nullptr);  // pool full
}

TEST_CASE("TagVm param ring: type 2 is not duplicated, capacity is 4") {
  VmHost host;
  TagVm vm(host);
  const Bytes code = {END};
  TagContext* ctx = vm.createContext(0, code, 0);
  CHECK(vm.addParam(*ctx, 2));
  CHECK_FALSE(vm.addParam(*ctx, 2));  // already in the ring
  CHECK(vm.addParam(*ctx, 1));
  CHECK(vm.addParam(*ctx, 1));        // other types repeat
  CHECK(vm.addParam(*ctx, 3));
  CHECK(ctx->paramCount == 4);
  CHECK(vm.addParam(*ctx, 4));        // ring full: returns 1 without adding
  CHECK(ctx->paramCount == 4);
  CHECK(ctx->paramRing[0] == 2);
  CHECK(ctx->paramRing[3] == 3);

  TagContext* run = vm.createContext(0, code, 0);
  run->mode = 2;
  CHECK_FALSE(vm.addParam(*run, 2));  // current mode is already 2
}

TEST_CASE("TagVm param ring: type 3 while area-pending restarts the transition") {
  VmHost host;
  TagVm vm(host);
  const Bytes code = {END};
  TagContext* ctx = vm.createContext(4, code, 0);
  ctx->state = kTagStateAreaPending;
  vm.addParam(*ctx, 3);
  REQUIRE(host.calls.size() == 1);
  CHECK(host.calls[0].opcode == kTagWorldAddParamAreaTransition);
  ctx->state = kTagStateRunning;
  vm.addParam(*ctx, 3);
  CHECK(host.calls.size() == 1);
}

TEST_CASE("AdvanceTagContextState: the param selects the entry point") {
  VmHost host;
  TagVm vm(host);
  const Bytes code = {0x02, 0x02, 0x02, END};
  TagContext* ctx = vm.createContext(0, code, 1, 2, 3);
  ctx->flags = 0xFF;
  vm.addParam(*ctx, 2);
  vm.addParam(*ctx, 1);

  vm.advance(*ctx);
  CHECK(ctx->state == kTagStateRunning);
  CHECK(ctx->mode == 2);
  CHECK(ctx->cursor == 2);
  CHECK(ctx->flags == 0);  // reset
  CHECK(ctx->paramCount == 1);
  CHECK(ctx->paramRing[0] == 1);
  CHECK(ctx->paramRing[1] == 0);

  vm.advance(*ctx);  // state 1: nothing to do while the script runs
  CHECK(ctx->paramCount == 1);
  CHECK(ctx->mode == 2);

  ctx->state = kTagStateStopped;
  vm.advance(*ctx);
  CHECK(ctx->mode == 1);
  CHECK(ctx->cursor == 1);
  CHECK(ctx->paramCount == 0);
}

TEST_CASE("AdvanceTagContextState: missing entry, state 9, dialogue running, release") {
  VmHost host;
  TagVm vm(host);
  const Bytes code = {END};
  SUBCASE("missing entry point: cursor is zero and state stays 0") {
    TagContext* ctx = vm.createContext(0, code, 0, 0, 0);
    vm.addParam(*ctx, 3);
    vm.advance(*ctx);
    CHECK(ctx->state == kTagStateStopped);
    CHECK(ctx->cursor == 0);
    CHECK(ctx->mode == 3);
    CHECK(ctx->paramCount == 0);
  }
  SUBCASE("state 9 goes back to 1") {
    TagContext* ctx = vm.createContext(0, code, 0);
    ctx->state = kTagStateAreaPending;
    vm.advance(*ctx);
    CHECK(ctx->state == kTagStateRunning);
  }
  SUBCASE("nothing advances during a dialogue (scenario mode 3)") {
    host.mode = 3;
    TagContext* ctx = vm.createContext(0, code, 1);
    ctx->state = kTagStateAreaPending;
    vm.addParam(*ctx, 1);
    vm.advance(*ctx);
    CHECK(ctx->state == kTagStateAreaPending);
    CHECK(ctx->paramCount == 1);
  }
  SUBCASE("param 4 frees the context") {
    TagContext* ctx = vm.createContext(0, code, 1);
    vm.addParam(*ctx, 4);
    vm.advance(*ctx);
    CHECK(host.freed == 1);
    CHECK(vm.contextCount() == 0);
  }
}

TEST_CASE("AdvanceTagContextState: an area transition pending over 60 s is forced") {
  VmHost host;
  TagVm vm(host);
  const Bytes code = {END};
  TagContext* ctx = vm.createContext(0, code, 1);
  vm.area.contextIndex = ctx->poolSlot;
  vm.area.objectB = 42;
  vm.area.currentArea = 7;
  vm.area.lastTime = 1000;

  host.now = 1000 + 0xEA60;  // not yet: normal path
  ctx->state = kTagStateAreaLoading;
  vm.advance(*ctx);
  CHECK(ctx->state == kTagStateAreaLoading);  // unchanged (the normal path only resumes state 9)

  host.now = 1000 + 0xEA61;
  vm.advance(*ctx);
  CHECK(host.activations == 1);
  CHECK(ctx->state == kTagStateAreaLoaded);
  CHECK(vm.area.contextIndex == -1);
  CHECK(vm.area.objectB == -1);
  CHECK(vm.area.lastTime == host.now);
}

TEST_CASE("RunTagScript: script end, nesting and scene release") {
  VmHost host;
  TagVm vm(host);
  const Bytes code = {0x07, 0x05, END};

  SUBCASE("mode 2: decrements nesting and triggers the character action") {
    TagContext* ctx = vm.createContext(1, code, 0, 0, 0);
    ctx->state = kTagStateRunning;
    ctx->mode = 2;
    ctx->cursor = 0;
    vm.activeScriptDepth = 1;
    vm.endRequested = true;
    const auto r = vm.run(*ctx);
    REQUIRE(r.ok());
    CHECK(ctx->state == kTagStateStopped);
    CHECK(ctx->mode == 0);
    CHECK(vm.activeScriptDepth == 0);
    CHECK_FALSE(vm.endRequested);
    CHECK(host.persoActions == 1);
  }
  SUBCASE("nested mode 2: no action while another script runs") {
    TagContext* ctx = vm.createContext(1, code, 0, 0, 0);
    ctx->state = kTagStateRunning;
    ctx->mode = 2;
    vm.activeScriptDepth = 2;
    vm.endRequested = true;
    REQUIRE(vm.run(*ctx).ok());
    CHECK(vm.activeScriptDepth == 1);
    CHECK(host.persoActions == 0);
    CHECK_FALSE(vm.endRequested);
  }
  SUBCASE("mode 1: clears g_pSceneSlotTagContext; flag 8 releases the scene") {
    TagContext* ctx = vm.createContext(1, code, 0, 0, 0);
    ctx->state = kTagStateRunning;
    ctx->mode = 1;
    ctx->flags = kTagFlagSceneSlot;
    vm.sceneSlotTagContext = ctx;
    vm.lastZoneSlot = 3;
    REQUIRE(vm.run(*ctx).ok());
    CHECK(vm.sceneSlotTagContext == nullptr);
    CHECK(host.released == 1);
    CHECK(vm.lastZoneSlot == 0xFF);
    CHECK(vm.activeScriptDepth == 0);  // mode 1 leaves nesting alone
  }
}

TEST_CASE("RunTagScript: 0x3D yields, 0x2D and 0x2F wait for the area transition") {
  VmHost host;
  TagVm vm(host);
  SUBCASE("LoadTagDialog") {
    const Bytes code = {0x3D, 0x07, 0x00, 0x07, 0x09, END};
    TagContext* ctx = vm.createContext(0, code, 0);
    ctx->state = kTagStateRunning;
    const auto r = vm.run(*ctx);
    REQUIRE(r.ok());
    CHECK(r.value().status == TagStatus::Yield);
    CHECK(r.value().steps == 1);
    CHECK(ctx->state == kTagStateRunning);
    CHECK(ctx->cursor == 3);  // resumes at the next instruction
    CHECK((ctx->flags & kTagFlagBlocking) != 0);
    REQUIRE(host.calls.size() == 1);
    CHECK(host.calls[0].args[0] == 7);
  }
  SUBCASE("HandleAreasTag with an active transition") {
    const Bytes code = {0x2F, 1, 0, 2, 0, 3, 0, END};
    TagContext* ctx = vm.createContext(0, code, 0);
    ctx->state = kTagStateRunning;
    vm.activeContextIndex = 5;
    const auto r = vm.run(*ctx);
    REQUIRE(r.ok());
    CHECK(r.value().status == TagStatus::Blocked);
    CHECK(ctx->state == kTagStateAreaPending);
    CHECK(ctx->cursor == 0);
    CHECK(host.calls.empty());
  }
  SUBCASE("SwitchTagArea with an active transition: state unchanged") {
    const Bytes code = {0x2D, 1, 0, END};
    TagContext* ctx = vm.createContext(0, code, 0);
    ctx->state = kTagStateRunning;
    vm.activeContextIndex = 5;
    const auto r = vm.run(*ctx);
    REQUIRE(r.ok());
    CHECK(r.value().status == TagStatus::Blocked);
    CHECK(ctx->state == kTagStateRunning);
  }
  SUBCASE("HandleAreasTag rewinds until the transition is ready") {
    const Bytes code = {0x2F, 1, 0, 2, 0, 3, 0, END};
    TagContext* ctx = vm.createContext(0, code, 0);
    ctx->state = kTagStateRunning;
    host.rewind = true;
    REQUIRE(vm.step(*ctx).ok());
    CHECK(ctx->cursor == 0);
    host.rewind = false;
    REQUIRE(vm.step(*ctx).ok());
    CHECK(ctx->cursor == 7);
    REQUIRE(host.calls.size() == 2);
    CHECK(host.calls[0].args == std::vector<int32_t>{1, 2, 3});
  }
}

TEST_CASE("World opcodes: VM flags and state in execute and resume passes") {
  VmHost host;
  TagVm vm(host);

  auto make = [&](const Bytes& code) {
    TagContext* ctx = vm.createContext(0, code, 0);
    ctx->state = kTagStateRunning;
    return ctx;
  };

  SUBCASE("LoadTagAreaScene: flag 0x10 before the call, then 4 and state 4") {
    static const Bytes code = {0x3A, 9, 0, 0xE8, 0x03, 5, 0, END};
    TagContext* ctx = make(code);
    REQUIRE(vm.step(*ctx).ok());
    REQUIRE(host.calls.size() == 1);
    CHECK(host.calls[0].opcode == 0x3A);
    CHECK(host.calls[0].args == std::vector<int32_t>{9, 1000, 5});
    CHECK(host.calls[0].flagsAtCall == kTagFlagBlocking);  // set before the call
    CHECK(ctx->flags == (kTagFlagBlocking | kTagFlagAreaScene));
    CHECK(ctx->state == kTagStateSwapped);
    CHECK(ctx->cursor == 7);
  }
  SUBCASE("resume pass: VM flags only, no call and no state change") {
    static const Bytes code = {0x3A, 9, 0, 0xE8, 0x03, 5, 0, END};
    TagContext* ctx = make(code);
    REQUIRE(vm.step(*ctx, TagPass::Resume).ok());
    CHECK(host.calls.empty());
    CHECK(ctx->flags == kTagFlagBlocking);
    CHECK(ctx->state == kTagStateRunning);
    CHECK(ctx->cursor == 7);
  }
  SUBCASE("opcode without flag: HandleCharacterPlacementTag only changes the state") {
    static const Bytes code = {0x3C, 1, 0, 2, 0, 3, 0, END};
    TagContext* ctx = make(code);
    REQUIRE(vm.step(*ctx).ok());
    CHECK(ctx->flags == 0);
    CHECK(ctx->state == kTagStateSwapped);
  }
  SUBCASE("raw and resolved words: BindSceneObjectToCharacter reads its second word unresolved") {
    static const Bytes code = {0x3B, 0x00, 0x40, 0x00, 0x40, 0x07, 0x00, END};
    TagContext* ctx = make(code);
    ctx->locals = std::array<int16_t, 4>{0, 321, 0, 0};
    REQUIRE(vm.step(*ctx).ok());
    REQUIRE(host.calls.size() == 1);
    CHECK(host.calls[0].args[0] == 321);     // local variable 0
    CHECK(host.calls[0].args[1] == 0x4000);  // raw
    CHECK(host.calls[0].args[2] == 7);
  }
  SUBCASE("opcodes without pass check: 0x6A also acts in the resume pass") {
    static const Bytes code = {0x6A, END};
    TagContext* ctx = make(code);
    REQUIRE(vm.step(*ctx, TagPass::Resume).ok());
    CHECK(host.calls.size() == 1);
  }
  SUBCASE("ShowTagI2DBitmap: screen 0x1D remembers its context") {
    static const Bytes code = {0x46, 0x1D, 0, 0xFF, 0xFF, 0x04, 0, END};
    TagContext* ctx = make(code);
    REQUIRE(vm.step(*ctx).ok());
    CHECK(ctx->state == kTagStateBitmap);
    CHECK(vm.sceneSlotTagContext == ctx);
    static const Bytes other = {0x46, 0x05, 0, 0xFF, 0xFF, 0x04, 0, END};
    TagContext* c2 = make(other);
    vm.sceneSlotTagContext = nullptr;
    REQUIRE(vm.step(*c2).ok());
    CHECK(vm.sceneSlotTagContext == nullptr);
  }
  SUBCASE("ReadTagSelectedObjectId: flag 2 only in the execute pass") {
    static const Bytes code = {0x4B, 0x03, 0x00, END};
    TagContext* ctx = make(code);
    REQUIRE(vm.step(*ctx, TagPass::Resume).ok());
    CHECK(ctx->flags == 0);
    ctx->cursor = 0;
    REQUIRE(vm.step(*ctx).ok());
    CHECK(ctx->flags == kTagFlagObjectRead);
  }
}

TEST_CASE("ExecuteTagBlock and ResumeTagContextOpcodes: walk in the resume pass") {
  VmHost host;
  TagVm vm(host);

  SUBCASE("a block without blocking opcode is walked up to 0x03") {
    static const Bytes code = {0x00, 0x07, 0x01, 0x40, 0x05, 0x00, 0x0B, END};  // mode 2 at 1: push, EnableTagZone, drop
    TagContext* ctx = vm.createContext(0, code, 0, 1, 0);
    ctx->cursor = 99 % code.size();
    const uint32_t before = ctx->cursor;
    const auto r = vm.executeBlock(*ctx);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error()));
    CHECK(r.value() == 0);
    CHECK(ctx->cursor == before);
    CHECK(host.calls.empty());  // the resume pass applies no effect
    CHECK(ctx->flags == 0);
  }
  SUBCASE("a blocking opcode stops the walk") {
    static const Bytes code = {0x00, 0x3D, 0x07, 0x00, END};  // LoadTagDialog sets flag 0x10
    TagContext* ctx = vm.createContext(0, code, 0, 1, 0);
    const auto r = vm.executeBlock(*ctx);
    REQUIRE(r.ok());
    CHECK(r.value() == 0);  // the handler sets the flag, checked before the next opcode: 0x03 comes first
    CHECK(ctx->flags == kTagFlagBlocking);

    static const Bytes two = {0x00, 0x3D, 0x07, 0x00, 0x02, END};
    TagContext* c2 = vm.createContext(0, two, 0, 1, 0);
    const auto r2 = vm.executeBlock(*c2);
    REQUIRE(r2.ok());
    CHECK(r2.value() == 1);  // the next 0x02 is not executed: the flag is already set
  }
  SUBCASE("ResumeTagContextOpcodes stops on 0x4B") {
    static const Bytes code = {0x00, 0x02, 0x4B, 0x01, 0x00, END};
    TagContext* ctx = vm.createContext(0, code, 0, 1, 0);
    const auto r = vm.resumeOpcodes(*ctx);
    REQUIRE(r.ok());
    CHECK(r.value() == 1);
  }
  SUBCASE("script without 0x03") {
    static const Bytes code = {0x00, 0x02, 0x02};
    TagContext* ctx = vm.createContext(0, code, 0, 1, 0);
    CHECK_FALSE(vm.executeBlock(*ctx).ok());
  }
}

// A zone context as `AddZoneToScene` (0x409420) sets it up: local variable table, params 1 then 4.
TEST_CASE("TagVm zone context lifecycle: create, params, run, release") {
  VmHost host;
  TagVm vm(host);
  // 1: push local var 0 (indirect); 4: store into variable 9; 7: end (offset 0 means "no script")
  static const Bytes code = {0x02, 0x0A, 0x00, 0x40, 0x12, 0x09, 0x00, END};
  TagContext* ctx = vm.createContext(0, code, 1);
  ctx->locals = std::array<int16_t, 4>{77, 100, 0, 0};  // zone tag, associated entity (here a variable index)
  host.vars[100] = 55;
  ctx->tagId = 77;
  vm.addParam(*ctx, 1);
  vm.addParam(*ctx, 4);

  vm.advance(*ctx);                 // mode 1, state 1
  REQUIRE(ctx->state == kTagStateRunning);
  REQUIRE(vm.run(*ctx).ok());
  CHECK(host.vars[9] == 55);  // 0x0A reads the scenario variable indexed by local variable 0
  CHECK(ctx->state == kTagStateStopped);

  vm.advance(*ctx);                 // param 4: release
  CHECK(host.freed == 1);
  CHECK(vm.contextCount() == 0);
}
