#include "game/perso.h"

#include <optional>

#include <bit>
#include <cctype>
#include <cfloat>
#include <cmath>

#include "core/orig_addr.h"
#include "game/animation_math.h"

namespace omikron::game {

Result<std::shared_ptr<const formats::ThreeDoModel>> GamePersoModelSource::model(const std::string& fileName) {
  std::string key;
  for (char c : fileName) key += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  std::erase_if(cache_, [](const auto& e) { return e.second.expired(); });
  for (const auto& [name, model] : cache_) {
    if (name == key) return model.lock();
  }
  auto bytes = files_.read("MESHES/PERSOS/" + fileName);
  if (!bytes.ok()) return fail(bytes.error());
  auto parsed = formats::parseThreeDo(bytes.value());
  if (!parsed.ok()) return fail(fileName + ": " + parsed.error());
  parsed.value().path = "PERSOS/" + fileName;
  auto shared = std::make_shared<const formats::ThreeDoModel>(std::move(parsed.value()));
  cache_.emplace_back(key, shared);
  return shared;
}

// The entry whose scene heads the chain (`g_pActiveScene`), else the first occupied one.
int PersoSystem::headEntry() const {
  const int head = graph_.activeEntry();
  if (head >= 0) return head;
  for (int i = 0; i < 2; ++i) {
    if (graph_.entry(i).state != 0) return i;
  }
  return -1;
}

// The original compares each slot's +8 word (the root node) with the handle and requires +0x51B non-zero; a node handle here
// is (pool entry, index).
int PersoSystem::findByHandle(int entry, int node) const {
  ORIG_ADDR(0x0041c300);  // FindPersoByHandle
  for (int i = 0; i < kCount; ++i) {
    const Perso& p = persos_[static_cast<size_t>(i)];
    if (p.active != 0 && p.homeEntry == entry && p.root == node) return i;
  }
  return -1;
}

// First the active character's record copy in the scenario state (`g_pActiveScenario`, +0x3C), which answers its own id or -1
// (decoded on each call, without the "Signs" and "Interests" texts). Then, for each occupied area slot: the area's record
// table, then its linked scene's.
formats::ScenePerso* PersoSystem::findFiche(int16_t persoId) {
  ORIG_ADDR(0x0040b190);  // FindPersoById
  if (scenario_.activePersoId() == persoId || persoId == -1) {
    activeFiche_ = formats::decodePersoFields(scenario_.activePersoRecord());
    return &activeFiche_;
  }
  for (int i = 0; i < kSceneSlotCount; ++i) {
    const SceneSlots::Slot& s = slots_.slot(i);
    if (s.areaId == kNoArea) continue;
    if (s.area) {
      for (formats::ScenePerso& f : s.area->persos) {
        if (f.id == persoId) return &f;
      }
    }
    if (s.linkedSceneId >= 0 && s.linkedScene) {
      for (formats::ScenePerso& f : s.linkedScene->persos) {
        if (f.id == persoId) return &f;
      }
    }
  }
  return nullptr;
}

std::span<uint8_t> PersoSystem::ficheBytes(int16_t persoId) {
  ORIG_ADDR(0x0040b190);  // FindPersoById
  if (scenario_.activePersoId() == persoId || persoId == -1) return scenario_.activePersoRecordMutable();
  formats::ScenePerso* fiche = findFiche(persoId);
  return fiche ? std::span<uint8_t>(fiche->raw) : std::span<uint8_t>();
}

// With `SetObjectSubtreeInvisible` (0x436f20) / `ClearObjectSubtreeInvisible` (0x436f50) and their callbacks `SetObjectInvisibleFlag`
// (0x436f40) / `ClearObjectInvisibleFlag` (0x436f70). Bit 0x2 is in the 0x800043 mask of `CullAndRenderSceneObjects`.
void PersoSystem::setModelSkipsRender(int slot, bool hidden) {
  ORIG_ADDR(0x0041ced0);  // SetPersoModelRootInvisible
  const Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.root < 0 || p.homeEntry < 0) return;
  SceneNodeTree& nodes = tree(p.homeEntry);
  nodes.walkSubtree(p.root, [&](int n) {
    uint32_t& flags = nodes.node(n).flags;
    flags = hidden ? (flags | 2u) : (flags & ~2u);
  });
}

// Callbacks `SetObjectInvisibleUnlessPinned` (0x436d00) / `ClearObjectInvisibleUnlessPinned` (0x436d40). Called on `Perso+0x08` when
// entering Shooting (`InitializeTagSpawnScene`, `RestoreTagSpawnCamera`, `UpdatePersoObject`, `UpdatePlayerCharacter`) and leaving it
// (`ResetCombatSceneState`, `EndFightScene`, `ResetAllPersoCombat`).
void PersoSystem::setModelHiddenUnlessPinned(int slot, bool hidden) {
  ORIG_ADDR(0x00436ce0);  // HideObjectSubtreeUnlessPinned
  ORIG_ADDR(0x00436d20);  // RevealObjectSubtreeUnlessPinned
  const Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.root < 0 || p.homeEntry < 0) return;
  SceneNodeTree& nodes = tree(p.homeEntry);
  nodes.walkSubtree(p.root, [&](int n) {
    uint32_t& flags = nodes.node(n).flags;
    if ((flags & 0x200000u) == 0) flags = hidden ? (flags | 2u) : (flags & ~2u);
  });
}

