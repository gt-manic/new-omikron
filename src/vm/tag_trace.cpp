#include "vm/tag_trace.h"

#include <cstring>

namespace omikron::vm {

namespace {

uint32_t low32(const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); }

uint32_t ctxId(const TagContext& ctx) { return low32(&ctx); }

// Script base + position, truncated to 32 bits like the original's addresses.
uint32_t cursorAddress(const TagContext& ctx, uint32_t position) { return low32(ctx.code.data()) + position; }

}  // namespace

// `tag_enter` / `tag_exit` around `RunTagScript` (0x406460). The byte at the cursor is 0xFFFFFFFF when the cursor is past the
// script; the exit event carries cursor, state and mode after execution.
void OracleTagTracer::runEnter(const TagContext& ctx) {
  const uint32_t first = ctx.cursor < ctx.code.size() ? ctx.code[ctx.cursor] : 0xFFFFFFFFu;
  writer_.emit(TraceKind::TagEnter, ctxId(ctx), cursorAddress(ctx, ctx.cursor), static_cast<uint16_t>(ctx.state),
               static_cast<uint32_t>(ctx.mode), first);
}

void OracleTagTracer::runExit(const TagContext& ctx) {
  writer_.emit(TraceKind::TagExit, ctxId(ctx), cursorAddress(ctx, ctx.cursor), static_cast<uint16_t>(ctx.state),
               static_cast<uint32_t>(ctx.mode));
}

// `op` carries the 8 bytes at the cursor (zeros past the script, where the original reads neighbouring memory); `op_end` the
// signed stack depth and top (0xFFFFFFFF when empty).
void OracleTagTracer::opBegin(const TagContext& ctx, uint8_t opcode, uint32_t cursor) {
  uint8_t bytes[8] = {};
  for (uint32_t i = 0; i < 8 && cursor + i < ctx.code.size(); ++i) bytes[i] = ctx.code[cursor + i];
  uint32_t w0, w1;
  std::memcpy(&w0, bytes, 4);
  std::memcpy(&w1, bytes + 4, 4);
  writer_.emit(TraceKind::Op, opcode, ctxId(ctx), cursorAddress(ctx, cursor), static_cast<uint16_t>(ctx.state), w0, w1);
}

void OracleTagTracer::opEnd(const TagContext& ctx, uint8_t opcode) {
  const int depth = static_cast<int16_t>(ctx.depth);
  const uint32_t top = depth > 0 && depth <= static_cast<int>(kTagStackSize) ? static_cast<uint32_t>(ctx.stack[static_cast<size_t>(depth) - 1])
                                                                            : 0xFFFFFFFFu;
  writer_.emit(TraceKind::OpEnd, opcode, ctxId(ctx), cursorAddress(ctx, ctx.cursor), static_cast<uint16_t>(ctx.state),
               static_cast<uint32_t>(depth), top);
}

}  // namespace omikron::vm
