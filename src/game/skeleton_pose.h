#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "formats/animation.h"
#include "formats/three_do.h"

namespace omikron::game {

// The original's 3x3 matrix: nine floats, row-major, row-vector convention (`v' = v . M`).
using Mat3 = std::array<float, 9>;
inline constexpr Mat3 kIdentity3 = {1, 0, 0, 0, 1, 0, 0, 0, 1};

// `QuaternionToMatrix` (0x442a00), `q = (w, x, y, z)`.
Mat3 quaternionToMatrix(const formats::Quat& q);
// `MultiplyMatrix3x3` (0x442290), `C = A . B`.
Mat3 multiply(const Mat3& a, const Mat3& b);
// Row vector times matrix, as `ApplyParentTransform` does for a child's offset.
formats::Vec3 transform(const formats::Vec3& v, const Mat3& m);

// Pose of a `.3DO` skeleton: one local matrix per node (`obj + 0x38`), updated by animation frames, and the forward
// kinematics giving each node's world position and orientation. Matrices persist across calls as in the original: a
// track missing a key keeps the previous frame's matrix. Root motion (`InterpolateTrackPosition`) is not applied.
class SkeletonPose {
 public:
  struct Bone {
    Mat3 rotation = kIdentity3;   // `W`: node world orientation (`obj + 0x5C`)
    formats::Vec3 position = {};  // pivot world position (`obj + 0x2C`)
  };

  explicit SkeletonPose(const formats::ThreeDoModel& model);

  // Fractional `frame`: each node takes rotation key `max(trunc(frame), 1)` of its track (key 0 is the rest pose, which the
  // original never shows: its animation time starts at 1.0). No track: identity. Track id 0xFFFFFFFF: untouched.
  // Missing key: matrix kept.
  void applyFrame(const formats::AnimBank& bank, float frame);

  // `applyFrame` with key `key` taken as is (0 included); used to check that key 0 gives the model's rest pose.
  void applyKey(const formats::AnimBank& bank, size_t key);

  // All local matrices back to identity.
  void reset();

  // --- Track binding (`obj + 0xA4` of each node) ---------------------------------------------------------------------------
  // `InitializeAnimationTracks` (0x471040): binds each node to the bank's first track with its id, or none (0xFFFFFFFF
  // included). `applyBound*` and the blend only use these links; `applyFrame` / `applyKey` look the track up on each call.
  void bindTracks(const formats::AnimBank& bank);
  // `RemapObjectAnimationTracks` (0x471070): nodes whose `mask[trackId]` equals `select` rebind to `bank`; others keep theirs.
  void bindMasked(const formats::AnimBank& bank, std::span<const int32_t> mask, int32_t select);
  const formats::AnimTrack* boundTrack(size_t node) const { return bound_[node]; }
  void unbindTrack(size_t node) { bound_[node] = nullptr; }
  void setLocalMatrix(size_t node, const Mat3& m) { local_[node] = m; }

  // `ApplyAnimationFrameTransform` (0x471690), the unblended path of `ComputeAnimationFrameDisplacement`: `applyFrame` on bound tracks.
  void applyBoundFrame(float frame);
  // `InterpolateHierarchyAnimationFrames` (0x4725b0), the pose (block aiming, `+0x4E4` bit 4): keys `offset[k] + trunc(frame)` of the
  // four blocks; `slerp(o0, o1, alpha0)` and `slerp(o3, o2, alpha0)` are blended by `alpha1` (weights out of 256). Unbound node:
  // identity, 0xFFFFFFFF included. Deviation: the original does not bound the keys; an out-of-track key keeps the matrix here.
  void applyQuadBlendFrame(float frame, int32_t alpha0, int32_t alpha1, const uint16_t (&offset)[4]);

  // Character orientation (`obj + 0x9C`, `Perso.aWorldMatrix`): the root's world matrix becomes `local . orientation`.
  void setOrientation(const Mat3& m) { orientation_ = m; hasOrientation_ = true; }
  void clearOrientation() { hasOrientation_ = false; }
  const Mat3* orientation() const { return hasOrientation_ ? &orientation_ : nullptr; }
  // World position added to every bone (the character's position; the root's rest pivot is added to it).
  void setOrigin(const formats::Vec3& origin) { origin_ = origin; }

  // Forward kinematics, one bone per node in model order.
  std::vector<Bone> bones() const;

  const std::vector<Mat3>& localMatrices() const { return local_; }

 private:
  const formats::ThreeDoModel* model_;
  std::vector<Mat3> local_;
  std::vector<const formats::AnimTrack*> bound_;
  Mat3 orientation_ = kIdentity3;
  bool hasOrientation_ = false;
  formats::Vec3 origin_ = {0, 0, 0};
};

}  // namespace omikron::game
