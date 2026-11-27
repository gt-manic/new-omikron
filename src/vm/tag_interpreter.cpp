#include "vm/tag_interpreter.h"

#include <string>

#include "core/orig_addr.h"

namespace omikron::vm {

namespace {

// Deviation: the errors below are cases where the original reads or writes out of bounds, or crashes (division by zero).
// Game bytecode never gets there: they mean a corrupt script or a porting bug.

Result<int32_t> resolve(const TagContext& ctx, const TagOperand& op) {
  if (!op.indirect()) return op.value;
  if (!ctx.locals) return fail("Tags: indirect reference without a local variable table");
  const int32_t index = op.variableIndex();
  if (index < 0 || index > 2) return fail("Tags: local variable " + std::to_string(index) + " out of the table");
  return static_cast<int32_t>((*ctx.locals)[static_cast<size_t>(index) + 1]);
}

// Resolved 16-bit operand, sign-extended (`(int)(short)` in the handlers).
Result<int32_t> resolved16(const TagContext& ctx, const TagOperand& op) {
  auto r = resolve(ctx, op);
  if (!r.ok()) return r;
  return static_cast<int32_t>(static_cast<int16_t>(r.value()));
}

std::optional<Error> push(TagContext& ctx, int32_t value) {
  if (ctx.depth >= kTagStackSize) return fail("Tags: stack full");
  ctx.stack[ctx.depth++] = value;
  return std::nullopt;
}

Result<int32_t> pop(TagContext& ctx) {
  if (ctx.depth == 0) return fail("Tags: stack empty");
  return ctx.stack[--ctx.depth];
}

// Pops the top and replaces the second with the result: the original does `depth--`, reads the top, `depth--`, writes the
// second, then `depth++`.
template <class F>
std::optional<Error> binary(TagContext& ctx, F&& fn) {
  if (ctx.depth < 2) return fail("Tags: stack empty");
  const int32_t top = ctx.stack[ctx.depth - 1];
  const int32_t second = ctx.stack[ctx.depth - 2];
  ctx.stack[ctx.depth - 2] = fn(top, second);
  --ctx.depth;
  return std::nullopt;
}

int32_t wrapAdd(int32_t a, int32_t b) { return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b)); }
int32_t wrapSub(int32_t a, int32_t b) { return static_cast<int32_t>(static_cast<uint32_t>(a) - static_cast<uint32_t>(b)); }
int32_t wrapMul(int32_t a, int32_t b) { return static_cast<int32_t>(static_cast<uint32_t>(a) * static_cast<uint32_t>(b)); }

// `idiv` faults on a zero divisor and on INT_MIN / -1.
Result<int32_t> divide(int32_t a, int32_t b) {
  if (b == 0 || (a == INT32_MIN && b == -1)) return fail("Tags: invalid division (the original crashes)");
  return a / b;
}

}  // namespace