// Mode 8 (callbacks `SetObjectHiddenFlag` / `ClearObjectHiddenFlag` via `WalkObjectSubtree`). On the `Perso+0x08` model only
// `EnterSliderInterfaceMode` (0x46b7f0) and `StartCameraFollow` (0x457030) hide, `SeatPlayerInSlider` (0x468fa0) and
// `CallSliderToPosition` (0x452570) restore; other callers target the `Perso+0x50` shadow (mode 4), decors or path-moved objects.
void PersoSystem::setModelRenderSuppressed(int slot, bool hidden) {
  ORIG_ADDR(0x00436e70);  // SuppressObjectRendering
  ORIG_ADDR(0x00436ed0);  // RestoreObjectRendering
  if (slot < 0 || static_cast<size_t>(slot) >= persos_.size()) return;
  const Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.root < 0 || p.homeEntry < 0) return;
  SceneNodeTree& nodes = tree(p.homeEntry);
  nodes.walkSubtree(p.root, [&](int n) {
    uint32_t& flags = nodes.node(n).flags;
    flags = hidden ? (flags | 0x40u) : (flags & ~0x40u);
  });
}

const formats::ScenePerso* PersoSystem::findFicheConst(int16_t persoId) const { return const_cast<PersoSystem*>(this)->findFiche(persoId); }

// The model in entry `pool`'s node pool: its own scene, its root (the top-level node with the most triangles and quads) and the
// named limb nodes (`LoadPersoModel`).
void PersoSystem::installNodes(Perso& p, int pool, bool reuse) {
  SceneNodeTree& nodes = tree(pool);
  p.homeEntry = pool;
  if (reuse && pool >= 0 && pool < 2 && p.copies[static_cast<size_t>(pool)].scene >= 0) {  // dormant copy; caller restores its state
    const Perso::ModelCopy& copy = p.copies[static_cast<size_t>(pool)];
    p.scene = copy.scene;
    p.root = copy.root;
    p.parts = copy.parts;
    p.fireNodes = copy.fireNodes;
    return;
  }
  p.scene = nodes.addScene(p.model);
  const int top = nodes.sceneTop(p.scene);
  if (top >= 0) {
    const int base = nodes.sceneBase(p.scene);
    const auto geometry = [&](int n) {
      const formats::Node& src = p.model->nodes[static_cast<size_t>(n - base)];
      return src.triangleCount + src.quadCount;
    };
    p.root = top;
    uint32_t best = geometry(top);
    for (int n = nodes.node(top).nextSibling; n >= 0; n = nodes.node(n).nextSibling) {
      if (best < geometry(n)) {
        best = geometry(n);
        p.root = n;
      }
    }
  }
  // `RegisterObjectLight(root)` (0x436f80, called by `LoadPersoModel`): the root enters the lighting grid (`node+0xB4 != -1`); its
  // vertices get the scene ambient color then its lights at render time (`render/cpu_pipeline`).
  if (p.root >= 0) nodes.node(p.root).lit = true;
  static constexpr const char* kPartNames[kPartCount] = {"Visage", "Tete", "Buste", "Epauleg", "Brasd", "Brasg", "Avantd", "Avantg", "Maing", "Maind", "Cuisseg", "Cuissed", "Jambeg", "Jambed", "Piedg", "Piedd", "Ventre"};
  for (int k = 0; k < kPartCount; ++k) p.parts[static_cast<size_t>(k)] = nodes.findSubstring(p.root, kPartNames[k]);
  installFireNodes(p, nodes);
  if (pool >= 0 && pool < 2) p.copies[static_cast<size_t>(pool)] = {p.scene, p.root, p.parts, p.fireNodes};
}

// With `CollectObjectByNameMatch` (0x436e10) and the fire-node loop of `LoadPersoModel` (0x41a9a4 to 0x41aab2). The preorder walk
// of the root (`WalkObjectSubtree`) keeps at most 4 nodes whose FIRST FOUR name bytes are "Tire" (a word compare, not a string
// compare). For each: its subtree is hidden (bit 0x2), the aim node is found by `FindObjectByNameSubstring` with bytes 0 and 2 of
// the name set to 'V' and 's' ("Tire000001" -> "Vise000001"), both subtrees are hidden and the fire direction is
// `(Tire - Vise) / |Tire - Vise|` on the object positions (+0x24), differences stored as floats, x87 root (here double).
// Deviation: without an aim node the original dereferences null; we log an error.
void PersoSystem::installFireNodes(Perso& p, SceneNodeTree& nodes) {
  ORIG_ADDR(0x00436dd0);  // CollectObjectNodesByName
  p.fireNodes.fill(-1);
  if (p.root < 0) return;
  size_t count = 0;
  nodes.walkSubtree(p.root, [&](int n) {
    const std::string& name = nodes.node(n).name;
    if (count < p.fireNodes.size() && name.size() >= 4 && name.compare(0, 4, "Tire") == 0) p.fireNodes[count++] = n;
  });
  const auto hide = [&](int root) {
    nodes.walkSubtree(root, [&](int n) { nodes.node(n).flags |= 2u; });
  };
  for (size_t i = 0; i < count; ++i) {
    const int fire = p.fireNodes[i];
    hide(fire);
    std::string aimName = nodes.node(fire).name;
    aimName[0] = 'V';
    aimName[2] = 's';
    const int aim = nodes.findSubstring(p.root, aimName);
    if (aim < 0) {
      fail("LoadPersoModel: fire node \"" + nodes.node(fire).name + "\" has no \"" + aimName + "\" node");
      continue;
    }
    hide(aim);
    const formats::Vec3& a = nodes.position(fire);
    const formats::Vec3& b = nodes.position(aim);
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    const auto length = static_cast<float>(std::sqrt(static_cast<double>(dx) * dx + static_cast<double>(dy) * dy + static_cast<double>(dz) * dz));
    p.fireDirections[i] = {dx / length, dy / length, dz / length};
  }
}

