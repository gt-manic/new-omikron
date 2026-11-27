#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/area_transition.h"
#include "formats/iam_area.h"
#include "formats/iam_container.h"
#include "formats/iam_dialog.h"
#include "formats/iam_global.h"
#include "formats/iam_scene.h"
#include "game/world.h"
#include "trace_replay.h"
#include "vm/tag_script_refs.h"
#include "vm/tag_interpreter.h"

using namespace omikron;
using namespace omikron::game;
using namespace omikron::vm;

namespace {

using Bytes = std::vector<uint8_t>;

formats::ScenarioState makeState(uint16_t areaCount = 16) {
  std::vector<uint8_t> b(formats::kScenarioStateSize, 0);
  auto put32 = [&](size_t o, uint32_t v) { std::memcpy(&b[o], &v, 4); };
  auto put16 = [&](size_t o, uint16_t v) { std::memcpy(&b[o], &v, 2); };
  const uint16_t counts[6] = {8, areaCount, 4, 8, 32, 64};
  const int bits[6] = {32, 16, 2, 1, 1, 1};
  size_t pos = 0x58C;
  put32(0x00, 0x67);
  put32(0x04, 0x013109DC);
  for (int s = 0; s < 6; ++s) {
    put32(0x08 + 4 * static_cast<size_t>(s), static_cast<uint32_t>(pos));
    put16(0x20 + 2 * static_cast<size_t>(s), counts[s]);
    const size_t size = (static_cast<size_t>(counts[s]) * static_cast<size_t>(bits[s]) + 7) / 8;
    pos += s == 5 ? size : (size + 3) & ~size_t{3};
  }
  put16(0x586, 1);
  put16(0x588, 0xFFFF);
  auto s = formats::ScenarioState::fromBuffer(b);
  REQUIRE(s.ok());
  for (int a = 0; a < areaCount; ++a) s.value().setAreaScene(a, -1);
  return std::move(s.value());
}

struct FakeSource : SceneSource {
  std::map<uint32_t, formats::Area> areas;
  Result<std::shared_ptr<formats::Area>> area(uint32_t id) override {
    const auto it = areas.find(id);
    if (it == areas.end()) return fail("unknown area");
    return std::make_shared<formats::Area>(it->second);
  }
  Result<std::shared_ptr<formats::Scene>> scene(int32_t) override { return fail("no scene"); }
};

// Log of scene graph calls, in order.
struct GraphHooks : SceneHooks {
  std::vector<std::string> log;
  bool playerFlags = false, logZones = false;
  void addSceneToActiveList(int32_t area) override { log.push_back("add " + std::to_string(area)); }
  void removeSceneFromActiveList(int32_t area) override { log.push_back("remove " + std::to_string(area)); }
  void activateSceneObject(int32_t object, int32_t area, int32_t table, int32_t flag) override {
    log.push_back("activate " + std::to_string(object) + "@" + std::to_string(area) + " table " + std::to_string(table) + " flag " + std::to_string(flag));
  }
  bool objectHasPlayerSlotFlags(int32_t, int32_t) override { return playerFlags; }
  void startTransitionCamera(int32_t duration) override { log.push_back("camera " + std::to_string(duration)); }
  void flipActiveSceneOrder() override { log.push_back("flip"); }
  void playAreaMusic(int16_t track, int32_t) override { log.push_back("music " + std::to_string(track)); }
  void activeAreaObjectListChanged(const formats::Area&) override { log.push_back("objects"); }
  void zonesChanged(int slot) override {
    if (logZones) log.push_back("zones@" + std::to_string(slot));
  }
  void clear() { log.clear(); }
};

formats::Area makeArea(int16_t music = 0) {
  formats::Area a;
  a.record = {0, 0, 0, 0, 0x02, 0x03};  // entry at 4: nop, end
  a.entryScript = 4;
  a.music = music;
  return a;
}

// Area 10 is in active slot 0, as at the start of a building exit sequence.
struct Fixture {
  FakeSource source;
  GraphHooks hooks;
  World world;
  TagVm vm;
  SceneSlots scenes;
  AreaTransition transition;
  Fixture() : world(makeState()), vm(world), scenes(source, world.scenario(), vm, &hooks), transition(vm, scenes) {
    world.attachScenes(&scenes);
    world.attachTransitions(&transition);
    source.areas[10] = makeArea();
    source.areas[11] = makeArea(7);
    source.areas[12] = makeArea();
    REQUIRE_FALSE(scenes.loadArea(10, 0).has_value());
    REQUIRE(scenes.loadSlotAsync(0).value());
    hooks.clear();
  }
  // A context running `code` from the start, in scene slot 0.
  TagContext* script(const Bytes& code, uint8_t sceneSlot = 0) {
    codes.push_back(std::make_unique<Bytes>(code));
    TagContext* ctx = vm.createContext(sceneSlot, *codes.back(), 0);
    REQUIRE(ctx != nullptr);
    ctx->state = kTagStateRunning;
    ctx->cursor = 0;
    return ctx;
  }
  void step(TagContext& ctx) { REQUIRE(vm.step(ctx).ok()); }
  std::vector<std::unique_ptr<Bytes>> codes;
};

// 0x2F area, object A, object B (16-bit words)
Bytes areasTag(int16_t area, int16_t a, int16_t b) {
  Bytes c = {0x2F};
  for (int16_t v : {area, a, b}) {
    c.push_back(static_cast<uint8_t>(v & 0xFF));
    c.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  }
  return c;
}

}  // namespace