namespace {

// Opcodes acting on the world. `flagsAlways`: flags set BEFORE the pass test, so in the resume pass too (hence `ExecuteTagBlock`
// stopping on 0x10). `flagsExecute`, `state`: set in the execute pass after the world call. `gated`: effect limited to the
// execute pass; only 0x53, 0x6A and 0x6B also act in the resume pass. Conditional VM effects are left to the world (it changes
// `ctx`): 0x2D (state 8, `activeContextIndex`), 0x48 (flag 8), 0x60 and 0x7E (state 7 if the entity exists); 0x30 and 0x2F go
// through `UpdateAreaTransition`. The world writes the scenario variables some opcodes fill (0x31, 0x4B, 0x56, 0x5B, 0x73, 0x78, 0x80).
struct TagWorldOp {
  uint8_t opcode;
  uint8_t flagsAlways;
  uint8_t flagsExecute;
  int8_t state;  // -1: unchanged
  bool gated;
};

constexpr uint8_t kB = kTagFlagBlocking;
#define W(op, fa, fe, st, gated) {op, fa, fe, st, gated}
constexpr TagWorldOp kWorldOps[] = {
    W(0x2D, kTagFlagAreaSwitch, 0, -1, true),
    W(0x2E, kB, 0, kTagStateSwapped, true),
    W(0x30, 0, 0, -1, true),
    W(0x31, 0, 0, -1, true), W(0x32, 0, 0, -1, true), W(0x33, 0, 0, -1, true), W(0x34, 0, 0, -1, true),
    W(0x35, 0, 0, -1, true), W(0x36, 0, 0, -1, true), W(0x37, 0, 0, -1, true), W(0x38, 0, 0, -1, true),
    W(0x39, kB, 0, -1, true),
    W(0x3A, kB, kTagFlagAreaScene, kTagStateSwapped, true),
    W(0x3B, kB, 0, -1, true),
    W(0x3C, 0, 0, kTagStateSwapped, true),
    W(0x3D, kB, 0, -1, true),
    W(0x3E, kB, 0, kTagStateDuel, true),
    W(0x3F, kB, 0, -1, true),
    W(0x40, 0, 0, -1, true), W(0x41, 0, 0, -1, true), W(0x42, 0, 0, -1, true), W(0x43, 0, 0, -1, true),
    W(0x44, 0, 0, -1, true), W(0x45, 0, 0, -1, true),
    W(0x46, kB, 0, kTagStateBitmap, true),
    W(0x47, 0, 0, -1, true), W(0x48, 0, 0, -1, true),
    W(0x49, kB, 0, -1, true),
    W(0x4B, 0, kTagFlagObjectRead, -1, true),
    W(0x4C, 0, 0, -1, true), W(0x4D, 0, 0, -1, true), W(0x4E, 0, 0, -1, true), W(0x4F, 0, 0, -1, true),
    W(0x50, 0, 0, -1, true), W(0x51, 0, 0, -1, true), W(0x52, 0, 0, -1, true),
    W(0x53, 0, 0, -1, false),
    W(0x54, 0, 0, -1, true), W(0x55, 0, 0, -1, true), W(0x56, 0, 0, -1, true), W(0x57, 0, 0, -1, true),
    W(0x58, 0, 0, -1, true),
    W(0x59, kB, 0, kTagStateSwapped, true),
    W(0x5A, kB, 0, -1, true),
    W(0x5B, 0, 0, -1, true),
    W(0x5C, kB, 0, -1, true),
    W(0x5D, 0, 0, -1, true),
    W(0x5E, kB, 0, -1, true),
    W(0x5F, kB, 0, -1, true),
    W(0x60, kB, 0, -1, true),
    W(0x61, 0, 0, -1, true), W(0x62, 0, 0, -1, true), W(0x63, 0, 0, -1, true),
    W(0x67, 0, 0, -1, true), W(0x68, 0, 0, -1, true), W(0x69, 0, 0, -1, true),
    W(0x6A, 0, 0, -1, false), W(0x6B, 0, 0, -1, false),
    W(0x6E, 0, 0, -1, true), W(0x6F, 0, 0, -1, true), W(0x70, 0, 0, -1, true), W(0x71, 0, 0, -1, true),
    W(0x72, 0, 0, -1, true), W(0x73, 0, 0, -1, true), W(0x74, 0, 0, -1, true), W(0x75, 0, 0, -1, true),
    W(0x76, kB, 0, -1, true), W(0x77, kB, 0, -1, true),
    W(0x7A, kB, 0, -1, true), W(0x7B, kB, 0, -1, true),
    W(0x7E, kB, 0, -1, true),
    W(0x7F, 0, 0, -1, true), W(0x80, 0, 0, -1, true),
    W(0x81, kB, 0, -1, true), W(0x82, kB, 0, -1, true),
    W(0x83, 0, 0, -1, true), W(0x84, 0, 0, -1, true), W(0x85, 0, 0, -1, true), W(0x86, 0, 0, -1, true),
    W(0x87, 0, 0, -1, true), W(0x88, 0, 0, -1, true), W(0x89, 0, 0, -1, true),
    W(0x8A, kB, 0, -1, true), W(0x8B, kB, 0, -1, true),
    W(0x8E, 0, 0, -1, true), W(0x8F, 0, 0, -1, true), W(0x90, 0, 0, -1, true),
    W(0x91, 0, 0, -1, true), W(0x92, 0, 0, -1, true), W(0x93, 0, 0, -1, true), W(0x94, 0, 0, -1, true),
    W(0x95, 0, 0, -1, true), W(0x96, 0, 0, -1, true), W(0x97, 0, 0, -1, true), W(0x98, 0, 0, -1, true),
};
#undef W

const TagWorldOp* worldOp(uint8_t opcode) {
  for (const TagWorldOp& w : kWorldOps) {
    if (w.opcode == opcode) return &w;
  }
  return nullptr;
}

}  // namespace

