#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "core/result.h"

namespace omikron::vm {

// Tag bytecode instruction encoding: an opcode byte followed by contiguous little-endian operands. The 153 opcodes are in
// `g_aTagOpcodeTable` (0x4c0140), whose size field no VM loop reads: operand sizes and kinds come from the handlers' code.

enum class OperandKind : uint8_t {
  Byte,      // signed byte, raw
  Word,      // signed 16-bit word, raw (never indirect)
  Variable,  // 16-bit word read as by `ReadTagOperand` (0x401aa0): may be indirect
  Dword,     // 32-bit integer, raw
  Jump,      // 16-bit relative offset (read like Variable), from the byte after the operand
};

constexpr uint8_t kMaxTagOpcode = 0x98;
constexpr size_t kTagOpcodeCount = 153;
constexpr size_t kMaxTagOperands = 4;

struct TagOpcodeInfo {
  uint8_t opcode;
  const char* name;      // handler name (label only: just the cursor behavior is checked)
  uint32_t handler;      // handler address in `Runtime.exe`
  const char* layout;    // one letter per operand: b Byte, w Word, v Variable, d Dword, j Jump
  uint8_t operandSize;   // operand bytes consumed by the handler
};

// Opcode descriptor, or nullptr beyond `kMaxTagOpcode`.
const TagOpcodeInfo* tagOpcodeInfo(uint8_t opcode);

struct TagOperand {
  OperandKind kind = OperandKind::Byte;
  int32_t value = 0;  // sign-extended value, variables not resolved

  // Variable and Jump: the handler substitutes a local variable when the value is not -1 and has bit 0x4000 (`ReadTagOperand`).
  bool indirect() const {
    return (kind == OperandKind::Variable || kind == OperandKind::Jump) && value != -1 && (value & 0x4000) != 0;
  }
  // As the original: `& 0xffffbfff` on the sign-extended value.
  int32_t variableIndex() const { return value & ~0x4000; }
};

// Control flow of an instruction.
enum class TagFlow : uint8_t {
  Next,        // falls through
  End,         // 0x03 EndTagScriptBlock: the script stops
  Jump,        // 0x04: unconditional jump
  Branch,      // 0x05, 0x06: conditional jump
  CaseSkip,    // 0x2A to 0x2C: falls through if the value matches, jumps otherwise
};

struct TagInstruction {
  uint32_t offset = 0;      // opcode position in the buffer
  uint8_t opcode = 0;
  const TagOpcodeInfo* info = nullptr;
  uint8_t operandCount = 0;
  std::array<TagOperand, kMaxTagOperands> operands{};
  // Jump (or case-miss) target: `offset + 1 + operand bytes up to and including the jump + displacement`. Absent if the
  // operand is indirect (known only at run time).
  std::optional<uint32_t> target;
  bool indirectTarget = false;  // jump whose target depends on a local variable

  uint32_t size() const { return 1u + info->operandSize; }
  uint32_t next() const { return offset + size(); }
  TagFlow flow() const;
};

// Fails on an unknown opcode or a truncated operand.
Result<TagInstruction> decodeTagInstruction(std::span<const uint8_t> code, uint32_t offset);

}  // namespace omikron::vm