// Shadow, lights and rendering are not ported ("Tire" nodes: `installFireNodes`). Named limbs: `FindObjectByNameSubstring`, the
// last matching node of the subtree. Root: first top-level node with the most triangles + quads. The contact spheres give the
// vertical extent (y +/- radius). Deviation: the original clones a model already loaded for another slot; here each slot has its
// own node copy and `cloned` records it.
bool PersoSystem::load(int slot, const std::string& fileName, int entry) {
  ORIG_ADDR(0x0041a730);  // LoadPersoModel
  if (slot < 0 || slot >= kCount) {
    fail("Perso: slot " + std::to_string(slot) + " out of range");
    return false;
  }
  const int pool = entry >= 0 ? entry : headEntry();
  if (pool < 0) {
    fail("Perso: " + fileName + ": no scene entry to receive the model");
    return false;
  }
  auto model = models_.model(fileName);
  if (!model.ok()) {
    fail("Perso: " + fileName + ": " + model.error());
    return false;
  }
  Perso& p = persos_[static_cast<size_t>(slot)];
  p = Perso();
  p.model = model.value();
  for (int i = 0; i < kCount; ++i) {
    if (i != slot && persos_[static_cast<size_t>(i)].active != 0 && persos_[static_cast<size_t>(i)].model == p.model) p.cloned = true;
  }
  installNodes(p, pool);
  p.entry = entry;
  p.gravity = std::bit_cast<float>(uint32_t{0x414dc637});
  p.clamp = FLT_MAX;
  p.unk1c0 = 2.0f;
  float lo = FLT_MAX, hi = -FLT_MAX;
  for (const formats::TouchSphere& s : p.model->touchSpheres) {
    if (hi < s.y + s.radius) hi = s.y + s.radius;
    if (s.y - s.radius < lo) lo = s.y - s.radius;
  }
  p.boundMin = lo;
  p.boundMax = hi;
  p.anim = std::make_unique<AnimationState>(*p.model);
  p.id = slots_.persoSlotIds[static_cast<size_t>(slot)];
  p.active = 1;
  return true;
}

void PersoSystem::offsetNode(int slot, const formats::Vec3& delta) {
  const Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.root >= 0) tree(p.homeEntry).offsetPosition(p.root, delta);
}

void PersoSystem::setNodePosition(int slot, const formats::Vec3& position) {
  const Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.root >= 0) tree(p.homeEntry).setWorldPosition(p.root, position);
}

formats::Vec3 PersoSystem::nodePosition(int slot) {
  const Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.root < 0) return {0, 0, 0};
  return tree(p.homeEntry).position(p.root);
}

formats::Vec3 PersoSystem::partPosition(int slot, int part) {
  const Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.root < 0 || part < 0 || part >= kPartCount || p.parts[static_cast<size_t>(part)] < 0) return {0, 0, 0};
  return tree(p.homeEntry).position(p.parts[static_cast<size_t>(part)]);
}

void PersoSystem::clearPartMatrix(int slot, int part) {
  const Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.root < 0 || part < 0 || part >= kPartCount || p.parts[static_cast<size_t>(part)] < 0) return;
  tree(p.homeEntry).node(p.parts[static_cast<size_t>(part)]).hasExternal = false;
}

// `SetObjectWorldMatrix(head, Perso+0x144)`: node+0x9C receives the pointer.
void PersoSystem::pointHeadMatrix(int slot) {
  ORIG_ADDR(0x00437140);  // SetObjectWorldMatrix
  const Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.root < 0 || p.parts[PartTete] < 0) return;
  SceneNode& head = tree(p.homeEntry).node(p.parts[PartTete]);
  head.external = p.headMatrix;
  head.hasExternal = true;
}

