#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "core/result.h"
#include "formats/three_do.h"
#include "game/scene_nodes.h"

namespace omikron::game {

// Source of the misc meshes (`MESHES\MISC\<name>.3DO`: skies, shadows, the bike, the aim cursor).
class MiscMeshSource {
 public:
  virtual ~MiscMeshSource() = default;
  virtual Result<std::shared_ptr<const formats::ThreeDoModel>> miscMesh(const std::string& fileName) = 0;
};

class GameMiscMeshSource : public MiscMeshSource {
 public:
  explicit GameMiscMeshSource(const GameFiles& files) : files_(files) {}
  Result<std::shared_ptr<const formats::ThreeDoModel>> miscMesh(const std::string& fileName) override;

 private:
  const GameFiles& files_;
  // Weak: the model dies when the game drops it, and its textures leave the pool (`ReleaseSceneHandle`).
  std::vector<std::pair<std::string, std::weak_ptr<const formats::ThreeDoModel>>> cache_;
};

// The area sky: `g_pSkyScene` (0x930728, the scene of `MESHES\MISC\<area.sky>.3DO`) and `g_pSkyNode` (0x910680). One sky
// at a time; `LoadSceneSlotAsync` replaces it when the loading area names one (an empty field keeps the previous one),
// `SwitchAreaSlot` releases it when neither area has one, and `RemoveSceneSlotFromSceneGraph` when the remaining active
// scene is not the one the frame linked it to (so the sky of a quit game does not show behind the vortex).
//
// The model is a flat 13 x 13 vertex disc (one 256 x 256 texture) whose node has flag 0x01000000 (U scrolling: moving
// clouds). `LoadSkyMesh` scales it by 12.5, lowers it by 2250, clears node flags 0x1000 / 0x2000 (alpha, additive) and sets
// `ApplyObjectRenderFlags(0xC0)` = 0x10000 (extended fog: doubled far-fade distances) and 0x20000 (no near-plane rejection).
// `RenderGameFrame` (0x4200f0) recenters the disc on the camera X and Z each frame and relinks it first among the roots of
// the active scene, or just detaches it when "Display Sky" is off (`g_bSkyEnabled` = 0).
// Here the sky has its own one-scene tree, submitted before the active scene's decor, and is detached or linked the same way.
class SkyMesh {
 public:
  // Loads `fileName` ("Masky.3DO"). False if the file does not exist; the name of the sky already loaded does nothing.
  bool load(MiscMeshSource& source, const std::string& fileName);
  void release();
  bool loaded() const { return node_ >= 0; }
  const std::string& fileName() const { return fileName_; }

  // The sky placement part of `RenderGameFrame`, just before drawing: `followEnabled` = `g_bSkyEnabled`
  // (`GameSettings::miscMeshFollow`), `camera` = view camera position (+0x14 of its state), `activeArea` = area of
  // `g_pActiveScene` (-1: none, the sky is not moved).
  void update(const formats::Vec3& camera, bool followEnabled, int64_t activeArea);
  // `g_pActiveScene == *(g_pSkyNode + 0x24)` (-1: no scene, like a detached node whose scene is null).
  bool linkedTo(int64_t activeArea) const { return parentArea_ == activeArea; }

  // Tree to submit (scene 0); its only node is linked only while the sky shows.
  SceneNodeTree& tree() { return tree_; }
  const SceneNodeTree& tree() const { return tree_; }
  int node() const { return node_; }
  bool visible() const { return node_ >= 0 && tree_.sceneTop(0) == node_; }
  // `InitializeSecondTexture(*(scene+0x14) + 0x40)`: the sky's first texture is the second texture of environment-mapped
  // objects (node flag 0x04000000).
  const formats::ThreeDoModel* model() const { return tree_.sceneCount() > 0 ? tree_.sceneModel(0) : nullptr; }

 private:
  SceneNodeTree tree_;
  int node_ = -1;
  std::string fileName_;
  // Scene of the node (+0x24): its own scene after `Load3DSceneFile` (`kOwnScene`, never an area), null once detached (-1),
  // otherwise the area of the active scene the frame linked it to.
  static constexpr int64_t kOwnScene = -2;
  int64_t parentArea_ = kOwnScene;
};

}  // namespace omikron::game
