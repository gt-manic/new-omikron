#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "vm/tag_interpreter.h"
#include "vm/tag_opcodes.h"

using namespace omikron::vm;

namespace {

// Oracle trace format: header (v1: 12 bytes; v2: `OMIKTRC2` signature, record size, header size), then 36-byte records:
// seq, frame, kind, thread, 6 words.
constexpr size_t kRecordSize = 36;
constexpr uint16_t kKindTagEnter = 4, kKindTagExit = 5, kKindOp = 6;

struct Record {
  uint32_t seq, frame;
  uint16_t kind, thread;
  uint32_t w[6];
};

// Context state between two opcodes: where the cursor should resume.
struct Expected {
  bool valid = false;
  uint32_t next = 0;       // expected cursor (fall-through)
  uint32_t alternate = 0;  // expected cursor if the jump is taken, or the 0x2F rewind; 0: none
};

struct Stats {
  size_t ops = 0, checked = 0, mismatches = 0, detailedFiles = 0, plainFiles = 0, skippedTargets = 0;
  std::map<unsigned, size_t> perOpcode, perOpcodeMismatch;
  std::vector<std::string> samples;
};

// Decodes the instruction seen by the oracle: the opcode and the 8 bytes after it. The instruction sits in the middle of a
// large buffer so that relative jumps (forward or backward) stay in bounds.
bool expectedFor(uint8_t opcode, uint64_t operandBytes, uint32_t cursor, Expected& out) {
  constexpr uint32_t kBase = 0x8000;
  std::vector<uint8_t> buf(0x10000, 0);
  buf[kBase] = opcode;
  std::memcpy(&buf[kBase + 1], &operandBytes, 8);
  const auto r = decodeTagInstruction(buf, kBase);
  if (!r.ok()) return false;
  const TagInstruction& ins = r.value();

  // `cursor`: position right after the opcode byte; the next instruction's cursor is its opcode + 1.
  const uint32_t next = cursor + ins.info->operandSize + 1;
  out.valid = true;
  out.next = next;
  out.alternate = 0;
  if (ins.target) out.alternate = cursor - 1 + (*ins.target - kBase) + 1;
  if (opcode == 0x04) {  // unconditional jump: never falls through
    out.next = out.alternate;
    out.alternate = 0;
  }
  if (opcode == 0x2F) out.alternate = cursor;  // HandleAreasTag rewinds: the opcode runs again
  return true;
}

// Traces recorded without `trace_opdetail` have zero operand bytes: jump targets are not observable, only the advance by
// operand size is.
bool hasOperandDetail(const std::filesystem::path& file, size_t headerSize) {
  std::ifstream in(file, std::ios::binary);
  in.seekg(static_cast<std::streamoff>(headerSize));
  std::vector<char> chunk(kRecordSize * 4096);
  while (in) {
    in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    const size_t n = static_cast<size_t>(in.gcount()) / kRecordSize;
    for (size_t i = 0; i < n; ++i) {
      uint16_t kind;
      uint32_t e, f;
      std::memcpy(&kind, &chunk[i * kRecordSize + 8], 2);
      std::memcpy(&e, &chunk[i * kRecordSize + 12 + 16], 4);
      std::memcpy(&f, &chunk[i * kRecordSize + 12 + 20], 4);
      if (kind == kKindOp && (e || f)) return true;
    }
    if (n == 0) break;
  }
  return false;
}

void run(const std::filesystem::path& file, Stats& st) {
  std::ifstream in(file, std::ios::binary);
  REQUIRE(in.good());
  char head[16];
  in.read(head, 16);
  REQUIRE(in.gcount() == 16);
  const bool v2 = std::memcmp(head, "OMIKTRC2", 8) == 0;
  REQUIRE((v2 || std::memcmp(head, "OMIKTRC1", 8) == 0));
  uint32_t headerSize = 12;
  if (v2) std::memcpy(&headerSize, head + 12, 4);
  in.seekg(headerSize);
  const bool detailed = hasOperandDetail(file, headerSize);
  ++(detailed ? st.detailedFiles : st.plainFiles);

  std::map<uint32_t, Expected> byContext;
  std::vector<char> chunk(kRecordSize * 4096);
  while (in) {
    in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    const size_t n = static_cast<size_t>(in.gcount()) / kRecordSize;
    for (size_t i = 0; i < n; ++i) {
      Record r;
      std::memcpy(&r.seq, &chunk[i * kRecordSize], 4);
      std::memcpy(&r.frame, &chunk[i * kRecordSize + 4], 4);
      std::memcpy(&r.kind, &chunk[i * kRecordSize + 8], 2);
      std::memcpy(&r.thread, &chunk[i * kRecordSize + 10], 2);
      std::memcpy(r.w, &chunk[i * kRecordSize + 12], 24);

      if (r.kind == kKindTagEnter || r.kind == kKindTagExit) {
        byContext.erase(r.w[0]);  // a new pass: the cursor restarts from an entry point
        continue;
      }
      if (r.kind != kKindOp) continue;

      const uint32_t opcode = r.w[0], ctx = r.w[1], cursor = r.w[2];
      uint64_t operandBytes;
      std::memcpy(&operandBytes, &r.w[4], 8);
      ++st.ops;

      Expected& exp = byContext[ctx];
      if (exp.valid) {
        ++st.checked;
        if (cursor != exp.next && cursor != exp.alternate) {
          ++st.mismatches;
          if (st.samples.size() < 10) {
            char buf[160];
            std::snprintf(buf, sizeof buf, "%s seq %u frame %u ctx %#x: cursor %#x, expected %#x or %#x",
                          file.filename().string().c_str(), r.seq, r.frame, ctx, cursor, exp.next, exp.alternate);
            st.samples.push_back(buf);
          }
        }
      }
      exp = Expected{};
      if (opcode == 0x03) continue;  // end of script: nothing expected
      if (opcode > kMaxTagOpcode || !expectedFor(static_cast<uint8_t>(opcode), operandBytes, cursor, exp)) {
        ++st.mismatches;
        if (st.samples.size() < 10) st.samples.push_back("undecodable opcode " + std::to_string(opcode));
        exp = Expected{};
      } else if (!detailed && (opcode == 0x04 || opcode == 0x05 || opcode == 0x06 || (opcode >= 0x2A && opcode <= 0x2C) ||
                               opcode == 0x2F)) {
        exp = Expected{};  // target not observable without operand detail
        ++st.skippedTargets;
      } else {
        ++st.perOpcode[opcode];
      }
    }
    if (n == 0) break;
  }
}

}  // namespace