// `ResetXForm(head, 4)` (0x437190) and `ApplyToObjectChildren` (0x440c80) on both models, step 8 of `UpdateAllCharacters`
// (0x46877d to 0x4687c3). The target's head is its +0x10 node, checked non-null before anything else.
bool PersoSystem::prepareHeadLook(int slot, int target, HeadLookPose& out) {
  Perso& p = persos_[static_cast<size_t>(slot)];
  if (target < 0 || target >= kCount) return false;
  Perso& t = persos_[static_cast<size_t>(target)];
  if (p.root < 0 || p.parts[PartTete] < 0 || t.root < 0 || t.parts[PartTete] < 0) return false;
  SceneNodeTree& nodes = tree(p.homeEntry);
  const int head = p.parts[PartTete];
  syncPose(p);
  nodes.resetTransform(head, 4);
  if (p.anim) p.anim->pose().setLocalMatrix(static_cast<size_t>(head - nodes.sceneBase(p.scene)), kIdentity3);
  nodes.applyTransforms(p.root);
  if (&t != &p) syncPose(t);
  SceneNodeTree& targetNodes = tree(t.homeEntry);
  targetNodes.applyTransforms(t.root);
  out.headRotation = nodes.node(head).worldRotation;
  out.headPosition = nodes.node(head).renderPosition;
  out.targetHeadPosition = targetNodes.node(t.parts[PartTete]).renderPosition;
  return true;
}

// `ApplyToObjectChildren(Perso+0x08)` (0x440c80) and the fire-node read of `SpawnProjectile` / `AddFireProjectile` (node+0x2C,
// +0x5C, `*(node+0x08)+0x10`; 0x44cec7 to 0x44cee2 and 0x44d6ee to 0x44d70e).
bool PersoSystem::firePose(int slot, int index, bool apply, FirePose& out) {
  if (slot < 0 || slot >= kCount || index < 0 || index >= 4) return false;
  Perso& p = persos_[static_cast<size_t>(slot)];
  const int node = p.fireNodes[static_cast<size_t>(index)];
  if (p.root < 0 || node < 0) return false;
  SceneNodeTree& nodes = tree(p.homeEntry);
  if (apply) {
    syncPose(p);
    nodes.applyTransforms(p.root);
  }
  const SceneNode& n = nodes.node(node);
  out.position = n.renderPosition;
  out.rotation = n.worldRotation;
  out.parentName = n.parent >= 0 ? nodes.node(n.parent).name : std::string();
  return true;
}

// In the original the model nodes hold the animation's local matrices directly and the root points to the `Perso` orientation
// (node+0x9C), so pose and orientation are copied in first (`FollowCharacterPath` 0x466580, `PlaceCharacterAtPosition`): the heading
// read after `GotoTagSceneAddress` is 0, not what the last render left in the node.
Mat3 PersoSystem::rootWorldRotation(int slot) {
  const Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.root < 0) return kIdentity3;
  SceneNodeTree& nodes = tree(p.homeEntry);
  syncPose(p);
  nodes.applyTransforms(p.root);
  return nodes.node(p.root).worldRotation;
}

// Non-players update their static collision entry; the player resets velocity, X rotation, move state and fall.
void PersoSystem::setPosition(int slot, const formats::Vec3& position, float yaw) {
  ORIG_ADDR(0x0041bdf0);  // SetPersoPosition
  Perso& p = persos_[static_cast<size_t>(slot)];
  p.saved = position;
  p.clamp = FLT_MAX;
  p.yaw = yaw;
  p.position = position;
  if (p.root >= 0) tree(p.homeEntry).setWorldPosition(p.root, position);
  if (slot != activeSceneIndex) collisions.setPosition(p.collisionEntryId, position);  // `SetCollisionEntryPosition`
  if (slot == activeSceneIndex) {
    p.rotX = 0;
    p.velocity = {0, 0, 0};
    p.moveState = 0;
    p.fallAccum = p.fallPeak = 0;
  }
  p.worldMatrix = orientationMatrix(p.rotX, p.yaw, p.rotZ);
  if (p.root >= 0) tree(p.homeEntry).applyTransforms(p.root);
}

// `AddMeshEntry` of the mesh buffer. The allocator is not decompiled: first free id assumed (the player gets 0, the duel opponent 1).
int PersoSystem::addRenderMesh() const {
  ORIG_ADDR(0x00443370);  // AddMeshToRenderBuffer
  for (int id = 0;; ++id) {
    bool used = false;
    for (const Perso& p : persos_) used = used || (p.renderMeshId == id && p.active != 0);
    if (!used) return id;
  }
}

// The position becomes the target, height minus `boundMax` (+0x114); the root keeps its offset from the old position. The player
// resets velocity, X rotation, move state, fall and position interpolation (`MdState::positionInterpolating`, in the caller); others
// update their static collision entry. `MoveCharacterWithCollision` follows in the caller.
void PersoSystem::placeAtPosition(int slot, const formats::Vec3& target, float angle) {
  ORIG_ADDR(0x0041bf50);  // PlaceCharacterAtPosition
  Perso& p = persos_[static_cast<size_t>(slot)];
  const formats::Vec3 old = p.position;
  const formats::Vec3 pos = {target[0], target[1] - p.boundMax, target[2]};
  p.saved = pos;
  p.clamp = FLT_MAX;
  p.yaw = angle;
  p.position = pos;
  if (p.root >= 0) {
    SceneNodeTree& nodes = tree(p.homeEntry);
    const formats::Vec3 at = nodes.position(p.root);
    nodes.setWorldPosition(p.root, {(at[0] - old[0]) + pos[0], (at[1] - old[1]) + pos[1], (at[2] - old[2]) + pos[2]});
  }
  if (slot != activeSceneIndex) {
    collisions.setPosition(p.collisionEntryId, pos);
  } else {
    p.velocity = {0, 0, 0};
    p.rotX = 0;
    p.moveState = 0;
    p.fallAccum = p.fallPeak = 0;
  }
  p.worldMatrix = orientationMatrix(p.rotX, p.yaw, p.rotZ);
  if (p.root >= 0) tree(p.homeEntry).applyTransforms(p.root);
}

