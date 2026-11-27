#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

#include "core/game_random.h"
#include "core/result.h"
#include "vm/tag_opcodes.h"

namespace omikron::vm {

// Tag virtual machine. Implements what bytecode does to the VM itself: stack, scenario variables, cursor, context state and
// flags, parameter ring, context pool, sliced execution. Effects on the world (scene, camera, audio, UI, characters) go
// through `TagHost::world` with resolved operands, as the original calls its functions.

constexpr size_t kTagStackSize = 16;  // `pnValueStack`: 16 32-bit ints
constexpr size_t kTagPoolSize = 32;   // `g_pTagContexts`

// `TagContext.state`.
constexpr int16_t kTagStateStopped = 0;      // stopped; restartable while parameters remain
constexpr int16_t kTagStateRunning = 1;      // `RunTagScript` loops while state is 1
constexpr int16_t kTagStateDuel = 3;         // 0x3E StartTagDuel
constexpr int16_t kTagStateSwapped = 4;      // character swapped or placed: context to recycle
constexpr int16_t kTagStateBitmap = 6;       // 0x46 ShowTagI2DBitmap: screen shown, waiting
constexpr int16_t kTagStateCameraWait = 7;   // camera cut running, waiting for its end
constexpr int16_t kTagStateAreaChange = 8;   // 0x2D SwitchTagArea: area change requested
constexpr int16_t kTagStateAreaPending = 9;  // waiting for an area or zone
constexpr int16_t kTagStateAreaLoading = 10; // area transition running
constexpr int16_t kTagStateAreaLoaded = 11;  // transition activated, waiting for loading to end

// `TagContext.bFlags` (+0x28).
constexpr uint8_t kTagFlagAreaSwitch = 0x01;  // 0x2D
constexpr uint8_t kTagFlagObjectRead = 0x02;  // 0x4B
constexpr uint8_t kTagFlagAreaScene = 0x04;   // 0x3A
constexpr uint8_t kTagFlagSceneSlot = 0x08;   // the slot scene belongs to the script (0x48, 0x03)
constexpr uint8_t kTagFlagBlocking = 0x10;    // pending block: `ExecuteTagBlock` stops on it

// `AddTagContextParam` ring types: 1, 2, 3 start the entry point of that number, 4 frees.
constexpr int kTagParamEntry1 = 1, kTagParamEntry2 = 2, kTagParamEntry3 = 3, kTagParamFree = 4;

// `g_dwTagBlockActive`: 0 to execute, 1 for the resume pass, where handlers consume operands but skip side effects (only
// stack, control flow and flags run).
enum class TagPass : uint8_t { Execute = 0, Resume = 1 };

// Script execution context (`TagContext`, 0x2C bytes). Code pointers are offsets into `code` (0: no script).
struct TagContext {
  std::span<const uint8_t> code;
  std::array<uint32_t, 3> entry{};         // +0x00 `pEntryMode1` to `pEntryMode3`
  uint32_t cursor = 0;                     // +0x0C `pCursor`
  std::array<int32_t, kTagStackSize> stack{};  // +0x10 `pnValueStack`
  uint16_t depth = 0;                      // +0x14 `nValueDepth`
  int16_t state = kTagStateStopped;        // +0x16
  std::array<int8_t, 4> paramRing{};       // +0x18 `aParamRing`
  int16_t paramCount = 0;                  // +0x1C `nParamCount`
  uint8_t poolSlot = 0xFF;                 // +0x1E `nPoolSlot` (0xFF: outside the pool)
  uint8_t sceneSlot = 0;                   // +0x1F `nSceneSlot`
  int32_t mode = 0;                        // +0x20 `nMode`: running entry point (1 to 3)
  // +0x24 `pVarTable`: 4 i16, set by `AddZoneToScene` only (NULL otherwise). Word 0 is the zone tag, word 1 the linked entity;
  // an indirect reference of index i reads word i + 1.
  std::optional<std::array<int16_t, 4>> locals;
  uint8_t flags = 0;                       // +0x28 `bFlags`
  uint8_t reserved29 = 0;                  // +0x29
  int16_t tagId = -1;                      // +0x2A `nTagId` (-1: none)
};

class TagVm;

// Pseudo-opcode: the side effect of `AddTagContextParam` type 3 on an area transition.
constexpr uint16_t kTagWorldAddParamAreaTransition = 0x100;

// A world opcode call. `args` are the operands in bytecode order: "v" words resolved (indirect reference -> local) and
// sign-extended, others raw.
struct TagWorldCall {
  uint16_t opcode;
  TagContext& ctx;  // area transition functions also get the context and change its state
  TagVm& vm;
  std::array<int32_t, kMaxTagOperands> args;
  size_t argCount;
};

struct TagWorldResult {
  bool rewind = false;  // 0x2F: transition not ready, the opcode runs again
};

// What the VM needs from the rest of the engine.
class TagHost {
 public:
  virtual ~TagHost() = default;