TEST_CASE("Area transition: 0x2F without objects loads the area, 0x30 removes the old one") {
  Fixture f;
  TagContext* ctx = f.script(areasTag(11, -1, -1));
  f.step(*ctx);
  CHECK(ctx->cursor == 7);  // opcode consumed
  CHECK(ctx->state == kTagStateAreaLoading);
  CHECK(f.scenes.slot(1).areaId == 11);  // loaded in the slot opposite the script's
  CHECK(f.vm.activeContextIndex == ctx->poolSlot);
  CHECK(f.vm.area.state == 3);
  CHECK(f.vm.area.slot == 0);
  CHECK(f.vm.area.currentArea == 10);
  CHECK(f.vm.area.newArea == 11);
  CHECK(f.vm.area.contextIndex == ctx->poolSlot);
  CHECK(f.transition.turnCdOverlay);

  // Loading done: the area is added to the active list, the script resumes.
  f.hooks.clear();
  REQUIRE_FALSE(f.transition.endOfFrame().has_value());
  CHECK(f.hooks.log.back() == "add 11");
  CHECK(f.vm.area.state == 8);
  CHECK(ctx->state == kTagStateRunning);
  CHECK(f.vm.activeContextIndex == -1);
  CHECK_FALSE(f.transition.turnCdOverlay);

  // The player crossed the boundary (SwitchSceneSlot); 0x30 then removes the area left and the machine goes idle.
  CHECK(f.scenes.switchActiveSlot(11));
  TagContext* next = f.script({0x30, 10, 0});
  f.hooks.clear();
  f.step(*next);
  CHECK(next->cursor == 3);
  CHECK(f.hooks.log == std::vector<std::string>{"remove 10"});
  CHECK(f.vm.area.state == 0);
  CHECK(f.vm.area.slot == -1);
  CHECK(f.vm.area.contextIndex == -1);
}

TEST_CASE("Area transition: 0x2F with two objects, sequence then block order") {
  Fixture f;
  TagContext* ctx = f.script(areasTag(11, 19, 20));
  f.step(*ctx);
  CHECK(f.vm.area.state == 1);
  CHECK(f.vm.area.objectA == 19);
  CHECK(f.vm.area.objectB == 20);

  f.hooks.clear();
  REQUIRE_FALSE(f.transition.endOfFrame().has_value());
  const std::string slotText = std::to_string(ctx->poolSlot);
  // The first object is activated in the start area, with the context as table slot.
  CHECK(f.hooks.log == std::vector<std::string>{"add 11", "activate 19@10 table " + slotText + " flag 1"});
  CHECK(f.vm.area.state == 5);
  CHECK(ctx->state == kTagStateAreaLoading);

  f.hooks.clear();
  REQUIRE_FALSE(f.transition.transitionScene(ctx->poolSlot).has_value());  // TransitionScene: 5 -> 7
  CHECK(f.vm.area.state == 7);
  CHECK(f.hooks.log.empty());

  REQUIRE_FALSE(f.transition.contextReady(*ctx).has_value());  // AddTagContextParam(ctx, 3): the second object
  CHECK(f.hooks.log == std::vector<std::string>{"activate 20@10 table " + slotText + " flag 1"});
  CHECK(f.vm.area.state == 9);

  CHECK(f.scenes.switchActiveSlot(11));
  f.hooks.clear();
  REQUIRE_FALSE(f.transition.transitionScene(ctx->poolSlot).has_value());  // TransitionScene: 9 -> idle
  CHECK(f.hooks.log == std::vector<std::string>{"remove 10"});
  CHECK(f.vm.area.state == 0);
  CHECK(ctx->state == kTagStateRunning);
}

TEST_CASE("Area transition: 0x2F with two objects, block then sequence order") {
  Fixture f;
  TagContext* ctx = f.script(areasTag(11, 19, 20));
  f.step(*ctx);
  REQUIRE_FALSE(f.transition.endOfFrame().has_value());
  REQUIRE(f.vm.area.state == 5);
  f.hooks.clear();
  REQUIRE_FALSE(f.transition.contextReady(*ctx).has_value());  // 5 -> 6
  CHECK(f.vm.area.state == 6);
  CHECK(f.hooks.log.empty());
  REQUIRE_FALSE(f.transition.transitionScene(ctx->poolSlot).has_value());  // 6 -> 9, second object
  CHECK(f.vm.area.state == 9);
  CHECK(f.hooks.log.size() == 1);
  CHECK(f.hooks.log[0].rfind("activate 20@10", 0) == 0);
}

TEST_CASE("Area transition: block ends before loading is done") {
  Fixture f;
  TagContext* ctx = f.script(areasTag(11, 19, 20));
  f.step(*ctx);
  REQUIRE_FALSE(f.transition.contextReady(*ctx).has_value());  // 1 -> 2
  CHECK(f.vm.area.state == 2);
  f.hooks.clear();
  REQUIRE_FALSE(f.transition.endOfFrame().has_value());  // on load: back to idle without activating anything
  CHECK(f.vm.area.state == 0);
  CHECK(f.hooks.log.empty());
}

TEST_CASE("Area transition: 0x30 before loading is done cancels the transition") {
  Fixture f;
  TagContext* ctx = f.script(areasTag(11, -1, -1));
  f.step(*ctx);
  TagContext* start = f.script({0x30, 10, 0});
  f.step(*start);  // 3 -> 4: the opcode is consumed anyway
  CHECK(start->cursor == 3);
  CHECK(f.vm.area.state == 4);
  f.hooks.clear();
  REQUIRE_FALSE(f.transition.endOfFrame().has_value());
  CHECK(f.vm.area.state == 0);
  CHECK(f.hooks.log == std::vector<std::string>{"remove 11"});  // the inactive slot's area: just loaded, never added
}

TEST_CASE("Area transition: a second 0x2F during a transition") {
  Fixture f;
  TagContext* first = f.script(areasTag(11, 19, 20));
  f.step(*first);
  REQUIRE(f.vm.area.state == 1);

  // State 1: the second script waits (state 9) and its opcode will run again.
  TagContext* second = f.script(areasTag(12, -1, -1));
  f.step(*second);
  CHECK(second->cursor == 0);
  CHECK(second->state == kTagStateAreaPending);
  CHECK(f.vm.area.newArea == 11);

  // When the waiting script gets parameter 3 without owning the transition, it skips its opcode (7 bytes).
  CHECK(f.vm.addParam(*second, 3));
  CHECK(second->state == kTagStateRunning);
  CHECK(second->cursor == 7);

  // States 5 to 9: the script that started the transition, called again, is accepted without doing anything.
  REQUIRE_FALSE(f.transition.endOfFrame().has_value());
  REQUIRE(f.vm.area.state == 5);
  first->cursor = 0;
  f.hooks.clear();
  f.step(*first);
  CHECK(first->cursor == 7);
  CHECK(f.hooks.log.empty());
}