// Opcode handlers 0x00 to 0x2C. Opcodes 0x00, 0x01, 0x0F, 0x10, 0x2B, 0x2C and the reserved ones never appear in game scripts.
//
// Stack convention: for binary operators the LEFT operand is the top and the right one the second (0x20 computes top - second,
// 0x1A tests top < second), so game bytecode pushes the constant before the variable (`07 1E 0A AA 00 1A` = variable 0xAA < 30).
Result<TagStatus> TagVm::stepImpl(TagContext& ctx, TagPass pass) {
  ORIG_ADDR(0x00406460);  // RunTagScript (handlers)

  auto decoded = decodeTagInstruction(ctx.code, ctx.cursor);
  if (!decoded.ok()) return fail(decoded.error());
  const TagInstruction& ins = decoded.value();
  const bool execute = pass == TagPass::Execute;
  const uint32_t next = ins.next();
  const auto& o = ins.operands;

  // Relative jump from the byte after the offset word.
  auto jumpTarget = [&](const TagOperand& offset) -> Result<uint32_t> {
    auto rel = resolved16(ctx, offset);
    if (!rel.ok()) return fail(rel.error());
    const int64_t target = static_cast<int64_t>(ins.offset) + 3 + rel.value();
    if (target < 0 || target >= static_cast<int64_t>(ctx.code.size())) return fail("Tags: jump outside the script");
    return static_cast<uint32_t>(target);
  };
  auto setVar = [&](int32_t index, int32_t value) -> std::optional<Error> {
    if (!host_.setVariable(index, value)) return fail("Tags: scenario variable " + std::to_string(index) + " out of the state");
    return std::nullopt;
  };
  auto getVar = [&](int32_t index) { return host_.getVariable(index); };

  ctx.cursor = next;  // jumps override it

  switch (ins.opcode) {
    // `DebugDumpTagBytecode`, `TraceTagBytecodeDump` (print 0x40 bytes without advancing), `TagOpcodeNop`, reserved opcodes
    // (empty bodies), `SkipTagOperandDword` / `SkipTagOperandWord` (skip without reading).
    case 0x00: case 0x01: case 0x02: case 0x4A: case 0x64: case 0x65: case 0x66: case 0x6C: case 0x6D: case 0x79:
    case 0x7C: case 0x7D: case 0x8C: case 0x8D:
      break;

    // `EndTagScriptBlock`: stops; frees the script's scene (flag 8); mode 1 clears `g_pSceneSlotTagContext`, mode 2 decrements
    // nesting and may trigger the character action.
    case 0x03:
      lastZoneSlot = 0xFF;
      ctx.state = kTagStateStopped;
      if ((ctx.flags & kTagFlagSceneSlot) != 0) host_.releaseSceneSlotRef(ctx.sceneSlot);
      if (ctx.mode == 1) {
        sceneSlotTagContext = nullptr;
      } else if (ctx.mode == 2) {
        finishScript(ctx);
      }
      break;

    // `JumpTagRelative`, `JumpTagIfTrue`, `JumpTagIfFalse`: conditional jumps always pop, in both passes.
    case 0x04: case 0x05: case 0x06: {
      auto target = jumpTarget(o[0]);
      if (!target.ok()) return fail(target.error());
      if (ins.opcode == 0x04) {
        ctx.cursor = target.value();
        break;
      }
      auto cond = pop(ctx);
      if (!cond.ok()) return fail(cond.error());
      if ((cond.value() != 0) == (ins.opcode == 0x05)) ctx.cursor = target.value();
      break;
    }

    // `PushTagConstantByte`, `PushTagConstantShort`, `PushTagConstantInt`.
    case 0x07: case 0x08: case 0x09: {
      int32_t value = o[0].value;
      if (ins.opcode == 0x08) {
        auto v = resolved16(ctx, o[0]);
        if (!v.ok()) return fail(v.error());
        value = v.value();
      }
      if (auto e = push(ctx, value)) return *e;
      break;
    }

    // `PushTagScenarioVariable`.
    case 0x0A: {
      auto index = resolved16(ctx, o[0]);
      if (!index.ok()) return fail(index.error());
      auto value = getVar(index.value());
      if (!value.ok()) return fail(value.error());
      if (auto e = push(ctx, value.value())) return *e;
      break;
    }

    // `DropTagValue`.
    case 0x0B: {
      auto v = pop(ctx);
      if (!v.ok()) return fail(v.error());
      break;
    }

    // `ClearTagVariable`, `SetTagVariableOne`, `SetTagVariableByte`, `SetTagVariableShort`, `SetTagVariableInt32`: execute pass only.
    case 0x0C: case 0x0D: case 0x0E: case 0x0F: case 0x10: {
      auto index = resolved16(ctx, o[0]);
      if (!index.ok()) return fail(index.error());
      int32_t value = 0;
      switch (ins.opcode) {
        case 0x0C: value = 0; break;
        case 0x0D: value = 1; break;
        case 0x0E: value = o[1].value; break;  // signed byte
        case 0x0F: {
          auto v = resolved16(ctx, o[1]);
          if (!v.ok()) return fail(v.error());
          value = v.value();
          break;
        }
        default: value = o[1].value; break;  // 0x10: 32-bit int
      }
      if (execute) {
        if (auto e = setVar(index.value(), value)) return *e;
      }
      break;
    }

    // `AssignTagVariableFromVar`: variable -> variable, WITHOUT a pass test (also in the resume pass).
    case 0x11: {
      auto dst = resolved16(ctx, o[0]);
      auto src = resolved16(ctx, o[1]);
      if (!dst.ok()) return fail(dst.error());
      if (!src.ok()) return fail(src.error());
      auto value = getVar(src.value());
      if (!value.ok()) return fail(value.error());
      if (auto e = setVar(dst.value(), value.value())) return *e;
      break;
    }

    // `StoreTagValueToVariable`: pops into the variable (pops in both passes).
    case 0x12: {
      auto index = resolved16(ctx, o[0]);
      if (!index.ok()) return fail(index.error());
      auto value = pop(ctx);
      if (!value.ok()) return fail(value.error());
      if (execute) {
        if (auto e = setVar(index.value(), value.value())) return *e;
      }
      break;
    }

    // `AddTagVariable` (top + variable), `SubTagVariable` (variable - top), `MulTagVariable`, `DivTagVariable` (variable / top),
    // `AndTagVariable`, `OrTagVariable`. Read and pop in both passes; write in the execute pass only.
    case 0x13: case 0x14: case 0x15: case 0x16: case 0x17: case 0x18: {
      auto index = resolved16(ctx, o[0]);
      if (!index.ok()) return fail(index.error());
      auto current = getVar(index.value());
      if (!current.ok()) return fail(current.error());
      auto top = pop(ctx);
      if (!top.ok()) return fail(top.error());
      const int32_t cur = current.value(), t = top.value();
      int32_t result = 0;
      switch (ins.opcode) {
        case 0x13: result = wrapAdd(t, cur); break;
        case 0x14: result = wrapSub(cur, t); break;
        case 0x15: result = wrapMul(t, cur); break;
        case 0x16: {
          auto q = divide(cur, t);
          if (!q.ok()) {
            if (!execute) break;  // the original only divides in the execute pass
            return fail(q.error());
          }
          result = q.value();
          break;
        }
        case 0x17: result = static_cast<int32_t>(static_cast<uint32_t>(t) & static_cast<uint32_t>(cur)); break;
        default: result = static_cast<int32_t>(static_cast<uint32_t>(t) | static_cast<uint32_t>(cur)); break;
      }
      if (execute) {
        if (auto e = setVar(index.value(), result)) return *e;
      }
      break;
    }

    // `CompareTagEqualValues`, `CompareTagLessThan`, `CompareTagGreaterThan`, `CompareTagLessOrEqual`, `CompareTagGreaterOrEqual`,
    // `CompareTagDifferentValues`.
    case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E: {
      const uint8_t op = ins.opcode;
      if (auto e = binary(ctx, [op](int32_t top, int32_t second) -> int32_t {
            switch (op) {
              case 0x19: return top == second;
              case 0x1A: return top < second;
              case 0x1B: return top > second;
              case 0x1C: return top <= second;
              case 0x1D: return top >= second;
              default: return top != second;
            }
          })) {
        return *e;
      }
      break;
    }

    // `AddTagOperands` (second + top), `SubTagOperands` (top - second), `MulTagOperands`, `DivTagOperands` (top / second),
    // `BitwiseAndTagOperands`, `BitwiseOrTagOperands`, `LogicalAndTagOperands`, `LogicalOrTagOperands`.
    case 0x1F: case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: {
      if (ctx.depth < 2) return fail("Tags: stack empty");
      const int32_t top = ctx.stack[ctx.depth - 1], second = ctx.stack[ctx.depth - 2];
      int32_t result = 0;
      switch (ins.opcode) {
        case 0x1F: result = wrapAdd(second, top); break;
        case 0x20: result = wrapSub(top, second); break;
        case 0x21: result = wrapMul(second, top); break;
        case 0x22: {
          auto q = divide(top, second);
          if (!q.ok()) return fail(q.error());
          result = q.value();
          break;
        }
        case 0x23: result = static_cast<int32_t>(static_cast<uint32_t>(second) & static_cast<uint32_t>(top)); break;
        case 0x24: result = static_cast<int32_t>(static_cast<uint32_t>(second) | static_cast<uint32_t>(top)); break;
        case 0x25: result = top != 0 && second != 0; break;
        default: result = top != 0 || second != 0; break;
      }
      ctx.stack[ctx.depth - 2] = result;
      --ctx.depth;
      break;
    }

    // `NegateTagOperand`, `LogicalNotTagOperand`, `ComplementTagOperand`.
    case 0x27: case 0x28: case 0x29: {
      if (ctx.depth < 1) return fail("Tags: stack empty");
      int32_t& top = ctx.stack[ctx.depth - 1];
      if (ins.opcode == 0x27) top = wrapSub(0, top);
      else if (ins.opcode == 0x28) top = top == 0;
      else top = ~top;
      break;
    }

    // `SwitchTagCaseByte`, `SwitchTagCaseShort`, `SwitchTagCaseInt`: compare the top WITHOUT popping (a `DropTagValue` ends the
    // switch); jump if different, else enter the case.
    case 0x2A: case 0x2B: case 0x2C: {
      if (ctx.depth < 1) return fail("Tags: stack empty");
      int32_t expected = o[1].value;
      if (ins.opcode == 0x2B) {
        auto v = resolved16(ctx, o[1]);
        if (!v.ok()) return fail(v.error());
        expected = v.value();
      }
      auto target = jumpTarget(o[0]);
      if (!target.ok()) return fail(target.error());
      if (ctx.stack[ctx.depth - 1] != expected) ctx.cursor = target.value();
      break;
    }

    // `SetTagVariableRandom`: picks an int in [min, max] other than the previous pick (`PickRandomValueNotEqual`); execute pass only.
    case 0x78: {
      auto minValue = resolved16(ctx, o[0]);
      auto maxValue = resolved16(ctx, o[1]);
      auto index = resolved16(ctx, o[2]);
      if (!minValue.ok()) return fail(minValue.error());
      if (!maxValue.ok()) return fail(maxValue.error());
      if (!index.ok()) return fail(index.error());
      if (!execute) break;
      if (!random_) return fail("Tags: 0x78 without a random stream");
      int32_t value = 0;
      if (!pickRandomValueNotEqual(*random_, lastRandomPick, minValue.value(), maxValue.value(), value)) {
        return fail("Tags: impossible pick (the original crashes or loops forever)");
      }
      if (auto e = setVar(index.value(), value)) return *e;
      break;
    }

    // `HandleAreasTag`: requests the area transition on every pass; while not ready the world sets `rewind` and the cursor
    // goes back to the opcode.
    case 0x2F: {
      if (!execute) break;
      TagWorldCall call{0x2F, ctx, *this, {}, 0};
      for (size_t i = 0; i < ins.operandCount; ++i) {
        auto v = resolved16(ctx, o[i]);
        if (!v.ok()) return fail(v.error());
        call.args[call.argCount++] = v.value();
      }
      auto r = host_.world(call);
      if (!r.ok()) return fail(r.error());
      if (r.value().rewind) ctx.cursor = ins.offset;
      break;
    }

    default: {
      const TagWorldOp* spec = worldOp(ins.opcode);
      if (!spec) {
        ctx.cursor = ins.offset;  // unchanged: opcode not ported
        return TagStatus::NotPorted;
      }
      TagWorldCall call{ins.opcode, ctx, *this, {}, 0};
      for (size_t i = 0; i < ins.operandCount; ++i) {
        const TagOperand& op = o[i];
        if (op.kind == OperandKind::Variable) {
          auto v = resolved16(ctx, op);
          if (!v.ok()) return fail(v.error());
          call.args[call.argCount++] = v.value();
        } else {
          call.args[call.argCount++] = op.value;
        }
      }
      ctx.flags |= spec->flagsAlways;
      if (execute || !spec->gated) {
        // `ShowTagI2DBitmap`: state 6 and the 0x1D screen context are set BEFORE `SetGlobalI2DBitmapSlot`, because opening the
        // screen can wake the context at once (videophone: `FlushPendingI2DBitmap` sets state 1 and the script goes on).
        const bool stateFirst = ins.opcode == 0x46;
        if (stateFirst) {
          ctx.state = spec->state;
          if (call.args[0] == 0x1D) sceneSlotTagContext = &ctx;
        }
        auto r = host_.world(call);
        if (!r.ok()) return fail(r.error());
        ctx.flags |= spec->flagsExecute;
        if (spec->state >= 0 && !stateFirst) ctx.state = spec->state;
      }
      if (ins.opcode == 0x3D) return TagStatus::Yield;
      return TagStatus::Executed;
    }
  }
  return TagStatus::Executed;
}

