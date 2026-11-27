#pragma once

#include "core/trace_writer.h"
#include "vm/tag_interpreter.h"

namespace omikron::vm {

// Writes tag VM events in the trace format of the original: `tag_enter`, `tag_exit`, `op` (with 8 operand bytes) and `op_end`
// (with stack depth and top). Context and cursor are heap addresses, never compared; the engine writes its own.
class OracleTagTracer : public TagTracer {
 public:
  explicit OracleTagTracer(TraceWriter& writer) : writer_(writer) {}

  void runEnter(const TagContext& ctx) override;
  void runExit(const TagContext& ctx) override;
  void opBegin(const TagContext& ctx, uint8_t opcode, uint32_t cursor) override;
  void opEnd(const TagContext& ctx, uint8_t opcode) override;

 private:
  TraceWriter& writer_;
};

}  // namespace omikron::vm