TEST_CASE("Area transition: another 0x2F to another area replaces an object-less request waiting for Start") {
  Fixture f;
  TagContext* first = f.script(areasTag(11, -1, -1));
  f.step(*first);
  TagContext* start = f.script({0x30, 10, 0});
  f.step(*start);
  REQUIRE(f.vm.area.state == 4);

  TagContext* other = f.script(areasTag(12, -1, -1));
  f.step(*other);
  CHECK(other->cursor == 7);
  CHECK(first->state == 5);  // the previous request's context is released
  CHECK(f.scenes.slot(1).areaId == 12);
  CHECK(f.vm.area.state == 3);
  CHECK(f.vm.area.contextIndex == other->poolSlot);
  CHECK(f.vm.activeContextIndex == other->poolSlot);

  // Same area: nothing changes and the opcode runs again.
  TagContext* start2 = f.script({0x30, 10, 0});
  f.step(*start2);
  CHECK(f.vm.area.state == 4);
  TagContext* same = f.script(areasTag(12, -1, -1));
  f.step(*same);
  CHECK(same->cursor == 0);
}

TEST_CASE("Area transition: 0x2D loads the area in the free slot") {
  Fixture f;
  TagContext* ctx = f.script({0x2D, 11, 0});
  f.step(*ctx);
  CHECK(ctx->cursor == 3);
  CHECK((ctx->flags & kTagFlagAreaSwitch) != 0);
  CHECK(ctx->state == kTagStateAreaChange);
  CHECK(f.vm.activeContextIndex == ctx->poolSlot);
  CHECK(f.scenes.slot(1).areaId == 11);

  // The area is already in the other slot: it is just added to the active list.
  f.hooks.clear();
  f.vm.activeContextIndex = -1;
  TagContext* again = f.script({0x2D, 11, 0});
  f.step(*again);
  CHECK(f.hooks.log == std::vector<std::string>{"add 11"});
  CHECK(again->state == kTagStateRunning);

  // The active slot's area: nothing.
  f.hooks.clear();
  TagContext* here = f.script({0x2D, 10, 0});
  f.step(*here);
  CHECK(f.hooks.log.empty());

  // Loading done with a context not in state 10: it is just released.
  f.vm.activeContextIndex = ctx->poolSlot;
  REQUIRE_FALSE(f.transition.endOfFrame().has_value());
  CHECK(f.vm.activeContextIndex == -1);
  CHECK(ctx->state == kTagStateRunning);
}

TEST_CASE("Area transition: 0x39 and 0x3A activate an object of the script's scene") {
  Fixture f;
  f.hooks.playerFlags = true;
  TagContext* a = f.script({0x39, 20, 0, 12, 0, 1, 0});
  f.step(*a);
  CHECK(a->cursor == 7);
  CHECK(f.hooks.log == std::vector<std::string>{"activate 20@10 table -1 flag 1", "camera 12"});
  CHECK((a->flags & kTagFlagBlocking) != 0);

  f.hooks.clear();
  f.hooks.playerFlags = false;
  TagContext* b = f.script({0x3A, 0x21, 0, 0xFF, 0xFF, 0, 0});
  f.step(*b);
  CHECK(f.hooks.log == std::vector<std::string>{"activate 33@10 table " + std::to_string(b->poolSlot) + " flag 0"});
  CHECK((b->flags & kTagFlagAreaScene) != 0);
  CHECK(b->state == kTagStateSwapped);

  f.hooks.clear();
  f.hooks.playerFlags = true;
  TagContext* c = f.script({0x3A, 0x21, 0, 0xFF, 0xFF, 0, 0});
  f.step(*c);
  CHECK(f.hooks.log.back() == "camera 0");  // negative duration clamped to 0
}

TEST_CASE("Area transition: SwitchSceneSlot") {
  Fixture f;
  // Other slot empty: nothing changes, but the "previous" area is written.
  CHECK_FALSE(f.scenes.switchActiveSlot(11));
  CHECK(f.scenes.previousAreaId == 11);
  CHECK(f.scenes.activeSlot == 0);
  CHECK(f.hooks.log.empty());

  REQUIRE_FALSE(f.scenes.loadArea(11, 1).has_value());
  f.hooks.logZones = true;
  f.hooks.clear();
  CHECK(f.scenes.switchActiveSlot(11));
  CHECK(f.scenes.activeSlot == 1);
  CHECK(f.hooks.log == std::vector<std::string>{"flip", "zones@1", "music 7", "objects"});
  CHECK(f.scenes.musicTrack == 7);

  // The track is already playing; area 10 has no music.
  f.hooks.clear();
  CHECK(f.scenes.switchActiveSlot(10));
  CHECK(f.scenes.activeSlot == 0);
  CHECK(f.hooks.log == std::vector<std::string>{"flip", "zones@0", "objects"});
  f.hooks.clear();
  CHECK(f.scenes.switchActiveSlot(11));
  CHECK(f.hooks.log == std::vector<std::string>{"flip", "zones@1", "objects"});
}

TEST_CASE("Area transition: transitionScene on contexts in other states") {
  Fixture f;
  REQUIRE_FALSE(f.transition.transitionScene(31).has_value());  // no context: nothing
  TagContext* ctx = f.script({0x03});
  ctx->state = 4;
  REQUIRE_FALSE(f.transition.transitionScene(ctx->poolSlot).has_value());
  CHECK(ctx->state == kTagStateRunning);

  REQUIRE_FALSE(f.scenes.loadArea(11, 1).has_value());
  ctx->state = kTagStateAreaLoaded;  // transition forced by timeout: the inactive slot's scene is removed
  f.hooks.clear();
  REQUIRE_FALSE(f.transition.transitionScene(ctx->poolSlot).has_value());
  CHECK(f.hooks.log == std::vector<std::string>{"remove 11"});
  CHECK(ctx->state == kTagStateRunning);
}

