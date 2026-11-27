#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "core/game_random.h"
#include "formats/iam_area.h"
#include "formats/iam_container.h"
#include "formats/iam_dialog.h"
#include "formats/iam_global.h"
#include "formats/iam_scene.h"
#include "formats/iam_state.h"
#include "game/world.h"
#include "vm/scenario_host.h"
#include "vm/tag_interpreter.h"
#include "vm/tag_script_refs.h"

using namespace omikron;
using namespace omikron::vm;

namespace {

using Bytes = std::vector<uint8_t>;

struct MockHost : TagHost {
  std::map<int32_t, int32_t> vars;
  Result<int32_t> getVariable(int32_t index) override {
    if (index < 0 || index >= 0x200) return fail("variable outside the state");
    return vars[index];
  }
  bool setVariable(int32_t index, int32_t value) override {
    if (index < 0 || index >= 0x200) return false;
    vars[index] = value;
    return true;
  }
};

template <class R>
std::string why(const R& r) {
  return r.ok() ? std::string() : r.error();
}

// Runs `code` (ending with 0x03) to the end and returns the context.
TagContext run(const Bytes& code, MockHost& host, TagPass pass = TagPass::Execute) {
  TagContext ctx;
  ctx.code = code;
  ctx.state = kTagStateRunning;
  for (int i = 0; i < 1000 && ctx.state == kTagStateRunning; ++i) {
    const auto r = stepTag(ctx, host, pass);
    REQUIRE_MESSAGE(r.ok(), why(r));
    REQUIRE(r.value() == TagStatus::Executed);
  }
  return ctx;
}

constexpr uint8_t END = 0x03;
Bytes push(int8_t v) { return {0x07, static_cast<uint8_t>(v)}; }
Bytes pushVar(uint16_t i) { return {0x0A, static_cast<uint8_t>(i), static_cast<uint8_t>(i >> 8)}; }

Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}

}  // namespace

TEST_CASE("TAG stack: constants, scenario variable and pop") {
  MockHost host;
  host.vars[0xAA] = 77;
  const Bytes code = cat({push(-3), {0x08, 0x34, 0x12}, {0x09, 0x78, 0x56, 0x34, 0x12}, pushVar(0xAA), {END}});
  const TagContext ctx = run(code, host);
  CHECK(ctx.depth == 4);
  CHECK(ctx.stack[0] == -3);
  CHECK(ctx.stack[1] == 0x1234);
  CHECK(ctx.stack[2] == 0x12345678);
  CHECK(ctx.stack[3] == 77);
  CHECK(ctx.state == kTagStateStopped);

  const TagContext dropped = run(cat({push(1), push(2), {0x0B}, {END}}), host);
  CHECK(dropped.depth == 1);
  CHECK(dropped.stack[0] == 1);
}

TEST_CASE("TAG stack: the left operand is the top") {
  MockHost host;
  host.vars[0xAA] = 5;
  // The game pushes the constant then the variable: `07 1E 0A AA 00 1A` = variable 0xAA < 30.
  CHECK(run(cat({push(30), pushVar(0xAA), {0x1A}, {END}}), host).stack[0] == 1);
  CHECK(run(cat({push(30), pushVar(0xAA), {0x1B}, {END}}), host).stack[0] == 0);  // 5 > 30
  CHECK(run(cat({push(5), pushVar(0xAA), {0x1C}, {END}}), host).stack[0] == 1);   // 5 <= 5
  CHECK(run(cat({push(5), pushVar(0xAA), {0x1D}, {END}}), host).stack[0] == 1);   // 5 >= 5
  CHECK(run(cat({push(5), pushVar(0xAA), {0x19}, {END}}), host).stack[0] == 1);
  CHECK(run(cat({push(5), pushVar(0xAA), {0x1E}, {END}}), host).stack[0] == 0);

  // Subtraction and division: top OP second.
  const TagContext sub = run(cat({push(3), push(10), {0x20}, {END}}), host);
  CHECK(sub.depth == 1);
  CHECK(sub.stack[0] == 7);
  CHECK(run(cat({push(3), push(12), {0x22}, {END}}), host).stack[0] == 4);
  CHECK(run(cat({push(3), push(4), {0x1F}, {END}}), host).stack[0] == 7);
  CHECK(run(cat({push(3), push(4), {0x21}, {END}}), host).stack[0] == 12);
  CHECK(run(cat({push(6), push(3), {0x23}, {END}}), host).stack[0] == 2);
  CHECK(run(cat({push(6), push(3), {0x24}, {END}}), host).stack[0] == 7);
  CHECK(run(cat({push(0), push(3), {0x25}, {END}}), host).stack[0] == 0);
  CHECK(run(cat({push(0), push(3), {0x26}, {END}}), host).stack[0] == 1);
  CHECK(run(cat({push(0), push(0), {0x26}, {END}}), host).stack[0] == 0);
}

