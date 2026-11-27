#include "game/skeleton_pose.h"

#include <algorithm>

#include "core/orig_addr.h"
#include "game/animation_math.h"

namespace omikron::game {

using formats::AnimBank;
using formats::AnimTrack;
using formats::Quat;
using formats::Vec3;

// Standard formula. The original computes in x87 and rounds each store to 32 bits; not reproduced bit for bit.
Mat3 quaternionToMatrix(const Quat& q) {
  ORIG_ADDR(0x00442a00);  // QuaternionToMatrix
  const float w = q[0], x = q[1], y = q[2], z = q[3];
  const float x2 = x + x, y2 = y + y, z2 = z + z;
  const float xx = x2 * x, yy = y2 * y, zz = z2 * z;
  const float xy = y2 * x, xz = z2 * x, yz = z2 * y;
  const float wx = w * x2, wy = w * y2, wz = w * z2;
  return {1.0f - (zz + yy), xy - wz,          xz + wy,
          xy + wz,          1.0f - (zz + xx), yz - wx,
          xz - wy,          yz + wx,          1.0f - (yy + xx)};
}

Mat3 multiply(const Mat3& a, const Mat3& b) {
  ORIG_ADDR(0x00442290);  // MultiplyMatrix3x3
  Mat3 c;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) c[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
  return c;
}

Vec3 transform(const Vec3& v, const Mat3& m) {
  return {m[0] * v[0] + m[3] * v[1] + m[6] * v[2], m[1] * v[0] + m[4] * v[1] + m[7] * v[2],
          m[2] * v[0] + m[5] * v[1] + m[8] * v[2]};
}

SkeletonPose::SkeletonPose(const formats::ThreeDoModel& model)
    : model_(&model), local_(model.nodes.size(), kIdentity3), bound_(model.nodes.size(), nullptr) {}

void SkeletonPose::reset() { std::fill(local_.begin(), local_.end(), kIdentity3); }

// The plain path only (no blend, no aiming). The default matrix at 0x004c7700 is the identity.
void SkeletonPose::applyFrame(const AnimBank& bank, float frame) {
  ORIG_ADDR(0x00471950);  // ApplyObjectAnimationFrame
  const float clamped = frame < 1.0f ? 1.0f : frame;  // `FCOMP [0x004bc9e0]` then `FST [obj + 0xA0]`
  const auto key = static_cast<size_t>(clamped);       // `_ftol` truncates
  for (size_t i = 0; i < model_->nodes.size(); ++i) {
    const uint32_t trackId = model_->nodes[i].trackId;
    if (trackId == formats::kAnimNoTrackId) continue;
    const AnimTrack* track = bank.findTrack(trackId);
    if (!track) {
      local_[i] = kIdentity3;  // `g_flDefaultTransformMatrix`
    } else if (key < track->rotationKeys.size()) {
      local_[i] = quaternionToMatrix(track->rotationKeys[key]);
    }
  }
}

void SkeletonPose::bindTracks(const AnimBank& bank) {
  ORIG_ADDR(0x00471040);  // InitializeAnimationTracks
  for (size_t i = 0; i < model_->nodes.size(); ++i) bound_[i] = bank.findTrack(model_->nodes[i].trackId);
}

// Deviation: a track id beyond `mask` has no entry; the original reads past the table.
void SkeletonPose::bindMasked(const AnimBank& bank, std::span<const int32_t> mask, int32_t select) {
  ORIG_ADDR(0x00471070);  // RemapObjectAnimationTracks
  for (size_t i = 0; i < model_->nodes.size(); ++i) {
    const uint32_t id = model_->nodes[i].trackId;
    if (id >= mask.size() || mask[id] != select) continue;
    bound_[i] = bank.findTrack(id);
  }
}

void SkeletonPose::applyBoundFrame(float frame) {
  ORIG_ADDR(0x00471690);  // ApplyAnimationFrameTransform
  const float clamped = frame < 1.0f ? 1.0f : frame;
  const auto key = static_cast<size_t>(clamped);
  for (size_t i = 0; i < model_->nodes.size(); ++i) {
    if (model_->nodes[i].trackId == formats::kAnimNoTrackId) continue;
    const AnimTrack* track = bound_[i];
    if (!track) {
      local_[i] = kIdentity3;
    } else if (key < track->rotationKeys.size()) {
      local_[i] = quaternionToMatrix(track->rotationKeys[key]);
    }
  }
}

// The key is `ftol` of the current frame, not clamped to 1. `SlerpQuaternion` argument order: +0x8 / +0xA, +0xE / +0xC, then both results.
void SkeletonPose::applyQuadBlendFrame(float frame, int32_t alpha0, int32_t alpha1, const uint16_t (&offset)[4]) {
  ORIG_ADDR(0x004725b0);  // InterpolateHierarchyAnimationFrames
  const auto key = static_cast<size_t>(frame < 0.0f ? 0.0f : frame);
  for (size_t i = 0; i < model_->nodes.size(); ++i) {
    const AnimTrack* track = bound_[i];
    if (!track) {
      local_[i] = kIdentity3;
      continue;
    }
    const auto& keys = track->rotationKeys;
    const size_t k0 = offset[0] + key, k1 = offset[1] + key, k2 = offset[2] + key, k3 = offset[3] + key;
    if (std::max({k0, k1, k2, k3}) >= keys.size()) continue;
    const formats::Quat near = slerpQuaternion(keys[k0], keys[k1], static_cast<uint32_t>(alpha0));
    const formats::Quat far = slerpQuaternion(keys[k3], keys[k2], static_cast<uint32_t>(alpha0));
    local_[i] = quaternionToMatrix(slerpQuaternion(near, far, static_cast<uint32_t>(alpha1)));
  }
}

void SkeletonPose::applyKey(const AnimBank& bank, size_t key) {
  for (size_t i = 0; i < model_->nodes.size(); ++i) {
    const uint32_t trackId = model_->nodes[i].trackId;
    if (trackId == formats::kAnimNoTrackId) continue;
    const AnimTrack* track = bank.findTrack(trackId);
    if (!track) {
      local_[i] = kIdentity3;
    } else if (key < track->rotationKeys.size()) {
      local_[i] = quaternionToMatrix(track->rotationKeys[key]);
    }
  }
}

std::vector<SkeletonPose::Bone> SkeletonPose::bones() const {
  ORIG_ADDR(0x004942a0);  // ApplyParentTransform
  const auto& nodes = model_->nodes;
  std::vector<Bone> out(nodes.size());
  std::vector<uint8_t> done(nodes.size(), 0);

  // A node depends only on its parent: explicit chain rather than assuming a node order in the file.
  std::vector<size_t> chain;
  for (size_t start = 0; start < nodes.size(); ++start) {
    if (done[start]) continue;
    chain.clear();
    for (int i = static_cast<int>(start); i >= 0 && !done[static_cast<size_t>(i)]; i = nodes[static_cast<size_t>(i)].parent) {
      chain.push_back(static_cast<size_t>(i));
      if (chain.size() > nodes.size()) break;  // cycle: invalid model, stop
    }
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
      const size_t n = *it;
      const formats::Node& node = nodes[n];
      Bone& bone = out[n];
      if (node.parent < 0 || chain.size() > nodes.size()) {
        bone.rotation = hasOrientation_ ? multiply(local_[n], orientation_) : local_[n];
        bone.position = {origin_[0] + node.pivot[0], origin_[1] + node.pivot[1], origin_[2] + node.pivot[2]};
      } else {
        const Bone& parent = out[static_cast<size_t>(node.parent)];
        const Vec3 offset = transform({node.restOffset[0], node.restOffset[1], node.restOffset[2]}, parent.rotation);
        bone.position = {parent.position[0] + offset[0], parent.position[1] + offset[1], parent.position[2] + offset[2]};
        bone.rotation = multiply(local_[n], parent.rotation);
      }
      done[n] = 1;
    }
  }
  return out;
}

}  // namespace omikron::game