// Takes the first free slot of 32. Deviation: the original returns a context outside the pool when full (never reached).
TagContext* TagVm::createContext(uint8_t sceneSlot, std::span<const uint8_t> code, uint32_t entry1, uint32_t entry2,
                                 uint32_t entry3) {
  ORIG_ADDR(0x00406290);  // CreateTagContext
  for (size_t i = 0; i < kTagPoolSize; ++i) {
    if (pool_[i]) continue;
    auto ctx = std::make_unique<TagContext>();
    ctx->code = code;
    ctx->entry = {entry1, entry2, entry3};
    ctx->sceneSlot = sceneSlot;
    ctx->poolSlot = static_cast<uint8_t>(i);
    pool_[i] = std::move(ctx);
    return pool_[i].get();
  }
  return nullptr;
}

size_t TagVm::contextCount() const {
  size_t n = 0;
  for (const auto& c : pool_) n += c != nullptr;
  return n;
}

bool TagVm::owns(const TagContext* ctx) const {
  if (!ctx) return false;
  for (const auto& c : pool_) {  // address comparison only: the pointer may be stale
    if (c.get() == ctx) return true;
  }
  return false;
}

void TagVm::clearPool() {
  ORIG_ADDR(0x00406270);  // ClearTagContextPool
  for (auto& c : pool_) c.reset();
  sceneSlotTagContext = nullptr;
}