TEST_CASE("TAG stack: unary operators") {
  MockHost host;
  CHECK(run(cat({push(5), {0x27}, {END}}), host).stack[0] == -5);
  CHECK(run(cat({push(5), {0x28}, {END}}), host).stack[0] == 0);
  CHECK(run(cat({push(0), {0x28}, {END}}), host).stack[0] == 1);
  CHECK(run(cat({push(5), {0x29}, {END}}), host).stack[0] == ~5);
}

TEST_CASE("TAG variables: immediate assignments and copy") {
  MockHost host;
  run(cat({{0x0C, 0x01, 0x00},                  // ClearTagVariable 1
           {0x0D, 0x02, 0x00},                  // SetTagVariableOne 2
           {0x0E, 0x03, 0x00, 0xFE},            // SetTagVariableByte 3, -2
           {0x0F, 0x04, 0x00, 0x34, 0xB2},      // SetTagVariableShort 4, 0xB234 (signed 16-bit value)
           {0x10, 0x05, 0x00, 0x78, 0x56, 0x34, 0x12},
           {0x11, 0x06, 0x00, 0x05, 0x00},      // variable 6 = variable 5
           {END}}),
      host);
  CHECK(host.vars[1] == 0);
  CHECK(host.vars[2] == 1);
  CHECK(host.vars[3] == -2);
  CHECK(host.vars[4] == static_cast<int16_t>(0xB234));
  CHECK(host.vars[5] == 0x12345678);
  CHECK(host.vars[6] == 0x12345678);
}

TEST_CASE("TAG variables: StoreTagValueToVariable and operations on a variable") {
  MockHost host;
  host.vars[10] = 100;
  run(cat({push(7), {0x12, 0x14, 0x00}, {END}}), host);  // variable 20 = popped value
  CHECK(host.vars[20] == 7);

  // variable OP top: Sub = variable - top, Div = variable / top.
  run(cat({push(30), {0x14, 0x0A, 0x00}, {END}}), host);
  CHECK(host.vars[10] == 70);
  run(cat({push(7), {0x16, 0x0A, 0x00}, {END}}), host);
  CHECK(host.vars[10] == 10);
  run(cat({push(5), {0x13, 0x0A, 0x00}, {END}}), host);
  CHECK(host.vars[10] == 15);
  run(cat({push(2), {0x15, 0x0A, 0x00}, {END}}), host);
  CHECK(host.vars[10] == 30);
  run(cat({push(0x0F), {0x17, 0x0A, 0x00}, {END}}), host);
  CHECK(host.vars[10] == 14);
  run(cat({push(0x21), {0x18, 0x0A, 0x00}, {END}}), host);
  CHECK(host.vars[10] == 0x2F);
}

TEST_CASE("TAG resume pass: stack and variable copies run, other writes do not") {
  MockHost host;
  host.vars[10] = 100;
  host.vars[11] = 9;
  const TagContext ctx = run(cat({{0x0D, 0x02, 0x00},            // SetTagVariableOne: no effect
                                  push(30), {0x14, 0x0A, 0x00},  // SubTagVariable: pops, does not write
                                  push(4), {0x12, 0x0C, 0x00},   // Store: pops, does not write
                                  {0x11, 0x0D, 0x00, 0x0B, 0x00},  // AssignTagVariableFromVar: no pass check
                                  push(1), {END}}),
                             host, TagPass::Resume);
  CHECK(ctx.depth == 1);
  CHECK_FALSE(host.vars.count(2));
  CHECK(host.vars[10] == 100);
  CHECK_FALSE(host.vars.count(12));
  CHECK(host.vars[13] == 9);
}

