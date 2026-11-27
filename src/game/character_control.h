#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "formats/ctl.h"
#include "game/animation_state.h"

namespace omikron::game {

// What the driver asks of its host (the game world: inputs, position, rotation, script messages). Names follow the original.
class ControlHost {
 public:
  virtual ~ControlHost() = default;
  // `PollInputDevices` (0x43d920): device state, one bit per hardware input (see `CharacterControl::controlFlags`).
  virtual uint32_t pollInput() = 0;
  // `g_flFrameDeltaTime`: frame duration in 1/30 s units (1.0 in game, 0.0 when paused).
  virtual float frameDelta() = 0;
  // `ApplyPersoTranslation` (0x45c2f0): displacement in animation space, oriented by the host with the character matrix.
  virtual void translate(const formats::Vec3& v) = 0;
  // `AddObjectRotation` (0x45c1b0): adds degrees (x, heading, z) immediately.
  virtual void addRotation(const formats::Vec3& degrees) = 0;
  // `ApplyObjectRotation` (0x45c080): degrees per frame, multiplied by `frameDelta()`.
  virtual void rotatePerFrame(const formats::Vec3& degrees) = 0;
  // `QueueScriptCommand` (0x45d0e0): a move's message name (never empty nor "none").
  virtual void script(const std::string& message) = 0;
  // From `UpdateObjectAnimation`: one frame's root displacement (world space), added by the host to the character position.
  virtual void moved(const formats::Vec3& delta) = 0;
  // `UpdateObjectAnimation` for a character in DuelAI state (grid cell, duel camera phase); `NotDuel` for any other state.
  // `duelBegin` precedes the step loop (`ApplyGridCellChildren`), `duelStepDone` follows each step (`CollideObjectWithGrid`).
  enum class DuelAnim { NotDuel, NoCell, Substeps, Single };
  virtual DuelAnim duelAnimation() { return DuelAnim::NotDuel; }
  // `UpdateObjectAnimation`: false for a state with no branch in its jump table (0x45ce40: Idle, ScriptControlled, SceneReinit,
  // ScriptPause, Cutscene; DeathHandled is past the table): no pose nor displacement, only the times advance.
  virtual bool animatedState() { return true; }
  virtual void duelBegin() {}
  virtual void duelStepDone() {}
  // `UpdateObjectAnimation`, active, stunned, climb, fall, swim, death and shoot states: before `GetAnimationDelta` (clip running)
  // the shoot request (`g_bShootAnimUpdateFlag`) becomes a pending shot; clip finished, it is the attack animation update
  // (`UpdatePersoAttackAnimation(perso, -1, ...)`), before the time advances.
  virtual void shootRequestPending() {}
  virtual void attackAnimationFinished() {}
  // `FinishObjectAnimation`: the same when a clip is overrun (`dt` skipped its last frame), whatever the character state; plus the
  // clip-end displacement: X and Z of the position, the whole root node (neither the fall/swim height nor the object-approach
  // scale, which `moved` adds for `UpdateObjectAnimation`).
  virtual void finishShootRequest() {}
  virtual void finishAttackAnimation() {}
  virtual void finishMoved(const formats::Vec3& delta) { moved(delta); }
  // `UpdateObjectAnimation`, CombatComplete state (player down): the clip displacement is always computed (no "clip finished" nor
  // shoot branch) and the shoot request is cleared; true in that state.
  virtual bool combatCompleteAnimation() { return false; }
  // `SetObjectAnimation` (0x45c3b0) puts the model root node back at the character position
  // (`SetObjectWorldPosition(root, flPosX, flPosY, flPosZ)`): the vertical offset accumulated by root motion is lost.
  virtual void animationSet() {}
  // Mouse look (`MouseLookEnabled`): `GetMouseDeltas` then `RotateCameraFromMouseDelta`, on each pass of the input loop.
  virtual void mouseLook() {}
};

// Drives a character through its `.CTL` move graph: one control slot (`PersoControlSlot`, 0xE4 bytes) and the functions that
// advance it: `UpdateCharacterControl` (0x4a8160), `SwitchControlMove` (0x4a7b80), `FindChildByAnimFlags` (0x4a8bd0),
// `CheckAnimFlagsCompatible` (0x4a8ad0), `ConvertDeviceInputToLogical` (0x4a7a20), `RegisterPersoBankList`,
// `ConfigurePersoBankMove`, `SetPersoBank` (0x45a700 / 0x45a630 / 0x45a510). Skeleton animation is `AnimationState`'s.
//
// Not covered: aiming and duel states (combat priorities only through flag 0x400), the mouse, several controlled characters (the
// original input repeat counter is global; one per driver here) and the combat effects of `FinishObjectAnimation`. Move voices
// (`UpdateChildVoices`) are in `game/object_voices`. A move with `dwCombat == 0xFFFFFFFF` counts as "clip finished"
// (`IsObjectAnimationFinished`).
class CharacterControl {
 public:
  // Slot flags (`PersoControlSlot + 4`), named after their use.
  static constexpr uint32_t kHidden = 0x01;       // input disabled: the queue is reset to "no input" every frame (with 0x80)
  static constexpr uint32_t kBlendPhase = 0x02;   // a transition node plays its blend, the target move is saved (+0xC0 / +0xC4)
  static constexpr uint32_t kInputEnabled = 0x04;
  static constexpr uint32_t kMirror = 0x08;       // swaps inputs 0 and 1 (side steps)
  static constexpr uint32_t kLinked = 0x10;       // the clip end has just followed its link
  static constexpr uint32_t kChain = 0x20;        // a link is being followed (chained instant or transition node)
  static constexpr uint32_t kSkipPointer = 0x40;  // do not copy the current clip into `pAnimationPtr` on the next update
  static constexpr uint32_t kDisabled = 0x80;
  static constexpr uint32_t kMouseLook = 0x100;
  static constexpr uint32_t kFrozen = 0x200;      // `MovementFrozen`: no movement nor animation change (replay)
  static constexpr uint32_t kDuel = 0x400;        // move priorities count
  static constexpr uint32_t kLatched = 0x800;     // an input is waiting for replacement in the queue