void TagVm::freeContext(TagContext* ctx) {
  ORIG_ADDR(0x00406390);  // FreeTagContext
  if (!ctx || ctx->poolSlot >= kTagPoolSize || pool_[ctx->poolSlot].get() != ctx) return;
  if (sceneSlotTagContext == ctx) sceneSlotTagContext = nullptr;
  pool_[ctx->poolSlot].reset();
}

void TagVm::freeContextsOfScene(uint8_t sceneSlot) {
  ORIG_ADDR(0x00406320);  // FreeTagContextsByScene
  for (auto& c : pool_) {
    if (c && c->sceneSlot == sceneSlot) {
      if (sceneSlotTagContext == c.get()) sceneSlotTagContext = nullptr;
      c.reset();
    }
  }
}

// A duplicate type 2 (in the ring or as the running mode) is ignored; a full ring prints an error and adds nothing.
// Type 3 on a context waiting for an area (states 9 and 10) reruns `UpdateAreaTransition` phase 2.
bool TagVm::addParam(TagContext& ctx, int type) {
  ORIG_ADDR(0x004063d0);  // AddTagContextParam
  if (ctx.paramCount < 4) {
    for (int i = 0; i < 4; ++i) {
      if (type == ctx.paramRing[static_cast<size_t>(i)] && type == 2) return false;
    }
    if (type == ctx.mode && type == 2) return false;
    ctx.paramRing[static_cast<size_t>(ctx.paramCount)] = static_cast<int8_t>(type);
    ++ctx.paramCount;
  }
  if (type == 3 && (ctx.state == kTagStateAreaPending || ctx.state == kTagStateAreaLoading)) {
    TagWorldCall call{kTagWorldAddParamAreaTransition, ctx, *this, {}, 0};
    (void)host_.world(call);
  }
  return true;
}

