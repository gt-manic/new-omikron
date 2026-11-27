#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>

#include "formats/animation.h"
#include "formats/three_do.h"
#include "game/animation_math.h"
#include "game/skeleton_pose.h"

namespace omikron::game {

// Blend fields of a `Perso` (`PersoAnimBlend`: Perso+0x1CC to +0x4F4).
struct BlendFields {
  const formats::AnimBank* from = nullptr;  // +0x1CC source bank (old animation); null: no blend
  const formats::AnimBank* to = nullptr;    // +0x1D0 destination bank
  float ratio = 0;                          // +0x1D4 time / duration
  float frozenFrame = 0;                    // +0x1D8 frozen source frame
  float destFrame = 0;                      // +0x1DC destination frame used during the blend
  float span = 0;                           // +0x1E0 blend duration in frames
  std::array<formats::Quat, 48> lastPose;   // +0x1E4 last applied rotation per track (indexed by track id)
  uint32_t flags = 0;                       // +0x4E4
  float sumSource = 0;                      // +0x4E8 sum of source Y up to the frozen frame
  float elapsed = 0;                        // +0x4EC blend elapsed time
  float slope = 0;                          // +0x4F0 blend vertical slope (pelvis Y), per frame

  BlendFields() { lastPose.fill({1, 0, 0, 0}); }
};
inline constexpr uint32_t kBlendNoWrite = 1;     // do not write the pose into `lastPose`
inline constexpr uint32_t kBlendFromBank = 2;    // bank -> bank blend, slope to compute
inline constexpr uint32_t kBlendCapture = 8;     // resume: slope from the height reached (`ConfigurePersoAnimation` without source)

// Character animation: the `Perso` fields touched by `SetObjectAnimation`, `ConfigurePersoAnimation`, `CommitAnimationFrame`,
// `GetAnimationDelta` and `UpdateObjectAnimation` (active-character path), and the skeleton pose they drive.
//
// Not here: Astaroth's 3 x 3 block aiming (class 0xD, `UpdatePersoAimAngle`; the four-block mix is ported for pickup gestures,
// the weapons' 5 x 3 grid by `applyAimedFrame`), duel states, the `.CTL` driver that picks the animation (`SwitchControlMove`),
// player scaling and the character position (the caller adds the returned displacement).
class AnimationState {
 public:
  explicit AnimationState(const formats::ThreeDoModel& model);

  SkeletonPose& pose() { return pose_; }
  const SkeletonPose& pose() const { return pose_; }

  const formats::AnimBank* bank() const { return bank_; }          // +0xA8
  float time() const { return time_; }                              // +0xBC
  float prevTime() const { return prevTime_; }                      // +0xC0
  const BlendFields& blend() const { return blend_; }
  bool blending() const { return blend_.from != nullptr && blend_.to != nullptr && !isPlayer; }

  bool isPlayer = false;  // `perso == g_pPlayerPerso`: the player is never blended

  // Character orientation (`Perso.aWorldMatrix`): multiplies the root displacement and orients the skeleton root.
  void setOrientation(const Mat3& m);
  const Mat3& orientation() const { return orientation_; }

  // `SetObjectAnimation` (0x45c3b0): installs `bank` without blend or time change. `speedDivisor` = bits 12..15 of `wMode`: above
  // 1, duration becomes `(frames + 1 - d) / d` and block aiming is enabled (root displacement and pose mixed by the +0x4F8 buffer).
  void setAnimation(const formats::AnimBank& bank, uint32_t speedDivisor = 0);
  // `Perso+0xC4`: current animation duration in frames.
  float duration() const { return duration_; }