// Its handler's name (`ResetTagPlayerMovement`) is misleading: it snaps the player back onto its model.
void PersoSystem::resetMovement(int slot) {
  ORIG_ADDR(0x0041c140);  // ResetCharacterMovementState
  Perso& p = persos_[static_cast<size_t>(slot)];
  const formats::Vec3 at = nodePosition(slot);
  p.position = at;
  p.saved = at;
  p.clamp = FLT_MAX;
  p.rotX = 0;
  p.velocity = {0, 0, 0};
  p.moveState = 0;
  p.fallAccum = p.fallPeak = 0;
  p.worldMatrix = orientationMatrix(p.rotX, p.yaw, p.rotZ);
  if (p.root >= 0) tree(p.homeEntry).applyTransforms(p.root);
}

// The original's animation writes local matrices into the model nodes (`obj+0x38`) and the root points to the `Perso` orientation
// (`SetObjectWorldMatrix`). The engine keeps the pose apart (`SkeletonPose`) and copies it into the nodes before each world-matrix
// update (duel, fall, swim) and, here, before a render.
void PersoSystem::prepareRender() {
  for (int slot = 0; slot < kCount; ++slot) {
    const Perso& p = persos_[static_cast<size_t>(slot)];
    if (p.active == 2 && p.root >= 0) syncPose(p);
  }
}

// The stream's pose stays in the nodes when it stops: `StopSecondaryAudioStream` leaves the local matrices (`obj + 0x38`) written by
// `UpdateMusicStream`, and a character in state 0 is animated by nothing (`UpdateAllCharacters`), so it keeps the stream's last pose
// instead of snapping to its animation. The engine keeps the animation pose apart, so the stream pose is copied into it.
void PersoSystem::setSpeechPose(int slot, std::shared_ptr<const formats::AnimBank> bank) {
  if (!bank && speechBank_ && speechSlot_ >= 0) {
    Perso& p = persos_[static_cast<size_t>(speechSlot_)];
    if (p.anim) p.anim->pose().applyFrame(*speechBank_, 1.0f);
  }
  speechSlot_ = bank ? slot : -1;
  speechBank_ = std::move(bank);
}

void PersoSystem::syncPose(const Perso& p) {
  if (p.root < 0) return;
  SceneNodeTree& nodes = tree(p.homeEntry);
  if (p.parts[PartTete] >= 0) {  // the head pointer (`pointHeadMatrix`) sees the current matrix
    SceneNode& head = nodes.node(p.parts[PartTete]);
    if (head.hasExternal) head.external = p.headMatrix;
  }
  if (!p.anim) return;
  const int base = nodes.sceneBase(p.scene);
  const std::vector<Mat3>* matrices = &p.anim->pose().localMatrices();
  std::optional<SkeletonPose> speaking;
  if (speechBank_ && speechSlot_ >= 0 && &p == &persos_[static_cast<size_t>(speechSlot_)]) {  // speech stream pose overrides the animation
    speaking.emplace(p.anim->pose());
    speaking->applyFrame(*speechBank_, 1.0f);
    matrices = &speaking->localMatrices();
  }
  const std::vector<Mat3>& local = *matrices;
  for (size_t i = 0; i < local.size(); ++i) nodes.node(base + static_cast<int>(i)).localRotation = local[i];
  SceneNode& root = nodes.node(p.root);
  root.external = p.rootMatrix();
  root.hasExternal = true;
}

// Static collision, shadow and rendering not ported. Links to the character's entry's scene; without one, the chain head's, which
// becomes its entry.
bool PersoSystem::attach(int slot) {
  ORIG_ADDR(0x0041cca0);  // AttachPersoToAreaScene
  Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.root < 0) return false;
  SceneNodeTree& nodes = tree(p.homeEntry);
  if (p.collisionId == -1 && p.collisionEntryId == -1) p.collisionEntryId = static_cast<int16_t>(collisions.addStatic(slot + 1, p.position));
  nodes.detach(p.root);
  int target = p.entry >= 0 ? p.entry : headEntry();
  if (target != p.homeEntry) {
    fail("Perso: " + std::to_string(slot) + ": target scene is not its model's");
    target = p.homeEntry;
  }
  nodes.link(p.root, 0, -1);
  p.entry = target;
  p.active = 2;
  return true;
}