void TagVm::advance(TagContext& ctx) {
  ORIG_ADDR(0x00408220);  // AdvanceTagContextState

  const int32_t elapsed = static_cast<int32_t>(host_.elapsedTime() - area.lastTime);
  if (static_cast<int32_t>(ctx.poolSlot) != area.contextIndex || elapsed < 0xEA61) {
    if (host_.scenarioMode() == 3) return;
    if (ctx.state == kTagStateAreaPending) ctx.state = kTagStateRunning;
    if (ctx.state != kTagStateStopped || ctx.paramCount == 0) return;

    ctx.mode = ctx.paramRing[0];
    ctx.flags = 0;
    ctx.reserved29 = 0;
    switch (ctx.paramRing[0]) {
      case 1:
      case 2:
      case 3: {
        const uint32_t entry = ctx.entry[static_cast<size_t>(ctx.paramRing[0] - 1)];
        ctx.cursor = entry;
        if (entry != 0) ctx.state = kTagStateRunning;
        break;
      }
      case 4:
        host_.contextFreed(ctx);
        freeContext(&ctx);
        return;
      default:
        break;
    }
    ctx.paramRing[0] = ctx.paramRing[1];
    --ctx.paramCount;
    ctx.paramRing[1] = ctx.paramRing[2];
    ctx.paramRing[2] = ctx.paramRing[3];
    ctx.paramRing[3] = 0;
    return;
  }

  // Area transition pending for over 60 s: force it.
  if (ctx.state == kTagStateAreaLoading) ctx.state = kTagStateRunning;
  const bool waiting = area.state == 5 || area.state == 6 || area.state == 9;
  if (area.objectB != -1 && area.state != 5 && !waiting) {
    host_.activateSceneObject(area.objectB, area.currentArea, area.contextIndex, 1);
    ctx.state = kTagStateAreaLoaded;
  } else if (waiting) {
    ctx.state = kTagStateAreaLoaded;
  }
  area = AreaTransitionRecord{};
  area.lastTime = host_.elapsedTime();
}