TEST_CASE("TAG jumps: conditional jumps pop, the base is the byte after the offset") {
  MockHost host;
  // 0: push 1; 2: JumpTagIfTrue +2 (base 5) -> 7; 5: push 11 (not run); 7: push 22; 9: end
  const Bytes t = cat({push(1), {0x05, 0x02, 0x00}, push(11), push(22), {END}});
  const TagContext a = run(t, host);
  CHECK(a.depth == 1);
  CHECK(a.stack[0] == 22);

  const Bytes f = cat({push(0), {0x05, 0x02, 0x00}, push(11), push(22), {END}});
  const TagContext b = run(f, host);
  CHECK(b.depth == 2);
  CHECK(b.stack[0] == 11);

  const Bytes g = cat({push(0), {0x06, 0x02, 0x00}, push(11), push(22), {END}});
  CHECK(run(g, host).depth == 1);

  const Bytes j = cat({{0x04, 0x02, 0x00}, push(11), push(22), {END}});  // 0: jump +2 -> 5
  CHECK(run(j, host).depth == 1);
}

TEST_CASE("TAG switch: compares the top without popping, jumps when the value differs") {
  MockHost host;
  // 0: push 5; 2: SwitchTagCaseByte (jump +3, case 5); 6: push 100; 8: jump +3; 11: push 200 (missed-case target);
  // 13: end
  auto prog = [&](int8_t value, int8_t caseValue) {
    return cat({push(value), {0x2A, 0x05, 0x00, static_cast<uint8_t>(caseValue)}, push(100), {0x04, 0x02, 0x00}, push(60),
                {END}});
  };
  // matching case: enters the body (push 100) then jumps to the end
  const TagContext hit = run(prog(5, 5), host);
  CHECK(hit.depth == 2);
  CHECK(hit.stack[0] == 5);  // the top is not popped
  CHECK(hit.stack[1] == 100);
  // missed case: jumps past the body, to push 60
  const TagContext miss = run(prog(5, 6), host);
  CHECK(miss.depth == 2);
  CHECK(miss.stack[1] == 60);

  // 16-bit case (may be indirect) and 32-bit case
  const Bytes s16 = cat({{0x08, 0x34, 0x12}, {0x2B, 0x00, 0x00, 0x34, 0x12}, push(1), {END}});
  CHECK(run(s16, host).depth == 2);
  const Bytes s32 = cat({{0x09, 0x78, 0x56, 0x34, 0x12}, {0x2C, 0x00, 0x00, 0x78, 0x56, 0x34, 0x12}, push(1), {END}});
  CHECK(run(s32, host).depth == 2);
}

TEST_CASE("TAG locals: indirect reference") {
  MockHost host;
  host.vars[0x21] = 55;
  TagContext ctx;
  const Bytes code = cat({{0x0A, 0x00, 0x40}, {END}});  // PushTagScenarioVariable var[0] (indirect)
  ctx.code = code;
  ctx.state = kTagStateRunning;
  ctx.locals = std::array<int16_t, 4>{0x1234, 0x21, 0, 0};  // word 1 = entity tied to the zone
  REQUIRE(stepTag(ctx, host).ok());
  CHECK(ctx.stack[0] == 55);

  SUBCASE("without a variable table") {
    TagContext c;
    c.code = code;
    c.state = kTagStateRunning;
    CHECK_FALSE(stepTag(c, host).ok());
  }
  SUBCASE("index outside the table") {
    const Bytes bad = cat({{0x0A, 0x03, 0x40}, {END}});
    TagContext c;
    c.code = bad;
    c.state = kTagStateRunning;
    c.locals = std::array<int16_t, 4>{};
    CHECK_FALSE(stepTag(c, host).ok());
  }
}