// For each opcode the real engine ran under the oracle, the next opcode's cursor in the same context is the one the decoder
// predicts (operand size, jump and case targets). Optional: OMIKRON_ORACLE_TRACES names a folder (searched recursively)
// of `oracle_trace_*.bin` files.
TEST_CASE("Oracle: in-game cursor advance matches the decoder") {
  const char* dir = std::getenv("OMIKRON_ORACLE_TRACES");
  if (!dir) {
    MESSAGE("OMIKRON_ORACLE_TRACES not set: oracle check skipped");
    return;
  }

  std::vector<std::filesystem::path> files;
  for (const auto& e : std::filesystem::recursive_directory_iterator(dir)) {
    const std::string name = e.path().filename().string();
    if (e.is_regular_file() && name.rfind("oracle_trace_", 0) == 0 && e.path().extension() == ".bin") {
      files.push_back(e.path());
    }
  }
  std::sort(files.begin(), files.end());
  REQUIRE_MESSAGE(!files.empty(), "no trace in " << dir);

  Stats st;
  for (const auto& f : files) run(f, st);
  MESSAGE(files.size() << " traces (" << st.detailedFiles << " with operands, " << st.plainFiles << " without), "
                       << st.ops << " opcodes run, " << st.checked << " advances checked, "
                       << st.perOpcode.size() << " distinct opcodes, " << st.skippedTargets
                       << " unobservable jump targets");
  for (const std::string& s : st.samples) MESSAGE(s);
  CHECK(st.mismatches == 0);
  CHECK(st.checked > 0);
}

// ---------------------------------------------------------------------------------------------------------------------
// Interpreter replay: after each ported opcode, the real engine's stack (depth and top), state and cursor match what
// `stepTag` predicts from the traced opcode and operands. Scenario variables are not traced: a read (0x0A) takes the value
// observed on top of the stack, the others are 0.