  // Block aiming buffer (`Perso+0x4F8`, `pAnimInterpBuffer`): two weights (0 to 256) and four frame offsets to animation blocks.
  // With bit 4 of +0x4E4, the root displacement is the linear mix of four translation-track displacements at those offsets
  // (`InterpolateTrackQuadBlend`, 0x472820); a zero buffer gives the plain displacement. The pose mixes each node's four rotations.
  struct AimBlend {
    int32_t alpha0 = 0, alpha1 = 0;
    uint16_t offset[4] = {0, 0, 0, 0};  // +0x8, +0xA, +0xC, +0xE
  };
  const AimBlend& aimBlend() const { return aim_; }
  AimBlend& aimBlendMutable() { return aim_; }
  // `Perso+0x4F4` written directly (`UpdatePersoAimAngle` stores 9, the block count of Astaroth's aiming).
  void setSpeedDivisor(uint32_t divisor) { speedDivisor_ = divisor; }
  uint32_t speedDivisor() const { return speedDivisor_; }
  // `InterpolateHierarchyAnimationFrames(root, bank, prev, cur, out, Perso+0x4F8)` (0x4725b0) called directly: four-block pose at
  // `cur` and mixed root displacement of the interval. False (nothing posed, `out` zero) without a bound root track, if `cur`
  // exceeds `bank`'s duration or `cur < prev`.
  bool interpolateBlocks(const formats::AnimBank& bank, float prev, float cur, formats::Vec3& out);
  bool aimBlocks() const { return aimBlocks_; }
  // `SetPersoApproachBlend` (0x466210), before `ConfigurePersoBankMove(600)`: the four buffer offsets become 1 (weights kept), so
  // the first move step, done inside `ConfigurePersoBankMove`, mixes root keys shifted by one frame.
  void primeApproachBlend();
  // `SetPersoApproachBlend`, the part filling the buffer: the player turns toward an object (`yaw` in degrees).
  void setApproachBlend(float yaw);
  // `SetPersoReachBlend` (0x466390): pickup gesture buffer (`yaw` and `pitch` toward the target, degrees).
  void setReachBlend(float yaw, float pitch);
  // Both fills above end by posing frame 1 of the mixed pose (`InterpolateHierarchyAnimationFrames`).
  void applyAimPoseNow();
  // `GetAnimationLength` (0x45d220): integer bank length with the current speed divisor (`Perso+0x4F4`).
  uint32_t animationLength(const formats::AnimBank& bank) const;

  // `SetCharacterAnimationBank` (0x4693e0): writes only the bank pointer (+0xA8), no duration or blend.
  void setBankField(const formats::AnimBank* bank) { bank_ = bank; }
  // `ComputeAnimationFrameDisplacement` (0x4715b0) for a sequence command (`Script_SelectBodyAnimation`): applies frame `cur` of
  // `bank` to the bound tracks and returns the (prev, cur) root displacement times the orientation. False (outputs untouched) if the
  // root track is unbound, `cur` exceeds the duration or `cur < prev`: the original logs a message.
  bool bodyFrame(const formats::AnimBank& bank, float prev, float cur, formats::Vec3& out);

  // The driver sets the time by passing it to `UpdateObjectAnimation`.
  void setTime(float time) { time_ = time; }
  void setPrevTime(float time) { prevTime_ = time; }  // +0xC0

  // `SetPersoMoveAnimation` (0x421a20), move path: installs the bank, time 1.0, applies the first frame and returns its
  // displacement.
  formats::Vec3 play(const formats::AnimBank& bank);

  // --- Split-track animations: aiming upper body of shooter enemies ---
  // Aimed-track table (`slot + 0x54`, `DAT_004c3798` / `DAT_004c37e8`): one int per track id, 1 for nodes taking the aim bank.
  void setAimMask(std::span<const int32_t> mask) { mask_ = mask; }
  bool hasAimMask() const { return !mask_.empty(); }
  // `BindObjectAnimationTracks(perso, bank, mask, select)` (0x434a90) with a mask: `select` 0, body nodes take the bank (then any
  // `bindAnimation` blend); 1, aimed nodes take the aim bank (nothing else changes, except a character without a current bank loses
  // its blend). True if a blend starts.
  bool bindMasked(const formats::AnimBank& bank, int select, float dt);
  // Aim inputs of `CommitAnimationFrame(..., aim, mask)` (`DAT_006a4720`): horizontal and vertical aim angles (radians), weight of
  // the return to rest (0 to 1) and the rest bank (null: no return).
  struct AimInput {
    float angleA = 0, angleB = 0, weight = 0;
    const formats::AnimBank* rest = nullptr;
  };
  // `CommitAnimationFrame` with aiming = `ApplyObjectAnimationFrame` (0x471950): poses (prev, cur); aimed nodes mix five keys of
  // their aim track by the sines of the angles; root displacement in `out`. True if a blend is still running.
  bool commitAimed(float prev, float cur, const AimInput& aim, formats::Vec3& out);

  // Ends the running blend and nothing else (`+0x1CC = +0x1D0 = 0`).
  void endBlend() { blend_.from = blend_.to = nullptr; }

  // `ConfigurePersoAnimation` (0x45c510): blend from `from` (frozen at `frozenFrame`) to `to` (at `destFrame`) over `span` frames;
  // `span == 0`: install `to` directly. `from == nullptr` is the RESUME: the running blend (fields still from the old pair) is
  // captured, then the source becomes `lastPose`; only meaningful during a blend (the driver uses it only from a pass-through
  // node). Does not touch the animation time.
  bool configure(const formats::AnimBank* from, float frozenFrame, const formats::AnimBank* to, float destFrame, uint32_t span);