TEST_CASE("TAG errors: stack, division, variable, jump") {
  MockHost host;
  auto fails = [&](const Bytes& code) {
    TagContext ctx;
    ctx.code = code;
    ctx.state = kTagStateRunning;
    for (int i = 0; i < 100 && ctx.state == kTagStateRunning; ++i) {
      const auto r = stepTag(ctx, host);
      if (!r.ok()) return true;
    }
    return false;
  };
  CHECK(fails(cat({{0x0B}, {END}})));                              // pop from an empty stack
  CHECK(fails(cat({push(1), {0x1F}, {END}})));                     // binary operator with a single element
  CHECK(fails(cat({push(0), push(5), {0x22}, {END}})));            // division by zero
  CHECK(fails(cat({push(0), {0x16, 0x01, 0x00}, {END}})));         // same on a variable
  CHECK(fails(cat({{0x0C, 0xFF, 0x7F}, {END}})));                  // variable outside the state
  Bytes overflow;
  for (int i = 0; i < 17; ++i) overflow.insert(overflow.end(), {0x07, 0x01});
  overflow.push_back(END);
  CHECK(fails(overflow));                                          // one element past the sixteen
  CHECK(fails(Bytes{0x04, 0xFF, 0x3F, END}));                      // jump outside the script
}

TEST_CASE("TAG no-effect opcodes: reserved, nop, operand skip") {
  MockHost host;
  const TagContext ctx = run(cat({{0x02}, {0x4A}, {0x64, 1, 2, 3, 4}, {0x79, 1, 2}, {0x65}, {0x00}, push(9), {END}}), host);
  CHECK(ctx.depth == 1);
  CHECK(ctx.stack[0] == 9);
}

TEST_CASE("TAG: all 153 opcodes are handled") {
  // No opcode returns NotPorted: an opcode acting on the world calls `TagHost::world`.
  MockHost host;
  for (unsigned op = 0; op <= kMaxTagOpcode; ++op) {
    Bytes code(16, 0);
    code[0] = static_cast<uint8_t>(op);
    code[15] = END;
    TagContext ctx;
    ctx.code = code;
    ctx.state = kTagStateRunning;
    ctx.depth = 2;  // enough for the stack operators
    const auto r = stepTag(ctx, host);
    if (r.ok()) CHECK_MESSAGE(r.value() != TagStatus::NotPorted, "opcode " << op);
  }
}

TEST_CASE("TAG runTag: stops on 0x03 and on the instruction limit") {
  MockHost host;
  TagContext ctx;
  const Bytes code = cat({push(1), push(2), {END}});
  ctx.code = code;
  ctx.state = kTagStateRunning;
  const auto r = runTag(ctx, host);
  REQUIRE(r.ok());
  CHECK(r.value().steps == 3);
  CHECK(r.value().status == TagStatus::Executed);
  CHECK(ctx.state == kTagStateStopped);

  TagContext loop;
  const Bytes forever = cat({{0x04, 0x00, 0x00}, {END}});  // jumps to itself... that is, to the next instruction: no loop
  loop.code = forever;
  loop.state = kTagStateRunning;
  CHECK(runTag(loop, host, 10).ok());
}

// A 16-bit immediate with bit 0x4000 set is not a constant: the handler reads it as a local variable reference (ReadTagOperand),
// like any "v" operand.
TEST_CASE("TAG SetTagVariableShort: a value with bit 0x4000 is an indirect reference") {
  MockHost host;
  TagContext ctx;
  const Bytes code = cat({{0x0F, 0x04, 0x00, 0x34, 0xF2}, {END}});
  ctx.code = code;
  ctx.state = kTagStateRunning;
  CHECK_FALSE(stepTag(ctx, host).ok());  // no local variable table
}

