#include "vm/tag_opcodes.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "core/orig_addr.h"

namespace omikron::vm {

namespace {

// `g_aTagOpcodeTable` (0x4c0140). The executors (`RunTagScript` 0x406460, `ExecuteTagBlock` 0x4060b0,
// `ResumeTagContextOpcodes` 0x406120) only call the function pointer at +0, never read the size at +4.
//
// Size: sum of the handler's `pCursor` advances (`ReadTagOperand`: 2 bytes; direct reads: the type size). It differs from
// the table's size field for 23 opcodes. Kind: each operand is read either by `ReadTagOperand` or its inlined equivalent
// (`!= -1 && & 0x4000`, letter v), or raw (b, w, d). E.g. 0x2E reads a raw word then an indirect one, 0x5F two indirects
// and an ignored word, 0x76 a raw 32-bit color then two indirects.
constexpr TagOpcodeInfo kOpcodes[kTagOpcodeCount] = {
    {0x00, "DebugDumpTagBytecode", 0x00401B00, "", 0},
    {0x01, "TraceTagBytecodeDump", 0x00401B40, "", 0},
    {0x02, "TagOpcodeNop", 0x00401B80, "", 0},
    {0x03, "EndTagScriptBlock", 0x00401B90, "", 0},
    {0x04, "JumpTagRelative", 0x00401C50, "j", 2},
    {0x05, "JumpTagIfTrue", 0x00401C90, "j", 2},
    {0x06, "JumpTagIfFalse", 0x00401CE0, "j", 2},
    {0x07, "PushTagConstantByte", 0x00401D30, "b", 1},
    {0x08, "PushTagConstantShort", 0x00401D70, "v", 2},
    {0x09, "PushTagConstantInt", 0x00401DD0, "d", 4},
    {0x0A, "PushTagScenarioVariable", 0x00401E30, "v", 2},
    {0x0B, "DropTagValue", 0x00401EA0, "", 0},
    {0x0C, "ClearTagVariable", 0x00401EB0, "v", 2},
    {0x0D, "SetTagVariableOne", 0x00401F10, "v", 2},
    {0x0E, "SetTagVariableByte", 0x00401F70, "vb", 3},
    {0x0F, "SetTagVariableShort", 0x00401FE0, "vv", 4},
    {0x10, "SetTagVariableInt32", 0x00402070, "vd", 6},
    {0x11, "AssignTagVariableFromVar", 0x00402110, "vv", 4},
    {0x12, "StoreTagValueToVariable", 0x00402190, "v", 2},
    {0x13, "AddTagVariable", 0x00402210, "v", 2},
    {0x14, "SubTagVariable", 0x00402290, "v", 2},
    {0x15, "MulTagVariable", 0x00402310, "v", 2},
    {0x16, "DivTagVariable", 0x00402390, "v", 2},
    {0x17, "AndTagVariable", 0x00402410, "v", 2},
    {0x18, "OrTagVariable", 0x00402490, "v", 2},
    {0x19, "CompareTagEqualValues", 0x00402510, "", 0},
    {0x1A, "CompareTagLessThan", 0x00402550, "", 0},
    {0x1B, "CompareTagGreaterThan", 0x00402590, "", 0},
    {0x1C, "CompareTagLessOrEqual", 0x004025D0, "", 0},
    {0x1D, "CompareTagGreaterOrEqual", 0x00402610, "", 0},
    {0x1E, "CompareTagDifferentValues", 0x00402650, "", 0},
    {0x1F, "AddTagOperands", 0x00402690, "", 0},
    {0x20, "SubTagOperands", 0x004026D0, "", 0},
    {0x21, "MulTagOperands", 0x00402710, "", 0},
    {0x22, "DivTagOperands", 0x00402750, "", 0},
    {0x23, "BitwiseAndTagOperands", 0x00402790, "", 0},
    {0x24, "BitwiseOrTagOperands", 0x004027D0, "", 0},
    {0x25, "LogicalAndTagOperands", 0x00402810, "", 0},
    {0x26, "LogicalOrTagOperands", 0x00402860, "", 0},
    {0x27, "NegateTagOperand", 0x004028B0, "", 0},
    {0x28, "LogicalNotTagOperand", 0x004028E0, "", 0},
    {0x29, "ComplementTagOperand", 0x00402910, "", 0},
    {0x2A, "SwitchTagCaseByte", 0x00402940, "jb", 3},
    {0x2B, "SwitchTagCaseShort", 0x004029A0, "jv", 4},
    {0x2C, "SwitchTagCaseInt", 0x00402A30, "jd", 6},
    {0x2D, "SwitchTagArea", 0x00402AB0, "v", 2},
    {0x2E, "SwapTagCameraObject", 0x00402C30, "wv", 4},
    {0x2F, "HandleAreasTag", 0x00402D20, "vvv", 6},
    {0x30, "StartTagAreaTransition", 0x00402E10, "v", 2},
    {0x31, "HandleObjectCheckTag", 0x0040A440, "vvv", 6},
    {0x32, "AddTaggedObject", 0x0040A4D0, "vv", 4},
    {0x33, "HandleObjectRemoveTag", 0x0040A5A0, "vv", 4},
    {0x34, "RemoveTaggedObjectsByFlag", 0x0040A6A0, "vv", 4},
    {0x35, "DebugPrintTagCameraName", 0x00402E80, "v", 2},
    {0x36, "InitTagCamera", 0x00402ED0, "", 0},
    {0x37, "LoadTagAnimBank", 0x00402EF0, "v", 2},
    {0x38, "SwapTagActiveCharacter", 0x00402F60, "v", 2},
    {0x39, "ActivateTagAreaScene", 0x004030E0, "wvv", 6},
    {0x3A, "LoadTagAreaScene", 0x004031E0, "wvv", 6},
    {0x3B, "BindSceneObjectToCharacter", 0x00403300, "vwv", 6},
    {0x3C, "HandleCharacterPlacementTag", 0x00403430, "vwv", 6},
    {0x3D, "LoadTagDialog", 0x00403560, "v", 2},
    {0x3E, "StartTagDuel", 0x004035D0, "vvv", 6},
    {0x3F, "PlayTagPlayerTrack", 0x00403730, "v", 2},
    {0x40, "EnableTagZone", 0x00403780, "v", 2},
    {0x41, "DisableTagZone", 0x004037F0, "v", 2},
    {0x42, "HandleObjectSelectTag", 0x0040A910, "v", 2},
    {0x43, "HandleObjectActivateTag", 0x0040A9D0, "vv", 4},
    {0x44, "ClearTagActiveObject", 0x0040AAF0, "", 0},
    {0x45, "DetachTagCharacterItem", 0x0040AC20, "v", 2},
    {0x46, "ShowTagI2DBitmap", 0x00403860, "vvv", 6},
    {0x47, "LoadTagLinkedScene", 0x00403950, "vv", 4},
    {0x48, "UnloadTagLinkedScene", 0x00403AF0, "v", 2},
    {0x49, "GotoTagSceneAddress", 0x00403C30, "v", 2},
    {0x4A, "ReservedTagOpcode74", 0x00403CA0, "", 0},
    {0x4B, "ReadTagSelectedObjectId", 0x0040AC90, "v", 2},
    {0x4C, "AttachTagSceneChild", 0x0040ACF0, "v", 2},
    {0x4D, "UnlinkTagSceneObject", 0x0040ADD0, "v", 2},
    {0x4E, "PlaceTagCharacterInScene", 0x00403CB0, "vv", 4},
    {0x4F, "RemoveTagCharacterFromScene", 0x00403DD0, "v", 2},
    {0x50, "StartTagSpawnSearch", 0x00403E80, "v", 2},
    {0x51, "EndTagFight", 0x00403F10, "v", 2},
    {0x52, "TriggerTagCharacterAction", 0x00403FB0, "v", 2},
    {0x53, "StopTagCharacterShoot", 0x00404030, "v", 2},
    {0x54, "HandleCharactersCombatTag", 0x00404090, "vvv", 6},
    {0x55, "SetTagShootTarget", 0x00404170, "vv", 4},
    {0x56, "ReadTagCharacterStatIntoVar", 0x00404230, "vvv", 6},
    {0x57, "EnableTagAddress", 0x00404330, "v", 2},
    {0x58, "DisableTagAddress", 0x00404390, "v", 2},
    {0x59, "AwaitTagPlayerTrack", 0x004043F0, "v", 2},
    {0x5A, "ReplaceTagSceneObject", 0x00404450, "wv", 4},
    {0x5B, "GetTagActiveCharacterId", 0x00404530, "v", 2},
    {0x5C, "DisplayTagMessage", 0x00404590, "v", 2},
    {0x5D, "AssignTagCharacterStatFromVar", 0x00404790, "vvv", 6},
    {0x5E, "LoadTagBitmap", 0x004048D0, "v", 2},
    {0x5F, "SetTagCameraEntity", 0x00404940, "vvw", 6},
    {0x60, "WaitTagCameraEntity", 0x00404AF0, "vvv", 6},
    {0x61, "PositionTagSceneObject", 0x00404CE0, "v", 2},
    {0x62, "PositionTagObjectAtCharacter", 0x00404DB0, "vv", 4},
    {0x63, "MoveTagCharacterToObject", 0x00404EB0, "v", 2},
    {0x64, "SkipTagOperandDword", 0x00404F60, "d", 4},
    {0x65, "ReservedTagOpcode101", 0x00404FA0, "", 0},
    {0x66, "ReservedTagOpcode102", 0x00405090, "", 0},
    {0x67, "PlayTagMusic", 0x00404FB0, "vvv", 6},
    {0x68, "ShowActivePerso", 0x004050A0, "", 0},
    {0x69, "HideActivePerso", 0x004050C0, "", 0},
    {0x6A, "SetTagCombatFlag", 0x00405300, "", 0},
    {0x6B, "ClearTagCombatFlag", 0x00405310, "", 0},
    {0x6C, "ReservedTagOpcode108", 0x00405320, "", 0},
    {0x6D, "ReservedTagOpcode109", 0x00405330, "", 0},
    {0x6E, "ResetTagGameTimer", 0x00405340, "", 0},
    {0x6F, "SuspendTagGameTimer", 0x00405350, "", 0},
    {0x70, "ReactivateTagGameTimer", 0x00405360, "", 0},
    {0x71, "SetTagTimerLimitSeconds", 0x00405370, "v", 2},
    {0x72, "SetTagGameTimerFlags", 0x004053D0, "v", 2},
    {0x73, "QueryTagGameTimerElapsed", 0x00405420, "v", 2},
    {0x74, "ResetTagInventory", 0x004050E0, "", 0},
    {0x75, "ResetTagSpawn", 0x00405130, "", 0},
    {0x76, "BeginTagScreenColorFade", 0x00405180, "dvv", 8},
    {0x77, "BeginTagScreenFlash", 0x00405240, "dvv", 8},
    {0x78, "SetTagVariableRandom", 0x00405480, "vvv", 6},
    {0x79, "SkipTagOperandWord", 0x00405540, "w", 2},
    {0x7A, "EnableTagPath", 0x00405570, "v", 2},
    {0x7B, "DisableTagPath", 0x004055C0, "v", 2},
    {0x7C, "ReservedTagOpcode124", 0x00405610, "", 0},
    {0x7D, "ReservedTagOpcode125", 0x00405620, "", 0},
    {0x7E, "SetTagCameraSceneWait", 0x00405630, "vvv", 6},
    {0x7F, "ResetTagPlayerMovement", 0x00405800, "", 0},
    {0x80, "MoveTagObjectsBetweenLists", 0x00405810, "vvvv", 8},
    {0x81, "DisableTagCharacterFallReaction", 0x004059D0, "", 0},
    {0x82, "EnableTagCharacterFallReaction", 0x004059F0, "", 0},
    {0x83, "StartTagMusicVolumeFade", 0x00405A10, "vv", 4},
    {0x84, "EnableTagScreenFade", 0x00405A90, "", 0},
    {0x85, "DisableTagScreenFade", 0x00405AB0, "", 0},
    {0x86, "RestoreTagMirrorNode", 0x00405AD0, "", 0},
    {0x87, "SuspendTagMirrorNode", 0x00405AF0, "", 0},
    {0x88, "StartTagCameraShake", 0x00405B10, "vv", 4},
    {0x89, "StopTagCutscene", 0x00405BA0, "", 0},
    {0x8A, "EnableTagCharacterLookAt", 0x00405BB0, "v", 2},
    {0x8B, "DisableTagCharacterLookAt", 0x00405C30, "v", 2},
    {0x8C, "ReservedTagOpcode140", 0x00405CB0, "", 0},
    {0x8D, "ReservedTagOpcode141", 0x00405CC0, "", 0},
    {0x8E, "InsertTagBestTimeAndShowScores", 0x00405CD0, "vvv", 6},
    {0x8F, "StoreTagUnreadObjectId", 0x00405DD0, "v", 2},
    {0x90, "StartTagSpeechMorph", 0x00405E30, "vww", 6},
    {0x91, "StopTagSecondaryAudio", 0x00405EF0, "", 0},
    {0x92, "EnableTagRadar", 0x00405F00, "", 0},
    {0x93, "DisableTagRadar", 0x00405F20, "", 0},
    {0x94, "SaveTagObjectSnapshot", 0x00405F40, "", 0},
    {0x95, "RestoreTagObjectSnapshot", 0x00405FC0, "", 0},
    {0x96, "EnableTagRenderBackend1", 0x00406050, "", 0},
    {0x97, "EnableTagRenderBackend0", 0x00406070, "", 0},
    {0x98, "StartTagCinematicScene", 0x00406090, "", 0},
};

static_assert(sizeof(kOpcodes) / sizeof(kOpcodes[0]) == kTagOpcodeCount);

OperandKind kindOf(char c) {
  switch (c) {
    case 'b': return OperandKind::Byte;
    case 'w': return OperandKind::Word;
    case 'v': return OperandKind::Variable;
    case 'd': return OperandKind::Dword;
    default: return OperandKind::Jump;  // 'j'
  }
}

size_t kindSize(OperandKind k) {
  switch (k) {
    case OperandKind::Byte: return 1;
    case OperandKind::Dword: return 4;
    default: return 2;
  }
}

}  // namespace

const TagOpcodeInfo* tagOpcodeInfo(uint8_t opcode) {
  return opcode <= kMaxTagOpcode ? &kOpcodes[opcode] : nullptr;
}

TagFlow TagInstruction::flow() const {
  switch (opcode) {
    case 0x03: return TagFlow::End;
    case 0x04: return TagFlow::Jump;
    case 0x05:
    case 0x06: return TagFlow::Branch;
    case 0x2A:
    case 0x2B:
    case 0x2C: return TagFlow::CaseSkip;
    default: return TagFlow::Next;
  }
}

// Also covers the handlers' inlined operand reads. Jumps 0x04 to 0x06 and cases 0x2A to 0x2C compute their target from the
// byte after the offset word.
Result<TagInstruction> decodeTagInstruction(std::span<const uint8_t> code, uint32_t offset) {
  ORIG_ADDR(0x00401aa0);  // ReadTagOperand

  if (offset >= code.size()) return fail("Tag bytecode: position " + std::to_string(offset) + " outside the buffer");
  const TagOpcodeInfo* info = tagOpcodeInfo(code[offset]);
  if (!info) {
    char hex[8];
    std::snprintf(hex, sizeof hex, "0x%02X", code[offset]);
    return fail(std::string("Tag bytecode: unknown opcode ") + hex + " at " + std::to_string(offset));
  }
  if (static_cast<uint64_t>(offset) + 1 + info->operandSize > code.size()) {
    return fail("Tag bytecode: truncated instruction at " + std::to_string(offset));
  }

  TagInstruction ins;
  ins.offset = offset;
  ins.opcode = info->opcode;
  ins.info = info;

  size_t at = offset + 1;
  for (const char* c = info->layout; *c; ++c) {
    TagOperand& op = ins.operands[ins.operandCount++];
    op.kind = kindOf(*c);
    switch (op.kind) {
      case OperandKind::Byte: op.value = static_cast<int8_t>(code[at]); break;
      case OperandKind::Dword: {
        int32_t v;
        std::memcpy(&v, &code[at], 4);
        op.value = v;
        break;
      }
      default: {
        int16_t v;
        std::memcpy(&v, &code[at], 2);
        op.value = v;
        break;
      }
    }
    if (op.kind == OperandKind::Jump) {
      if (op.indirect()) {
        ins.indirectTarget = true;
      } else {
        const int64_t base = static_cast<int64_t>(at) + 2;  // first byte after the offset word
        const int64_t target = base + op.value;
        if (target < 0 || target >= static_cast<int64_t>(code.size())) {
          return fail("Tag bytecode: jump outside the buffer at " + std::to_string(offset));
        }
        ins.target = static_cast<uint32_t>(target);
      }
    }
    at += kindSize(op.kind);
  }
  return ins;
}

}  // namespace omikron::vm
