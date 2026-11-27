#pragma once


#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "formats/scx.h"
#include "game/game_audio.h"
#include "game/scene_graph.h"
#include "game/perso.h"
#include "game/scene_nodes.h"

namespace omikron::game {

class CharacterPhysics;
class EffectSystem;

// What sequence commands need from the rest of the engine: current-scene 3D nodes (by name), sound voices, body animation.
// Path moves and scales are computed here and applied to the node tree. By default every node name exists (a stub tree
// grown on demand, see `findNode`) and nothing else happens.
class ScriptEffects {
 public:
  virtual ~ScriptEffects() = default;
  // `GetCurrentScene()`: the tree `FindObjectNodeByName` searches.
  virtual SceneNodeTree& sceneTree() { return stub_; }
  // `GetOtherScene()`: the other loaded scene, where moves are repeated on the same-named node; nullptr if none.
  virtual SceneNodeTree* otherSceneTree() { return nullptr; }
  // `FindObjectNodeByName(GetCurrentScene(), name)`: node index in `sceneTree()`, -1 if absent. By default an unknown name is created.
  virtual int findNode(const std::string& name) {
    const int found = stub_.find(name);
    return found >= 0 ? found : stub_.add(name);
  }
  // `g_pMoveObjectOnPathCallback` (`MoveObjectOnPathWithCollision`, 0x4691b0), asked when the object has bit 2 of +0x5C and is past its
  // first step; `delta` = target - position. True: the move is blocked this step (nothing placed, path position does not advance).
  virtual bool moveBlocked(const std::string& /*node*/, const formats::Vec3& /*delta*/) { return false; }
  // `FindPersoByHandle`: the character whose model root is this node (nullptr: body animations move the node alone).
  virtual Perso* persoOfNode(int /*node*/) { return nullptr; }
  // `SetCollisionEntryPosition(Perso+0x512, ...)`: the static collision entry of a non-player character follows its position.
  virtual void persoMoved(Perso& /*perso*/) {}
  // Body animation wrote the pose and orientation. In the original the root node points at the `Perso` orientation matrix.
  virtual void persoPosed(Perso& /*perso*/) {}
  // `UpdateObjectSfxEffects` (0x4a4130): effects of body animation `animation` for this frame (`node`: animated root, `delta`: frame
  // displacement, `dt`: `g_flFrameDeltaTime`). False = script error (missing descriptor or node).
  virtual bool updateSfx(size_t /*animation*/, int /*node*/, const formats::Vec3& /*delta*/, float /*frameCount*/, float /*dt*/) { return true; }
  // Sounds: `GetSoundIdAtIndex` (loaded?), `PlaySound3D` (voice, -1: none; empty `node`: no emitter), `FindActiveSoundVoice` (-1: none),
  // `FreeSoundVoice` (false: failure).
  virtual bool soundLoaded(size_t /*wav*/, size_t /*wavCount*/) { return true; }
  virtual int playSound(size_t /*wav*/, bool /*loop*/, const std::string& /*node*/) { return 0; }
  // `Script_PlaySyncSound`: same call, with distances 0 and 30 for a sound on a node.
  virtual int playSyncSound(size_t wav, bool loop, const std::string& node) { return playSound(wav, loop, node); }
  virtual int findActiveSoundVoice(size_t /*wav*/, const std::string& /*node*/) { return -1; }
  virtual bool freeSoundVoice(int /*voice*/, const std::string& /*node*/) { return true; }

 private:
  SceneNodeTree stub_;
};

// The sequence commands the game's SCX files use: path move, body animation (relative or not), scale, wait, sounds.
// The other dispatched codes (`SetScriptActiveCameraByName`, `InterpolateCameras`, `AnimationFromExternalScene`, `MorphObject`,
// `SwapObject`, `ChainObjects`, `MorphPaletteSprite`, `SendMessage`) appear in no file and do nothing.
class SceneScripts : public ScriptHandlers {
 public:
  explicit SceneScripts(ScriptEffects* effects = nullptr) : effects_(effects ? effects : &defaultEffects_) {}

  void reinit(formats::Scx& scene, formats::ScxObject& object, formats::ScxCommand& command) override;
  uint8_t play(formats::Scx& scene, formats::ScxObject& object, formats::ScxCommand& command, float dt) override;

  // Script errors (`ReportScriptError`) since creation: out-of-table references, missing nodes or files.
  const std::vector<std::string>& errors() const { return errors_; }

 private:
  struct Ctx;
  uint8_t wait(Ctx&);
  uint8_t move(Ctx&);
  uint8_t bodyAnimation(Ctx&, bool relative);
  uint8_t scale(Ctx&, char axis);
  void playSound(Ctx&);
  uint8_t playSyncSound(Ctx&);
  void stopSound(Ctx&);