  // `GetScenarioVariable` / `SetScenarioVariable`.
  virtual Result<int32_t> getVariable(int32_t index) = 0;
  virtual bool setVariable(int32_t index, int32_t value) = 0;

  // World effect of an opcode in the execute pass (list and VM-side effects: `kWorldOps` in tag_interpreter.cpp).
  virtual Result<TagWorldResult> world(const TagWorldCall&) { return TagWorldResult{}; }

  // 0x03 with flag 8: frees the scene the script loaded in `sceneSlot` (`g_pSceneSlotRef`).
  virtual void releaseSceneSlotRef(uint8_t /*sceneSlot*/) {}
  // End of a mode-2 script with an end requested and no nesting left: triggers the active character's action if possible
  // (character present, not fighting).
  virtual void maybeTriggerPersoAction() {}
  // `AdvanceTagContextState` mode 4: the context is about to be freed (the scenario drops its references).
  virtual void contextFreed(const TagContext&) {}
  // `g_nScenarioMode` (3: dialogue running, contexts do not advance).
  virtual int scenarioMode() { return 1; }
  // `GetElapsedTime` (ms).
  virtual uint32_t elapsedTime() { return 0; }
  // `ActivateAreaTransitionScene` (0x41dc10), from the timeout branch of `AdvanceTagContextState`. Misnamed: it activates
  // object `objectId` of the scene of area `areaId` (twin of `ActivateSceneObjectByName`).
  virtual void activateSceneObject(int32_t /*objectId*/, int32_t /*areaId*/, int32_t /*tableSlot*/, int32_t /*flag*/) {}
};

// Execution observer for traces (vm/tag_trace.h): `RunTagScript` enter / exit, and before / after each opcode handler,
// whatever loop calls it.
class TagTracer {
 public:
  virtual ~TagTracer() = default;
  virtual void runEnter(const TagContext&) {}
  virtual void runExit(const TagContext&) {}
  // `cursor`: just after the opcode byte (`pCursor` when the handler starts).
  virtual void opBegin(const TagContext&, uint8_t /*opcode*/, uint32_t /*cursor*/) {}
  virtual void opEnd(const TagContext&, uint8_t /*opcode*/) {}
};

enum class TagStatus : uint8_t {
  Executed,  // instruction executed
  NotPorted, // opcode not ported: context unchanged
  Yield,     // 0x3D LoadTagDialog: `RunTagScript` returns without rereading state
  Blocked,   // 0x2D / 0x2F during an area transition: cursor on the opcode, `RunTagScript` returns
};

struct TagRun {
  size_t steps = 0;
  TagStatus status = TagStatus::Executed;
};

class TagVm {
 public:
  explicit TagVm(TagHost& host) : host_(host) {}
  TagHost& host() { return host_; }
  void setTracer(TagTracer* tracer) { tracer_ = tracer; }
  // Main-thread random stream for opcode 0x78 (which fails without it).
  void setRandom(GameRandom* random) { random_ = random; }

  // --- Context pool ----------------------------------------------------------------------------------
  // `CreateTagContext` (0x406290): state 0, no parameters, mode 0.
  // Deviation: nullptr when the pool is full; the original returns a context outside the pool.
  TagContext* createContext(uint8_t sceneSlot, std::span<const uint8_t> code, uint32_t entry1, uint32_t entry2 = 0,
                            uint32_t entry3 = 0);
  TagContext* context(size_t poolSlot) { return pool_[poolSlot].get(); }
  // `FreeTagContext` / `FreeTagContextsByScene`.
  void freeContext(TagContext* ctx);
  void freeContextsOfScene(uint8_t sceneSlot);
  size_t contextCount() const;
  // Deviation: the original keeps stale pointers in scenario block slots; here they are checked with this before use.
  bool owns(const TagContext* ctx) const;
  // `ClearTagContextPool` (0x406270): empties the 32 slots (the original does not free memory; here contexts are destroyed).
  // The caller resets `activeContextIndex` and `sceneSlotTagContext`.
  void clearPool();

