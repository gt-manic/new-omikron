#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "core/result.h"
#include "vm/tag_opcodes.h"

namespace omikron::vm {

// A disassembled tag script: every instruction reachable from its entry through jumps and cases. Scripts have no length in the
// original: execution stops at opcode 0x03 (`EndTagScriptBlock`), which a branching script can reach in several places.
struct TagScript {
  uint32_t entry = 0;                       // entry offset in the buffer
  std::vector<TagInstruction> instructions; // sorted by offset
  uint32_t end = 0;                         // first byte after the last reached instruction
  uint32_t indirectJumps = 0;               // jumps whose target is a local variable (not followed)

  const TagInstruction* at(uint32_t offset) const;
};

// Follows every path to a `0x03`. Fails on an unknown opcode, a truncated operand, a jump out of the buffer, a path leaving the
// buffer without `0x03`, or overlapping instructions (a jump into the middle of another).
Result<TagScript> disassembleTagScript(std::span<const uint8_t> code, uint32_t entry);

// Listing line: `00000010: JumpTagRelative  v=0x0004 -> 0x16`.
std::string formatTagInstruction(const TagInstruction& ins);

}  // namespace omikron::vm