TEST_CASE("ScenarioHost: variables of the game scenario state") {
  // 0x2000-byte buffer as in tests/test_iam_state.cpp: 4 variables at 0x58C, the other sections empty.
  std::vector<uint8_t> buffer(formats::kScenarioStateSize, 0);
  auto put32 = [&](size_t o, uint32_t v) { for (int i = 0; i < 4; ++i) buffer[o + i] = static_cast<uint8_t>(v >> (8 * i)); };
  auto put16 = [&](size_t o, uint16_t v) { buffer[o] = static_cast<uint8_t>(v); buffer[o + 1] = static_cast<uint8_t>(v >> 8); };
  put32(0x00, 0x67);
  put32(0x04, 0x013109DC);
  put32(0x08, 0x58C);
  put32(0x0C, 0x59C);                          // area -> scene table: 2 entries
  for (size_t k = 2; k < 6; ++k) put32(0x08 + 4 * k, 0x5A0);
  put16(0x20, 4);
  put16(0x22, 2);
  put16(0x586, 1);
  put16(0x588, 0xFFFF);
  auto state = formats::ScenarioState::fromBuffer(buffer);
  REQUIRE_MESSAGE(state.ok(), why(state));
  ScenarioHost host(state.value());
  const Bytes code = cat({push(41), {0x12, 0x02, 0x00}, pushVar(2), push(1), {0x1F}, {END}});
  TagContext ctx;
  ctx.code = code;
  ctx.state = kTagStateRunning;
  REQUIRE(runTag(ctx, host).ok());
  CHECK(ctx.stack[0] == 42);
  CHECK(state.value().getScenarioVariable(2).value() == 41);
  CHECK_FALSE(state.value().getScenarioVariable(4).ok());  // outside the section
}

// Needs the game installation (OMIKRON_GAME_DIR). Every game script runs from the start state (`IAM\START`) to its end, with an
// inert world. No error is allowed: the original's stack, variables and jumps never leave their bounds on these scripts.
TEST_CASE("TAG: game scripts run without error in an inert world") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto start = files.read("IAM/START");
  REQUIRE(start.ok());

  size_t completed = 0, yielded = 0, blocked = 0, errors = 0, total = 0;
  std::map<unsigned, size_t> opcodes;
  auto exec = [&](std::span<const uint8_t> code, const std::vector<uint32_t>& entries, const std::string& what) {
    for (uint32_t entry : entries) {
      auto state = formats::ScenarioState::fromStartFile(start.value());
      REQUIRE(state.ok());
      game::World host(std::move(state.value()));
      TagContext ctx;
      ctx.code = code;
      ctx.cursor = entry;
      ctx.state = kTagStateRunning;
      ctx.locals = std::array<int16_t, 4>{0, 0, 0, 0};  // zone context
      TagVm machine(host);
      GameRandom random(12345u);
      machine.setRandom(&random);
      const auto r = machine.run(ctx, 100000);
      ++total;
      if (!r.ok()) {
        ++errors;
        if (errors <= 5) MESSAGE(what << " @" << entry << ": " << r.error());
      } else if (r.value().status == TagStatus::Yield) {
        ++yielded;
        ++opcodes[0x3D];
      } else if (r.value().status == TagStatus::Blocked) {
        ++blocked;
      } else {
        ++completed;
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
        exec(v.value().record, tagScriptEntries(v.value()), what);
      } else if (std::string(name) == "AREA") {
        const auto v = formats::parseArea(record.value());
        REQUIRE(v.ok());
        exec(v.value().record, tagScriptEntries(v.value()), what);
      } else {
        const auto v = formats::parseDialog(record.value());
        REQUIRE(v.ok());
        exec(v.value().record, tagScriptEntries(v.value()), what);
      }
    }
  }
  const auto global = files.read("IAM/GLOBAL");
  REQUIRE(global.ok());
  const auto g = formats::parseGlobal(global.value());
  REQUIRE(g.ok());
  exec(g.value().record, tagScriptEntries(g.value()), "GLOBAL");

  MESSAGE(total << " scripts: " << completed << " completed (0x03), " << yielded << " suspended by 0x3D, " << blocked
                << " blocked by an area transition, " << errors << " errors");
  CHECK(errors == 0);
  CHECK(total == 6594);
  CHECK(completed + yielded + blocked == total);
}
