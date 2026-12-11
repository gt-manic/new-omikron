#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "core/trace_writer.h"
#include "vm/tag_interpreter.h"
#include "vm/tag_trace.h"

using namespace omikron;
using namespace omikron::vm;

namespace {

using Bytes = std::vector<uint8_t>;

struct Rec {
  uint32_t seq, frame;
  uint16_t kind, tid;
  uint32_t w[6];
};

struct TraceFile {
  std::vector<char> header;
  std::vector<Rec> records;
};

TraceFile readTrace(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  std::vector<char> all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  REQUIRE(all.size() >= kTraceHeaderSize);
  TraceFile t;
  t.header.assign(all.begin(), all.begin() + kTraceHeaderSize);
  REQUIRE((all.size() - kTraceHeaderSize) % kTraceRecordSize == 0);
  for (size_t o = kTraceHeaderSize; o < all.size(); o += kTraceRecordSize) {
    Rec r;
    std::memcpy(&r.seq, &all[o], 4);
    std::memcpy(&r.frame, &all[o + 4], 4);
    std::memcpy(&r.kind, &all[o + 8], 2);
    std::memcpy(&r.tid, &all[o + 10], 2);
    std::memcpy(r.w, &all[o + 12], 24);
    t.records.push_back(r);
  }
  return t;
}

std::string tempPath(const std::string& name) {
  return (std::filesystem::temp_directory_path() / ("omikron_test_" + name)).string();
}

struct VarHost : TagHost {
  Result<int32_t> getVariable(int32_t) override { return 0; }
  bool setVariable(int32_t, int32_t) override { return true; }
};

constexpr uint16_t kEnter = 4, kExit = 5, kOp = 6, kOpEnd = 7;

}  // namespace

TEST_CASE("TraceWriter: v2 header and 36-byte records") {
  const std::string path = tempPath("writer.bin");
  {
    auto w = TraceWriter::create(path, {{"profile", "test"}, {"state", "start"}});
    REQUIRE(w.ok());
    w.value().setFrame(7);
    w.value().emit(TraceKind::Rand, 123, 0x401000);
    w.value().emit(TraceKind::Frame, 0x3F800000u, 1, 0, 0, 5, 6);
    CHECK(w.value().recordCount() == 2);
    CHECK(w.value().flush());
  }
  const TraceFile t = readTrace(path);
  CHECK(std::memcmp(t.header.data(), "OMIKTRC2", 8) == 0);
  uint32_t recordSize, headerSize;
  std::memcpy(&recordSize, t.header.data() + 8, 4);
  std::memcpy(&headerSize, t.header.data() + 12, 4);
  CHECK(recordSize == 36);
  CHECK(headerSize == 4096);
  const std::string text(t.header.data() + 16);
  CHECK(text.find("source=engine\n") != std::string::npos);
  CHECK(text.find("profile=test\n") != std::string::npos);
  REQUIRE(t.records.size() == 2);
  CHECK(t.records[0].seq == 1);
  CHECK(t.records[1].seq == 2);
  CHECK(t.records[0].frame == 7);
  CHECK(t.records[0].kind == 3);
  CHECK(t.records[0].w[0] == 123);
  CHECK(t.records[0].w[1] == 0x401000);
  CHECK(t.records[1].kind == 1);
  CHECK(t.records[1].w[0] == 0x3F800000u);
  CHECK(t.records[1].w[5] == 6);
  std::filesystem::remove(path);

  CHECK_FALSE(TraceWriter::create("/nonexistent-dir/x.bin").ok());
}

