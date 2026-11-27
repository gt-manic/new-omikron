#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "core/trace_writer.h"
#include "game/world.h"
#include "trace_replay.h"
#include "vm/tag_interpreter.h"

using namespace omikron;
using namespace omikron::game;
using namespace omikron::vm;

namespace {

constexpr size_t kFirstSection = 0x58C;

// Minimal scenario state: 8 variables, 2 areas, 4 placements, 8 spawns, 32 addresses, 64 zones (same layout rules as
// tests/test_iam_state.cpp: consecutive sections, 4-byte aligned except the last).
std::vector<uint8_t> makeStateBuffer() {
  std::vector<uint8_t> b(formats::kScenarioStateSize, 0);
  auto put32 = [&](size_t o, uint32_t v) { std::memcpy(&b[o], &v, 4); };
  auto put16 = [&](size_t o, uint16_t v) { std::memcpy(&b[o], &v, 2); };
  const uint16_t counts[6] = {8, 2, 4, 8, 32, 64};
  const int bits[6] = {32, 16, 2, 1, 1, 1};
  size_t pos = kFirstSection;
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
  return b;
}

formats::ScenarioState makeState() {
  auto s = formats::ScenarioState::fromBuffer(makeStateBuffer());
  REQUIRE(s.ok());
  return std::move(s.value());
}

struct CountingListener : World::Listener {
  int zoneChanges = 0;
  void zonesChanged() override { ++zoneChanges; }
};

}  // namespace

TEST_CASE("World: scenario state zones and addresses") {
  World world(makeState());
  CountingListener listener;
  world.setListener(&listener);
  TagVm vm(world);
  // 1: EnableTagZone 5; 4: EnableTagAddress 9; 7: EnableTagZone 0x8003 (single-use bit ignored); 10: DisableTagZone 5;
  // 13: DisableTagAddress 9; 16: end
  static const std::vector<uint8_t> code = {0x02, 0x40, 5, 0, 0x57, 9, 0, 0x40, 0x03, 0x80, 0x41, 5, 0, 0x58, 9, 0, 0x03};
  TagContext ctx;
  ctx.code = code;
  ctx.state = kTagStateRunning;
  ctx.cursor = 1;

  REQUIRE(vm.step(ctx).ok());  // EnableTagZone 5
  CHECK(world.scenario().getScenarioFlag(5).value() == 1);
  CHECK(listener.zoneChanges == 1);
  REQUIRE(vm.step(ctx).ok());  // EnableTagAddress 9
  CHECK(world.scenario().isAddressEnabled(9).value());
  REQUIRE(vm.step(ctx).ok());  // EnableTagZone 0x8003
  CHECK(world.scenario().getScenarioFlag(3).value() == 1);
  REQUIRE(vm.step(ctx).ok());  // DisableTagZone 5
  CHECK(world.scenario().getScenarioFlag(5).value() == 0);
  CHECK(world.scenario().getScenarioFlag(3).value() == 1);
  REQUIRE(vm.step(ctx).ok());  // DisableTagAddress 9
  CHECK_FALSE(world.scenario().isAddressEnabled(9).value());
  CHECK(listener.zoneChanges == 3);
  CHECK(world.unsupported().empty());
}

TEST_CASE("World: resume pass has no effect, out-of-state indices are rejected") {
  World world(makeState());
  TagVm vm(world);
  static const std::vector<uint8_t> code = {0x40, 5, 0, 0x57, 200, 0, 0x03};
  TagContext ctx;
  ctx.code = code;
  ctx.state = kTagStateRunning;
  REQUIRE(vm.step(ctx, TagPass::Resume).ok());
  CHECK(world.scenario().getScenarioFlag(5).value() == 0);  // the resume pass leaves the state alone
  REQUIRE(vm.step(ctx, TagPass::Resume).ok());

  ctx.cursor = 3;
  CHECK_FALSE(vm.step(ctx).ok());  // address 200: past the state's 32 addresses
}

TEST_CASE("World: opcodes without a system are counted") {
  World world(makeState());
  TagVm vm(world);
  static const std::vector<uint8_t> code = {0x5C, 1, 0, 0x5C, 2, 0, 0x89, 0x03};
  TagContext ctx;
  ctx.code = code;
  ctx.state = kTagStateRunning;
  REQUIRE(vm.run(ctx).ok());
  CHECK(world.unsupported().at(0x5C) == 2);
  CHECK(world.unsupported().at(0x89) == 1);
}