  // `BindObjectAnimationTracks` (0x434a90, mode 0, from `UpdatePersoPathMove` / `SetupPersoAnimation`): 5-frame blend to `bank`
  // when applicable (other bank, same track count, no running blend, not the player); else direct install. True if a blend starts.
  bool bindAnimation(const formats::AnimBank& bank, float dt);

  // `CommitAnimationFrame` (0x434c30, no aiming): poses (prev, cur); ends the blend if `span <= cur` (time 1.0, previous 0).
  // True if a blend is still running.
  bool commit(float prev, float cur, formats::Vec3& delta);

  // `InterpolateAnimationTrack` (0x434d30): root displacement of (prev, time) WITHOUT posing: during a blend (`pAnimBlendFrom` set)
  // the blend's vertical slope, otherwise the sum of translation keys times the orientation. `out` untouched without a root track.
  void trackDisplacement(formats::Vec3& out);
  // `GetAnimationDelta` (0x45ce90): applies the (prev, time) pose and returns the root displacement (world space, oriented). False
  // without a root track or when time exceeds the duration.
  bool delta(formats::Vec3& out);

  // `UpdateObjectAnimation` (0x45c680, active state): time clamped to 1.0, `GetAnimationDelta`, then prev := time, time += dt.
  bool update(float dt, formats::Vec3& out);

  // `UpdateObjectAnimation(perso, time, &newTime, inPlace)` as the driver calls it: sets `time` (clamped to 1.0), applies (prev,
  // time), cancels horizontal displacement if `inPlace`, then prev := time, time += dt. A finished clip (`dwCombat == 0xFFFFFFFF`,
  // `IsObjectAnimationFinished`) applies nothing and only advances. False if the interval is refused.
  // `onFinished`: what the original does with a finished clip before advancing (`UpdatePersoAttackAnimation`).
  bool updateObject(float time, bool inPlace, float dt, bool clipIsFinished, formats::Vec3& delta, float& newTime, const std::function<void()>& onFinished = {});

  // `UpdateObjectAnimation`, DuelAI state. `Skip`: no grid cell, only time advances; `Substeps`: duel camera phase zero, (prev,
  // time) walked in steps of at most one frame, `step` receiving each root displacement (X and Z cancelled if `inPlace`); `Single`:
  // replay phases, one `GetAnimationDelta`. False if the `Single` interval is refused.
  enum class DuelMode { Skip, Substeps, Single };
  bool updateObjectDuel(float time, bool inPlace, float dt, DuelMode mode, const std::function<void(const formats::Vec3&)>& step, float& newTime);

  // `FinishObjectAnimation` (0x45cf50): brings time to the clip end (duration +0xC4, or the blend duration), applies the remaining
  // displacement, then prev := time.
  bool finishObject(bool clipIsFinished, formats::Vec3& delta, const std::function<void()>& onFinished = {});

  // Viewer: jumps to `frame` without displacement and sets prev to the current time.
  void seek(float frame);

  // One looping frame for a viewer: ends the blend at its duration, restarts past the duration (prev 0, time 1.0), then `update`.
  // `looped` is true when the animation restarted.
  struct Tick {
    formats::Vec3 delta = {0, 0, 0};
    bool looped = false;
    bool blendEnded = false;
  };
  Tick tick(float dt);

 private:
  bool applyBlendedFrame(float prev, float cur, formats::Vec3* out);
  bool applyAimedFrame(float prev, float cur, const AimInput& aim, formats::Vec3* out);
  bool displacementDuringBlend(const formats::AnimTrack* track, float dt, formats::Vec3& out);
  void quadBlendFrame(const formats::AnimTrack& root, float prev, float cur, formats::Vec3& out);

  const formats::ThreeDoModel* model_;
  SkeletonPose pose_;
  std::span<const int32_t> mask_;
  Mat3 orientation_ = kIdentity3;
  const formats::AnimBank* bank_ = nullptr;
  float time_ = 0, prevTime_ = 0;
  float duration_ = 0;        // +0xC4
  uint32_t speedDivisor_ = 0; // +0x4F4
  bool aimBlocks_ = false;    // bit 4 of +0x4E4
  AimBlend aim_;              // +0x4F8
  BlendFields blend_;
};

}  // namespace omikron::game
