#include <algorithm>
#include <cmath>

#include "core/orig_addr.h"
#include "game/animation_math.h"
#include "game/passers.h"

namespace omikron::game {

namespace {

float f(double v) { return static_cast<float>(v); }

constexpr double kDegrees = 57.29577951308232;
constexpr double kRadians = 0.017453292519943295;
constexpr uint32_t kNodeNoCull = 0x40;  // `SuppressObjectRendering(node, 4)`: the top-level object is not submitted

Mat3 transposed(const Mat3& m) { return {m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]}; }

}  // namespace

// `LoadShadowSceneMesh` (0x41d080, called by `InitShadowScene` 0x419060). `MESHES\MISC\shadows.3DO`: one "Shadow Soustract"
// node (flags 0x5000: transparent and subtractive, so alpha at most 0.5), a 551.2-wide quad, a 256 x 256 texture; scale
// 0.07 on the whole subtree.
void PasserSystem::loadShadowMesh() {
  if (shadowTree_ || !miscMeshes) return;
  auto model = miscMeshes->miscMesh("shadows.3DO");
  if (!model.ok()) {
    fail(model.error());
    return;
  }
  auto tree = std::make_shared<SceneNodeTree>(model.value());
  shadowRoot_ = tree->top();
  if (shadowRoot_ < 0) return;
  tree->setScale(shadowRoot_, 'X', 0.07f, 8);
  tree->setScale(shadowRoot_, 'Y', 0.07f, 8);
  tree->setScale(shadowRoot_, 'Z', 0.07f, 8);
  shadowTree_ = std::move(tree);
}

// Redoes the kinematics of `model`'s children (`ApplyToObjectChildren`: the pose the last render left in the model's
// SHARED nodes), projects the midpoint of the feet (`Piedg`, `Piedd`) onto the ground (`PickObjectInBox`: shadow 2 units
// above the hit polygon; no polygon: normal (0, -1, 0) and feet height), and lays the shadow's plane on the normal: a yaw
// around Y bringing the normal into the XY plane, then a roll. The last bit of the trig functions may differ (x87 vs double).
void PasserSystem::alignShadow(Passer& p, const Skin& skin, int model) {
  ORIG_ADDR(0x00467f50);  // AlignObjectToGround
  if (skin.footLeft < 0 || skin.footRight < 0 || model < 0) return;
  SceneNodeTree& tree = *skin.tree;
  tree.applyTransforms(model);
  const Vec3& left = tree.node(skin.footLeft).renderPosition;
  const Vec3& right = tree.node(skin.footRight).renderPosition;
  const float x = f((static_cast<double>(right[0]) + left[0]) * 0.5);
  float y = f((static_cast<double>(right[1]) + left[1]) * 0.5);
  const float z = f((static_cast<double>(right[2]) + left[2]) * 0.5);
  Vec3 normal = {0.0f, -1.0f, 0.0f};
  float distance = 0;
  if (pickGround && pickGround(x, y, z, normal, distance)) {
    y = f(static_cast<double>(distance) + y - 2.0);
  } else {
    normal = {0.0f, -1.0f, 0.0f};
  }
  p.shadowPosition = {x, y, z};
  p.shadowNormal = normal;
  const double nx = normal[0], nz = normal[2];
  const float horizontal = f(std::sqrt(nz * nz + nx * nx));
  double yawDegrees = 0;
  if (0.0001 <= horizontal) {
    const float cosine = f(nx / horizontal);
    yawDegrees = std::acos(-static_cast<double>(cosine)) * kDegrees;  // `FCHS` before `_CIacos`
    if (nz < 0.0) yawDegrees = -yawDegrees;
  }
  const float yaw = f(yawDegrees * kRadians);
  const float c = f(std::cos(yawDegrees * kRadians));  // cosine from the UNROUNDED value, sine from the rounded one
  const float sn = f(std::sin(static_cast<double>(yaw)));
  const Mat3 turn = {c, 0.0f, sn, 0.0f, 1.0f, 0.0f, -sn, 0.0f, c};
  Vec3 v = transformVectorByMatrix(normal[0], normal[1], normal[2], turn);
  const float length = f(std::sqrt(static_cast<double>(v[2]) * v[2] + static_cast<double>(v[1]) * v[1] + static_cast<double>(v[0]) * v[0]));
  v = {f(v[0] / length), f(v[1] / length), f(v[2] / length)};
  double rollDegrees = std::acos(static_cast<double>(v[0])) * kDegrees;
  if (v[1] < 0.0f) rollDegrees = -rollDegrees;
  const Mat3 build = buildRotationMatrix(0.0f, yaw, f((rollDegrees - -90.0) * kRadians));
  p.shadowRotation = transposed(build);
}

// Shadow part of `UpdateCrowd` (0x454BB0) for an active passer: hidden (flag 0x40) when the shadow option is off or the
// last render did not see the instance; otherwise the instance's object node takes the slot's position and matrix and
// `AlignObjectToGround` places the shadow.
void PasserSystem::updateShadow(Passer& p, Slot& s) {
  if (!shadowTree_ || !s.skin || !s.skin->tree || s.object < 1 || s.object > s.skin->objects) return;
  if (!displayShadows || !s.seen) {
    p.shadowHidden = true;
    return;
  }
  p.shadowHidden = false;
  const int model = s.skin->roots[static_cast<size_t>(s.object - 1)];
  SceneNodeTree& tree = *s.skin->tree;
  tree.setWorldPosition(model, s.localPosition);
  tree.node(model).external = s.matrix;
  tree.node(model).hasExternal = true;
  alignShadow(p, *s.skin, model);
  p.shadowPlaced = true;
}

// Shadows are linked at the head of the crowd scene's roots: most recent first.
std::vector<PasserSystem::RenderShadow> PasserSystem::renderShadows() const {
  std::vector<RenderShadow> out;
  if (!shadowTree_) return out;
  for (int i = static_cast<int>(passers_.size()) - 1; i >= 0; --i) {
    const Passer& p = passers_[static_cast<size_t>(i)];
    if (p.slot < 0 || !p.shadowPlaced || p.shadowHidden) continue;
    out.push_back({p.shadowPosition, p.shadowRotation, i});
  }
  return out;
}

}  // namespace omikron::game