// Scenario timer (0x6E to 0x73, `GameTimer`): settings only apply while stopped, 0x71 counts in seconds, bit 0x10 returns
// the duration.
TEST_CASE("World: scenario timer") {
  World world(makeState());
  uint32_t now = 1000;
  world.gameTimeMs = [&] { return now; };
  TagVm vm(world);
  // 0: 0x6E reset; 1: 0x71 duration 5 s; 4: 0x70 resume; 5: 0x73 -> variable 3; 8: 0x6F halt; 9: 0x72 flags 0x10;
  // 12: 0x73 -> variable 4; 15: end
  static const std::vector<uint8_t> code = {0x6E, 0x71, 5, 0, 0x70, 0x73, 3, 0, 0x6F, 0x72, 0x10, 0, 0x73, 4, 0, 0x03};
  TagContext ctx;
  ctx.code = code;
  ctx.state = kTagStateRunning;
  REQUIRE(vm.step(ctx).ok());
  CHECK(world.timer().flags == 1);
  REQUIRE(vm.step(ctx).ok());
  CHECK(world.timer().duration == 5000);
  REQUIRE(vm.step(ctx).ok());  // the reference is game time, bits 0 and 4 are cleared
  CHECK(world.timer().reference == 1000);
  CHECK(world.timer().flags == 0);
  now = 1750;
  REQUIRE(vm.step(ctx).ok());
  CHECK(world.scenario().getScenarioVariable(3).value() == 750);
  REQUIRE(vm.step(ctx).ok());  // halt
  CHECK(world.timer().flags == 1);
  REQUIRE(vm.step(ctx).ok());  // timer stopped: flags are written (bit 0 always set)
  CHECK(world.timer().flags == 0x11);
  REQUIRE(vm.step(ctx).ok());  // bit 0x10: the duration, not the elapsed time
  CHECK(world.scenario().getScenarioVariable(4).value() == 5000);
  // Running timer: duration and flags can no longer be set.
  GameTimer t;
  CHECK(t.resume(10) == false);  // not stopped
  CHECK(t.setDuration(7) == false);
  CHECK(t.setFlags(0x10) == false);
  CHECK(t.halt() == true);
  CHECK(t.halt() == false);
  CHECK(world.unsupported().empty());
}

// 0x80 `MoveTagObjectsBetweenLists`, 0x94 / 0x95 inventory snapshot: order reverses on each pass (insertion at the head).
TEST_CASE("World: moving between object lists and inventory snapshot") {
  World world(makeState());
  ObjectLists& lists = world.objectLists();
  for (size_t i = 0; i < 18; ++i) world.scenario().setObjectSlot(0, i, -1);  // the initial state memory is zero: empty slots are -1
  for (size_t i = 0; i < 256; ++i) world.scenario().setObjectSlot(1, i, -1);
  lists.recount(0, 18);
  lists.recount(1, 256);
  REQUIRE(lists.insert(0, 10));
  REQUIRE(lists.insert(0, 11));
  REQUIRE(lists.insert(0, 12));  // [12, 11, 10]
  world.scenario().setScenarioVariable(2, 2);
  TagVm vm(world);
  // 0x80 list 0 -> list 1, count in variable 2, result in variable 3
  static const std::vector<uint8_t> move = {0x80, 0, 0, 1, 0, 2, 0, 3, 0, 0x03};
  TagContext ctx;
  ctx.code = move;
  ctx.state = kTagStateRunning;
  REQUIRE(vm.step(ctx).ok());
  CHECK(world.scenario().getScenarioVariable(3).value() == 2);
  CHECK(lists.count(0) == 1);
  CHECK(lists.slot(0, 0) == 10);
  CHECK(lists.count(1) == 2);
  CHECK(lists.slot(1, 0) == 11);  // the second one moved goes first
  CHECK(lists.slot(1, 1) == 12);
  // -1: everything left; a full destination caps the count
  world.scenario().setScenarioVariable(2, -1);
  lists.recount(1, 2);
  ctx.cursor = 0;
  REQUIRE(vm.step(ctx).ok());
  CHECK(world.scenario().getScenarioVariable(3).value() == 0);
  CHECK(lists.count(0) == 1);
  // snapshot: 0x94 copies, 0x95 empties then restores (at the head, one by one) and copies back the active record's five words
  auto record = world.scenario().activePersoRecordMutable();
  REQUIRE(record.size() >= 0x10E);
  const uint16_t words[5] = {7, 8, 9, 10, 0xFFFF};
  std::memcpy(record.data() + 0x104, words, sizeof words);
  lists.recount(0, 18);
  lists.recount(1, 256);
  static const std::vector<uint8_t> save = {0x94, 0x95, 0x03};
  ctx.code = save;
  ctx.cursor = 0;
  REQUIRE(vm.step(ctx).ok());
  REQUIRE(lists.insert(0, 99));
  const uint16_t other[5] = {1, 2, 3, 4, 5};
  std::memcpy(record.data() + 0x104, other, sizeof other);
  REQUIRE(vm.step(ctx).ok());
  CHECK(lists.count(0) == 1);
  CHECK(lists.slot(0, 0) == 10);
  uint16_t back[5];
  std::memcpy(back, record.data() + 0x104, sizeof back);
  CHECK(std::equal(std::begin(back), std::end(back), std::begin(words)));
}

