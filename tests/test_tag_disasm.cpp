#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/iam_area.h"
#include "formats/iam_container.h"
#include "formats/iam_dialog.h"
#include "formats/iam_global.h"
#include "formats/iam_scene.h"
#include "vm/tag_disasm.h"
#include "vm/tag_opcodes.h"
#include "vm/tag_script_refs.h"

using namespace omikron;
using namespace omikron::vm;

namespace {

using Bytes = std::vector<uint8_t>;

template <class R>
std::string why(const R& r) {
  return r.ok() ? std::string() : r.error();
}

uint64_t fnv(uint64_t h, const uint8_t* p, size_t n) {
  for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ULL;
  return h;
}

// Canonical stream: same definition as tools/gen_tag_golden.py (little-endian u32).
void put32(Bytes& s, uint32_t v) {
  for (int i = 0; i < 4; ++i) s.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

struct Summary {
  size_t scripts = 0, instructions = 0;
  uint64_t hash = 0;
};

Summary summarize(std::span<const uint8_t> code, const std::vector<uint32_t>& entries, const std::string& what) {
  Summary out;
  Bytes stream;
  for (uint32_t entry : entries) {
    const auto script = disassembleTagScript(code, entry);
    REQUIRE_MESSAGE(script.ok(), what << " script @" << entry << ": " << why(script));
    const TagScript& sc = script.value();
    put32(stream, entry);
    put32(stream, static_cast<uint32_t>(sc.instructions.size()));
    put32(stream, sc.end);
    put32(stream, sc.indirectJumps);
    for (const TagInstruction& ins : sc.instructions) {
      put32(stream, ins.offset);
      put32(stream, ins.opcode);
      put32(stream, ins.target ? *ins.target : 0xFFFFFFFFu);
    }
    ++out.scripts;
    out.instructions += sc.instructions.size();
  }
  out.hash = fnv(0xCBF29CE484222325ULL, stream.data(), stream.size());
  return out;
}

}  // namespace

TEST_CASE("Opcode table: 153 consistent entries") {
  std::set<uint32_t> handlers;
  for (unsigned op = 0; op <= kMaxTagOpcode; ++op) {
    const TagOpcodeInfo* info = tagOpcodeInfo(static_cast<uint8_t>(op));
    REQUIRE(info != nullptr);
    CHECK_MESSAGE(info->opcode == op, op);
    CHECK_MESSAGE(std::string(info->name).size() > 3, op);
    size_t size = 0;
    for (const char* c = info->layout; *c; ++c) {
      REQUIRE_MESSAGE(std::string("bwvdj").find(*c) != std::string::npos, op);
      size += *c == 'b' ? 1 : *c == 'd' ? 4 : 2;
    }
    CHECK_MESSAGE(size == info->operandSize, "opcode " << op);
    CHECK_MESSAGE(std::string(info->layout).size() <= kMaxTagOperands, op);
    const bool inCode = info->handler >= 0x00401000 && info->handler < 0x0040C000;
    CHECK_MESSAGE(inCode, "opcode " << op);
    handlers.insert(info->handler);
  }
  CHECK(handlers.size() == kTagOpcodeCount);  // one distinct handler per opcode
  CHECK(tagOpcodeInfo(0x99) == nullptr);
  CHECK(tagOpcodeInfo(0xFF) == nullptr);
}

TEST_CASE("Opcode table: sizes corrected from the raw field of the original table") {
  // These 23 opcodes have a wrong size in g_aTagOpcodeTable.
  const std::map<unsigned, unsigned> corrected = {
      {0x10, 6}, {0x11, 4}, {0x2A, 3}, {0x2B, 4}, {0x2C, 6}, {0x39, 6}, {0x3A, 6}, {0x3E, 6},
      {0x4E, 4}, {0x50, 2}, {0x54, 6}, {0x67, 6}, {0x76, 8}, {0x77, 8}, {0x8E, 6}, {0x90, 6},
      {0x91, 0}, {0x92, 0}, {0x93, 0}, {0x94, 0}, {0x95, 0}, {0x96, 0}, {0x97, 0}};
  for (const auto& [op, size] : corrected) {
    CHECK_MESSAGE(tagOpcodeInfo(static_cast<uint8_t>(op))->operandSize == size, "opcode " << op);
  }
}

TEST_CASE("Decoding: raw, indirect and signed operands") {
  SUBCASE("signed byte (SetTagVariableByte: variable, value)") {
    const Bytes code = {0x0E, 0x05, 0x00, 0xFE};
    const auto r = decodeTagInstruction(code, 0);
    REQUIRE_MESSAGE(r.ok(), why(r));
    const TagInstruction& i = r.value();
    CHECK(i.size() == 4);
    CHECK(i.operandCount == 2);
    CHECK(i.operands[0].kind == OperandKind::Variable);
    CHECK(i.operands[0].value == 5);
    CHECK_FALSE(i.operands[0].indirect());
    CHECK(i.operands[1].kind == OperandKind::Byte);
    CHECK(i.operands[1].value == -2);
  }
  SUBCASE("indirect reference: bit 0x4000, except the 0xFFFF sentinel") {
    const Bytes code = {0x0A, 0x01, 0x40, 0x0A, 0xFF, 0xFF};
    const auto a = decodeTagInstruction(code, 0);
    const auto b = decodeTagInstruction(code, 3);
    REQUIRE(a.ok());
    REQUIRE(b.ok());
    CHECK(a.value().operands[0].indirect());
    CHECK(a.value().operands[0].variableIndex() == 1);
    CHECK_FALSE(b.value().operands[0].indirect());  // -1: sentinel, returned as is
  }
  SUBCASE("raw word: never indirect, even with bit 0x4000 (0x2E: raw word then indirect word)") {
    const Bytes code = {0x2E, 0x00, 0x40, 0x00, 0x40};
    const auto r = decodeTagInstruction(code, 0);
    REQUIRE(r.ok());
    CHECK(r.value().operands[0].kind == OperandKind::Word);
    CHECK_FALSE(r.value().operands[0].indirect());
    CHECK(r.value().operands[1].indirect());
  }
  SUBCASE("32-bit integer (SetTagVariableInt32: variable then raw dword)") {
    const Bytes code = {0x10, 0x02, 0x00, 0x78, 0x56, 0x34, 0xF2};
    const auto r = decodeTagInstruction(code, 0);
    REQUIRE(r.ok());
    CHECK(r.value().size() == 7);
    CHECK(r.value().operands[1].kind == OperandKind::Dword);
    CHECK(r.value().operands[1].value == static_cast<int32_t>(0xF2345678));
  }
  SUBCASE("raw 32-bit color then two indirects (BeginTagScreenColorFade)") {
    const Bytes code = {0x76, 0x00, 0x00, 0xFF, 0x00, 0x0A, 0x00, 0x01, 0x40};
    const auto r = decodeTagInstruction(code, 0);
    REQUIRE(r.ok());
    CHECK(r.value().size() == 9);
    CHECK(r.value().operands[0].kind == OperandKind::Dword);
    CHECK(r.value().operands[1].value == 10);
    CHECK(r.value().operands[2].indirect());
  }
}

TEST_CASE("Decoding: relative jump from the byte after the operand") {
  // 0x04 at position 1: operand at 2..3, base 4; offset +2 -> 6.
  const Bytes code = {0x02, 0x04, 0x02, 0x00, 0x02, 0x02, 0x03};
  const auto r = decodeTagInstruction(code, 1);
  REQUIRE(r.ok());
  REQUIRE(r.value().target.has_value());
  CHECK(*r.value().target == 6);
  CHECK(r.value().flow() == TagFlow::Jump);

  // Byte switch: offset then case byte; the jump starts from the byte after the offset (position + 3).
  const Bytes sw = {0x2A, 0x04, 0x00, 0x07, 0x02, 0x02, 0x02, 0x03};
  const auto s = decodeTagInstruction(sw, 0);
  REQUIRE(s.ok());
  CHECK(s.value().size() == 4);
  CHECK(*s.value().target == 7);
  CHECK(s.value().flow() == TagFlow::CaseSkip);
}

// The original reads the offset like any operand (`ReadTagOperand`), so an offset with bit 0x4000 set (any negative
// from -1 to -0x4000: 0xC000 to 0xFFFE) is a local variable reference, not a backward jump. The game bytecode has no
// backward and no indirect jumps.
TEST_CASE("Decoding: a short negative offset is a variable reference") {
  const Bytes code = {0x02, 0x02, 0x02, 0x04, 0xFC, 0xFF, 0x03};
  const auto r = decodeTagInstruction(code, 3);
  REQUIRE(r.ok());
  CHECK(r.value().indirectTarget);
  CHECK_FALSE(r.value().target.has_value());
  CHECK(r.value().operands[0].variableIndex() == (-4 & ~0x4000));
}

TEST_CASE("Decoding: indirect jump has no static target") {
  const Bytes code = {0x06, 0x00, 0x40, 0x03};
  const auto r = decodeTagInstruction(code, 0);
  REQUIRE(r.ok());
  CHECK_FALSE(r.value().target.has_value());
  CHECK(r.value().indirectTarget);
}

TEST_CASE("Decoding: invalid inputs") {
  CHECK_FALSE(decodeTagInstruction(Bytes{0x99}, 0).ok());           // opcode outside the table
  CHECK_FALSE(decodeTagInstruction(Bytes{0x08, 0x01}, 0).ok());     // truncated operand
  CHECK_FALSE(decodeTagInstruction(Bytes{0x02}, 5).ok());           // position outside the buffer
  CHECK_FALSE(decodeTagInstruction(Bytes{0x04, 0xFF, 0x3F}, 0).ok());  // jump outside the buffer (+0x3FFF)
  CHECK_FALSE(decodeTagInstruction(Bytes{0x04, 0x00, 0x80, 0x03}, 0).ok());  // jump before the start
}

TEST_CASE("Disassembly: a branching script has several 0x03") {
  // 0: PushTagConstantByte 1; 2: JumpTagIfFalse (operand at 3..4, base 5, +5 -> 10); 5: SetTagVariableOne 3;
  // 8: EndTagScriptBlock; 9: nop never reached; 10: ClearTagVariable 4; 13: EndTagScriptBlock
  const Bytes c = {0x07, 0x01, 0x06, 0x05, 0x00, 0x0D, 0x03, 0x00, 0x03, 0x02, 0x0C, 0x04, 0x00, 0x03};
  const auto r = disassembleTagScript(c, 0);
  REQUIRE_MESSAGE(r.ok(), why(r));
  const TagScript& s = r.value();
  CHECK(s.end == c.size());  // the "else" branch lies beyond the first 0x03
  CHECK(s.at(8) != nullptr);
  CHECK(s.at(9) == nullptr);  // no path reaches the nop at byte 9
  CHECK(s.at(10) != nullptr);
  CHECK(s.at(13) != nullptr);
  CHECK(s.instructions.size() == 6);
  CHECK(s.indirectJumps == 0);
}

TEST_CASE("Disassembly: a backward loop does not loop forever") {
  // A backward jump must go past -0x4000 not to be read as a variable: 0x4010-byte buffer.
  // 0: nop; 0x4004: JumpTagRelative (operand at 0x4005..0x4006, base 0x4007) to 0; 0x4007: End (not reached)
  Bytes code(0x4008, 0x02);
  code[0x4004] = 0x04;
  const int rel = 0 - 0x4007;
  code[0x4005] = static_cast<uint8_t>(rel & 0xFF);
  code[0x4006] = static_cast<uint8_t>((rel >> 8) & 0xFF);
  code[0x4007] = 0x03;
  const auto r = disassembleTagScript(code, 0);
  REQUIRE_MESSAGE(r.ok(), why(r));
  CHECK(r.value().instructions.size() == 0x4005);  // 0x4004 nops and the jump
  CHECK(r.value().end == 0x4007);
  CHECK(r.value().at(0x4007) == nullptr);
}

TEST_CASE("Disassembly: a switch follows both the case and the jump") {
  // 0: SwitchTagCaseByte; offset +4 (base 3 -> 7), case 9; 4: End; 5,6: nop; 7: End
  const Bytes code = {0x2A, 0x04, 0x00, 0x09, 0x03, 0x02, 0x02, 0x03};
  const auto r = disassembleTagScript(code, 0);
  REQUIRE_MESSAGE(r.ok(), why(r));
  CHECK(r.value().at(4) != nullptr);
  CHECK(r.value().at(7) != nullptr);
  CHECK(r.value().at(5) == nullptr);
}

TEST_CASE("Disassembly: invalid scripts are rejected") {
  SUBCASE("no 0x03") { CHECK_FALSE(disassembleTagScript(Bytes{0x02, 0x02}, 0).ok()); }
  SUBCASE("unknown opcode") { CHECK_FALSE(disassembleTagScript(Bytes{0xAA, 0x03}, 0).ok()); }
  SUBCASE("entry outside the buffer") { CHECK_FALSE(disassembleTagScript(Bytes{0x03}, 4).ok()); }
  SUBCASE("jump into the middle of an instruction") {
    // 0: JumpTagIfFalse +1 (base 3) -> 4; 3: PushTagConstantShort (operand 4..5): the target falls inside the operand
    const Bytes code = {0x06, 0x01, 0x00, 0x08, 0x03, 0x00, 0x03};
    CHECK_FALSE(disassembleTagScript(code, 0).ok());
  }
}

TEST_CASE("Disassembly: single instruction listing") {
  const Bytes code = {0x0E, 0x05, 0x00, 0xFE, 0x03};
  const auto r = decodeTagInstruction(code, 0);
  REQUIRE(r.ok());
  CHECK(formatTagInstruction(r.value()) == "00000000: SetTagVariableByte  v=5  b=-2");
}

// Corpus: needs the game installation (OMIKRON_GAME_DIR). Hashes from tools/gen_tag_golden.py: disassembly of every tag
// script (scenes, areas, dialogues, GLOBAL) matches the Python reference decoder, and no script has an unknown opcode,
// an overlap or a path without 0x03.
TEST_CASE("Corpus: every tag script disassembles like the reference decoder") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }

  struct Row {
    size_t scripts, instructions;
    uint64_t hash;
  };
  std::map<std::pair<std::string, size_t>, Row> golden;
  {
    std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/tag_scripts_golden.tsv");
    REQUIRE(in.good());
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      std::istringstream ls(line);
      std::string f[5];
      for (auto& x : f) std::getline(ls, x, '\t');
      golden[{f[0], std::stoull(f[1])}] = {std::stoull(f[2]), std::stoull(f[3]), std::stoull(f[4], nullptr, 16)};
    }
  }
  REQUIRE(golden.size() == 751);

  const GameFiles files(gameDir);
  size_t scripts = 0, instructions = 0, checked = 0;
  auto check = [&](const std::string& source, size_t index, std::span<const uint8_t> code,
                   const std::vector<uint32_t>& entries) {
    const auto it = golden.find({source, index});
    REQUIRE_MESSAGE(it != golden.end(), source << " " << index);
    const Summary s = summarize(code, entries, source + " " + std::to_string(index));
    CHECK_MESSAGE(s.scripts == it->second.scripts, source << " " << index);
    CHECK_MESSAGE(s.instructions == it->second.instructions, source << " " << index);
    CHECK_MESSAGE(s.hash == it->second.hash, source << " " << index << ": hash mismatch");
    scripts += s.scripts;
    instructions += s.instructions;
    ++checked;
  };

  for (const char* name : {"SCENE", "AREA", "DIALOG"}) {
    const auto bytes = files.read(std::string("IAM/") + name);
    REQUIRE(bytes.ok());
    const auto container = formats::IamContainer::parse(bytes.value());
    REQUIRE(container.ok());
    for (size_t i = 0; i < container.value().count(); ++i) {
      const auto record = container.value().record(i);
      REQUIRE(record.ok());
      if (std::string(name) == "SCENE") {
        const auto scene = formats::parseScene(record.value());
        REQUIRE_MESSAGE(scene.ok(), name << " " << i << ": " << why(scene));
        check(name, i, scene.value().record, tagScriptEntries(scene.value()));
      } else if (std::string(name) == "AREA") {
        const auto area = formats::parseArea(record.value());
        REQUIRE_MESSAGE(area.ok(), name << " " << i << ": " << why(area));
        check(name, i, area.value().record, tagScriptEntries(area.value()));
      } else {
        const auto dialog = formats::parseDialog(record.value());
        REQUIRE_MESSAGE(dialog.ok(), name << " " << i << ": " << why(dialog));
        check(name, i, dialog.value().record, tagScriptEntries(dialog.value()));
      }
    }
  }
  {
    const auto bytes = files.read("IAM/GLOBAL");
    REQUIRE(bytes.ok());
    const auto global = formats::parseGlobal(bytes.value());
    REQUIRE(global.ok());
    check("GLOBAL", 0, global.value().record, tagScriptEntries(global.value()));
  }

  CHECK(checked == 751);
  MESSAGE(scripts << " scripts, " << instructions << " instructions");
}