  static constexpr uint32_t kNoInput = 0x40000000;  // "no input" marker of the action queue

  CharacterControl(const formats::CtlFile& ctl, AnimationState& anim, ControlHost& host);

  // Device masks of the 14 logical inputs (`g_dwControlFlags`, `SetControlFlags` 0x45db80). Input k is bit k by default.
  std::array<uint32_t, 14> controlFlags;

  // `RegisterPersoBankList` (0x45a700): resets the slot, takes the first start table and its start move, and launches it.
  bool start(bool inputEnabled);
  // `ConfigurePersoBankMove` (0x45a630): resets the queue and launches the table's start move (`FindTableStartMove`).
  bool startTable(int table);
  // `SetPersoBank` (0x45a510): launches `move` (skipping instant nodes) at frame `startTime`.
  bool setMove(formats::CtlRef move, float startTime, bool clearClip);
  // `UpdateCharacterControl` (0x4a8160): one control frame. False: "error in control engine".
  bool update();

  // --- slot state ----------------------------------------------------------------------------------------------------------------
  // `pAnimationClip`: the current move (may be a transition node during its blend).
  formats::CtlRef clip() const { return clip_; }
  formats::CtlRef prevClip() const { return prevClip_; }  // `pAnimationPtr`: previous frame's move (`UpdateChildVoices`)
  uint32_t flags = 0;                              // `PersoControlSlot + 4`
  float length() const { return length_; }         // +0x08 clip (or blend) duration, in frames
  float time() const { return time_; }             // +0x10 current clip time
  float prevTime() const { return prevTime_; }     // +0x0C
  // `aActionQueue`: pending actions (at most 16), oldest first.
  std::vector<uint32_t> queue() const { return std::vector<uint32_t>(queue_.begin(), queue_.begin() + queueCount_); }
  uint32_t lastAction = 0;                         // +0x14
  const std::array<uint32_t, 20>& latched() const { return latched_; }  // +0x5C
  uint16_t priority = 0;                           // +0xD4 (combat: `FindChildByAnimFlags` keeps only children with priority <= this)
  uint32_t repeatCount() const { return repeatCount_; }  // +0xDC: how many times in a row the same move was relaunched
  const formats::CtlMove& move(formats::CtlRef r) const { return ctl_.move(r); }
  // A move's link and start frame: the original changes them at run time (`SET_RETURN`, `KEEP_PHASE`).
  formats::CtlRef link(formats::CtlRef r) const { return state(r).link; }
  float startFrame(formats::CtlRef r) const { return state(r).startFrame; }