  ScriptEffects defaultEffects_;
  ScriptEffects* effects_;
  std::vector<std::string> errors_;
};

// Command effects wired to the scene graph: `g_pCurrentScene` / `g_pOtherScene` are `SceneGraph::currentScene` / `otherScene`, their
// nodes those of the loaded decors (`Entry::nodes`); an entry without one falls back to the stub nodes. Sounds use the current
// scene's WAV table through `GameAudio`.
class SceneGraphEffects : public ScriptEffects {
 public:
  // The graph is created with the command handlers, which point to these effects, so it is attached afterwards.
  void attach(SceneGraph& graph) { graph_ = &graph; }
  void attachPersos(PersoSystem& persos) { persos_ = &persos; }
  void attachEffects(EffectSystem& effects) { effects_ = &effects; }
  void attachAudio(GameAudio& audio) { audio_ = &audio; }
  // Player sweep for `MoveObjectOnPathWithCollision`; without physics no move is blocked.
  void attachPhysics(CharacterPhysics& physics) { physics_ = &physics; }
  // `PersoMeleeAttack(victim, damage, direction)` (0x423b10): called with damage -1 (combat reset) when the object hitting the
  // player has flag 8.
  std::function<int(int, int, const float*)> meleeAttack;
  bool moveBlocked(const std::string& node, const formats::Vec3& delta) override;
  // Steps blocked by the callback since creation (diagnostics).
  size_t blockedMoves = 0;
  // `Script_PlaySound` / `Script_PlaySyncSound` / `Script_StopSound`: entry `wav` of the CURRENT scene's table. With an emitter node,
  // `PlaySound3D` gets the node position (`*node + 0x24`), zero velocity, distances 78 and 1170, and the node as owner.
  bool soundLoaded(size_t wav, size_t /*wavCount*/) override { return audio_ && graph_ && audio_->soundAt(graph_->currentScene, wav) != GameAudio::kNone; }
  int playSound(size_t wav, bool loop, const std::string& node) override { return play(wav, loop, node, 78.0f, 1170.0f); }
  // `Script_PlaySyncSound` (0x4a14d0): distances 0 and 30.
  int playSyncSound(size_t wav, bool loop, const std::string& node) override { return play(wav, loop, node, 0.0f, 30.0f); }
  int findActiveSoundVoice(size_t wav, const std::string& node) override {
    if (!audio_ || !graph_) return -1;
    const int index = node.empty() ? -1 : findNode(node);
    return audio_->device().findVoice(audio_->soundAt(graph_->currentScene, wav), node.empty() ? 0 : owner(index));
  }
  bool freeSoundVoice(int voice, const std::string& /*node*/) override { return audio_ && audio_->device().freeVoice(voice); }
  bool updateSfx(size_t animation, int node, const formats::Vec3& delta, float frameCount, float dt) override;
  Perso* persoOfNode(int node) override {
    if (!graph_ || !persos_) return nullptr;
    const int slot = persos_->findByHandle(graph_->findEntry(graph_->currentScene), node);
    return slot < 0 ? nullptr : &persos_->at(slot);
  }
  void persoPosed(Perso& perso) override {
    if (persos_) persos_->syncPose(perso);
  }
  void persoMoved(Perso& perso) override {
    if (persos_ && &perso != persos_->player()) persos_->collisions.setPosition(perso.collisionEntryId, perso.position);
  }
  SceneNodeTree& sceneTree() override {
    SceneNodeTree* t = tree(graph_ ? graph_->currentScene : kNoArea);
    return t ? *t : ScriptEffects::sceneTree();
  }
  SceneNodeTree* otherSceneTree() override { return graph_ ? tree(graph_->otherScene) : nullptr; }
  int findNode(const std::string& name) override {
    SceneNodeTree* t = graph_ ? tree(graph_->currentScene) : nullptr;
    return t ? t->find(name) : ScriptEffects::findNode(name);
  }

 private:
  SceneNodeTree* tree(uint32_t area) {
    const int index = graph_->findEntry(area);
    return index >= 0 && graph_->entryNodes(index).size() > 0 ? &graph_->entryNodes(index) : nullptr;  // a decor or characters
  }
  int play(size_t wav, bool loop, const std::string& node, float minDistance, float maxDistance) {
    if (!audio_ || !graph_) return -1;
    const uint16_t sound = audio_->soundAt(graph_->currentScene, wav);
    if (node.empty()) return audio_->play(sound, loop, nullptr, 0, 0, 0);
    const int index = findNode(node);
    if (index < 0) return -1;
    const formats::Vec3& p = sceneTree().position(index);
    const std::array<float, 3> position = {p[0], p[1], p[2]};
    return audio_->play(sound, loop, &position, minDistance, maxDistance, owner(index));
  }
  // Owner of a voice played on a node (the original passes the node address): area and node index, never zero.
  uint32_t owner(int node) const { return (graph_->currentScene & 0xFFFFu) << 16 | (static_cast<uint32_t>(node + 1) & 0xFFFFu); }
  SceneGraph* graph_ = nullptr;
  PersoSystem* persos_ = nullptr;
  EffectSystem* effects_ = nullptr;
  GameAudio* audio_ = nullptr;
  CharacterPhysics* physics_ = nullptr;
};

}  // namespace omikron::game