TEST_CASE("Area transition: timeout goes through the world to the scene graph") {
  Fixture f;
  TagContext* ctx = f.script({0x03});
  f.vm.area.contextIndex = ctx->poolSlot;
  f.vm.area.state = 7;
  f.vm.area.objectB = 20;
  f.vm.area.currentArea = 10;
  f.vm.area.lastTime = 0;
  ctx->state = kTagStateAreaLoading;
  f.hooks.clear();
  // `World` has no clock: the elapsed time stays zero and the transition never times out (test_tag_vm covers that path with a
  // dedicated host). Here we only check that the host forwards to the graph.
  f.world.activateSceneObject(20, 10, ctx->poolSlot, 1);
  CHECK(f.hooks.log == std::vector<std::string>{"activate 20@10 table " + std::to_string(ctx->poolSlot) + " flag 1"});
}

// ---------------------------------------------------------------------------------------------------------------------
// Oracle trace replay (optional: OMIKRON_ORACLE_TRACES; needs traces recorded with `trace_zones=1` and `trace_scenar=1`; the
// slot table region, when traced, adds checks).
//
// Replayed inputs, in trace order: opcodes 0x2F and 0x30 (operands, state and cursor before and after), scenario commands
// 3 `TransitionScene` (argument = the context's pool slot) and 9 `SwitchSceneSlot`. Compared outputs: each 0x2F accepted or
// refused (cursor consumed or rewound, context state 10 or 9); the `ActivateAreaTransitionScene` calls (kind 24: object, area,
// table slot, flag) the machine makes, one by one, in order; return to idle after 0x30; the active slot after
// `SwitchSceneSlot` and its return value; with the table: the start area read in the script's slot.
//
// The two triggers the trace does not show are inferred from the call site of the activation they cause:
//   0x408856 (`UpdateAreaTransition+0x326`): loading done (command 3, state 1)
//   0x408732 (`UpdateAreaTransition+0x202`): the context's block ends, `AddTagContextParam(ctx, 3)` (command 2, state 7)
// plus, when command 4 activates the second object from state 6 (site 0x40897f) while the machine is in state 5, a block
// that ended just before. Without an activation, loading done for an object-less request is placed just before the same
// context's next opcode (which resumes once loading is done). These inferences make the timing circular; the rest is not:
// each activation's arguments, the order, machine state consistency at each trigger, acceptance or refusal of each 0x2F
// given machine state and context identity, return to idle.
namespace {

struct Ev {
  enum Kind { Op, OpEnd, ScenarBegin, ScenarEnd, Activate, Slots } kind = Op;
  uint32_t frame = 0;
  uint32_t ptr = 0;
  uint8_t opcode = 0;
  uint8_t operands[6] = {};
  uint16_t state = 0;
  uint32_t cursor = 0;
  int cmd = 0;
  int32_t arg = 0;
  int32_t object = 0, area = 0, table = 0, flag = 0;
  uint32_t caller = 0;
  int32_t ret = 0;
  uint32_t slotArea[2] = {};
  uint32_t slotActive = 0;
};

bool machineCaller(uint32_t caller) { return caller == 0x408856 || caller == 0x408732 || caller == 0x40897f; }

struct ProducedActivation {
  int32_t object, area, table, flag;
};

struct AnyAreaSource : SceneSource {
  Result<std::shared_ptr<formats::Area>> area(uint32_t) override { return std::make_shared<formats::Area>(makeArea()); }
  Result<std::shared_ptr<formats::Scene>> scene(int32_t) override { return fail("no scene"); }
};

struct ActivationHooks : SceneHooks {
  std::vector<ProducedActivation> produced;
  void activateSceneObject(int32_t object, int32_t area, int32_t table, int32_t flag) override { produced.push_back({object, area, table, flag}); }
};

struct Counters {
  size_t traces = 0, requests = 0, accepted = 0, activations = 0, sceneObjects = 0, scenes = 0, switches = 0, idleChecks = 0, areaChecks = 0, mismatches = 0;
};

class Replay {
 public:
  Replay(const std::vector<Ev>& events, bool haveTable, Counters& counters, std::vector<std::string>& samples, const std::string& name)
      : ev_(events), haveTable_(haveTable), n_(counters), samples_(samples), name_(name),
        world_(makeState(512)), vm_(world_), scenes_(source_, world_.scenario(), vm_, &hooks_), transition_(vm_, scenes_) {
    world_.attachScenes(&scenes_);
    world_.attachTransitions(&transition_);
  }

  void run() {
    for (i_ = 0; i_ < ev_.size(); ++i_) {
      const Ev& e = ev_[i_];
      switch (e.kind) {
        case Ev::Slots:
          observed_ = e;
          haveObserved_ = true;
          if (pendingActiveCheck_ && e.frame == pendingActiveFrame_) {
            ++n_.areaChecks;
            if (e.slotActive != static_cast<uint32_t>(scenes_.activeSlot)) bad(e, "active slot " + std::to_string(e.slotActive) + " observed, " + std::to_string(scenes_.activeSlot) + " replayed");
            pendingActiveCheck_ = false;
          }
          break;
        case Ev::Op:
          if (pendingLoaded_ && e.ptr == requester_) {
            pendingLoaded_ = false;
            if (auto err = transition_.endOfFrame()) bad(e, "loading done: " + err->message);
          }
          if (e.opcode == 0x2F) request(e);
          else if (e.opcode == 0x30) start(e);
          else if (e.opcode == 0x39 || e.opcode == 0x3A) sceneObject(e);
          break;
        case Ev::ScenarBegin:
          if (e.cmd == 3) transitionScene(e);
          else if (e.cmd == 9) switchSlot(e);
          break;
        case Ev::Activate:
          if (machineCaller(e.caller)) activation(e);
          break;
        default:
          break;
      }
    }
  }

 private:
  void bad(const Ev& e, const std::string& what) {
    ++n_.mismatches;
    if (samples_.size() < 40) samples_.push_back(name_ + " frame " + std::to_string(e.frame) + ": " + what);
  }