TEST_CASE("OracleTagTracer: tag_enter, op, op_end and tag_exit of a script") {
  const std::string path = tempPath("vm.bin");
  // 1: push 1; 3: push 5; 5: LessThan (top 5 < second 1 -> 0); 6: JumpTagIfFalse +1 -> 10; 9: nop (skipped); 10: End
  const Bytes code = {0x02, 0x07, 0x01, 0x07, 0x05, 0x1A, 0x06, 0x01, 0x00, 0x02, 0x03};
  VarHost host;
  TagVm vm(host);
  {
    auto w = TraceWriter::create(path);
    REQUIRE(w.ok());
    w.value().setFrame(3);
    OracleTagTracer tracer(w.value());
    vm.setTracer(&tracer);
    TagContext* ctx = vm.createContext(0, code, 1);
    ctx->mode = 2;
    ctx->state = kTagStateRunning;
    ctx->cursor = 1;
    vm.activeScriptDepth = 1;
    REQUIRE(vm.run(*ctx).ok());
  }
  const TraceFile t = readTrace(path);
  // enter, (op, op_end) x5: push, push, compare, jump, end, exit
  REQUIRE(t.records.size() == 12);
  for (size_t i = 0; i < t.records.size(); ++i) {
    CHECK(t.records[i].seq == i + 1);
    CHECK(t.records[i].frame == 3);
  }
  const Rec& enter = t.records[0];
  CHECK(enter.kind == kEnter);
  CHECK(enter.w[2] == 1);   // state
  CHECK(enter.w[3] == 2);   // mode
  CHECK(enter.w[4] == 0x07);  // byte at cursor

  const Rec& push = t.records[1];
  CHECK(push.kind == kOp);
  CHECK(push.w[0] == 0x07);
  CHECK(push.w[1] == enter.w[0]);               // same context
  CHECK(push.w[2] == enter.w[1] + 1);           // cursor right after the opcode byte
  CHECK(push.w[3] == 1);                        // state
  CHECK((push.w[4] & 0xFF) == 0x01);            // first operand byte
  CHECK(((push.w[4] >> 8) & 0xFF) == 0x07);     // then the next script bytes
  const Rec& pushEnd = t.records[2];
  CHECK(pushEnd.kind == kOpEnd);
  CHECK(pushEnd.w[0] == 0x07);
  CHECK(pushEnd.w[2] == enter.w[1] + 2);        // after the operand
  CHECK(pushEnd.w[4] == 1);                     // depth
  CHECK(pushEnd.w[5] == 1);                     // top

  CHECK(t.records[4].w[4] == 2);                // second push: depth 2
  CHECK(t.records[4].w[5] == 5);
  const Rec& cmp = t.records[6];
  CHECK(cmp.kind == kOpEnd);
  CHECK(cmp.w[0] == 0x1A);
  CHECK(cmp.w[4] == 1);
  CHECK(cmp.w[5] == 0);                         // 5 < 1 is false

  const Rec& jumpEnd = t.records[8];
  CHECK(jumpEnd.w[0] == 0x06);
  CHECK(jumpEnd.w[4] == 0);                     // the jump pops
  CHECK(jumpEnd.w[5] == 0xFFFFFFFFu);           // empty stack
  CHECK(jumpEnd.w[2] == enter.w[1] + 9);        // cursor: jump target (position 10)

  const Rec& endOp = t.records[10];
  CHECK(endOp.kind == kOpEnd);
  CHECK(endOp.w[0] == 0x03);
  CHECK(endOp.w[3] == 0);                       // state 0 after 0x03

  const Rec& exit = t.records[11];
  CHECK(exit.kind == kExit);
  CHECK(exit.w[2] == 0);                        // state
  CHECK(exit.w[3] == 0);                        // mode reset to 0 by the end of a mode 2 script
  std::filesystem::remove(path);
}

TEST_CASE("OracleTagTracer: a stopped context emits only tag_enter and tag_exit, an area wait no op") {
  const std::string path = tempPath("idle.bin");
  const Bytes code = {0x02, 0x2F, 1, 0, 2, 0, 3, 0, 0x03};
  VarHost host;
  TagVm vm(host);
  {
    auto w = TraceWriter::create(path);
    REQUIRE(w.ok());
    OracleTagTracer tracer(w.value());
    vm.setTracer(&tracer);
    TagContext* idle = vm.createContext(0, code, 0);  // no script: cursor 0, state 0
    REQUIRE(vm.run(*idle).ok());
    TagContext* waiting = vm.createContext(0, code, 1);
    waiting->state = kTagStateRunning;
    waiting->cursor = 1;
    vm.activeContextIndex = 3;
    REQUIRE(vm.run(*waiting).ok());
  }
  const TraceFile t = readTrace(path);
  REQUIRE(t.records.size() == 4);
  CHECK(t.records[0].kind == kEnter);
  CHECK(t.records[0].w[2] == 0);
  CHECK(t.records[0].w[4] == 0x02);
  CHECK(t.records[1].kind == kExit);
  CHECK(t.records[2].kind == kEnter);
  CHECK(t.records[2].w[4] == 0x2F);
  CHECK(t.records[3].kind == kExit);
  CHECK(t.records[3].w[2] == kTagStateAreaPending);  // 0x2F sets state 9
  std::filesystem::remove(path);
}