void PersoSystem::detachFromScene(int slot) {
  ORIG_ADDR(0x0041cdd0);  // DetachPersoFromAreaScene
  Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.root < 0) return;
  SceneNodeTree& nodes = tree(p.homeEntry);
  if (p.collisionEntryId != -1) {
    collisions.remove(slot + 1);  // `RemoveStaticCollision`
    p.collisionEntryId = -1;
  }
  nodes.detach(p.root);
  nodes.link(p.root, p.scene, -1);
  p.active = 1;
}

// Not ported: camera bindings, duel, shared animation banks, shadow, stopping fire. Unloading the player leaves no player
// (`LoadAndActivateSceneByIndex(-1)`, collision part only). Deviation: the model's nodes stay in the pool; the original frees the
// model's scene once no character uses it.
void PersoSystem::unload(int slot) {
  ORIG_ADDR(0x0041ad60);  // UnloadPersoScene
  Perso& p = persos_[static_cast<size_t>(slot)];
  if (activeSceneIndex == slot) activate(-1);
  if (p.collisionEntryId != -1) collisions.remove(slot + 1);
  if (p.root >= 0 && p.homeEntry >= 0) {
    SceneNodeTree& nodes = tree(p.homeEntry);
    nodes.detach(p.root);
    nodes.link(p.root, p.scene, -1);
  }
  p = Perso();
}

void PersoSystem::resetScript(int slot) {
  Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.scriptObject >= 0) graph_.resetObject(p.scriptObject, p.scriptArea);
  clearScript(p);
}

int PersoSystem::scriptInstructionCount(const Perso& p) const {
  if (p.scriptObject < 0) return -1;
  const formats::ScxObject* object = const_cast<SceneGraph&>(graph_).findObject(p.scriptObject, p.scriptArea);
  return object ? object->layer : -1;
}

// The previous object is reset (`ResetSceneObjectFlags`); the new one targets the model root (`SceneGraph::bindObjectToNode`) and
// becomes its script (+0xAC). The player's inputs are neutralized (`SetPersoControlHidden(slot, 0)`). A character not already
// ScriptControlled saves its state in +0x198; the player is then shown (bit 0x2 cleared on the subtree except 0x200000 nodes).
// The player loses velocity, fall and move state; the matrix is rebuilt from the angles. `tableSlot` is -1 for 0x3B and 0x5A;
// 0x2E passes its context slot, registering the object in the scene object table, whose context resumes when it ends.
bool PersoSystem::swapSceneObject(int slot, int32_t objectId, int32_t areaId, int tableSlot) {
  ORIG_ADDR(0x0041ba80);  // SwapSceneObject
  if (slot < 0 || slot >= kCount || persos_[static_cast<size_t>(slot)].active == 0 || persos_[static_cast<size_t>(slot)].root < 0) {
    fail("SwapSceneObject: character in slot " + std::to_string(slot) + " is not loaded");
    return false;
  }
  Perso& p = persos_[static_cast<size_t>(slot)];
  const bool isPlayer = slot == activeSceneIndex;
  resetScript(slot);
  const int target = graph_.findEntry(static_cast<uint32_t>(areaId));
  if (target != p.homeEntry) {
    if (target < 0 || graph_.entry(target).state == 0 || p.root < 0) {
      fail("SwapSceneObject: no scene for area " + std::to_string(areaId) + " (character " + std::to_string(slot) + "'s model is in entry " + std::to_string(p.homeEntry) + "'s node pool)");
      return false;
    }
    moveModel(slot, target, false);  // the area's scripted scene addresses nodes of its own pool
  }
  formats::ScxObject* object = graph_.bindObjectToNode(objectId, areaId, p.root, tableSlot);
  if (!object) return false;
  p.scriptArea = areaId;
  p.scriptObject = object->id;
  if (isPlayer && p.control) p.control->setHiddenArgument(false);
  SceneNodeTree& nodes = tree(p.homeEntry);
  if (p.state != PersoState::ScriptControlled) {
    p.prevState = p.state;
    if (isPlayer) {
      nodes.walkSubtree(p.root, [&](int n) {  // FUN_00436d40
        uint32_t& flags = nodes.node(n).flags;
        if ((flags & 0x200000u) == 0) flags &= ~2u;
      });
    }
    p.state = PersoState::ScriptControlled;
  }
  if (isPlayer) {
    p.rotX = 0;
    p.velocity = {0, 0, 0};
    p.moveState = 0;
    p.fallAccum = p.fallPeak = 0;
  }
  p.worldMatrix = orientationMatrix(p.rotX, p.yaw, p.rotZ);
  nodes.applyTransforms(p.root);
  return true;
}