// End of a mode-2 script (same code in handler 0x03 and at the end of `RunTagScript`).
void TagVm::finishScript(TagContext& ctx) {
  --activeScriptDepth;
  if (endRequested) {
    if (activeScriptDepth == 0) host_.maybeTriggerPersoAction();
    endRequested = false;
  }
  ctx.mode = 0;
}

// 0x2D and 0x2F do not run while an area transition is active (`activeContextIndex` != -1): the cursor stays on the opcode and
// 0x2F sets state 9. After 0x3D the loop returns without rereading the state.
Result<TagRun> TagVm::runImpl(TagContext& ctx, size_t maxSteps) {
  ORIG_ADDR(0x00406460);  // RunTagScript
  TagRun result;
  while (ctx.state == kTagStateRunning) {
    if (result.steps >= maxSteps) return fail("Tags: too many instructions without the script ending");
    if (ctx.cursor >= ctx.code.size()) return fail("Tags: cursor outside the script");
    const uint8_t opcode = ctx.code[ctx.cursor];
    if ((opcode == 0x2D || opcode == 0x2F) && activeContextIndex != -1) {
      if (opcode == 0x2F) ctx.state = kTagStateAreaPending;
      result.status = TagStatus::Blocked;
      return result;
    }
    auto s = step(ctx, TagPass::Execute);
    if (!s.ok()) return fail(s.error());
    if (s.value() == TagStatus::NotPorted) {
      result.status = TagStatus::NotPorted;
      return result;
    }
    ++result.steps;
    if (s.value() == TagStatus::Yield) {
      result.status = TagStatus::Yield;
      return result;
    }
  }
  if (ctx.mode == 2 && ctx.state == kTagStateStopped) finishScript(ctx);
  return result;
}