  // `AddTagContextParam` (0x4063d0): 1 if added, 0 for a duplicate type 2. The type-3 side effect on an area transition
  // (states 9 and 10) goes through `world` with `kTagWorldAddParamAreaTransition`.
  bool addParam(TagContext& ctx, int type);
  // `AdvanceTagContextState` (0x408220), every frame. May free the context (parameter 4).
  void advance(TagContext& ctx);

  // --- Execution -------------------------------------------------------------------------------------
  // One instruction in the given pass.
  Result<TagStatus> step(TagContext& ctx, TagPass pass = TagPass::Execute);
  // `RunTagScript` (0x406460): runs while state is 1. Fails after `maxSteps` instructions.
  Result<TagRun> run(TagContext& ctx, size_t maxSteps = 1u << 20);
  // `ExecuteTagBlock` (0x4060b0) / `ResumeTagContextOpcodes` (0x406120): walk the mode-2 script in the resume pass up to the
  // first 0x03. Return 1 if interrupted (flag 0x10 set, or opcode 0x4B), else 0; the cursor is restored.
  Result<int> executeBlock(TagContext& ctx);
  Result<int> resumeOpcodes(TagContext& ctx);

  // --- VM globals ----------------------------------------------------------------------------------------
  int activeContextIndex = -1;       // `g_nActiveTagContextIndex`: context waiting for an area transition (-1: none)
  int activeScriptDepth = 0;         // `g_nActiveTagScriptDepth`: nested mode-2 scripts
  bool endRequested = false;         // `g_dwTagScriptEndRequested`
  uint8_t lastZoneSlot = 0xFF;       // `BYTE_004c012c`: pool slot of the last type-0 zone (0xFF: none)
  TagContext* sceneSlotTagContext = nullptr;  // `g_pSceneSlotTagContext`
  int32_t lastRandomPick = 0;        // `g_nLastRandomPick`: last 0x78 pick, shared by all contexts

  // Area transition record (`DAT_006a0600`, 8 words): `UpdateAreaTransition` state (`game/area_transition`), reset by
  // `AdvanceTagContextState` after 60 s. Original global names do not all match the content (see `area_transition.cpp`).
  struct AreaTransitionRecord {
    int32_t slot = -1;          // [0] 0x006a0600: scene slot of the requesting script (-1: idle)
    int32_t contextIndex = -1;  // [1] 0x006a0604 `g_nPendingAreaTransitionId`: pool slot of the waiting context
    int32_t state = 0;          // [2] 0x006a0608 `g_nScenarModeAux`: machine state (0: idle, 1 to 9)
    int32_t currentArea = -1;   // [3] 0x006a060c `g_nAreaTransitionTargetScene`: starting area of the requesting slot
    int32_t newArea = -1;       // [4] 0x006a0610: requested area
    int32_t objectA = -1;       // [5] 0x006a0614: first object to activate (-1: none)
    int32_t objectB = -1;       // [6] 0x006a0618 `g_nAreaTransitionSceneId`: second object to activate
    uint32_t lastTime = 0;      // [7] 0x006a061c: last `GetElapsedTime` of the transition
  } area;

 private:
  void finishScript(TagContext& ctx);
  Result<TagStatus> stepImpl(TagContext& ctx, TagPass pass);
  Result<TagRun> runImpl(TagContext& ctx, size_t maxSteps);

  TagHost& host_;
  TagTracer* tracer_ = nullptr;
  GameRandom* random_ = nullptr;
  std::array<std::unique_ptr<TagContext>, kTagPoolSize> pool_;
};

// For a standalone context (tests, tools): a throwaway VM, so no persistent globals.
Result<TagStatus> stepTag(TagContext& ctx, TagHost& host, TagPass pass = TagPass::Execute);
Result<TagRun> runTag(TagContext& ctx, TagHost& host, size_t maxSteps = 1u << 20);

}  // namespace omikron::vm