namespace {

constexpr uint16_t kKindOpEnd = 7;

struct ReplayHost : TagHost {
  std::map<int32_t, int32_t> vars;
  omikron::Result<int32_t> getVariable(int32_t index) override { return vars[index]; }
  bool setVariable(int32_t index, int32_t value) override {
    vars[index] = value;
    return true;
  }
};

struct Pending {
  bool valid = false;
  uint32_t opcode = 0, cursor = 0;
  int16_t state = 0;
  uint64_t operands = 0;
};

struct ContextModel {
  bool inRun = false;  // between `tag_enter` and `tag_exit`: `RunTagScript`; elsewhere, resume pass (`ExecuteTagBlock`)
  bool synced = false;  // the model stack is known (seen empty since the last doubt)
  uint16_t depth = 0;
  std::array<int32_t, kTagStackSize> stack{};
  Pending pending;
};

struct ReplayStats {
  size_t plainFiles = 0;
  size_t ported = 0, checkedStack = 0, checkedTop = 0, checkedCursor = 0, unported = 0, skipped = 0, mismatches = 0;
  std::map<unsigned, size_t> perOpcode;
  std::vector<std::string> samples;
};

void replay(const std::filesystem::path& file, ReplayStats& st) {
  std::ifstream in(file, std::ios::binary);
  REQUIRE(in.good());
  char head[16];
  in.read(head, 16);
  uint32_t headerSize = 12;
  if (std::memcmp(head, "OMIKTRC2", 8) == 0) std::memcpy(&headerSize, head + 12, 4);
  if (!hasOperandDetail(file, headerSize)) {  // without `trace_opdetail`, stack and top are not traced (0)
    ++st.plainFiles;
    return;
  }
  in.seekg(headerSize);

  std::map<uint32_t, ContextModel> models;
  ReplayHost host;
  std::vector<char> chunk(kRecordSize * 4096);
  auto note = [&](const std::string& what, const Record& r) {
    ++st.mismatches;
    if (st.samples.size() < 12) {
      st.samples.push_back(file.filename().string() + " seq " + std::to_string(r.seq) + " frame " + std::to_string(r.frame) + ": " + what);
    }
  };

  while (in) {
    in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    const size_t n = static_cast<size_t>(in.gcount()) / kRecordSize;
    for (size_t i = 0; i < n; ++i) {
      Record r;
      std::memcpy(&r.seq, &chunk[i * kRecordSize], 4);
      std::memcpy(&r.frame, &chunk[i * kRecordSize + 4], 4);
      std::memcpy(&r.kind, &chunk[i * kRecordSize + 8], 2);
      std::memcpy(&r.thread, &chunk[i * kRecordSize + 10], 2);
      std::memcpy(r.w, &chunk[i * kRecordSize + 12], 24);

      if (r.kind == kKindTagEnter || r.kind == kKindTagExit) {
        models.erase(r.w[0]);
        models[r.w[0]].inRun = r.kind == kKindTagEnter;
        continue;
      }
      if (r.kind == kKindOp) {
        ContextModel& m = models[r.w[1]];
        m.pending = {true, r.w[0], r.w[2], static_cast<int16_t>(r.w[3]), 0};
        std::memcpy(&m.pending.operands, &r.w[4], 8);
        continue;
      }
      if (r.kind != kKindOpEnd) continue;

      auto it = models.find(r.w[1]);
      if (it == models.end() || !it->second.pending.valid || it->second.pending.opcode != r.w[0]) continue;
      ContextModel& m = it->second;
      const Pending p = m.pending;
      m.pending.valid = false;

      const int32_t observedDepth = static_cast<int32_t>(r.w[4]);
      const int32_t observedTop = static_cast<int32_t>(r.w[5]);
      const uint32_t observedCursor = r.w[2];
      const int16_t observedState = static_cast<int16_t>(r.w[3]);
      if (observedDepth < 0 || observedDepth > static_cast<int32_t>(kTagStackSize)) {
        m.synced = false;
        continue;
      }

      auto adopt = [&] {
        m.depth = static_cast<uint16_t>(observedDepth);
        if (observedDepth > 0) m.stack[m.depth - 1] = observedTop;
        if (observedDepth == 0) m.synced = true;
      };

      // The instruction is replayed in the middle of a large buffer so jumps stay in bounds.
      constexpr uint32_t kBase = 0x8000;
      std::vector<uint8_t> code(0x10000, 0);
      code[kBase] = static_cast<uint8_t>(p.opcode);
      std::memcpy(&code[kBase + 1], &p.operands, 8);

      TagContext ctx;
      ctx.code = code;
      ctx.cursor = kBase;
      ctx.state = p.state;  // state before the opcode: some run outside RunTagScript, context 0
      ctx.depth = m.depth;
      ctx.stack = m.stack;

      if (p.opcode == 0x0A) {  // the value read is the one that appeared on top
        const auto d = decodeTagInstruction(code, kBase);
        if (d.ok() && !d.value().operands[0].indirect() && observedDepth > 0) host.vars[static_cast<int16_t>(d.value().operands[0].value)] = observedTop;
      }

      TagVm vm(host);
      omikron::GameRandom random(12345u);  // 0x78 draws are not observable on the stack
      vm.setRandom(&random);
      // Outside `RunTagScript`, the opcode is walked by `ExecuteTagBlock` (g_dwTagBlockActive = 1): handlers do not set their
      // state there (e.g. 0x46 walked in resume, then run with state 6 in the same frame).
      const auto s = vm.step(ctx, m.inRun ? TagPass::Execute : TagPass::Resume);
      if (!s.ok()) {  // indirect operand (unknown locals), inconsistent model stack: take the observed values
        ++st.skipped;
        m.synced = false;
        adopt();
        continue;
      }
      if (s.value() == TagStatus::NotPorted) {
        ++st.unported;
        if (observedDepth != m.depth) m.synced = false;
        adopt();
        continue;
      }

      ++st.ported;
      ++st.perOpcode[p.opcode];
      if (m.synced) {
        ++st.checkedStack;
        if (ctx.depth != observedDepth) {
          note("opcode " + std::to_string(p.opcode) + ": stack " + std::to_string(ctx.depth) + ", observed " + std::to_string(observedDepth), r);
        } else if (observedDepth > 0) {
          ++st.checkedTop;
          if (ctx.stack[ctx.depth - 1] != observedTop) {
            note("opcode " + std::to_string(p.opcode) + ": top " + std::to_string(ctx.stack[ctx.depth - 1]) + ", observed " + std::to_string(observedTop), r);
          }
        }
        // Conditional VM effects left to the world (see `kWorldOps`): neither state nor cursor is predicted.
        const bool worldDecides = p.opcode == 0x2D || p.opcode == 0x2F || p.opcode == 0x30 || p.opcode == 0x48 ||
                                  p.opcode == 0x60 || p.opcode == 0x7E;
        if (worldDecides) {
          adopt();
          continue;
        }
        if (ctx.state != observedState) note("opcode " + std::to_string(p.opcode) + ": state " + std::to_string(ctx.state) + ", observed " + std::to_string(observedState), r);
        // Final cursor (jumps taken or not): same coordinates as observed, offset by the traced position.
        const uint32_t predicted = p.cursor + (ctx.cursor - (kBase + 1));
        ++st.checkedCursor;
        if (predicted != observedCursor) note("opcode " + std::to_string(p.opcode) + ": cursor " + std::to_string(predicted) + ", observed " + std::to_string(observedCursor), r);
      }
      adopt();
    }
    if (n == 0) break;
  }
}

}  // namespace

