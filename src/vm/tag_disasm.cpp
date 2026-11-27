#include "vm/tag_disasm.h"

#include <algorithm>
#include <cstdio>
#include <map>

#include "core/orig_addr.h"

namespace omikron::vm {

const TagInstruction* TagScript::at(uint32_t offset) const {
  const auto it = std::lower_bound(instructions.begin(), instructions.end(), offset,
                                   [](const TagInstruction& i, uint32_t o) { return i.offset < o; });
  return it != instructions.end() && it->offset == offset ? &*it : nullptr;
}

// The loop reads the opcode, advances one byte and calls the handler; only jumps 0x04-0x06, cases 0x2A-0x2C and the 0x2F rewind
// move the cursor other than past operands. Both branches of a conditional jump are followed, where execution takes one.
Result<TagScript> disassembleTagScript(std::span<const uint8_t> code, uint32_t entry) {
  ORIG_ADDR(0x00406460);  // RunTagScript

  TagScript script;
  script.entry = entry;
  std::map<uint32_t, TagInstruction> seen;  // by offset
  std::vector<uint32_t> pending{entry};

  while (!pending.empty()) {
    uint32_t pc = pending.back();
    pending.pop_back();
    for (;;) {
      if (seen.count(pc)) break;  // path already followed
      auto decoded = decodeTagInstruction(code, pc);
      if (!decoded.ok()) return fail(decoded.error());
      const TagInstruction ins = decoded.value();

      const auto after = seen.lower_bound(ins.offset);
      if (after != seen.end() && after->first < ins.next()) {
        return fail("Tag bytecode: overlapping instructions at " + std::to_string(after->first));
      }
      if (after != seen.begin() && std::prev(after)->second.next() > ins.offset) {
        return fail("Tag bytecode: overlapping instructions at " + std::to_string(ins.offset));
      }
      seen.emplace(ins.offset, ins);

      if (ins.indirectTarget) ++script.indirectJumps;
      const TagFlow flow = ins.flow();
      if (flow == TagFlow::End) break;
      if (ins.target) pending.push_back(*ins.target);
      if (flow == TagFlow::Jump) break;
      pc = ins.next();
      if (pc >= code.size()) return fail("Tag bytecode: script leaves the buffer without 0x03");
    }
  }

  script.instructions.reserve(seen.size());
  for (const auto& [offset, ins] : seen) {
    script.instructions.push_back(ins);
    script.end = std::max(script.end, ins.next());
  }
  return script;
}

std::string formatTagInstruction(const TagInstruction& ins) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "%08X: ", ins.offset);
  std::string s = buf;
  s += ins.info->name;
  for (size_t i = 0; i < ins.operandCount; ++i) {
    const TagOperand& op = ins.operands[i];
    switch (op.kind) {
      case OperandKind::Byte: std::snprintf(buf, sizeof buf, "  b=%d", op.value); break;
      case OperandKind::Word: std::snprintf(buf, sizeof buf, "  w=%d", op.value); break;
      case OperandKind::Dword: std::snprintf(buf, sizeof buf, "  d=%d", op.value); break;
      default:
        if (op.indirect()) {
          std::snprintf(buf, sizeof buf, "  %c=var[%d]", op.kind == OperandKind::Jump ? 'j' : 'v', op.variableIndex());
        } else {
          std::snprintf(buf, sizeof buf, "  %c=%d", op.kind == OperandKind::Jump ? 'j' : 'v', op.value);
        }
    }
    s += buf;
  }
  if (ins.target) {
    std::snprintf(buf, sizeof buf, "  -> %08X", *ins.target);
    s += buf;
  }
  return s;
}

}  // namespace omikron::vm
