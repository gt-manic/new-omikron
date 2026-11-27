#include "game/animation_state.h"

#include <cstdlib>

#include <algorithm>
#include <cmath>

#include "core/orig_addr.h"

namespace omikron::game {

using formats::AnimBank;
using formats::AnimTrack;
using formats::Quat;
using formats::Vec3;

namespace {

constexpr Quat kNeutral = {1, 0, 0, 0};

// Rotation track key. Deviation: the original reads unbounded (past the track's buffer); we take the last key, or the neutral
// quaternion for a track without keys.
Quat keyAt(const AnimTrack& track, size_t index) {
  if (track.rotationKeys.empty()) return kNeutral;
  return track.rotationKeys[std::min(index, track.rotationKeys.size() - 1)];
}

// `_ftol`: truncation toward zero.
long ftol(float x) { return static_cast<long>(x); }

}  // namespace

AnimationState::AnimationState(const formats::ThreeDoModel& model) : model_(&model), pose_(model) {}

void AnimationState::setOrientation(const Mat3& m) {
  orientation_ = m;
  pose_.setOrientation(m);
}

// Speed divisor <= 1 path (track setup). The world position is not set here.
void AnimationState::setAnimation(const AnimBank& bank, uint32_t speedDivisor) {
  ORIG_ADDR(0x0045c3b0);  // SetObjectAnimation
  blend_.from = blend_.to = nullptr;
  blend_.span = 0;
  blend_.flags &= ~4u;
  speedDivisor_ = speedDivisor > 1 ? speedDivisor : 0;
  aimBlocks_ = speedDivisor > 1;  // `+0x4E4 &= ~4`, then `| 4` with a divisor > 1; the +0x4F8 buffer is untouched
  prevTime_ = 0;
  pose_.bindTracks(bank);
  bank_ = &bank;
  duration_ = speedDivisor > 1 ? static_cast<float>(static_cast<int>(bank.frameCount) + (1 - static_cast<int>(speedDivisor))) / static_cast<float>(speedDivisor)
                               : static_cast<float>(bank.frameCount);
}

uint32_t AnimationState::animationLength(const AnimBank& bank) const {
  ORIG_ADDR(0x0045d220);  // GetAnimationLength
  if (speedDivisor_ > 1) return static_cast<uint32_t>((static_cast<int>(bank.frameCount) + (1 - static_cast<int>(speedDivisor_))) / static_cast<int>(speedDivisor_));
  return bank.frameCount;
}

// Move mode, no aiming. The current bank is cleared BEFORE `BindObjectAnimationTracks`, so this mode never blends (default blends
// only trigger in aim mode; `ConfigurePersoAnimation` is another path).
Vec3 AnimationState::play(const AnimBank& bank) {
  ORIG_ADDR(0x00421a20);  // SetPersoMoveAnimation
  blend_.from = blend_.to = nullptr;
  pose_.bindTracks(bank);
  bank_ = &bank;
  prevTime_ = 0;
  time_ = 1.0f;
  Vec3 d = {0, 0, 0};
  commit(0.0f, 1.0f, d);
  return d;
}

// The resume (null source bank, from the second call site of `SwitchControlMove`): target, its frame and the duration are already
// the new ones when the running blend's pose is computed one last time, with bits 0 and 3 set (`+0x4E4 |= 9`) and elapsed = prev
// time. Bit 0 stops `lastPose` writes (it keeps the last pose written by a bank -> bank blend, the new blend's source); bit 3
// recomputes the vertical slope from the height reached (`InterpolateTrackDataDisplacement` gets a real, discarded output vector).
// Bit 0 stays set: a resume blend never writes `lastPose`. A resume during a resume (source already null) makes the original
// dereference a null bank (the slope is then not recomputed).
bool AnimationState::configure(const AnimBank* from, float frozenFrame, const AnimBank* to, float destFrame, uint32_t span) {
  ORIG_ADDR(0x0045c510);  // ConfigurePersoAnimation
  if (span == 0) {
    if (!to) return false;
    setAnimation(*to);
    return true;
  }
  if (!from && !to) return false;
  if (!to) return false;
  blend_.to = to;
  blend_.destFrame = destFrame;
  blend_.span = static_cast<float>(span);
  if (!from) {
    // Resume: capture the running blend's pose with its current fields (no `lastPose` write, bit 3 = capture).
    blend_.elapsed = prevTime_;
    blend_.flags |= kBlendNoWrite | kBlendCapture;
    Vec3 discarded{};  // `local_c`: the displacement is dropped, only the recomputed slope matters
    if (!applyBlendedFrame(prevTime_, time_, &discarded)) return false;
    blend_.flags &= ~kBlendCapture;
  } else {
    blend_.elapsed = 0;
    blend_.flags = (blend_.flags & ~kBlendNoWrite) | kBlendFromBank;
  }
  blend_.from = from;
  blend_.frozenFrame = frozenFrame;
  prevTime_ = 0;
  pose_.bindTracks(*to);
  bank_ = to;
  return true;
}

// Mode 0 (`param_3 == 0`). `dt` is the original's global `g_flFrameDeltaTime`.
bool AnimationState::bindAnimation(const AnimBank& bank, float dt) {
  ORIG_ADDR(0x00434a90);  // BindObjectAnimationTracks
  const bool wasBlending = blend_.from != nullptr && blend_.to != nullptr;
  pose_.bindTracks(bank);
  if (!bank_) {
    blend_.from = blend_.to = nullptr;
    bank_ = &bank;
    return false;
  }
  if (!isPlayer) {
    if (&bank == bank_) return false;
    if (!wasBlending && bank_->tracks.size() == bank.tracks.size()) {
      float frozen = time_ - dt;
      if (frozen < 1.0f) frozen = 1.0f;
      if (static_cast<float>(bank_->frameCount) < frozen) frozen = static_cast<float>(bank_->frameCount);
      blend_.from = bank_;
      blend_.to = &bank;
      bank_ = &bank;
      blend_.flags = kBlendFromBank;
      blend_.destFrame = 1.0f;
      blend_.frozenFrame = frozen;
      blend_.span = 5.0f;
      blend_.elapsed = 0;
      blend_.ratio = 0;
      return true;
    }
    blend_.flags = 0;
  }
  blend_.from = blend_.to = nullptr;
  bank_ = &bank;
  return false;
}

// With a track table. Same blend as `bindAnimation` for `select` = 0.
bool AnimationState::bindMasked(const AnimBank& bank, int select, float dt) {
  ORIG_ADDR(0x00434a90);  // BindObjectAnimationTracks
  if (select != 0) {
    pose_.bindMasked(bank, mask_, select);
    if (!bank_) blend_.from = blend_.to = nullptr;
    return false;
  }
  const bool wasBlending = blend_.from != nullptr && blend_.to != nullptr;
  pose_.bindMasked(bank, mask_, 0);
  if (!bank_) {
    blend_.from = blend_.to = nullptr;
    bank_ = &bank;
    return false;
  }
  if (!isPlayer) {
    if (&bank == bank_) return false;
    if (!wasBlending && bank_->tracks.size() == bank.tracks.size()) {
      float frozen = time_ - dt;
      if (frozen < 1.0f) frozen = 1.0f;
      if (static_cast<float>(bank_->frameCount) < frozen) frozen = static_cast<float>(bank_->frameCount);
      blend_.from = bank_;
      blend_.to = &bank;
      bank_ = &bank;
      blend_.flags = kBlendFromBank;
      blend_.destFrame = 1.0f;
      blend_.frozenFrame = frozen;
      blend_.span = 5.0f;
      blend_.elapsed = 0;
      blend_.ratio = 0;
      return true;
    }
    blend_.flags = 0;
  }
  blend_.from = blend_.to = nullptr;
  bank_ = &bank;
  return false;
}

// With aiming. Same blend end as `commit`.
bool AnimationState::commitAimed(float prev, float cur, const AimInput& aim, Vec3& out) {
  ORIG_ADDR(0x00434c30);  // CommitAnimationFrame
  bool inBlend = blend_.from != nullptr && blend_.to != nullptr;
  if (isPlayer) inBlend = false;
  if (inBlend) {
    if (blend_.span <= cur) {
      prev = 0;
      cur = 1.0f;
      blend_.from = blend_.to = nullptr;
      inBlend = false;
    } else {
      blend_.elapsed = cur;
      blend_.ratio = cur / blend_.span;
    }
  }
  time_ = cur;
  prevTime_ = prev;
  applyAimedFrame(prev, cur, aim, &out);
  return inBlend;
}

// Body nodes (table 0) take key `max(cur, 1)` of their track (or, during a blend, the `ApplyTrackRotationSlerp` mix); aimed nodes
// mix four keys of their aim track picked by the sines of A and B, weights |B x 488.924| (256 / (pi / 6)) and |A x 366.693| (minus
// 256 above that), then optionally key 1 of the rest bank at weight x 256. x87 rounding is the least certain part.
bool AnimationState::applyAimedFrame(float prev, float cur, const AimInput& aim, Vec3* out) {
  ORIG_ADDR(0x00471950);  // ApplyObjectAnimationFrame
  const int top = model_->topNode;
  if (top < 0 || !pose_.boundTrack(static_cast<size_t>(top))) return false;  // "no animation applyed on object"
  if (cur < prev) return false;
  const auto& nodes = model_->nodes;
  const bool blending = blend_.from != nullptr && blend_.to != nullptr;
  const long frozen = ftol(blend_.frozenFrame), dest = ftol(blend_.destFrame);
  const auto alpha = static_cast<uint32_t>(std::max(0L, ftol(blend_.ratio * 255.0f)));
  const double sinA = std::sin(static_cast<double>(aim.angleA));
  const double sinB = std::sin(static_cast<double>(aim.angleB));
  int first, second;  // ESI / EDI
  if (sinA <= 0.0) {
    if (-0.707f <= sinA) {
      first = 2;
      second = 3;
    } else {
      first = 3;
      second = 4;
    }
  } else if (sinA <= 0.707f) {
    first = 2;
    second = 1;
  } else {
    first = 1;
    second = 0;
  }
  for (size_t i = 0; i < nodes.size(); ++i) {
    const uint32_t id = nodes[i].trackId;
    const AnimTrack* track = pose_.boundTrack(i);
    const bool aimed = id < mask_.size() && mask_[id] != 0;
    if (!aimed) {
      if (id == formats::kAnimNoTrackId) continue;
      if (!blending) {
        if (!track) {
          pose_.setLocalMatrix(i, kIdentity3);
          continue;
        }
        const float t = cur < 1.0f ? 1.0f : cur;
        const long key = ftol(t);
        if (key >= 0 && static_cast<size_t>(key) < track->rotationKeys.size()) pose_.setLocalMatrix(i, quaternionToMatrix(track->rotationKeys[static_cast<size_t>(key)]));
      } else {
        const AnimTrack* src = blend_.from->findTrack(id);
        if (!src || !track) {
          if (!src) pose_.unbindTrack(i);
          pose_.setLocalMatrix(i, kIdentity3);
          continue;
        }
        const Quat qDest = keyAt(*track, static_cast<size_t>(std::max(0L, dest)));
        const Quat qSrc = keyAt(*src, static_cast<size_t>(std::max(0L, frozen)));
        const Quat q = slerpQuaternion(qSrc, qDest, alpha);
        if (!(blend_.flags & kBlendNoWrite) && id < blend_.lastPose.size()) blend_.lastPose[id] = q;
        pose_.setLocalMatrix(i, quaternionToMatrix(q));
      }
      continue;
    }
    if (!track) {
      pose_.setLocalMatrix(i, kIdentity3);
      continue;
    }
    const auto key = [&](size_t k) { return keyAt(*track, k); };
    Quat a = key(1), b = key(1), c = key(1), d = key(1);
    if (sinB > 0.0) {
      if (first == 1) {
        a = key(0xB); c = key(4); d = key(3); b = key(0xD);
      } else if (first == 2) {
        a = key(1);
        if (second == 1) { c = key(0xB); d = key(2); b = key(3); }
        else { c = key(0xC); d = key(2); b = key(0xA); }
      } else {
        a = key(0xC); c = key(9); d = key(0xA); b = key(0xE);
      }
    } else {
      if (first == 1) {
        a = key(0xB); c = key(4); d = key(6); b = key(5);
      } else if (first == 2) {
        a = key(1);
        if (second == 1) { c = key(0xB); d = key(7); b = key(6); }
        else { c = key(0xC); d = key(7); b = key(8); }
      } else {
        a = key(0xC); c = key(9); d = key(8); b = key(0xF);
      }
    }
    const auto w1 = static_cast<uint32_t>(std::abs(ftol(static_cast<float>(static_cast<double>(aim.angleB) * 488.92401123046875))));
    const Quat out1 = slerpQuaternion(a, d, w1);
    const Quat out2 = slerpQuaternion(c, b, w1);
    uint32_t w2 = static_cast<uint32_t>(std::abs(ftol(static_cast<float>(static_cast<double>(aim.angleA) * 366.6929931640625))));
    if (w2 > 0x100) w2 -= 0x100;
    Quat result;
    if (aim.rest == nullptr) {
      result = slerpQuaternion(out1, out2, w2);
    } else {
      const Quat mid = slerpQuaternion(out1, out2, w2);
      const AnimTrack* restTrack = aim.rest->findTrack(id);
      const Quat rest = restTrack != nullptr ? keyAt(*restTrack, 1) : kNeutral;
      const auto w3 = static_cast<uint32_t>(ftol(static_cast<float>(static_cast<double>(aim.weight) * 256.0)));
      result = slerpQuaternion(mid, rest, w3);
    }
    pose_.setLocalMatrix(i, quaternionToMatrix(result));
  }
  if (out != nullptr && nodes[static_cast<size_t>(top)].parent < 0) {
    const AnimTrack* root = pose_.boundTrack(static_cast<size_t>(top));
    if (blending) {
      Vec3 d;
      if (displacementDuringBlend(root, cur - prev, d)) *out = d;
    } else if (root) {
      *out = interpolateTrackPosition(*root, &orientation_, prev, cur);
    }
  }
  return true;
}

bool AnimationState::commit(float prev, float cur, Vec3& out) {
  ORIG_ADDR(0x00434c30);  // CommitAnimationFrame (no aiming)
  bool inBlend = blend_.from != nullptr && blend_.to != nullptr;
  if (isPlayer) inBlend = false;
  if (inBlend) {
    if (blend_.span <= cur) {
      prev = 0;
      cur = 1.0f;
      blend_.from = blend_.to = nullptr;
      inBlend = false;
    } else {
      blend_.elapsed = cur;
      blend_.ratio = cur / blend_.span;
    }
  }
  time_ = cur;
  prevTime_ = prev;
  if (inBlend) {
    applyBlendedFrame(prev, cur, &out);
    return true;
  }
  delta(out);  // `ComputeAnimationFrameDisplacement(prev, cur)`: time and prev were just set
  return false;
}

void AnimationState::trackDisplacement(Vec3& out) {
  ORIG_ADDR(0x00434d30);  // InterpolateAnimationTrack
  const int top = model_->topNode;
  if (top < 0) return;
  const AnimTrack* root = pose_.boundTrack(static_cast<size_t>(top));
  if (blend_.from != nullptr) {
    blend_.ratio = blend_.elapsed / blend_.span;
    displacementDuringBlend(root, time_ - prevTime_, out);
    return;
  }
  if (!root) return;
  out = interpolateTrackPosition(*root, &orientation_, prevTime_, time_);
}

// Also covers `ComputeAnimationFrameDisplacement` (0x4715b0). The block-aim path (bit 4 of +0x4E4) mixes the four displacements
// (`InterpolateTrackQuadBlend`).
bool AnimationState::delta(Vec3& out) {
  ORIG_ADDR(0x0045ce90);  // GetAnimationDelta
  out = {0, 0, 0};
  if (!bank_) return false;
  if (blend_.from != nullptr || blend_.to != nullptr) {
    blend_.ratio = time_ / blend_.span;
    return applyBlendedFrame(prevTime_, time_, &out);
  }
  const int top = model_->topNode;
  if (top < 0) return false;
  const AnimTrack* root = pose_.boundTrack(static_cast<size_t>(top));
  if (!root) return false;                                              // "no animation applyed on object"
  if (static_cast<float>(bank_->frameCount) < time_) return false;      // "value for current frame is too big"
  if (time_ < prevTime_) return false;                                  // "old frame should be inferior to current"
  if (aimBlocks_) {  // `InterpolateHierarchyAnimationFrames` (four-block pose) then `InterpolateTrackQuadBlend` for the parentless node
    quadBlendFrame(*root, prevTime_, time_, out);
    return true;
  }
  pose_.applyBoundFrame(time_);
  out = interpolateTrackPosition(*root, &orientation_, prevTime_, time_);
  return true;
}

// Four-block pose of the +0x4F8 buffer at `cur` (`InterpolateHierarchyAnimationFrames`) and the (prev, cur) root displacement,
// linear mix of the four displacements at the block offsets (`InterpolateTrackQuadBlend`, 0x472820).
void AnimationState::quadBlendFrame(const AnimTrack& root, float prev, float cur, Vec3& out) {
  pose_.applyQuadBlendFrame(cur, aim_.alpha0, aim_.alpha1, aim_.offset);
  const auto at = [&](uint16_t offset) { return interpolateTrackPosition(root, &orientation_, prev + static_cast<float>(offset), cur + static_cast<float>(offset)); };
  const Vec3 a = at(aim_.offset[0]), b = at(aim_.offset[1]), c = at(aim_.offset[2]), d = at(aim_.offset[3]);
  const float w0 = static_cast<float>(std::abs(aim_.alpha0)), w1 = static_cast<float>(std::abs(aim_.alpha1));
  const float inv = 0.00390625f;
  for (int k = 0; k < 3; ++k) {
    const float vertical = static_cast<float>((static_cast<double>(d[k]) * (256.0f - w0) + static_cast<double>(c[k]) * w0) * inv * w1);
    const float rest = static_cast<float>((static_cast<double>(a[k]) * (256.0f - w0) + static_cast<double>(b[k]) * w0) * inv * (256.0f - w1));
    out[k] = static_cast<float>((static_cast<double>(vertical) + rest) * inv);
  }
}

// Called directly: three bound checks, then the pose and `InterpolateTrackQuadBlend` for the parentless node.
bool AnimationState::interpolateBlocks(const AnimBank& bank, float prev, float cur, Vec3& out) {
  ORIG_ADDR(0x004725b0);  // InterpolateHierarchyAnimationFrames
  out = {0, 0, 0};
  const int top = model_->topNode;
  if (top < 0) return false;
  const AnimTrack* root = pose_.boundTrack(static_cast<size_t>(top));
  if (!root) return false;                                         // "no animation applyed on object"
  if (static_cast<float>(bank.frameCount) < cur) return false;     // "value for current frame is too big"
  if (cur < prev) return false;                                    // "old frame should be inferior to current frame"
  quadBlendFrame(*root, prev, cur, out);
  return true;
}

// `InterpolateHierarchyAnimationFrames(root, bank, 0, 1.0, ..., Perso+0x4F8)`, ending `SetPersoApproachBlend` and following
// `SetPersoReachBlend` in `MoveCharacterTowardTarget`: frame 1 of the mixed pose is posed at once (root displacement dropped).
// Nothing without a bound root track (the "no animation applyed" message).
void AnimationState::applyAimPoseNow() {
  if (!bank_ || model_->topNode < 0 || !pose_.boundTrack(static_cast<size_t>(model_->topNode))) return;
  if (static_cast<float>(bank_->frameCount) < 1.0f) return;
  pose_.applyQuadBlendFrame(1.0f, aim_.alpha0, aim_.alpha1, aim_.offset);
}

// `SetPersoApproachBlend` (0x466210), the start: the four shorts +8 / +0xA / +0xC / +0xE of the buffer set to 1.
void AnimationState::primeApproachBlend() {
  for (uint16_t& o : aim_.offset) o = 1;
}

// Buffer part. Vertical weight = angle folded into [-90, 90] (`yaw`, `180 - yaw` above 90, `yaw + 180` below -90) times 256 / 90;
// horizontal weight zero; the four offsets are multiples of a block length of the CURRENT bank (`(frames - divisor + 1) / divisor
// + 1`, the preceding move's). A zero divisor makes the original divide by zero: nothing is written.
void AnimationState::setApproachBlend(float yaw) {
  ORIG_ADDR(0x00466210);  // SetPersoApproachBlend
  if (!bank_ || speedDivisor_ == 0) return;
  uint32_t code, row;
  double v;
  if (yaw < 0.0f) {
    row = 0;
    if (yaw < -90.0f) {
      code = 4;
      v = static_cast<double>(yaw) - -180.0f;
    } else {
      code = 2;
      v = yaw;
    }
  } else {
    row = 1;
    if (yaw > 90.0f) {
      code = 5;
      v = 180.0f - static_cast<double>(yaw);
    } else {
      code = 3;
      v = yaw;
    }
  }
  const float scaled = static_cast<float>(static_cast<float>(v * 256.0f) * 0.011111111380159855f);
  int32_t alpha0 = static_cast<int32_t>(std::fabs(scaled));
  const uint32_t blocks = (bank_->frameCount - speedDivisor_ + 1) / speedDivisor_ + 1;
  aim_.alpha0 = std::clamp(alpha0, 0, 0x100);
  aim_.alpha1 = 0;
  aim_.offset[0] = aim_.offset[3] = static_cast<uint16_t>(code * blocks);
  aim_.offset[1] = aim_.offset[2] = static_cast<uint16_t>(row * blocks);
  applyAimPoseNow();
}

// Yaw clamped to [-50, 50], weight |yaw| x 256 x 0.02; it picks the column (0 left, 2 right).
// Divisor 9 (3 x 3 blocks): pitch clamped to [-53, 51], row 6 (negative) or 0, weight its ratio to 53 or 51; blocks center 4,
// vertical neighbour row + 1, horizontal column + 3, corner column + row.
// Divisor 6 (2 x 3 blocks): pitch unclamped, weight pitch x 0.0338667 x 256 (then clamped to [0, 256]); blocks 1, 4, column,
// column + 3.
// Other divisors write the float angle's bits into the offsets (unchecked by the original): not ported, the buffer stays as is.
void AnimationState::setReachBlend(float yaw, float pitch) {
  ORIG_ADDR(0x00466390);  // SetPersoReachBlend
  if (!bank_ || (speedDivisor_ != 9 && speedDivisor_ != 6)) {
    applyAimPoseNow();  // the following `MoveCharacterTowardTarget` call, with the buffer as it was
    return;
  }
  float y = yaw;
  uint32_t yawRow;
  if (yaw < 0.0f) {
    if (yaw < -50.0f) y = -50.0f;
    yawRow = 0;
  } else {
    if (yaw > 50.0f) y = 50.0f;
    yawRow = 2;
  }
  const uint32_t blocks = (bank_->frameCount - speedDivisor_ + 1) / speedDivisor_ + 1;
  int32_t alpha0;
  if (speedDivisor_ == 9) {
    uint32_t pitchRow;
    float p = pitch;
    if (pitch < 0.0f) {
      if (pitch < -53.0f) p = -53.0f;
      pitchRow = 6;
    } else {
      if (pitch > 51.0f) p = 51.0f;
      pitchRow = 0;
    }
    aim_.offset[0] = static_cast<uint16_t>(4 * blocks);
    aim_.offset[3] = static_cast<uint16_t>((yawRow + 3) * blocks);
    aim_.offset[1] = static_cast<uint16_t>((pitchRow + 1) * blocks);
    aim_.offset[2] = static_cast<uint16_t>((yawRow + pitchRow) * blocks);
    const double scaledPitch = static_cast<double>(p) * 256.0;
    alpha0 = static_cast<int32_t>(p <= 0.0f ? scaledPitch * -0.01886792480945587 : scaledPitch * 0.019607843831181526);
  } else {
    aim_.offset[0] = static_cast<uint16_t>(1 * blocks);
    aim_.offset[3] = static_cast<uint16_t>(yawRow * blocks);
    aim_.offset[1] = static_cast<uint16_t>(4 * blocks);
    aim_.offset[2] = static_cast<uint16_t>((yawRow + 3) * blocks);
    alpha0 = static_cast<int32_t>(static_cast<double>(pitch) * 0.03386666625738144 * 256.0);  // x87: `FMUL [0x004BC84C]`, `FMUL 256`
  }
  aim_.alpha0 = alpha0;
  aim_.alpha1 = static_cast<int32_t>(std::fabs(static_cast<double>(y) * 256.0 * 0.019999999552965164));
  aim_.alpha1 = std::clamp(aim_.alpha1, 0, 0x100);
  aim_.alpha0 = std::clamp(aim_.alpha0, 0, 0x100);
  applyAimPoseNow();  // `MoveCharacterTowardTarget` @ 0x004660f3
}

// Called by `Script_SelectBodyAnimation`.
bool AnimationState::bodyFrame(const AnimBank& bank, float prev, float cur, Vec3& out) {
  ORIG_ADDR(0x004715b0);  // ComputeAnimationFrameDisplacement
  const int top = model_->topNode;
  if (top < 0) return false;
  const AnimTrack* root = pose_.boundTrack(static_cast<size_t>(top));
  if (!root) return false;
  if (static_cast<float>(bank.frameCount) < cur) return false;
  if (cur < prev) return false;
  pose_.applyBoundFrame(cur);
  out = interpolateTrackPosition(*root, &orientation_, prev, cur);
  return true;
}

// Active state: `GetAnimationDelta`, then time advance. The displacement is not applied to the position (the caller does it).
bool AnimationState::update(float dt, Vec3& out) {
  ORIG_ADDR(0x0045c680);  // UpdateObjectAnimation
  if (time_ < 1.0f) time_ = 1.0f;
  if (blend_.span != 0) blend_.ratio = time_ / blend_.span;
  if (!delta(out)) return false;
  prevTime_ = time_;
  time_ += dt;
  return true;
}

void AnimationState::seek(float frame) {
  if (!bank_) return;
  blend_.from = blend_.to = nullptr;
  time_ = prevTime_ = std::max(frame, 1.0f);
  pose_.applyBoundFrame(time_);
}

// Driver call (active state; other character states are not ported). The binary's `iVar5` is the in-place flag (`param_4`).
bool AnimationState::updateObject(float time, bool inPlace, float dt, bool clipIsFinished, Vec3& delta, float& newTime, const std::function<void()>& onFinished) {
  ORIG_ADDR(0x0045c680);  // UpdateObjectAnimation
  delta = {0, 0, 0};
  if (time < 1.0f) time = 1.0f;
  time_ = time;
  if (blend_.span != 0) blend_.ratio = time / blend_.span;
  if (!clipIsFinished) {
    if (!this->delta(delta)) return false;
    if (inPlace) {
      delta[0] = 0;
      delta[2] = 0;
    }
  } else if (onFinished) {
    onFinished();
  }
  prevTime_ = time_;
  time_ += dt;
  newTime = time_;
  return true;
}

// DuelAI case. Time clamped to 1.0 and set; with a zero camera phase, the loop starts at prev and advances at most one frame per
// turn up to the requested time (step displacement: `ComputeAnimationFrameDisplacement` without blend, `ApplyAnimationFrameToHierarchy`
// with the time / blend-duration ratio), cancels X and Z if `inPlace`, then the host moves the character and tests the spheres. A
// refused step keeps the previous step's displacement (locals not rewritten in the original).
bool AnimationState::updateObjectDuel(float time, bool inPlace, float dt, DuelMode mode, const std::function<void(const Vec3&)>& step, float& newTime) {
  ORIG_ADDR(0x0045c680);  // UpdateObjectAnimation
  if (time < 1.0f) time = 1.0f;
  time_ = time;
  if (blend_.span != 0) blend_.ratio = time / blend_.span;
  if (mode == DuelMode::Single) {
    Vec3 d;
    if (!delta(d)) return false;
    if (inPlace) {
      d[0] = 0;
      d[2] = 0;
    }
    step(d);
  } else if (mode == DuelMode::Substeps) {
    float prev = prevTime_;
    float cur;
    Vec3 d = {0, 0, 0};
    do {
      cur = prev + 1.0f;
      if (time < cur) cur = time;
      if (blend_.from == nullptr && blend_.to == nullptr) {
        if (bank_) bodyFrame(*bank_, prev, cur, d);
      } else {
        blend_.ratio = cur / blend_.span;
        applyBlendedFrame(prev, cur, &d);
      }
      Vec3 moved = d;
      if (inPlace) {
        moved[0] = 0;
        moved[2] = 0;
      }
      step(moved);
      prev = cur;
    } while (cur < time);
  }
  prevTime_ = time_;
  time_ += dt;
  newTime = time_;
  return true;
}

// The "clip finished" branch runs the attack animation update (`onFinished`).
bool AnimationState::finishObject(bool clipIsFinished, Vec3& out, const std::function<void()>& onFinished) {
  ORIG_ADDR(0x0045cf50);  // FinishObjectAnimation
  out = {0, 0, 0};
  time_ = duration_;
  if (clipIsFinished) {
    if (onFinished) onFinished();  // `UpdatePersoAttackAnimation` (time set to the clip duration)
    prevTime_ = time_;
    return true;
  }
  if (blend_.from == nullptr && blend_.to == nullptr) {
    if (speedDivisor_ < 2 && bank_) time_ = static_cast<float>(bank_->frameCount);
  } else {
    time_ = blend_.span;
  }
  if (!delta(out)) return false;
  prevTime_ = time_;
  return true;
}

AnimationState::Tick AnimationState::tick(float dt) {
  Tick t;
  if (!bank_) return t;
  if (blending() && blend_.span <= time_) {
    // Same as `CommitAnimationFrame` when `span <= time`: the new animation plays from its start.
    blend_.from = blend_.to = nullptr;
    prevTime_ = 0;
    time_ = 1.0f;
    t.blendEnded = true;
  }
  if (!blending() && time_ > static_cast<float>(bank_->frameCount)) {
    prevTime_ = 0;
    time_ = 1.0f;
    t.looped = true;
  }
  update(dt, t.delta);
  return t;
}

// Also `ApplyTrackRotationSlerp` (0x471820, constant 255.0 at 0x4bc9e4). A node whose source bank lacks the track loses its
// binding (identity matrix) until the next `bindTracks`, as in the original.
bool AnimationState::applyBlendedFrame(float prev, float cur, Vec3* out) {
  ORIG_ADDR(0x00471710);  // ApplyAnimationFrameToHierarchy
  ORIG_ADDR(0x00471820);  // ApplyTrackRotationSlerp
  const int top = model_->topNode;
  if (top < 0 || !pose_.boundTrack(static_cast<size_t>(top))) return false;  // "no animation applyed on object"

  const auto& nodes = model_->nodes;
  const long frozen = ftol(blend_.frozenFrame), dest = ftol(blend_.destFrame);
  const auto alpha = static_cast<uint32_t>(std::max(0L, ftol(blend_.ratio * 255.0f)));
  for (size_t i = 0; i < nodes.size(); ++i) {
    const AnimTrack* track = pose_.boundTrack(i);
    if (!track) continue;
    const AnimTrack* src = nullptr;
    if (blend_.from) {
      src = blend_.from->findTrack(track->trackId);
      if (!src) {
        pose_.unbindTrack(i);
        track = nullptr;
      }
    }
    if (!track) {
      pose_.setLocalMatrix(i, kIdentity3);  // `g_flDefaultTransformMatrix`
      continue;
    }
    const uint32_t id = nodes[i].trackId;
    const Quat qDest = keyAt(*track, static_cast<size_t>(std::max(0L, dest)));
    const Quat qSrc = src ? keyAt(*src, static_cast<size_t>(std::max(0L, frozen))) : (id < blend_.lastPose.size() ? blend_.lastPose[id] : kNeutral);
    const Quat q = slerpQuaternion(qSrc, qDest, alpha);
    if (!(blend_.flags & kBlendNoWrite) && id < blend_.lastPose.size()) blend_.lastPose[id] = q;
    pose_.setLocalMatrix(i, quaternionToMatrix(q));
  }
  if (out && top >= 0 && nodes[static_cast<size_t>(top)].parent < 0) {
    Vec3 d;
    if (displacementDuringBlend(pose_.boundTrack(static_cast<size_t>(top)), cur - prev, d)) *out = d;
  }
  return true;
}

// Bank -> bank path (bit 1) and resume (bit 3, reached through the `ConfigurePersoAnimation` capture): without bit 1, the
// "destination" sum is that of the SOURCE track up to the new destination frame. The vertical displacement is multiplied by
// `m[4]` of the orientation matrix.
bool AnimationState::displacementDuringBlend(const AnimTrack* track, float dt, Vec3& out) {
  ORIG_ADDR(0x00471460);  // InterpolateTrackDataDisplacement
  if (!track || track->positionKeys.empty()) return false;  // debug messages "PtrTrackData NULL", output not written
  if (blend_.flags & (kBlendFromBank | kBlendCapture)) {
    if (!blend_.from) return false;  // the original dereferences a null bank here
    const AnimTrack* src = blend_.from->findTrack(track->trackId);
    if (!src) return false;  // output not written
    const AnimTrack* first = (blend_.flags & kBlendFromBank) ? track : src;
    auto sumY = [](const AnimTrack& t, long n) {
      double acc = 0;
      for (long i = 1; i <= n; ++i)
        if (static_cast<size_t>(i) < t.positionKeys.size()) acc += t.positionKeys[static_cast<size_t>(i)][1];
      return acc;
    };
    const double accDest = sumY(*first, ftol(blend_.destFrame));
    if (blend_.flags & kBlendFromBank) {
      const double accSrc = sumY(*src, ftol(blend_.frozenFrame));
      blend_.flags &= ~kBlendFromBank;
      blend_.slope = static_cast<float>((accDest - accSrc) / static_cast<double>(blend_.span));
      blend_.sumSource = static_cast<float>(accSrc);
    }
    if (blend_.flags & kBlendCapture)
      blend_.slope = static_cast<float>((accDest - (static_cast<double>(blend_.elapsed) * blend_.slope + blend_.sumSource)) / static_cast<double>(blend_.span));
  }
  const float y = blend_.slope * dt;
  out = {0, orientation_[4] * y, 0};
  return true;
}

}  // namespace omikron::game