TEST_CASE("Oracle: interpreter stack, state and cursor match the real engine") {
  const char* dir = std::getenv("OMIKRON_ORACLE_TRACES");
  if (!dir) {
    MESSAGE("OMIKRON_ORACLE_TRACES not set: interpreter replay skipped");
    return;
  }
  std::vector<std::filesystem::path> files;
  for (const auto& e : std::filesystem::recursive_directory_iterator(dir)) {
    const std::string name = e.path().filename().string();
    if (e.is_regular_file() && name.rfind("oracle_trace_", 0) == 0 && e.path().extension() == ".bin") files.push_back(e.path());
  }
  std::sort(files.begin(), files.end());
  REQUIRE(!files.empty());

  ReplayStats st;
  for (const auto& f : files) replay(f, st);
  std::string perOpcode;
  for (const auto& [op, count] : st.perOpcode) perOpcode += " " + std::to_string(op) + ":" + std::to_string(count);
  MESSAGE(files.size() << " traces (" << st.plainFiles << " without traced operands, skipped): " << st.ported << " opcodes replayed (" << st.unported << " not ported, " << st.skipped
                       << " skipped), stacks checked " << st.checkedStack << ", tops " << st.checkedTop << ", cursors "
                       << st.checkedCursor << "\n  per opcode:" << perOpcode);
  for (const std::string& s : st.samples) MESSAGE(s);
  CHECK(st.mismatches == 0);
  CHECK(st.checkedStack > 0);
}