// Collision and state only. The old player goes Idle (0), the new one Active (1). The old player loses its collision object
// (+0x510 = -1); the new one loses its static entry (+0x512 = -1) and gets an object. The original refuses (returns 0) a free slot,
// one without an animation bank or one in a duel: only the first case is reproduced.
// The body left behind turns translucent: `ApplyObjectRenderFlags(root, 0x10C, 8)` on its whole model (0x100 alone without additive
// blending, always available here), i.e. node flags 0x1000 (transparent), 0x2000 (additive) and 0x08000000 (animated colors); the
// new player loses them (`ClearObjectRenderFlags`). Not ported: the `Perso+0x50` node (linked/unlinked, rendering restored/suppressed).
void PersoSystem::activate(int slot) {
  ORIG_ADDR(0x00419e10);  // LoadAndActivateSceneByIndex
  constexpr uint32_t kLeftBodyFlags = 0x1000u | 0x2000u | 0x08000000u;
  const auto setModelFlags = [&](const Perso& p, bool set) {
    if (p.homeEntry < 0 || p.root < 0) return;
    SceneNodeTree& nodes = tree(p.homeEntry);
    nodes.walkSubtree(p.root, [&](int n) {
      if (set) nodes.node(n).flags |= kLeftBodyFlags;
      else nodes.node(n).flags &= ~kLeftBodyFlags;
    });
  };
  if (activeSceneIndex != -1) {
    Perso& old = persos_[static_cast<size_t>(activeSceneIndex)];
    setModelFlags(old, true);
    if (polygons) polygons->resetCulling(old.polygonRow);  // `ResetScenePolygonCulling` (0x431c70)
    old.polygonRow = -1;
    old.controlSlot = -1;  // `ReleasePersoControlSlot`: motion graph freed (the bank is reloaded if it becomes the player again)
    old.control.reset();
    old.controlHost.reset();
    collisions.removeObject(old.collisionId);
    old.collisionId = -1;
    old.renderMeshId = -1;  // `ClearMeshFromRenderBuffer`
    old.state = PersoState::Idle;  // `Perso+0x194 = 0` (`DAT_00910834`)
    resetScript(activeSceneIndex);
    activeSceneIndex = -1;
  }
  if (slot < 0 || slot >= kCount) return;
  Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.active == 0) return;
  if (polygons) polygons->registerOwner(static_cast<uint32_t>(slot) + 1, p.polygonRow);  // `RegisterPolygonOwnerSlot` (0x431ba0), owner = model root
  if (p.collisionEntryId != -1) {
    collisions.remove(slot + 1);
    p.collisionEntryId = -1;
  }
  p.collisionId = static_cast<int16_t>(collisions.addObject(slot + 1));
  p.renderMeshId = static_cast<int16_t>(addRenderMesh());  // `AddMeshToRenderBuffer`
  p.state = PersoState::Active;  // `Perso+0x194 = 1`
  activeSceneIndex = slot;
  resetScript(slot);
  setModelFlags(p, false);
}

// `SortAndCullPolygons` (0x431d40) reads `*(float *)(*owner + 0x58)`. The row owner is `g_pPersoModelRoots[slot]`, the root
// `SceneNode`, whose first word is the `.3DO` object; its +0x58 is the node's local bounding-sphere radius, a model constant.
float PersoSystem::polygonRadius(int slot) {
  const Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.root < 0) return 0;
  const SceneNodeTree::Geometry g = tree(p.homeEntry).geometry(p.root);
  return g.source ? g.source->boundsRadius : 0;
}

// For each spawn: first free `g_nPersoSlotIds` slot (stored in the spawn), record (`FindPersoById`), `<model>.3DO` load, placement,
// and scene link when the spawn's scenario bit is set. Deviation: the original writes out of bounds when all 100 slots are taken or
// the record is missing; here an error is logged and the spawn skipped.
void PersoSystem::instantiateSpawns(uint32_t areaId, std::vector<formats::SceneSpawn>& spawns) {
  ORIG_ADDR(0x0040bb90);  // InstantiateScenePersoModels
  const int entry = areaId == kNoArea ? -1 : graph_.findEntry(areaId);
  for (formats::SceneSpawn& sp : spawns) {
    int slot = -1;
    for (int i = 0; i < kCount; ++i) {
      if (slots_.persoSlotIds[static_cast<size_t>(i)] == -1) {
        slot = i;
        break;
      }
    }
    sp.slot = static_cast<int16_t>(slot);
    if (slot < 0) {
      fail("Perso: " + std::to_string(sp.persoId) + ": no free slot");
      continue;
    }
    slots_.persoSlotIds[static_cast<size_t>(slot)] = sp.persoId;
    formats::ScenePerso* fiche = findFiche(sp.persoId);
    if (!fiche) {
      fail("Perso: " + std::to_string(sp.persoId) + ": record not found");
      continue;
    }
    if (!load(slot, fiche->model + ".3DO", entry)) continue;
    setPosition(slot, {static_cast<float>(sp.position[0]), static_cast<float>(sp.position[1]), static_cast<float>(sp.position[2])}, static_cast<float>(sp.angle));
    auto bit = scenario_.readScenarioFlagBit(sp.flagBit);
    if (bit.ok() && bit.value() != 0) attach(slot);
    fiche->runtimeSlot = -1;
  }
}

void PersoSystem::instantiate(uint32_t areaId, int32_t linkedSceneId, bool includeArea) {
  if (includeArea) {
    if (formats::Area* area = slots_.areaRecord(areaId)) instantiateSpawns(areaId, area->spawns);
  }
  if (linkedSceneId != -1) {
    if (formats::Scene* scene = slots_.linkedSceneRecord(linkedSceneId)) instantiateSpawns(areaId, scene->spawns);
  }
}

void PersoSystem::instantiateSlot(int slot, uint32_t areaId) {
  const SceneSlots::Slot& s = slots_.slot(slot);
  instantiate(areaId, s.linkedSceneId, true);
}