  // Pool slot of an observed context: that of the machine's next activation (up to the next accepted request), else -1.
  int32_t lookaheadIndex() const {
    for (size_t j = i_ + 1; j < ev_.size(); ++j) {
      const Ev& f = ev_[j];
      if (f.kind == Ev::Op && f.opcode == 0x2F) {
        // the next request: stop if it is accepted
        for (size_t k = j + 1; k < ev_.size() && k < j + 64; ++k) {
          if (ev_[k].kind == Ev::OpEnd && ev_[k].ptr == f.ptr && ev_[k].opcode == 0x2F) {
            if (ev_[k].cursor == f.cursor + 6) return -1;
            break;
          }
        }
      }
      if (f.kind == Ev::Activate && machineCaller(f.caller) && f.table != -1) return f.table;
    }
    return -1;
  }
  int32_t lookaheadArea() const {
    for (size_t j = i_ + 1; j < ev_.size(); ++j) {
      if (ev_[j].kind == Ev::Activate && machineCaller(ev_[j].caller)) return ev_[j].area;
      if (ev_[j].kind == Ev::Op && ev_[j].opcode == 0x2F) break;
    }
    return -1;
  }

  void syncSlot(int slot, uint32_t area) {
    if (scenes_.slot(slot).areaId == area) return;
    if (area == kNoArea) {
      scenes_.release(slot);
      return;
    }
    REQUIRE_FALSE(scenes_.switchAreaSlot(slot, area).has_value());
    REQUIRE(scenes_.loadSlotAsync(slot).value());
  }

  TagContext* contextAt(int32_t idx) { return idx < 0 || idx >= 32 ? nullptr : vm_.context(static_cast<size_t>(idx)); }

  // The replayed context of an observed pointer, if still alive (the engine frees those of a slot it reloads).
  TagContext* live(uint32_t ptr) {
    const auto it = idxOf_.find(ptr);
    if (it == idxOf_.end()) return nullptr;
    TagContext* ctx = vm_.context(static_cast<size_t>(it->second));
    const auto owner = ownerOf_.find(it->second);
    return ctx && owner != ownerOf_.end() && owner->second == ptr ? ctx : nullptr;
  }

  // A pool slot's context, only if created for an observed pointer. The original's other contexts (e.g. object scripts linked
  // by 0x3A) are in state 4 when `TransitionScene` targets them: the command restarts them without touching the transition,
  // which the replay need not model.
  TagContext* ownedAt(int32_t idx) {
    const auto owner = ownerOf_.find(static_cast<int>(idx));
    return owner != ownerOf_.end() ? live(owner->second) : nullptr;
  }

  void forget(TagContext* ctx) {
    const int idx = ctx->poolSlot;
    const auto owner = ownerOf_.find(idx);
    if (owner != ownerOf_.end()) {
      idxOf_.erase(owner->second);
      ownerOf_.erase(owner);
    }
    scenes_.forgetContext(ctx);  // a slot entry context freed from outside: the registry must forget it
    vm_.freeContext(ctx);
  }

  // The replayed context of an observed pointer, at the wanted pool slot (-1: any).
  TagContext* contextFor(uint32_t ptr, int32_t wantedIndex, int sceneSlot) {
    if (TagContext* ctx = live(ptr)) {
      if (wantedIndex < 0 || ctx->poolSlot == wantedIndex) {
        ctx->sceneSlot = static_cast<uint8_t>(sceneSlot);
        return ctx;
      }
      forget(ctx);
    }
    if (wantedIndex >= 0) {
      if (TagContext* other = contextAt(wantedIndex)) forget(other);
    }
    static const Bytes placeholder = {0x03};
    std::vector<TagContext*> fillers;
    TagContext* ctx = nullptr;
    for (int guard = 0; guard < 40; ++guard) {
      ctx = vm_.createContext(static_cast<uint8_t>(sceneSlot), placeholder, 0);
      REQUIRE(ctx != nullptr);
      if (wantedIndex < 0 || ctx->poolSlot == wantedIndex) break;
      fillers.push_back(ctx);
      ctx = nullptr;
    }
    for (TagContext* f : fillers) vm_.freeContext(f);
    REQUIRE(ctx != nullptr);
    idxOf_[ptr] = ctx->poolSlot;
    ownerOf_[ctx->poolSlot] = ptr;
    return ctx;
  }

  const Ev* findEnd(const Ev& begin) const {
    for (size_t k = i_ + 1; k < ev_.size() && k < i_ + 256; ++k) {
      if (ev_[k].kind == Ev::OpEnd && ev_[k].ptr == begin.ptr && ev_[k].opcode == begin.opcode) return &ev_[k];
    }
    return nullptr;
  }

  void execute(TagContext& ctx, const Ev& e, size_t operandBytes) {
    codes_.push_back(std::make_unique<Bytes>());
    Bytes& code = *codes_.back();
    code.push_back(e.opcode);
    code.insert(code.end(), e.operands, e.operands + operandBytes);
    ctx.code = code;
    ctx.cursor = 0;
    ctx.state = kTagStateRunning;
    REQUIRE(vm_.step(ctx).ok());
  }

