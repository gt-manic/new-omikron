#include "game/character_control.h"

#include <algorithm>
#include <cmath>

#include "core/orig_addr.h"

namespace omikron::game {

using formats::CtlFile;
using formats::CtlMove;
using formats::CtlRef;
using formats::Vec3;
namespace cf = formats::ctl_flag;

namespace {

constexpr uint32_t kAny = 0xFFFFFFFF;
constexpr uint32_t kHiddenOrDisabled = 0x81;

}  // namespace

CharacterControl::CharacterControl(const CtlFile& ctl, AnimationState& anim, ControlHost& host) : ctl_(ctl), anim_(anim), host_(host) {
  for (size_t k = 0; k < controlFlags.size(); ++k) controlFlags[k] = 1u << k;
  states_.resize(ctl.tables.size());
  for (size_t t = 0; t < ctl.tables.size(); ++t)
    for (const CtlMove& mv : ctl.tables[t].moves) states_[t].push_back({mv.link, mv.startFrame, mv.blend});
}

bool CharacterControl::compatible(uint32_t mask, uint32_t input) {
  ORIG_ADDR(0x004a8ad0);  // CheckAnimFlagsCompatible
  // Condition bit 15 + k: input k is FORBIDDEN; bits 0..14: required inputs.
  static constexpr uint32_t kForbid[14][2] = {{0x8000, 0x1},    {0x10000, 0x2},   {0x20000, 0x4},    {0x40000, 0x8},     {0x80000, 0x10},
                                              {0x100000, 0x20}, {0x200000, 0x40}, {0x400000, 0x80},  {0x800000, 0x100},  {0x1000000, 0x200},
                                              {0x2000000, 0x400}, {0x4000000, 0x800}, {0x8000000, 0x1000}, {0x10000000, 0x2000}};
  for (const auto& f : kForbid)
    if ((mask & f[0]) && (input & f[1])) return false;
  if (((input ^ mask) & mask & 0x7FFF) != 0) return false;
  if (mask == 0x80000000) return input < 0x2001;
  return true;
}

uint32_t CharacterControl::convertInput(uint32_t device) const {
  ORIG_ADDR(0x004a7a20);  // ConvertDeviceInputToLogical
  uint32_t out = 0;
  if (device == 0) out = kNoInput;
  const bool mirror = (flags & kMirror) != 0;
  if (device & controlFlags[0]) out |= mirror ? 2u : 1u;
  if (device & controlFlags[1]) out |= mirror ? 1u : 2u;
  for (size_t k = 2; k < controlFlags.size(); ++k)
    if (device & controlFlags[k]) out |= 1u << k;
  return out;
}

// The fallback search through the table's "global" moves (move flag 0x2000) looks in the CURRENT CLIP's table, like the original
// (`*(slot + 0xB8) + 0x38`), and ignores `requireA` / `requireB`.
CtlRef CharacterControl::findChild(CtlRef from, uint32_t input, uint32_t requireA, uint32_t requireB, bool useWindow) const {
  ORIG_ADDR(0x004a8bd0);  // FindChildByAnimFlags
  const CtlMove& mv = m(from);
  const bool anyA = requireA == kAny, anyB = requireB == kAny;
  const bool duel = (flags & kDuel) != 0;
  const float cur = time_, prev = prevTime_;
  auto windowOk = [&](const CtlMove& c) {
    const bool zero = c.windowStart == 0 && c.windowEnd == 0;
    // `TEST AH, 0x41` after the second `FCOMP` (0x4a8cf3..0x4a8d2b) means `prev <= winEnd`, not `<` as the decompiler shows.
    return zero || !useWindow || (c.windowStart <= cur && prev <= c.windowEnd && (c.windowStart <= prev || c.windowEnd <= cur));
  };
  // A child matches its input condition (`EXACT_MASK`: identical, otherwise compatible).
  auto matches = [&](const CtlMove& c) {
    if (c.flags & cf::ExactMask) return c.inputMask == input;
    return compatible(c.inputMask, input);
  };

  CtlRef best;
  const size_t n = mv.children.size();
  for (size_t k = 0; k < n; ++k) {
    const CtlRef c{from.table, mv.children[mv.reversedChildren() ? n - 1 - k : k]};
    const CtlMove& cm = m(c);
    if (duel && cm.priority > priority) continue;
    if (cm.inputMask == 0) continue;
    if (!((anyA || (requireA & cm.flags)) && (anyB || (requireB & cm.flags)))) continue;
    if (!windowOk(cm) || !matches(cm)) continue;
    if (!duel || cm.priority == priority) return c;
    if (!best.valid() || m(best).priority < cm.priority) best = c;
  }
  if (!best.valid() && (mv.flags & cf::UseTableGlobals) && clip_.valid()) {
    const auto& table = ctl_.tables[static_cast<size_t>(clip_.table)];
    for (size_t i = 0; i < table.moves.size(); ++i) {
      const CtlRef c{clip_.table, static_cast<int>(i)};
      const CtlMove& cm = table.moves[i];
      if (duel && cm.priority > priority) continue;
      if (!(cm.flags & cf::TableGlobal) || cm.inputMask == 0) continue;
      if (!windowOk(cm) || !matches(cm)) continue;
      if (!duel || cm.priority == priority) return c;
      if (!best.valid() || m(best).priority < cm.priority) best = c;
    }
  }
  return best;
}

bool CharacterControl::clipIsFinished(CtlRef r) const {
  // `IsObjectAnimationFinished` (0x45ab80): the move has `dwCombat == 0xFFFFFFFF`.
  return r.valid() && m(r).combat == 0xFFFFFFFF;
}

void CharacterControl::popQueue() {
  if (queueCount_ == 0) return;
  for (int i = 0; i + 1 < queueCount_; ++i) queue_[static_cast<size_t>(i)] = queue_[static_cast<size_t>(i) + 1];
  --queueCount_;
}

void CharacterControl::resetQueue() {
  *repeat_ = 0;  // ResetInputRepeat
  queueCount_ = 1;
  queue_[0] = kNoInput;
}

void CharacterControl::pushLatched(uint32_t mask) {
  for (size_t k = 0; k < latched_.size(); ++k) {
    if (latched_[k] == mask) break;
    if (latched_[k] == 0) {
      latched_[k] = mask;
      break;
    }
  }
}

// Only the filter; the message table (`g_aMdMessageTable`) and the 10-command limit belong to the host (player only).
void CharacterControl::queueMessage(const CtlMove& move) {
  ORIG_ADDR(0x0045d0e0);  // QueueScriptCommand
  if (move.message.empty() || move.message == "none") return;
  host_.script(move.message);
}

// The counter is global in the original (`shareRepeatCounter`).
bool CharacterControl::pollInputRepeat(uint32_t& device) {
  ORIG_ADDR(0x0043e080);  // PollInputRepeat
  device = host_.pollInput();
  ++*repeat_;
  if (*repeat_ > 15) {
    *repeat_ = 0;
    return false;
  }
  return true;
}

void CharacterControl::resetSlot(bool inputEnabled) {
  length_ = prevTime_ = time_ = 0;
  lastAction = 0;
  queueCount_ = 0;
  latched_.fill(0);
  prevClip_ = clip_ = {};
  savedTarget_ = {};
  savedStart_ = 0;
  holdCount_ = 0;
  holdMove_ = {};
  flags = inputEnabled ? (flags | kInputEnabled) : (flags & ~kInputEnabled);
}

bool CharacterControl::start(bool inputEnabled) {
  ORIG_ADDR(0x0045a700);  // RegisterPersoBankList
  resetSlot(inputEnabled);
  const int table = ctl_.firstTable();
  if (table < 0) return false;  // "start bank not found"
  *repeat_ = 0;
  queue_.fill(0);
  queueCount_ = 1;
  queue_[0] = kNoInput;
  lastAction = kNoInput;
  savedStart_ = 1.0f;
  flags &= ~kHidden;
  *repeat_ = 0;
  const CtlRef entry = ctl_.startMove(table);
  if (!entry.valid()) return false;  // "start move not found"
  if (!advance(clip_, entry, 1.0f)) return false;
  nextTime_ = 1.0f;
  return true;
}

// Negative `table`: no such table (`FindAnimationById` returned 0, or `StartPersoPutAnimation` passed the `Perso` itself, whose
// move count at +4 is zero). The original resets the queue, then fails for lack of a start move.
// Deviation: on a null pointer the original reads address 4 and crashes; here it fails.
bool CharacterControl::startTable(int table) {
  ORIG_ADDR(0x0045a630);  // ConfigurePersoBankMove
  *repeat_ = 0;
  queue_.fill(0);
  queueCount_ = 1;
  queue_[0] = kNoInput;
  lastAction = kNoInput;
  savedStart_ = 1.0f;
  flags &= ~kHidden;
  *repeat_ = 0;
  const CtlRef entry = table < 0 ? CtlRef{} : ctl_.startMove(table);
  if (!entry.valid()) return false;
  return advance(clip_, entry, 1.0f);
}

// The queue, `ResetInputRepeat`, then `FlushInputBuffers`.
void CharacterControl::resetControlSlot() {
  ORIG_ADDR(0x0045a9a0);  // ResetPersoControlSlot
  queue_.fill(0);
  queue_[0] = kNoInput;
  lastAction = kNoInput;
  queueCount_ = 1;
  *repeat_ = 0;
  ++*flushes_;
}

// `ShowActivePerso` brings the player's control slot flags to 0x85 = 0x80 | 0x04 | 0x01.
void CharacterControl::setRenderEnabled(bool enabled) {
  ORIG_ADDR(0x0045a3e0);  // SetPersoControlRenderEnabled
  if (enabled) {
    flags |= kDisabled;
    return;
  }
  flags &= ~kDisabled;
  resetControlSlot();
}

void CharacterControl::setHiddenArgument(bool hidden) {
  ORIG_ADDR(0x0045a870);  // SetPersoControlHidden
  if (!hidden) flags |= kHidden;
  else flags &= ~kHidden;
  resetQueue();
}

// The current move's link must be a transition node (flag 0x8000); its blend duration (+0x4E) becomes `frames` for the rest of
// the run (the file is untouched).
bool CharacterControl::setInterpolationFrames(uint16_t frames) {
  ORIG_ADDR(0x0047df00);  // SetInterpolationFrames
  if (!clip_.valid()) return false;                  // "SetITPNbFrames: move is NULL"
  const CtlRef target = state(clip_).link;
  if (!target.valid()) return false;                 // "SetGoToITPNbFrames: GoTo is NULL"
  if (!(m(target).flags & cf::Pass)) return false;   // "SetITPNbFrames: move is not an ITP"
  state(target).blend = frames;
  return true;
}

bool CharacterControl::setMove(CtlRef move, float startTime, bool clearClip) {
  ORIG_ADDR(0x0045a510);  // SetPersoBank
  if (!move.valid()) return false;
  if (m(move).flags & cf::Instant) {
    clearClip = false;
    do {
      move = state(move).link;
      if (!move.valid()) return false;
    } while (m(move).flags & cf::Instant);
  }
  *repeat_ = 0;
  queue_.fill(0);
  queueCount_ = 1;
  queue_[0] = kNoInput;
  lastAction = kNoInput;
  savedStart_ = 1.0f;
  flags &= ~kHidden;
  *repeat_ = 0;
  flags |= kSkipPointer;
  if (clearClip) prevClip_ = clip_ = {};
  const CtlRef before = clip_;
  if (!advance(clip_, move, startTime)) return false;
  prevClip_ = before;
  return true;
}

void CharacterControl::queueActions(const std::vector<uint32_t>& actions, uint32_t mask) {
  ORIG_ADDR(0x0045a9f0);  // QueuePersoAnimationActions
  queueCount_ = static_cast<int>(std::min<size_t>(actions.size(), queue_.size()));
  for (int i = 0; i < queueCount_; ++i) queue_[static_cast<size_t>(i)] = actions[static_cast<size_t>(i)] | mask;
}

bool CharacterControl::updateAnimation(float time, bool inPlace) {
  Vec3 delta;
  float newTime = time_;
  if (const ControlHost::DuelAnim duel = host_.duelAnimation(); duel != ControlHost::DuelAnim::NotDuel) {
    // `UpdateObjectAnimation`, DuelAI state: frame-by-frame animation against the collision grid.
    using Mode = AnimationState::DuelMode;
    const Mode mode = duel == ControlHost::DuelAnim::NoCell ? Mode::Skip : duel == ControlHost::DuelAnim::Substeps ? Mode::Substeps : Mode::Single;
    if (mode == Mode::Substeps) host_.duelBegin();
    if (!anim_.updateObjectDuel(time, inPlace, host_.frameDelta(), mode, [&](const Vec3& v) {
          host_.moved(v);
          if (mode == Mode::Substeps) host_.duelStepDone();
        }, newTime)) return false;
    time_ = newTime;
    return true;
  }
  if (!host_.animatedState()) {  // `UpdateObjectAnimation`, `switch` default: time only (same as a duel without a cell)
    if (!anim_.updateObjectDuel(time, inPlace, host_.frameDelta(), AnimationState::DuelMode::Skip, {}, newTime)) return false;
    time_ = newTime;
    return true;
  }
  const bool combatComplete = host_.combatCompleteAnimation();
  const bool finished = !combatComplete && clipIsFinished(clip_);
  if (!finished && !combatComplete) host_.shootRequestPending();
  if (!anim_.updateObject(time, inPlace, host_.frameDelta(), finished, delta, newTime, [&] { host_.attackAnimationFinished(); })) return false;
  time_ = newTime;
  host_.moved(delta);
  return true;
}

void CharacterControl::applyRotationBlock(const CtlMove& move, bool perFrame) {
  if (flags & kFrozen) return;
  if (perFrame)
    host_.rotatePerFrame(move.rotation.xyz);
  else
    host_.addRotation(move.rotation.xyz);
}

// `cur` is the running move (null at start), `next` the target, which the loop follows through instant nodes (0x2) and chained
// transition nodes.
bool CharacterControl::advance(CtlRef cur, CtlRef next, float startTime) {
  ORIG_ADDR(0x004a7b80);  // SwitchControlMove
  if (!next.valid()) return false;
  for (;;) {
    repeatCount_ = (next == cur) ? repeatCount_ + 1 : 0;
    if (flags & kHiddenOrDisabled) repeatCount_ = 0;
    const bool inPlace = startTime != 1.0f;
    CtlRef iv = next;  // iVar14

    if (!cur.valid()) {
      // First move: skip transition nodes up to a real move (or an instant node).
      uint32_t f = m(iv).flags;
      while (f & cf::Pass) {
        iv = state(iv).link;
        if (!iv.valid()) return false;
        f = m(iv).flags;
      }
    } else if (!(flags & kChain)) {
      // Leaving the current move.
      const CtlMove& cm = m(cur);
      if ((cm.flags & cf::PopOnLeave) && queueCount_ != 0) popQueue();
      if (cm.flags & cf::ResetOnLeave) resetQueue();
      if ((cm.flags & cf::RotationOnce) && !(flags & kFrozen)) host_.addRotation(cm.rotation.xyz);
      if ((cm.flags & cf::TranslationOnce) && !(flags & kFrozen)) host_.translate(cm.translation.xyz);
    }

    // Entering the target move.
    const CtlMove& im = m(iv);
    if (im.flags & cf::Message) queueMessage(im);
    uint32_t f = im.flags;
    if (f & cf::ClearLast) lastAction = 0;
    if ((f & cf::PopOnEnter) && queueCount_ != 0) popQueue();
    if (f & cf::ResetOnEnter) resetQueue();
    if (f & cf::Latch) pushLatched(im.inputMask);
    if (f & cf::SetReturn) state(iv).link = cur;

    if (f & cf::Instant) {
      startTime = state(iv).startFrame;
      flags |= kChain;
    } else if (cur.valid() && (m(cur).flags & cf::Pass) && (f & cf::Pass)) {
      startTime = state(iv).startFrame;  // transition to transition: follow the link
    } else {
      flags &= ~kChain;
      const float len = length_;
      float frozenTime = time_;
      if (len < time_ || (finishOnExactEnd && len == time_)) {
        if (cur.valid()) {
          if (!(flags & kFrozen)) {
            const bool finished = clipIsFinished(clip_);
            Vec3 d;
            if (!finished) host_.finishShootRequest();
            if (!anim_.finishObject(finished, d, [&] { host_.finishAttackAnimation(); })) return false;
            if (!finished) host_.finishMoved(d);
          }
        }
        float wrap = 0;
        if (len > 1.0f)
          for (wrap = time_ - 1.0f; len - 1.0f <= wrap; wrap -= (len - 1.0f)) {
          }
        startTime += wrap;
        frozenTime = len;
      }

      CtlRef ivFinal = iv;
      bool toUpdate = false;  // true: jump straight to the update (LAB_004a80c0)
      if (!cur.valid() || !(m(cur).flags & cf::Pass)) {
        if (f & cf::Pass) {
          // Target is a transition node: blend the current animation into the first real move after it.
          CtlRef target = iv;
          uint32_t tf = f;
          while (tf & 0x8002) {
            target = state(target).link;
            if (!target.valid()) return false;
            tf = m(target).flags;
          }
          if (f & cf::KeepPhase) {
            const CtlRef first = state(iv).link;
            const uint32_t length = anim_.animationLength(ctl_.banks[static_cast<size_t>(m(first).bank)]);
            float start = static_cast<float>(im.phase) + (time_ / len) * static_cast<float>(length);
            if (static_cast<float>(length) < start) start = (start - static_cast<float>(length)) + 1.0f;
            state(iv).startFrame = start;
          }
          clip_ = iv;
          if (!(flags & kFrozen)) {
            const formats::AnimBank* from = cur.valid() && m(cur).bank >= 0 ? &ctl_.banks[static_cast<size_t>(m(cur).bank)] : nullptr;
            const formats::AnimBank* to = &ctl_.banks[static_cast<size_t>(m(target).bank)];
            if (!anim_.configure(from, frozenTime, to, state(iv).startFrame, state(iv).blend)) return false;
          }
          length_ = state(iv).blend;
          flags &= ~kLinked;
          toUpdate = true;
        } else {
          // A real move.
          clip_ = iv;
          if (!(flags & kFrozen)) {
            host_.animationSet();
            anim_.setAnimation(ctl_.banks[static_cast<size_t>(im.bank)], im.mode >> 12);
          }
          length_ = static_cast<float>(anim_.animationLength(ctl_.banks[static_cast<size_t>(im.bank)]));
        }
      } else {
        // The current move is a transition node whose blend ends.
        if ((flags & 0x12) == 0 && !(m(cur).flags & cf::HardCut)) {
          CtlRef target = iv;
          uint32_t tf = f;
          while (tf & 0x8002) {
            target = state(target).link;
            if (!target.valid()) return false;
            tf = m(target).flags;
          }
          uint32_t span;
          const uint16_t curBlend = state(cur).blend;
          if (!(f & cf::BlendFromTail)) {
            span = time_ <= static_cast<float>(curBlend) ? curBlend - static_cast<uint32_t>(static_cast<long>(time_)) + 1u : 1u;
          } else {
            span = curBlend;
          }
          if (!(flags & kFrozen)) {
            // Resume: the source is the running blend's pose (`lastPose` table).
            if (!anim_.configure(nullptr, frozenTime, &ctl_.banks[static_cast<size_t>(m(target).bank)], startTime, span)) return false;
          }
          length_ = static_cast<float>(span);
          savedStart_ = startTime;
          startTime = 1.0f;
          flags |= kBlendPhase;
          savedTarget_ = iv;
          ivFinal = cur;
          toUpdate = true;
        } else {
          clip_ = iv;
          if (!(flags & kFrozen)) {
            host_.animationSet();
            anim_.setAnimation(ctl_.banks[static_cast<size_t>(im.bank)], im.mode >> 12);
          }
          length_ = static_cast<float>(anim_.animationLength(ctl_.banks[static_cast<size_t>(im.bank)]));
          if (flags & kBlendPhase) {
            flags &= ~0x12u;
            toUpdate = true;
          }
        }
      }
      if (!toUpdate) flags &= ~kLinked;

      // LAB_004a80c0: first update of the new move.
      if (length_ < startTime) startTime = length_;
      prevTime_ = time_;
      if (!(flags & kFrozen)) {
        time_ = nextTime_;
        if (!updateAnimation(startTime, inPlace)) return false;
      }
      if ((m(ivFinal).flags & cf::PopAfterEnter) && queueCount_ != 0) popQueue();
      return true;
    }

    next = state(iv).link;
    if (!next.valid()) return false;
  }
}

// Mouse look (flag 0x100, set only by shooting: `EnablePersoControlMouseLook`, called by `InitializePlayerController` and
// `ClearCombatTarget`) is covered. Not covered: the bank epoch test (+0xB0) and the mouse debug path (`g_bAnimationDebugFlag`:
// `GetCursorPos` / `SetCursorPos`).
bool CharacterControl::update() {
  ORIG_ADDR(0x004a8160);  // UpdateCharacterControl
  if (!clip_.valid()) return false;
  const CtlRef clip = clip_;
  if (!(flags & kSkipPointer))
    prevClip_ = clip;
  else
    flags &= ~kSkipPointer;
  const uint32_t clipFlags = m(clip).flags;  // local_2c

  if (flags & kHiddenOrDisabled) resetQueue();
  uint32_t lastMask = 0;  // local_24
  uint32_t mask = 0;      // local_30
  actionTriggered_ = false;

  while (flags & kInputEnabled) {
    if (flags & kMouseLook) host_.mouseLook();  // `GetMouseDeltas` + `RotateCameraFromMouseDelta`
    uint32_t device;
    if (!pollInputRepeat(device)) break;
    mask = convertInput(device);

    bool process = true;
    if (!holdMove_.valid()) {
      const CtlRef c = findChild(clip, mask, kAny, kAny, true);
      if (c.valid() && m(c).hold != 0) {
        holdMove_ = c;  // this move's input window opens
        holdCount_ = 1;
        actionTriggered_ = true;
        process = false;
      }
    } else {
      if (!actionTriggered_) ++holdCount_;
      if (m(holdMove_).hold < holdCount_) {
        holdMove_ = {};
        holdCount_ = 0;
        flags &= ~kLatched;
      } else {
        if (flags & kLatched) {
          mask = 0;
          break;
        }
        const int n = queueCount_;
        if (n == 0 || queue_[static_cast<size_t>(n) - 1] == kNoInput || mask == queue_[static_cast<size_t>(n) - 1]) break;
        queue_[static_cast<size_t>(n) - 1] = mask;
        flags |= kLatched;
      }
    }
    if (!process) continue;

    if (!(flags & kHiddenOrDisabled) && mask != lastMask) {
      lastMask = mask;
      uint32_t work = mask;
      for (size_t k = 0; k < latched_.size() && work != 0; ++k) {
        if (latched_[k] == 0) continue;
        if (!compatible(latched_[k], work)) {
          latched_[k] = 0;
          work = mask;
        } else {
          mask &= ~latched_[k];
          work = mask;
        }
      }

      // Instant nodes (flag 0x2) with an immediate effect (per-frame rotation / translation / message) fire without leaving the clip.
      bool again;
      do {
        again = false;
        const CtlRef c = findChild(clip, work, cf::Instant, 0x310, true);
        if (c.valid()) {
          const CtlMove& cm = m(c);
          uint32_t f = cm.flags;
          if (f & cf::RotationOnce) {
            applyRotationBlock(cm, true);
            mask &= ~cm.inputMask;
            again = true;
          }
          if (f & cf::TranslationOnce) {
            if (!(flags & kFrozen)) host_.translate(cm.translation.xyz);
            mask &= ~cm.inputMask;
            again = true;
          }
          if ((f & cf::Message) && (f & cf::MessageEveryFrame)) {
            queueMessage(cm);
            mask &= ~cm.inputMask;
            again = true;
          }
          f = cm.flags;
          if (f & cf::ClearLast) lastAction = 0;
          if ((f & cf::PopOnEnter) && queueCount_ != 0) popQueue();
          if (f & cf::ResetOnEnter) resetQueue();
          if (f & cf::Latch) pushLatched(cm.inputMask);
        }
        work = mask;
      } while (again);

      const CtlRef matched = findChild(clip, mask, kAny, kAny, true);
      if (matched.valid() || !(clipFlags & cf::DropUnmatched)) {
        if (mask == 0) mask = kNoInput;
        if (mask != lastAction) {
          lastAction = mask;
          int n = queueCount_;
          if (n < 16) {
            if (!(m(clip_).flags & cf::QueueDepth1) || n < 2) {
              if (n == 1 && (queue_[0] & kNoInput)) {
                queue_[0] = 0;
                n = 0;
              }
              if (n == 0 || queue_[static_cast<size_t>(n) - 1] != mask) {
                queue_[static_cast<size_t>(n)] = mask;
                ++n;
              }
              queueCount_ = n;
            } else {
              queueCount_ = 1;
            }
          }
        }
      }
    }
  }

  // Per-frame effects of the current clip (not during a transition node blend).
  if (!(flags & kBlendPhase)) {
    const CtlMove& cm = m(clip);
    if ((clipFlags & cf::Message) && (clipFlags & cf::MessageEveryFrame)) queueMessage(cm);
    // Per-frame translation / rotation: the part of [t0, t1] between the previous and current time, in frames.
    auto portion = [&](float t0, float t1, float& amount) {
      float cur = time_, prev = prevTime_;
      bool a = false, b = false;
      if (cur <= prev) {
        if (t0 <= cur && cur < t1) {
          prev = 1.0f;
          a = true;
        }
        if (t1 <= cur) {
          cur = t1;
          prev = t0;
          a = true;
        }
      } else {
        if (t0 <= prev && cur < t1) a = true;
        if (prev < t1 && t1 < cur) b = true;
      }
      if (a) amount = cur - prev;
      if (b) amount = t1 - prev;
      return a || b;
    };
    if ((clipFlags & cf::TranslationPerFrame) && cm.hasTranslation) {
      float amount = 0;
      if (portion(cm.translation.t0, cm.translation.t1, amount) && !(flags & kFrozen))
        host_.translate({amount * cm.translation.xyz[0], amount * cm.translation.xyz[1], amount * cm.translation.xyz[2]});
    }
    if ((clipFlags & cf::RotationPerFrame) && cm.hasRotation) {
      float amount = 0;
      if (portion(cm.rotation.t0, cm.rotation.t1, amount) && !(flags & kFrozen))
        host_.addRotation({amount * cm.rotation.xyz[0], amount * cm.rotation.xyz[1], amount * cm.rotation.xyz[2]});
    }
  }

  const bool finished = length_ <= time_;
  if (!(clipFlags & (cf::Polled | cf::Pass))) {
    if (clipFlags & cf::QueueDriven) {
      CtlRef child;
      if (queueCount_ != 0) child = findChild(clip_, queue_[0], kAny, kAny, true);
      if (child.valid()) return advance(clip_, child, 1.0f);
      if ((clipFlags & cf::SelfConsume) && queueCount_ != 0 && queue_[0] == m(clip).inputMask) {
        queueCount_ = 0;
        queue_[0] = 0;
        lastAction = 0;
      }
    }
    if (finished) return advance(clip_, clip_, 1.0f);
  } else {
    bool nextByLink = false;  // true: go straight to LAB_004a8947
    if (queueCount_ != 0) {
      const uint32_t requireA = (flags & kBlendPhase) ? 4u : (finished ? kAny : 0x80000000u);
      CtlRef child;
      if (!(clipFlags & cf::PurgeQueue)) {
        child = findChild(clip, queue_[0], requireA, kAny, true);
        if (!child.valid()) nextByLink = true;
      } else {
        for (;;) {
          if (queueCount_ == 0) {
            nextByLink = true;
            break;
          }
          child = findChild(clip, queue_[0], requireA, kAny, false);
          if (!child.valid()) {
            popQueue();
            continue;
          }
          const CtlMove& cm = m(child);
          if ((cm.windowStart != 0 || cm.windowEnd != 0) &&
              (time_ < cm.windowStart || cm.windowEnd < prevTime_ || (prevTime_ < cm.windowStart && time_ < cm.windowEnd))) {
            nextByLink = true;
            child = {};
          }
          break;
        }
      }
      if (!nextByLink && child != state(clip).link) return advance(clip, child, 1.0f);
    }
    if (finished) {
      if (!(flags & kBlendPhase)) {
        flags |= kLinked;
        return advance(clip, state(clip).link, state(clip).startFrame);
      }
      const float t = savedStart_;
      savedStart_ = 1.0f;
      return advance(clip, savedTarget_, t);
    }
  }

  // LAB_004a8a1f: the clip goes on.
  prevTime_ = time_;
  const float t = time_;
  if (!(flags & kFrozen)) {
    time_ = nextTime_;
    return updateAnimation(t, false);
  }
  return true;
}

}  // namespace omikron::game