// Characters of spawns with a slot, except the player (`g_nActiveSceneIndex`), are unloaded and their slot freed.
void PersoSystem::unloadSpawns(const std::vector<formats::SceneSpawn>& spawns) {
  ORIG_ADDR(0x0040bec0);  // UnloadScenePersos
  for (const formats::SceneSpawn& sp : spawns) {
    const int slot = sp.slot;
    if (slot == -1 || slot == activeSceneIndex || slot < 0 || slot >= kCount) continue;
    unload(slot);
    slots_.persoSlotIds[static_cast<size_t>(slot)] = -1;
  }
}

void PersoSystem::unloadScene(uint32_t areaId, int32_t linkedSceneId, bool includeArea) {
  if (includeArea && areaId != kNoArea) {
    if (formats::Area* area = slots_.areaRecord(areaId)) unloadSpawns(area->spawns);
  }
  if (linkedSceneId != -1) {
    if (formats::Scene* scene = slots_.linkedSceneRecord(linkedSceneId)) unloadSpawns(scene->spawns);
  }
}

}  // namespace omikron::game

namespace omikron::game {

// `slot`'s model changes node pool: entry `dest` gets a fresh copy at the character's position and orientation, linked as the old
// one was (the character's scene entry does not change). In the original a model is a separate scene that any area's scripts address
// by pointer; here a scene object's node handles belong to its area's tree, so the model must live there.
// `freed`: the old pool goes away with its entry (nothing to undo). `keepNodeState`: the original's model does not change across
// scenes, so the copy takes each old node's state (flags, position, offset, local/world/external matrices, scale, lighting) without
// `syncPose`, which would rewrite local rotations from the pose and change what the game reads on the root; links are the new pool's.
void PersoSystem::moveModel(int slot, int dest, bool freed, bool keepNodeState) {
  Perso& p = persos_[static_cast<size_t>(slot)];
  const bool attached = p.active == 2;
  std::vector<SceneNode> state;
  if (!freed && p.homeEntry >= 0 && p.root >= 0) {
    SceneNodeTree& old = tree(p.homeEntry);
    if (keepNodeState) {
      const int base = old.sceneBase(p.scene);
      for (size_t i = 0; i < p.model->nodes.size(); ++i) state.push_back(old.node(base + static_cast<int>(i)));
    }
    old.detach(p.root);
    old.link(p.root, p.scene, -1);  // the model sleeps in the old pool, like an unloaded one
  }
  installNodes(p, dest, keepNodeState);
  SceneNodeTree& nodes = tree(dest);
  if (!state.empty()) {
    const int base = nodes.sceneBase(p.scene);
    for (size_t i = 0; i < state.size(); ++i) {
      SceneNode& n = nodes.node(base + static_cast<int>(i));
      const SceneNode& o = state[i];
      n.flags = o.flags;
      n.position = o.position;
      n.offset = o.offset;
      n.renderPosition = o.renderPosition;
      n.localRotation = o.localRotation;
      n.worldRotation = o.worldRotation;
      n.scale = o.scale;
      n.external = o.external;
      n.hasExternal = o.hasExternal;
      n.lit = o.lit;
    }
  } else {
    nodes.setWorldPosition(p.root, p.position);
    SceneNode& root = nodes.node(p.root);
    root.external = p.rootMatrix();
    root.hasExternal = true;
  }
  if (attached) {
    nodes.detach(p.root);
    nodes.link(p.root, 0, -1);
  }
  if (state.empty()) syncPose(p);
}

void PersoSystem::reinstallModel(int slot) {
  if (slot < 0 || slot >= kCount) return;
  Perso& p = persos_[static_cast<size_t>(slot)];
  if (p.active == 0 || !p.model || p.root >= 0) return;
  const int dest = headEntry();
  if (dest < 0) return;
  moveModel(slot, dest, true);
}

void PersoSystem::entryFreed(int entry) {
  for (int slot = 0; slot < kCount; ++slot) {
    Perso& p = persos_[static_cast<size_t>(slot)];
    if (entry >= 0 && entry < 2) p.copies[static_cast<size_t>(entry)] = {};  // the pool goes, with the dormant copies it held
    if (p.active == 0 || !p.model) continue;
    if (p.entry == entry && p.homeEntry != entry) p.entry = -1;  // attached to the freed scene (its nodes are elsewhere)
    if (p.homeEntry != entry || p.root < 0) continue;
    int dest = -1;
    if (p.entry >= 0 && p.entry != entry && graph_.entry(p.entry).state != 0) dest = p.entry;
    for (int i = 0; dest < 0 && i < 2; ++i) {
      if (i != entry && graph_.entry(i).state != 0) dest = i;
    }
    if (dest < 0) {  // no other pool: the nodes are lost with the tree
      p.root = -1;
      p.scene = -1;
      p.parts.fill(-1);
      p.fireNodes.fill(-1);
      p.entry = -1;
      continue;
    }
    const bool attached = p.active == 2;
    moveModel(slot, dest, true);
    p.entry = attached ? dest : -1;
  }
}

}  // namespace omikron::game