struct CinematicHooks : World::ScenarioHooks {
  bool started = false;
  void startCinematicScene() override { started = true; }
};

TEST_CASE("World: 0x98 starts the cinematic scene") {
  World world(makeState());
  CinematicHooks hooks;
  world.attachScenario(&hooks);
  TagVm vm(world);
  static const std::vector<uint8_t> code = {0x98, 0x03};
  TagContext ctx;
  ctx.code = code;
  ctx.state = kTagStateRunning;
  REQUIRE(vm.step(ctx).ok());
  CHECK(hooks.started);
}

// ---------------------------------------------------------------------------------------------------------------------
// Replay against the real scenario state. Traces with the `ScenarioState` region (sim module) hold a full snapshot, then the
// 16-byte chunks changed at the end of each frame. Each tag opcode that writes this state (variables, zones, addresses) runs on
// our state, and at the end of the frame the bytes it changed are compared to the real engine's.
// The state is resynced to the observed one every frame (other writers exist: scenario commands, zones, gameplay).

namespace {

}  // namespace

namespace {
constexpr size_t kRecordSize = kTraceRecordSize;
using Rec = replay::Rec;
}  // namespace

TEST_CASE("Oracle: tag writes to the scenario state match the real state") {
  const char* dir = std::getenv("OMIKRON_ORACLE_TRACES");
  if (!dir) {
    MESSAGE("OMIKRON_ORACLE_TRACES not set: oracle check skipped");
    return;
  }

  size_t files = 0, ops = 0, skipped = 0, checkedBytes = 0, mismatches = 0, frames = 0, reloadFrames = 0;
  std::vector<std::string> samples;
  std::map<unsigned, size_t> perOpcode;

  for (const auto& e : std::filesystem::recursive_directory_iterator(dir)) {
    const std::string name = e.path().filename().string();
    if (!e.is_regular_file() || name.rfind("oracle_trace_", 0) != 0 || e.path().extension() != ".bin") continue;
    std::ifstream in(e.path(), std::ios::binary);
    std::vector<char> head(kTraceHeaderSize);
    in.read(head.data(), static_cast<std::streamsize>(head.size()));
    if (std::memcmp(head.data(), "OMIKTRC2", 8) != 0) continue;
    const int region = replay::findRegion(std::string(head.data() + 16), "ScenarioState");
    if (region < 0) continue;
    ++files;

    std::vector<uint8_t> observed(0x1640, 0);
    uint32_t base = 0, currentFrame = 0, prevSeq = 0;
    std::optional<World> world;
    std::optional<TagVm> vm;
    GameRandom random(12345u);
    std::set<size_t> touched;
    std::map<uint32_t, std::pair<int, int32_t>> lastEnd;  // ctx -> (depth, top) after the last opcode
    // 0x56 ReadTagCharacterStatIntoVar writes a character stat into a variable; the bare test `World` lacks the value. The next
    // read of that variable by 0x0A PushTagScenarioVariable in the same context gives it (stack top after the opcode); it is
    // applied before the writes that depend on it (e.g. player lives read, then decremented).
    std::map<uint32_t, int32_t> statVariable, pendingRead;  // ctx -> variable written by 0x56 / read by the current 0x0A
    // `LoadScenarioFromSave` (0x408fc0, the save) and `LoadScenarioStart` (0x40e060, `IAM\START`) replace the whole scenario
    // state mid-frame; later opcodes write the new state, which the trace only gives at frame end, so such a frame is not
    // compared. The trace only marks the FIRST run of a function (`cover` record): a second load in the same trace goes unseen.
    bool reloaded = false;

    auto closeFrame = [&] {
      if (reloaded && !touched.empty()) ++reloadFrames;
      if (!touched.empty() && world && !reloaded) {
        ++frames;
        const auto disk = replay::scenarioToDiskForm(observed, base);
        for (size_t i : touched) {
          ++checkedBytes;
          if (world->scenario().bytes()[i] != disk[i]) {
            ++mismatches;
            if (samples.size() < 10) {
              char buf[160];
              std::snprintf(buf, sizeof buf, "frame %u, byte %#zx: predicted %02x, observed %02x", currentFrame, i,
                            world->scenario().bytes()[i], disk[i]);
              samples.push_back(buf);
            }
          }
        }
      }
      touched.clear();
      reloaded = false;
      if (!observed.empty() && base != 0) {  // resync to the observed state
        auto s = formats::ScenarioState::fromBuffer(replay::scenarioToDiskForm(observed, base));
        if (s.ok()) {
          world.emplace(std::move(s.value()));
          vm.emplace(*world);
          vm->setRandom(&random);
        }
      }
    };

    std::vector<char> chunk(kRecordSize * 8192);
    bool stop = false;
    while (in && !stop) {
      in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
      const size_t n = static_cast<size_t>(in.gcount()) / kRecordSize;
      for (size_t i = 0; i < n; ++i) {
        const char* r = &chunk[i * kRecordSize];
        Rec rec;
        std::memcpy(&rec.seq, r, 4);
        std::memcpy(&rec.frame, r + 4, 4);
        std::memcpy(&rec.kind, r + 8, 2);
        std::memcpy(rec.w, r + 12, 24);
        if (rec.seq != prevSeq + 1) {
          stop = true;
          break;
        }
        prevSeq = rec.seq;
        if (rec.frame != currentFrame) {
          closeFrame();
          currentFrame = rec.frame;
        }
        if (rec.kind == 28 && rec.w[0] == static_cast<uint32_t>(region)) {
          if (rec.w[1] != 0) base = rec.w[1];
        } else if (rec.kind == 27 && rec.w[0] == static_cast<uint32_t>(region)) {
          const size_t off = rec.w[1];
          if (off + 16 <= observed.size()) std::memcpy(&observed[off], &rec.w[2], 16);
        } else if (rec.kind == 26 && (rec.w[0] == 0x00408fc0 || rec.w[0] == 0x0040e060)) {  // `cover`: first run of a state load
          reloaded = true;
        } else if (rec.kind == 7) {  // op_end: stack after the opcode
          lastEnd[rec.w[1]] = {static_cast<int>(rec.w[4]), static_cast<int32_t>(rec.w[5])};
          const auto read = pendingRead.find(rec.w[1]);
          if (read != pendingRead.end()) {
            if (rec.w[0] == 0x0A && world) world->setVariable(read->second, static_cast<int32_t>(rec.w[5]));
            pendingRead.erase(read);
          }
        } else if (rec.kind == 6 && vm) {
          const uint32_t opcode = rec.w[0];
          if (opcode == 0x56 || opcode == 0x0A) {
            uint8_t operands[8];
            std::memcpy(operands, &rec.w[4], 8);
            const size_t at = opcode == 0x56 ? 4 : 0;
            const int32_t variable = static_cast<int16_t>(operands[at] | operands[at + 1] << 8);
            const auto st = statVariable.find(rec.w[1]);
            if (opcode == 0x56 && (variable & 0x4000) == 0) statVariable[rec.w[1]] = variable;
            if (opcode == 0x0A && st != statVariable.end() && st->second == variable) {
              pendingRead[rec.w[1]] = variable;
              statVariable.erase(st);
            }
            continue;
          }
          const bool writesState = (opcode >= 0x0C && opcode <= 0x18 && opcode != 0x0A && opcode != 0x0B) || opcode == 0x40 ||
                                   opcode == 0x41 || opcode == 0x57 || opcode == 0x58;
          if (!writesState) continue;
          if (opcode <= 0x18) {  // a replayed write of the same variable before the read: the value read is no longer 0x56's
            const auto st = statVariable.find(rec.w[1]);
            if (st != statVariable.end() && st->second == static_cast<int16_t>(rec.w[4] & 0xffff)) {
              // 0x13 to 0x18 compute on the old value, the stat the test lacks (e.g. lives read, +1, rewritten by 0x5D with no
              // 0x0A): write skipped, the variable stays unknown until read.
              if (opcode >= 0x13) {
                ++skipped;
                continue;
              }
              statVariable.erase(st);
            }
          }
          ++ops;
          // Stack before the opcode: the depth and top observed after the previous one.
          TagContext ctx;
          std::vector<uint8_t> code(0x100, 0);
          code[0x80] = static_cast<uint8_t>(opcode);
          std::memcpy(&code[0x81], &rec.w[4], 8);
          ctx.code = code;
          ctx.cursor = 0x80;
          ctx.state = kTagStateRunning;
          const auto it = lastEnd.find(rec.w[1]);
          const bool needsTop = opcode == 0x12 || (opcode >= 0x13 && opcode <= 0x18);
          if (needsTop) {
            if (it == lastEnd.end() || it->second.first < 1 || it->second.first > 16) {
              ++skipped;
              continue;
            }
            ctx.depth = static_cast<uint16_t>(it->second.first);
            ctx.stack[ctx.depth - 1] = it->second.second;
          }
          const auto before = world->scenario().bytes();
          const std::vector<uint8_t> snapshot(before.begin(), before.end());
          const auto s = vm->step(ctx);
          if (!s.ok()) {
            ++skipped;
            continue;
          }
          ++perOpcode[opcode];
          const auto after = world->scenario().bytes();
          for (size_t k = 0; k < after.size(); ++k) {
            if (after[k] != snapshot[k]) touched.insert(k);
          }
        }
      }
      if (n == 0) break;
    }
    closeFrame();
  }

  std::string per;
  for (const auto& [op, c] : perOpcode) per += " " + std::to_string(op) + ":" + std::to_string(c);
  MESSAGE(files << " trace(s) with the scenario state, " << ops << " writes replayed (" << skipped
                << " skipped: unknown stack or operand), " << frames << " frames, " << checkedBytes << " bytes compared ("
                << reloadFrames << " state-load frame(s) not compared)\n  per opcode:" << per);
  for (const auto& s : samples) MESSAGE(s);
  CHECK(files >= 1);
  CHECK(mismatches == 0);
}