TEST_CASE("OracleTagTracer: unreadable cursor, bytes past the script, block walk") {
  const std::string path = tempPath("block.bin");
  // mode 2 at 1: nop; push 9; End. The script ends right after the push operand: following bytes read as zero.
  const Bytes code = {0x00, 0x02, 0x07, 0x09, 0x03};
  VarHost host;
  TagVm vm(host);
  {
    auto w = TraceWriter::create(path);
    REQUIRE(w.ok());
    OracleTagTracer tracer(w.value());
    vm.setTracer(&tracer);
    TagContext* ctx = vm.createContext(0, code, 0, 1, 0);
    ctx->cursor = 400;  // outside the script
    REQUIRE(vm.run(*ctx).ok());          // state 0: tag_enter / tag_exit with an unreadable byte
    ctx->cursor = 0;
    REQUIRE(vm.executeBlock(*ctx).ok()); // each handler is traced, in resume pass
  }
  const TraceFile t = readTrace(path);
  REQUIRE(t.records.size() == 6);
  CHECK(t.records[0].w[4] == 0xFFFFFFFFu);
  CHECK(t.records[2].kind == kOp);   // nop
  CHECK(t.records[4].kind == kOp);   // push 9
  CHECK(t.records[4].w[4] == ((0x03u << 8) | 0x09u));  // 09, then byte 03, then zeros
  CHECK(t.records[4].w[5] == 0);
  CHECK(t.records[5].kind == kOpEnd);
  CHECK(t.records[5].w[5] == 9);
  std::filesystem::remove(path);
}

// The oracle tools read engine traces: `trace_dump.py --verify` accepts them and `trace_diff.py` sees no difference
// between two identical runs. Optional: OMIKRON_ORACLE_TOOLS points to the tools directory.
TEST_CASE("Oracle tools: trace_dump --verify and trace_diff accept engine traces") {
  const char* tools = std::getenv("OMIKRON_ORACLE_TOOLS");
  if (!tools) {
    MESSAGE("OMIKRON_ORACLE_TOOLS not set: oracle tools check skipped");
    return;
  }
  const Bytes code = {0x02, 0x07, 0x01, 0x07, 0x05, 0x1A, 0x06, 0x01, 0x00, 0x02, 0x03};
  auto produce = [&](const std::string& path) {
    VarHost host;
    TagVm vm(host);
    auto w = TraceWriter::create(path, {{"profile", "test"}});
    REQUIRE(w.ok());
    OracleTagTracer tracer(w.value());
    vm.setTracer(&tracer);
    for (uint32_t frame = 1; frame <= 3; ++frame) {
      w.value().setFrame(frame);
      TagContext* ctx = vm.createContext(0, code, 1);
      ctx->mode = 2;
      ctx->state = kTagStateRunning;
      ctx->cursor = 1;
      vm.activeScriptDepth = 1;
      REQUIRE(vm.run(*ctx).ok());
      vm.freeContext(ctx);
      w.value().emit(TraceKind::Frame, 0x3F800000u, 1, 0, 0, 0, 0);
    }
    REQUIRE(w.value().flush());
  };
  const std::string a = tempPath("tool_a.bin"), b = tempPath("tool_b.bin");
  produce(a);
  produce(b);
  const std::string dir = tools;
  // The interpreter CMake found, not `python` from the PATH: on Windows that name can resolve to the Microsoft Store
  // alias, which only prints "Python was not found" (exit code 9009).
  // Double quotes (understood by `sh` and `cmd`); `cmd /c` strips the first and last ones of the line, hence the extra pair.
  const std::string python = "\"" OMIKRON_PYTHON_EXECUTABLE "\" ";
#ifdef _WIN32
  const auto run = [&](const std::string& args) { return std::system(("\"" + python + args + " > NUL\"").c_str()); };
#else
  const auto run = [&](const std::string& args) { return std::system((python + args + " > /dev/null").c_str()); };
#endif
  CHECK(run("\"" + dir + "/trace_dump.py\" \"" + a + "\" --verify") == 0);
  CHECK(run("\"" + dir + "/trace_dump.py\" \"" + a + "\" --kind op op_end") == 0);
  CHECK(run("\"" + dir + "/trace_diff.py\" \"" + a + "\" \"" + b + "\"") == 0);
  std::filesystem::remove(a);
  std::filesystem::remove(b);
}