  // `SetPersoControlRenderEnabled(slot, enabled)` (0x45a3e0): sets bit 0x80 (`kDisabled`); otherwise clears it AND resets the queue
  // (`ResetPersoControlSlot`). Returns 1 in the original.
  void setRenderEnabled(bool enabled);
  // `SetPersoControlHidden(slot, hidden)` (0x45a870): the argument is the opposite of the name: bit 0x01 (`kHidden`) is SET when
  // `hidden` is 0 and cleared otherwise; the queue is then reduced to one "no input" entry (rest of the queue and `lastAction`
  // untouched). The original names (`Hidden`, `RenderEnabled`, `SetPersoVisibility`) mislead: `SetPersoVisibility(perso, 1)` sets
  // both bits, which DISABLE the character's input.
  void setHiddenArgument(bool hidden);
  // `QueuePersoAnimationActions` (0x45a9f0): replaces the queue with `actions` (at most 16), each ORed with `mask`; the last played
  // action is untouched.
  void queueActions(const std::vector<uint32_t>& actions, uint32_t mask);
  // `SetPersoControlInputEnabled` (0x45a8d0, bit 0x4), `SetPersoControlDuelActive` (0x45a4c0, bit 0x400: move priorities count),
  // `EnablePersoControlMouseLook(slot, enabled)` (0x45aad0, bit 0x100).
  void setMouseLook(bool enabled) { flags = enabled ? (flags | kMouseLook) : (flags & ~kMouseLook); }
  void setInputEnabled(bool enabled) { flags = enabled ? (flags | kInputEnabled) : (flags & ~kInputEnabled); }
  void setDuelActive(bool active) { flags = active ? (flags | kDuel) : (flags & ~kDuel); }
  // `SetPersoControlMotionTime` (0x45ad70): the slot's previous time (+0x0C), set when replaying a motion sample.
  void setPrevTime(float t) { prevTime_ = t; }
  // Plugs in the global input repeat counter (`g_dwInputRepeatCounter` 0x90e1b8, shared by all drivers); without it the driver has its own.
  void shareRepeatCounter(uint32_t* counter) { repeat_ = counter ? counter : &ownRepeat_; }
  // Plugs in the input flush counter (`CharacterGlobals::inputFlushes`) that `ResetPersoControlSlot` increments (`FlushInputBuffers`);
  // without it the driver has its own.
  void shareFlushCounter(uint32_t* counter) { flushes_ = counter ? counter : &ownFlushes_; }
  // `ResetPersoControlSlot` (0x45a9a0): empties the action queue (one "no input" entry) and the input repeat counter.
  void resetControlSlot();
  // `SetInterpolationFrames` (0x47df00) on the current move: sets the blend duration (frames) of the transition node it leads to.
  // False if the move has no link or its link is not a transition node.
  bool setInterpolationFrames(uint16_t frames);
  // A move's blend duration (from the file, or as set by `setInterpolationFrames`).
  uint16_t blendFrames(formats::CtlRef r) const { return state(r).blend; }

  // Original functions exposed for tests.
  // `CheckAnimFlagsCompatible`: does input `input` satisfy a child's condition `mask`?
  static bool compatible(uint32_t mask, uint32_t input);
  // `ConvertDeviceInputToLogical`: logical inputs of a device state.
  uint32_t convertInput(uint32_t device) const;
  // `FindChildByAnimFlags`: the first child of `from` that `input` triggers; `requireA` / `requireB`: flags of which the child must
  // have at least one (0xFFFFFFFF: no constraint); `useWindow`: honours the child's frame window.
  formats::CtlRef findChild(formats::CtlRef from, uint32_t input, uint32_t requireA, uint32_t requireB, bool useWindow) const;

  // Deviation: `SwitchControlMove` finishes the animation (`FinishObjectAnimation`, which applies the last key's displacement) only
  // if `length < time`; at dt = 1.0 the time lands exactly on a whole clip's length, the final key is lost and the character stands
  // still one frame per loop. True: equality counts too. False by default so replays stay exact.
  bool finishOnExactEnd = false;

 private:
  struct MoveState {
    formats::CtlRef link;
    float startFrame = 0;
    uint16_t blend = 0;  // +0x4E: transition node blend duration (set at run time by `SetInterpolationFrames`)
  };
  MoveState& state(formats::CtlRef r) { return states_[static_cast<size_t>(r.table)][static_cast<size_t>(r.index)]; }
  const MoveState& state(formats::CtlRef r) const { return states_[static_cast<size_t>(r.table)][static_cast<size_t>(r.index)]; }
  const formats::CtlMove& m(formats::CtlRef r) const { return ctl_.move(r); }

  bool advance(formats::CtlRef cur, formats::CtlRef next, float startTime);
  bool updateAnimation(float time, bool inPlace);
  bool clipIsFinished(formats::CtlRef r) const;
  void popQueue();
  void resetQueue();
  void pushLatched(uint32_t mask);
  void queueMessage(const formats::CtlMove& move);
  void resetSlot(bool inputEnabled);
  bool pollInputRepeat(uint32_t& device);
  void applyRotationBlock(const formats::CtlMove& move, bool perFrame);
  void applyPerFrameBlocks(const formats::CtlMove& move);

  const formats::CtlFile& ctl_;
  AnimationState& anim_;
  ControlHost& host_;
  std::vector<std::vector<MoveState>> states_;

  formats::CtlRef clip_, prevClip_;
  formats::CtlRef savedTarget_;  // +0xC0: the move targeted after a transition node's blend
  float savedStart_ = 0;         // +0xC4
  float nextTime_ = 1.0f;        // +0xD8
  formats::CtlRef holdMove_;     // +0xE0: the move whose input window is open
  uint16_t holdCount_ = 0;       // +0xD6
  uint32_t repeatCount_ = 0;     // +0xDC
  float length_ = 0, time_ = 0, prevTime_ = 0;
  std::array<uint32_t, 16> queue_ = {};
  int queueCount_ = 0;
  std::array<uint32_t, 20> latched_ = {};
  uint32_t ownRepeat_ = 0;       // `g_dwInputRepeatCounter` when the driver is alone
  uint32_t ownFlushes_ = 0;
  uint32_t* flushes_ = &ownFlushes_;  // `FlushInputBuffers`: see `shareFlushCounter`
  uint32_t* repeat_ = &ownRepeat_;  // shared by all characters in the original (another driver's `ResetInputRepeat` zeroes it)
  bool actionTriggered_ = false; // `g_bCharacterActionTriggered`
};

}  // namespace omikron::game