  void request(const Ev& e) {
    const Ev* end = findEnd(e);
    if (!end) return;
    ++n_.requests;
    int16_t area, objA, objB;
    std::memcpy(&area, e.operands, 2);
    std::memcpy(&objA, e.operands + 2, 2);
    std::memcpy(&objB, e.operands + 4, 2);
    const bool consumed = end->cursor == e.cursor + 6;

    int scriptSlot = scenes_.activeSlot;
    if (vm_.area.state == 0) {
      // Set the slots as in the previous frame (table) or around the start area read from the next activation.
      if (haveTable_ && haveObserved_) {
        uint32_t target = 2;
        for (size_t j = i_ + 1; j < ev_.size(); ++j) {
          if (ev_[j].kind == Ev::Slots && ev_[j].frame >= e.frame) {
            for (uint32_t k = 0; k < 2; ++k) {
              if (ev_[j].slotArea[k] == static_cast<uint32_t>(static_cast<uint16_t>(area))) target = k;
            }
            if (target < 2) break;
          }
          if (ev_[j].frame > e.frame + 2) break;
        }
        if (target < 2) scriptSlot = static_cast<int>(1 - target);
        for (int k = 0; k < 2; ++k) syncSlot(k, observed_.slotArea[k]);
        scenes_.activeSlot = static_cast<int>(observed_.slotActive);
      } else {
        const int32_t startArea = lookaheadArea();
        if (startArea >= 0) {
          scriptSlot = scenes_.slot(0).areaId == static_cast<uint32_t>(startArea) ? 0 : scenes_.slot(1).areaId == static_cast<uint32_t>(startArea) ? 1 : scenes_.activeSlot;
          syncSlot(scriptSlot, static_cast<uint32_t>(startArea));
        }
        scenes_.activeSlot = scriptSlot;
      }
    } else {
      scriptSlot = vm_.area.slot >= 0 ? vm_.area.slot : scriptSlot;
    }
    TagContext* ctx = contextFor(e.ptr, consumed ? lookaheadIndex() : -1, scriptSlot);
    execute(*ctx, e, 6);
    const bool accepted = ctx->cursor == 7;
    if (accepted != consumed) bad(e, std::string("0x2F ") + (consumed ? "accepted" : "refused") + " observed, " + (accepted ? "accepted" : "refused") + " replayed (machine state " + std::to_string(vm_.area.state) + ")");
    if (ctx->state != static_cast<int16_t>(end->state)) bad(e, "context state " + std::to_string(end->state) + " observed, " + std::to_string(ctx->state) + " replayed");
    if (accepted && consumed) {
      ++n_.accepted;
      requester_ = e.ptr;
      pendingLoaded_ = vm_.area.state == 3;
      if (haveTable_) {
        // The requested area is loaded in the slot opposite the script's.
        ++n_.areaChecks;
        if (scenes_.slot(1 - scriptSlot).areaId != static_cast<uint32_t>(static_cast<uint16_t>(area))) bad(e, "requested area missing from the opposite slot");
      }
    }
  }

  void start(const Ev& e) {
    int16_t tag;
    std::memcpy(&tag, e.operands, 2);
    TagContext* ctx = contextFor(e.ptr, -1, scenes_.activeSlot);
    const int before = vm_.area.state;
    execute(*ctx, e, 2);
    if (ctx->cursor != 3) bad(e, "0x30 not consumed");
    if (before == 8) {
      ++n_.idleChecks;
      if (vm_.area.state != 0) bad(e, "machine not back to idle after 0x30");
    }
  }

  // Opcodes 0x39 (`ActivateTagAreaScene`) and 0x3A (`LoadTagAreaScene`): the object activation they trigger (call sites 0x403182
  // and 0x40328a) must have the operands' object, flag and table slot; the area depends on the script's slot, unknown here.
  void sceneObject(const Ev& e) {
    const uint32_t site = e.opcode == 0x39 ? 0x403182 : 0x40328a;
    const Ev* observed = nullptr;
    for (size_t j = i_ + 1; j < ev_.size() && j < i_ + 64; ++j) {
      if (ev_[j].kind == Ev::Activate && ev_[j].caller == site) {
        observed = &ev_[j];
        break;
      }
      if (ev_[j].kind == Ev::Op && ev_[j].ptr == e.ptr) break;  // the same context's next opcode: no activation (resume pass)
    }
    if (!observed) return;
    ++n_.sceneObjects;
    TagContext* ctx = contextFor(e.ptr, e.opcode == 0x3A && observed->table >= 0 ? observed->table : -1, scenes_.activeSlot);
    const size_t before = hooks_.produced.size();
    execute(*ctx, e, 6);
    if (hooks_.produced.size() != before + 1) {
      bad(e, "0x" + std::string(e.opcode == 0x39 ? "39" : "3A") + ": activation not produced");
      return;
    }
    const ProducedActivation p = hooks_.produced.back();
    hooks_.produced.pop_back();
    if (p.object != observed->object || p.table != observed->table || p.flag != observed->flag) {
      bad(e, "object activation observed (" + std::to_string(observed->object) + ", table " + std::to_string(observed->table) + ", flag " + std::to_string(observed->flag) + "), replayed (" +
                 std::to_string(p.object) + ", " + std::to_string(p.table) + ", " + std::to_string(p.flag) + ")");
    }
    if (e.opcode == 0x3A && (ctx->state != kTagStateSwapped || (ctx->flags & kTagFlagAreaScene) == 0)) bad(e, "0x3A: flag 4 or state 4 not set");
  }

  // The machine's next activation before the current scenario command ends, or nullptr.
  const Ev* activationInside() const {
    for (size_t j = i_ + 1; j < ev_.size() && j < i_ + 64; ++j) {
      if (ev_[j].kind == Ev::ScenarEnd) return nullptr;
      if (ev_[j].kind == Ev::Activate && machineCaller(ev_[j].caller)) return &ev_[j];
    }
    return nullptr;
  }

  void transitionScene(const Ev& e) {
    TagContext* ctx = ownedAt(e.arg);
    const Ev* inside = activationInside();
    const bool expectActivation = inside && inside->caller == 0x40897f;
    if (!ctx) {
      if (expectActivation) bad(e, "TransitionScene(" + std::to_string(e.arg) + ") on a context unknown to the replay, an activation was expected");
      return;
    }
    ++n_.scenes;
    if (expectActivation && vm_.area.state == 5) REQUIRE_FALSE(transition_.contextReady(*ctx).has_value());  // the block ended just before
    const size_t before = hooks_.produced.size();
    if (auto err = transition_.transitionScene(e.arg)) bad(e, err->message);
    const size_t made = hooks_.produced.size() - before;
    if (made != (expectActivation ? 1u : 0u)) bad(e, "TransitionScene(" + std::to_string(e.arg) + "): " + std::to_string(made) + " activation(s) produced, " + (expectActivation ? "1" : "0") + " expected");
  }

  void switchSlot(const Ev& e) {
    ++n_.switches;
    bool observedRet = true;
    for (size_t j = i_ + 1; j < ev_.size() && j < i_ + 64; ++j) {
      if (ev_[j].kind == Ev::ScenarEnd && ev_[j].cmd == 9) {
        observedRet = ev_[j].ret != 0;
        break;
      }
    }
    const bool switched = scenes_.switchActiveSlot(e.arg);
    if (switched != observedRet) bad(e, "SwitchSceneSlot: return observed " + std::to_string(observedRet) + ", replayed " + std::to_string(switched));
    if (haveTable_) {
      pendingActiveCheck_ = true;
      pendingActiveFrame_ = e.frame;
    }
  }