// `op` / `op_end` wrap each handler, like the instrumented opcode table; neither the area-transition wait of `run` (no handler
// called) nor a failing opcode emits them.
Result<TagStatus> TagVm::step(TagContext& ctx, TagPass pass) {
  if (!tracer_ || ctx.cursor >= ctx.code.size()) return stepImpl(ctx, pass);
  const uint8_t opcode = ctx.code[ctx.cursor];
  tracer_->opBegin(ctx, opcode, ctx.cursor + 1);
  auto r = stepImpl(ctx, pass);
  if (r.ok() && r.value() != TagStatus::NotPorted) tracer_->opEnd(ctx, opcode);
  return r;
}

// `tag_enter` / `tag_exit` wrap the whole `RunTagScript`, even when state is not 1 and nothing runs.
Result<TagRun> TagVm::run(TagContext& ctx, size_t maxSteps) {
  if (tracer_) tracer_->runEnter(ctx);
  auto r = runImpl(ctx, maxSteps);
  if (tracer_) tracer_->runExit(ctx);
  return r;
}

// Both walk from the mode-2 entry point in the resume pass and restore the cursor.
namespace {
enum class BlockStop { Flag, Opcode4B };
}

static Result<int> walkBlock(TagVm& vm, TagContext& ctx, BlockStop stop) {
  const uint32_t saved = ctx.cursor;
  uint32_t pc = ctx.entry[1];
  for (;;) {
    if (pc >= ctx.code.size()) {
      ctx.cursor = saved;
      return fail("Tags: block leaves the script without 0x03");
    }
    const uint8_t opcode = ctx.code[pc];
    if (opcode == 0x03) break;
    if ((stop == BlockStop::Flag && (ctx.flags & kTagFlagBlocking) != 0) || (stop == BlockStop::Opcode4B && opcode == 0x4B)) {
      ctx.cursor = saved;
      return 1;
    }
    ctx.cursor = pc;
    auto s = vm.step(ctx, TagPass::Resume);
    if (!s.ok()) {
      ctx.cursor = saved;
      return fail(s.error());
    }
    if (s.value() == TagStatus::NotPorted) {
      ctx.cursor = saved;
      return fail("Tags: unported opcode in a block");
    }
    pc = ctx.cursor;
  }
  ctx.cursor = saved;
  return 0;
}

Result<int> TagVm::executeBlock(TagContext& ctx) {
  ORIG_ADDR(0x004060b0);  // ExecuteTagBlock
  return walkBlock(*this, ctx, BlockStop::Flag);
}

Result<int> TagVm::resumeOpcodes(TagContext& ctx) {
  ORIG_ADDR(0x00406120);  // ResumeTagContextOpcodes
  return walkBlock(*this, ctx, BlockStop::Opcode4B);
}

Result<TagStatus> stepTag(TagContext& ctx, TagHost& host, TagPass pass) {
  TagVm vm(host);
  return vm.step(ctx, pass);
}

Result<TagRun> runTag(TagContext& ctx, TagHost& host, size_t maxSteps) {
  TagVm vm(host);
  return vm.run(ctx, maxSteps);
}

}  // namespace omikron::vm