struct PresentationHost : World::Listener {
  std::vector<std::pair<uint16_t, std::vector<int32_t>>> received;
  bool presentation(uint16_t opcode, std::span<const int32_t> args, const vm::TagContext&) override {
    received.push_back({opcode, std::vector<int32_t>(args.begin(), args.end())});
    return true;
  }
};

// Presentation opcodes (message, fades, music...) go to the display host; without one they are counted. The radar (0x92 / 0x93)
// is plain state.
TEST_CASE("World: presentation opcodes are forwarded to the display host") {
  World world(makeState());
  TagVm vm(world);
  // 0x5C message 7; 0x84 screen fade; 0x92 radar; 0x35 debug trace; end
  static const std::vector<uint8_t> code = {0x5C, 7, 0, 0x84, 0x92, 0x35, 1, 0, 0x03};
  TagContext ctx;
  ctx.code = code;
  ctx.state = kTagStateRunning;
  REQUIRE(vm.run(ctx).ok());
  CHECK(world.unsupported().at(0x5C) == 1);  // no host
  CHECK(world.unsupported().at(0x84) == 1);
  CHECK(world.radarEnabled);
  CHECK(world.unsupported().count(0x92) == 0);
  CHECK(world.unsupported().count(0x35) == 0);  // the debug trace has no effect
  PresentationHost host;
  World other(makeState());
  other.setListener(&host);
  TagVm vm2(other);
  TagContext ctx2;
  ctx2.code = code;
  ctx2.state = kTagStateRunning;
  REQUIRE(vm2.run(ctx2).ok());
  REQUIRE(host.received.size() == 2);
  CHECK(host.received[0].first == 0x5C);
  CHECK(host.received[0].second == std::vector<int32_t>{7});
  CHECK(host.received[1].first == 0x84);
  CHECK(other.unsupported().empty());
}