  void activation(const Ev& e) {
    ++n_.activations;
    if (e.caller == 0x408856) {
      hooks_.produced.clear();
      if (auto err = transition_.endOfFrame()) bad(e, "loading done: " + err->message);
      pendingLoaded_ = false;
    } else if (e.caller == 0x408732) {
      hooks_.produced.clear();
      TagContext* ctx = ownedAt(e.table);
      if (!ctx) {
        bad(e, "block ended on a context unknown to the replay (slot " + std::to_string(e.table) + ")");
        return;
      }
      REQUIRE_FALSE(transition_.contextReady(*ctx).has_value());
    }
    if (hooks_.produced.empty()) {
      bad(e, "observed activation (object " + std::to_string(e.object) + ", site " + std::to_string(e.caller) + ") not produced by the machine, state " + std::to_string(vm_.area.state));
      return;
    }
    const ProducedActivation p = hooks_.produced.front();
    hooks_.produced.erase(hooks_.produced.begin());
    if (p.object != e.object || p.area != e.area || p.table != e.table || p.flag != e.flag) {
      bad(e, "activation observed (object " + std::to_string(e.object) + ", area " + std::to_string(e.area) + ", table " + std::to_string(e.table) + ", flag " + std::to_string(e.flag) + "), replayed (" +
                 std::to_string(p.object) + ", " + std::to_string(p.area) + ", " + std::to_string(p.table) + ", " + std::to_string(p.flag) + ")");
    }
  }

  const std::vector<Ev>& ev_;
  bool haveTable_;
  Counters& n_;
  std::vector<std::string>& samples_;
  std::string name_;
  AnyAreaSource source_;
  ActivationHooks hooks_;
  World world_;
  TagVm vm_;
  SceneSlots scenes_;
  AreaTransition transition_;
  std::map<uint32_t, int> idxOf_;   // observed pointer -> replayed pool slot
  std::map<int, uint32_t> ownerOf_;  // and the reverse
  std::vector<std::unique_ptr<Bytes>> codes_;
  size_t i_ = 0;
  Ev observed_;
  bool haveObserved_ = false;
  bool pendingLoaded_ = false, pendingActiveCheck_ = false;
  uint32_t pendingActiveFrame_ = 0, requester_ = 0;
};

}  // namespace

TEST_CASE("Oracle: area transition machine reproduces traced 0x2F, 0x30, TransitionScene and SwitchSceneSlot") {
  const char* tracesDir = std::getenv("OMIKRON_ORACLE_TRACES");
  if (!tracesDir) {
    MESSAGE("OMIKRON_ORACLE_TRACES not set: oracle check skipped");
    return;
  }
  Counters n;
  std::vector<std::string> samples;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(tracesDir)) {
    const std::string name = entry.path().filename().string();
    if (!entry.is_regular_file() || name.rfind("oracle_trace_", 0) != 0 || entry.path().extension() != ".bin") continue;
    std::string header;
    {
      std::ifstream in(entry.path(), std::ios::binary);
      std::vector<char> head(kTraceHeaderSize);
      in.read(head.data(), static_cast<std::streamsize>(head.size()));
      if (std::memcmp(head.data(), "OMIKTRC2", 8) != 0) continue;
      header = std::string(head.data() + 16);
    }
    if (header.find("trace_zones=1") == std::string::npos || header.find("trace_scenar=1") == std::string::npos) continue;
    const int slotRegion = replay::findRegion(header, "SceneFicheSlots");

    std::vector<Ev> events;
    std::set<uint32_t> watched;  // contexts that requested a transition: their later opcodes are kept
    std::vector<uint8_t> image(0x30, 0);
    uint32_t lastArea[2] = {0xFFFFFFFF, 0xFFFFFFFF}, lastActive = 0;
    size_t transitions = 0;
    replay::forEachRecord(entry.path().string(), nullptr, [&](const replay::Rec& r) {
      Ev e;
      e.frame = r.frame;
      if (r.kind == 6 || r.kind == 7) {
        e.opcode = static_cast<uint8_t>(r.w[0]);
        e.ptr = r.w[1];
        e.cursor = r.w[2];
        e.state = static_cast<uint16_t>(r.w[3] & 0xFFFF);
        if (r.kind == 6) {
          if (e.opcode == 0x2F) watched.insert(e.ptr);
          const bool sceneObject = e.opcode == 0x39 || e.opcode == 0x3A;
          if (e.opcode != 0x2F && e.opcode != 0x30 && !sceneObject && !watched.count(e.ptr)) return;
          std::memcpy(e.operands, &r.w[4], 6);
          e.kind = Ev::Op;
        } else {
          if (e.opcode != 0x2F && e.opcode != 0x30) return;
          e.kind = Ev::OpEnd;
        }
        if (e.kind == Ev::Op && e.opcode != 0x2F && e.opcode != 0x30 && e.opcode != 0x39 && e.opcode != 0x3A) {
          e.opcode = 0xFF;  // another opcode of a watched context: only marks the time
        }
        events.push_back(e);
      } else if (r.kind == 20 || r.kind == 21) {
        const int cmd = static_cast<int>(r.w[0] & 0xFFFF);
        if (cmd != 3 && cmd != 9) return;
        e.kind = r.kind == 20 ? Ev::ScenarBegin : Ev::ScenarEnd;
        e.cmd = cmd;
        e.arg = static_cast<int32_t>(r.w[1]);
        e.ret = static_cast<int32_t>(r.w[5]);
        events.push_back(e);
      } else if (r.kind == 24) {
        e.kind = Ev::Activate;
        e.object = static_cast<int32_t>(r.w[0]);
        e.area = static_cast<int32_t>(r.w[1]);
        e.table = static_cast<int32_t>(r.w[2]);
        e.flag = static_cast<int32_t>(r.w[3]);
        e.caller = r.w[5];
        events.push_back(e);
      } else if (r.kind == 27 && slotRegion >= 0 && r.w[0] == static_cast<uint32_t>(slotRegion) && r.w[1] + 16 <= image.size()) {
        std::memcpy(&image[r.w[1]], &r.w[2], 16);
        uint32_t w[12];
        std::memcpy(w, image.data(), sizeof w);
        if (w[2] != lastArea[0] || w[6] != lastArea[1] || w[8] != lastActive) {
          lastArea[0] = w[2];
          lastArea[1] = w[6];
          lastActive = w[8];
          e.kind = Ev::Slots;
          e.slotArea[0] = w[2];
          e.slotArea[1] = w[6];
          e.slotActive = w[8];
          events.push_back(e);
        }
      }
      (void)transitions;
    });
    bool any = false;
    for (const Ev& e : events) any = any || (e.kind == Ev::Op && e.opcode == 0x2F);
    if (!any) continue;
    ++n.traces;
    Replay replayer(events, slotRegion >= 0, n, samples, entry.path().parent_path().filename().string());
    replayer.run();
  }
  MESSAGE(n.traces << " trace(s): " << n.requests << " 0x2F requests (" << n.accepted << " accepted), " << n.activations << " machine activations, " << n.sceneObjects << " 0x39 / 0x3A activations, "
                   << n.scenes << " TransitionScene, " << n.switches << " SwitchSceneSlot, " << n.idleChecks << " returns to idle, " << n.areaChecks
                   << " area or slot checks, " << n.mismatches << " mismatch(es)");
  for (const auto& s : samples) MESSAGE(s);
  CHECK(n.mismatches == 0);
}

