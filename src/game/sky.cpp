#include "game/sky.h"

#include <algorithm>
#include <cctype>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

constexpr float kSkyScale = 12.5f;       // 0x41480000
constexpr float kSkyDrop = 2250.0f;
constexpr uint32_t kClearedFlags = 0x3000;  // `*object &= 0xFFFFCFFF`: alpha (0x1000) and additive (0x2000)
constexpr uint32_t kSkyRenderFlags = 0x10000 | 0x20000;  // `ApplyObjectRenderFlags(node, 0xC0, 4)`: 0x40 -> 0x10000, 0x80 -> 0x20000

}  // namespace

Result<std::shared_ptr<const formats::ThreeDoModel>> GameMiscMeshSource::miscMesh(const std::string& fileName) {
  const std::string key = lower(fileName);
  std::erase_if(cache_, [](const auto& e) { return e.second.expired(); });
  for (const auto& [name, model] : cache_) {
    if (name == key) return model.lock();
  }
  auto bytes = files_.read("MESHES/MISC/" + fileName);
  if (!bytes.ok()) return fail(bytes.error());
  auto parsed = formats::parseThreeDo(bytes.value());
  if (!parsed.ok()) return fail(fileName + ": " + parsed.error());
  parsed.value().path = "MISC/" + fileName;
  auto shared = std::make_shared<const formats::ThreeDoModel>(std::move(parsed.value()));
  cache_.emplace_back(key, shared);
  return shared;
}

// A name equal to the loaded one (byte compare, case-sensitive) is not reloaded; otherwise the old node is detached and its
// scene released. The node is the one `FindObjectNodeByName(scene, NULL)` returns: the disc root.
bool SkyMesh::load(MiscMeshSource& source, const std::string& fileName) {
  ORIG_ADDR(0x0041d1a0);  // LoadSkyMesh
  if (loaded() && fileName_ == fileName) return true;
  release();
  auto model = source.miscMesh(fileName);
  if (!model.ok()) return false;
  tree_ = SceneNodeTree(model.value());
  node_ = tree_.top();
  parentArea_ = kOwnScene;
  if (node_ < 0) return false;
  fileName_ = fileName;
  tree_.setScale(node_, 'X', kSkyScale, 8);
  tree_.setScale(node_, 'Y', kSkyScale, 8);
  tree_.setScale(node_, 'Z', kSkyScale, 8);
  SceneNode& n = tree_.node(node_);
  n.position[1] -= kSkyDrop;  // world position Y of the object (+0x28)
  n.flags = (n.flags & ~kClearedFlags) | kSkyRenderFlags;
  return true;
}

void SkyMesh::release() {
  ORIG_ADDR(0x0041d320);  // ReleaseSkyMesh
  tree_ = SceneNodeTree();
  node_ = -1;
  fileName_.clear();
  parentArea_ = kOwnScene;
}

// The `RenderGameFrame` block after `ClearZBufferRect`. Only X and Z of the camera position are used; detach then link puts
// the node first among the active scene roots. Without an active scene the original leaves the node alone.
// Deviation: its condition on the frame camera state (null outside the game when no scene camera is chosen) is dropped.
void SkyMesh::update(const formats::Vec3& camera, bool followEnabled, int64_t activeArea) {
  if (node_ < 0) return;
  if (!followEnabled) {
    tree_.detach(node_);
    parentArea_ = -1;  // `DetachObjectFromParent`: +0x24 = 0
    return;
  }
  if (activeArea < 0) return;
  tree_.setWorldPosition(node_, {camera[0], tree_.position(node_)[1], camera[2]});
  tree_.detach(node_);
  tree_.link(node_, 0);
  parentArea_ = activeArea;  // `LinkObjectToParent(g_pSkyNode, g_pActiveScene, 0)` -> `SetObjectSubtreeParent`
}

}  // namespace omikron::game