// Corpus: every game script runs from the start state with the slot registry and transition machine attached (areas and scenes
// from `IAM\AREA` and `IAM\SCENE`). No error is allowed: every area requested by 0x2D and 0x2F exists and loads. A started
// transition is driven to completion as the engine does frame by frame.
TEST_CASE("Corpus: game scripts run with the area transition machine") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto start = files.read("IAM/START");
  REQUIRE(start.ok());
  GameSceneSource source(files);

  size_t total = 0, errors = 0, blocked = 0, launched = 0, completedTransitions = 0, stillRunning = 0;
  auto exec = [&](std::span<const uint8_t> code, const std::vector<uint32_t>& entries, const std::string& what, int areaToLoad) {
    for (uint32_t entry : entries) {
      auto state = formats::ScenarioState::fromStartFile(start.value());
      REQUIRE(state.ok());
      World world(std::move(state.value()));
      TagVm vm(world);
      GraphHooks hooks;
      SceneSlots scenes(source, world.scenario(), vm, &hooks);
      AreaTransition transition(vm, scenes);
      world.attachScenes(&scenes);
      world.attachTransitions(&transition);
      GameRandom random(12345u);
      vm.setRandom(&random);
      if (areaToLoad >= 0) {
        if (scenes.loadArea(static_cast<uint32_t>(areaToLoad), 0).has_value()) continue;  // area without a scenario table entry
        (void)scenes.loadSlotAsync(0);
      }
      TagContext* ctx = vm.createContext(0, code, entry);
      REQUIRE(ctx != nullptr);
      ctx->state = kTagStateRunning;
      ctx->cursor = entry;
      ctx->locals = std::array<int16_t, 4>{0, 0, 0, 0};
      ++total;
      const auto r = vm.run(*ctx, 100000);
      if (!r.ok()) {
        ++errors;
        if (errors <= 8) MESSAGE(what << " @" << entry << ": " << r.error());
        continue;
      }
      if (r.value().status == TagStatus::Blocked) ++blocked;
      if (vm.activeContextIndex != -1) {
        ++launched;
        // Following frames: loading ends, activated objects finish their scripts (TransitionScene), the block ends.
        for (int frame = 0; frame < 6 && vm.area.state != 0; ++frame) {
          if (auto e = transition.endOfFrame()) {
            ++errors;
            MESSAGE(what << " @" << entry << ": " << e->message);
            break;
          }
          for (int idx = 0; idx < 4; ++idx) {
            if (vm.area.contextIndex < 0) break;
            if (auto e = transition.transitionScene(vm.area.contextIndex)) {
              ++errors;
              MESSAGE(what << " @" << entry << ": " << e->message);
              break;
            }
            if (vm.area.contextIndex < 0) break;  // TransitionScene finished the block
            if (TagContext* waiting = vm.context(static_cast<size_t>(vm.area.contextIndex))) {
              if (vm.area.state == 5 || vm.area.state == 7) (void)transition.contextReady(*waiting);
            }
          }
        }
        if (vm.area.state == 0) ++completedTransitions;
        else ++stillRunning;
      }
    }
  };

  for (const char* name : {"SCENE", "AREA", "DIALOG"}) {
    const auto bytes = files.read(std::string("IAM/") + name);
    REQUIRE(bytes.ok());
    const auto container = formats::IamContainer::parse(bytes.value());
    REQUIRE(container.ok());
    for (size_t i = 0; i < container.value().count(); ++i) {
      const auto record = container.value().record(i);
      REQUIRE(record.ok());
      const std::string what = std::string(name) + " " + std::to_string(i);
      if (std::string(name) == "SCENE") {
        const auto v = formats::parseScene(record.value());
        REQUIRE(v.ok());
        exec(v.value().record, tagScriptEntries(v.value()), what, -1);
      } else if (std::string(name) == "AREA") {
        const auto v = formats::parseArea(record.value());
        REQUIRE(v.ok());
        exec(v.value().record, tagScriptEntries(v.value()), what, static_cast<int>(i));
      } else {
        const auto v = formats::parseDialog(record.value());
        REQUIRE(v.ok());
        exec(v.value().record, tagScriptEntries(v.value()), what, -1);
      }
    }
  }
  const auto global = files.read("IAM/GLOBAL");
  REQUIRE(global.ok());
  const auto g = formats::parseGlobal(global.value());
  REQUIRE(g.ok());
  exec(g.value().record, tagScriptEntries(g.value()), "GLOBAL", -1);

  MESSAGE(total << " scripts run, " << launched << " area transitions started (" << completedTransitions << " completed, " << stillRunning
                << " running), " << blocked << " scripts blocked by a transition, " << errors << " errors");
  CHECK(errors == 0);
  CHECK(launched > 0);
}
