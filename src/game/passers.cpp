#include "game/passers.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/orig_addr.h"
#include "game/animation_math.h"

namespace omikron::game {

namespace {

// Name tables of `LoadPerso3DObject` (0x4c25b8, 0x4c2738, 0x4c28b8, 0x4c2a38; 12 bytes per name: eight of text, four of
// starting quota, 1 for all). Bit k of the area mask picks name k.
const std::vector<std::string> kPshNames = {"PSH_FN", "CMH_FN", "KSH_FN", "PVH_FN", "AMH_FN", "CEM_FN", "KHO_FN", "TEH_FN", "YES_FN", "PSH1_FN", "KSH1_FN", "PVH1_FN"};
const std::vector<std::string> kFshNames = {"FSH_FN", "CWH_FN", "KWH_FN", "VFH_FN", "AN1_FN", "KIL2_FN", "FSH1_FN", "KWH1_FN", "VFH1_FN"};
const std::vector<std::string> kMotorNames = {"moto"};
const std::vector<std::string> kSlideNames = {"sli_fn", "sli_fn"};
// `BuildObjectLodChains` thresholds: float tables at 0x4C8870 (passers: 393.7 = 10 m, 20, 30, 40 m) and 0x4C8860
// (traffic: 20, 30, 40, 50 m).
const float kPasserLodDistances[4] = {393.7007751464844f, 787.4015502929688f, 1181.1024169921875f, 1574.8031005859375f};
const float kTrafficLodDistances[4] = {787.4015502929688f, 1181.1024169921875f, 1574.8031005859375f, 1968.50390625f};

// First names (`g_pPasserNamePrimary` 0x4c88a0, `g_pPasserAltNameTable` 0x4c8920), used in turn.
const char* const kPrimaryNames[] = {"Nicolas", "Gwenaël", "Fabien", "Stephane", "Xavier", "Christophe", "Johny", "Cliff", "Jordan", "Lionel", "Henri", "David", "François", "Michel", "Olivier", "Didier",
                                     "Eric", "Pierre", "Julien", "Gille", "Jean Charles", "KMel", "Franck", "Edouard", "Phillipe", "Dominique", "Jérome", "Yan", "Régis", "Thierry", "Amar", nullptr};
const char* const kAltNames[] = {"Caroline", "Gaëlle", "Salma", "Florence", "Aïcha", "Christelle", "Leïla", "Sophie", "Natalie", "Audrey", "Fanta", "Silvie", "Stephanie", "Hélène", "Sandrine", "Claire",
                                 "Anne", "Sidonie", "Noémie", "Josephine", "Chloé", "Marie", "Sandra", "Charlie", "Charlotte", "Christine", "Julie", "Lucille", "Lucie", "Rose", nullptr};

float f(double v) { return static_cast<float>(v); }

// `BuildBasisMatrix` (0x4427d0): axis `(x, y, z)` normalized, the second vector is the vertical axis projected, the third
// comes from cross products.
Mat3 basisMatrix(float x, float y, float z) {
  double len = std::sqrt(static_cast<double>(z) * z + static_cast<double>(y) * y + static_cast<double>(x) * x);
  if (0.0001 < f(len)) {
    x = f(x / len);
    y = f(y / len);
    z = f(z / len);
  }
  float a4 = f(1.0 - static_cast<double>(y) * y);
  float a8 = f(-(static_cast<double>(y) * x));
  float ac = f(-(static_cast<double>(y) * z));
  len = std::sqrt(static_cast<double>(ac) * ac + static_cast<double>(a4) * a4 + static_cast<double>(a8) * a8);
  if (0.0001 < f(len)) {
    a8 = f(a8 / len);
    a4 = f(a4 / len);
    ac = f(ac / len);
  }
  Mat3 m;
  m[0] = f(-(static_cast<double>(a4) * z - static_cast<double>(ac) * y));
  m[1] = f(static_cast<double>(ac) * x - static_cast<double>(a8) * z);
  m[2] = f(static_cast<double>(a8) * y - static_cast<double>(a4) * x);
  m[3] = a8;
  m[4] = a4;
  m[5] = f(-ac);
  m[6] = x;
  m[7] = y;
  m[8] = f(-z);
  return m;
}

// `TransposeMatrix3x3` (0x4423c0).
Mat3 transpose(const Mat3& m) { return {m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]}; }

}  // namespace

PasserSystem::PasserSystem(const GameFiles& files, PersoModelSource& models, CollisionEntries& collisions) : files_(files), models_(models), collisions_(collisions) {}

int PasserSystem::rand(uint32_t caller) {
  if (randomFn) return randomFn(caller);
  if (random) return random->rand(caller);
  fail("Passers: no random stream");
  return 0;
}

int PasserSystem::passerCount() const {
  int n = 0;
  for (const Passer& p : passers_) n += p.slot >= 0 ? 1 : 0;
  return n;
}

int PasserSystem::trafficCount() const {
  int n = 0;
  for (const TrafficObject& t : traffic_) n += t.slot >= 0 ? 1 : 0;
  return n;
}

// `ANIMS\<name>` replaces the previous bank (character classes are looked up by `GetPersoBankEntry`).
bool PasserSystem::loadAnimationBank(const std::string& name) {
  ORIG_ADDR(0x00434010);  // LoadAnimationBank
  ani_.reset();
  auto bytes = files_.read("ANIMS/" + name);
  if (!bytes.ok()) {
    fail(bytes.error());
    return false;
  }
  auto parsed = formats::parseAni(bytes.value());
  if (!parsed.ok()) {
    fail("ANIMS/" + name + ": " + parsed.error());
    return false;
  }
  ani_ = std::move(parsed.value());
  return true;
}

// A missing class shows "Perso %d non existant dans le .ani" (message box) and returns 0.
const formats::AniClass* PasserSystem::bankClass(int id) {
  ORIG_ADDR(0x00434530);  // GetPersoBankEntry
  const formats::AniClass* c = ani_ ? ani_->findClass(static_cast<uint32_t>(id)) : nullptr;
  if (!c) fail("Passers: character " + std::to_string(id) + " not in the .ani");
  return c;
}

// The `rand() % count` draw only happens if an entry of the type exists.
const formats::AniAnimation* PasserSystem::randomEntry(const formats::AniClass* bank, uint32_t kind) {
  ORIG_ADDR(0x004345e0);  // GetRandomEntryByType
  if (!bank) return nullptr;
  const std::vector<const formats::AniAnimation*> entries = bank->findByKind(kind);
  if (entries.empty()) return nullptr;
  return entries[static_cast<size_t>(rand(kRandListEntry)) % entries.size()];
}

// The block keeps the model (`MESHES\PERSOS\<name>.3do`) and, for `SpawnPasser` and `CreatePasserObject`, the radii of
// the top-level objects (up to four, those whose instance is not taken), from most to fewest triangles plus quads
// (`CollectObjectRoots`: stable descending bubble sort on `+0x44 + +0x48`). Render data of the block (textures, render
// flag 0x400) is not covered.
std::vector<PasserSystem::Skin> PasserSystem::loadSkins(const std::vector<std::string>& names, uint32_t mask, int chainStart, const float* thresholds, uint32_t nodeFlags) {
  ORIG_ADDR(0x004539b0);  // LoadPerso3DObject
  if (probe) probe(0x004539b0);
  std::vector<Skin> out;
  for (size_t bit = 0; bit < 32; ++bit) {
    if (!(mask & (1u << bit)) || bit >= names.size() || names[bit].empty()) continue;
    Skin skin;
    skin.file = names[bit];
    skin.quota = 1;
    auto model = models_.model(names[bit] + ".3DO");
    if (!model.ok()) {
      fail(model.error());
      out.push_back(std::move(skin));
      continue;
    }
    skin.model = model.value();
    if (probe) probe(0x00453a70);  // CollectObjectRoots
    struct Root {
      uint32_t polygons;
      float radius;
      int node;
    };
    std::vector<Root> roots;
    for (size_t k = 0; k < skin.model->nodes.size(); ++k) {
      const formats::Node& n = skin.model->nodes[k];
      if (n.parent < 0 && roots.size() < 4) roots.push_back({n.triangleCount + n.quadCount, n.boundsRadius, static_cast<int>(k)});
    }
    for (size_t i = 0; i + 1 < roots.size(); ++i) {
      for (size_t j = i + 1; j < roots.size(); ++j) {
        if (roots[i].polygons < roots[j].polygons) std::swap(roots[i], roots[j]);
      }
    }
    skin.objects = static_cast<int>(roots.size());
    for (size_t i = 0; i < roots.size(); ++i) {
      skin.radii[i] = roots[i].radius;
      skin.roots[i] = roots[i].node;
    }
    // Instance rendering: the model's node tree, its lit roots (`LightInstance`), the LOD chain (`BuildObjectLodChains`).
    skin.tree = std::make_shared<SceneNodeTree>(skin.model);
    if (!roots.empty()) {
      skin.footLeft = skin.tree->findSubstring(roots[0].node, "Piedg");
      skin.footRight = skin.tree->findSubstring(roots[0].node, "Piedd");
    }
    for (const Root& r : roots) skin.tree->node(r.node).lit = true;
    // `CollectObjectRoots(scene, block, flags)`: `ApplyObjectRenderFlags(node, flags, 8)` on the collected objects;
    // `LoadPerso3DObject` gives 0x400 (node flag 0x04000000: environment map) to the slider table.
    if (nodeFlags != 0)
      for (const Root& r : roots) skin.tree->walkSubtree(r.node, [&](int i) { skin.tree->node(i).flags |= nodeFlags; });
    for (size_t i = static_cast<size_t>(chainStart); i < roots.size(); ++i) skin.chain.push_back({roots[i].node, thresholds[i - static_cast<size_t>(chainStart)]});
    out.push_back(std::move(skin));
  }
  return out;
}

int PasserSystem::allocateSlot() {
  for (int i = 0; i < kSlotCount; ++i) {
    if (!(slots_[static_cast<size_t>(i)].flags & InUse)) return i;
  }
  fail("Passers: no free slot");
  return -1;
}

bool PasserSystem::body(int id, CollisionEntries::Body& out) const {
  const int index = id - kInstanceBase;
  if (index == kSlotCount && saved_) {  // camera object that survived the area (`DAT_00537798`)
    const Slot& s = saved_->slot;
    if (!saved_->skin.model || s.object < 1 || s.object > 4) return false;
    out.radius = saved_->skin.radii[static_cast<size_t>(s.object - 1)];
    out.matrix = &s.matrix;
    out.model = saved_->skin.model.get();
    return true;
  }
  if (index < 0 || static_cast<size_t>(index) >= slots_.size()) return false;
  const Slot& s = slots_[static_cast<size_t>(index)];
  if (!(s.flags & InUse) || !s.skin || !s.skin->model || s.object < 1 || s.object > 4) return false;
  out.radius = s.skin->radii[static_cast<size_t>(s.object - 1)];
  out.matrix = &s.matrix;
  out.model = s.skin->model.get();
  return true;
}

// Freeing the controls of scene entries that had some (`FreePersoControl`) is done by the scene graph before the call
// (`SceneGraph::loadAssets`); the scene entry then marks `+0x6C` (see `SceneGraph`).
bool PasserSystem::loadScenePaths(const std::string& name, uint32_t areaId, const formats::Area& area) {
  ORIG_ADDR(0x0041b420);  // LoadScenePaths
  return loadPersoControlBanks("TRAJECTOIRES/" + name, areaId, area);
}

// Frees the file, traffic objects, passers, halt pool, slot table and list nodes; instance collision entries are removed
// (`DetachObjectFromScene`).
void PasserSystem::freePersoControl() {
  ORIG_ADDR(0x004548c0);  // FreePersoControl
  file_.reset();
  releaseTraffic();
  releasePassers();
  pool_.clear();
  slots_.clear();
  nodes_.clear();
  nodeHeads_.clear();
  pointHeads_.clear();
  laneHeads_.clear();
}

// Collision entries, slots, voices and the camera object copy (`g_pCameraObject` rebuilt on `g_CameraSceneNode`, see
// `saveCameraObject`); scene handles are not modelled.
void PasserSystem::releaseTraffic() {
  ORIG_ADDR(0x004541e0);  // ReleasePasserControlScene
  if (!trafficBuilt_) return;
  for (TrafficObject& t : traffic_) {
    if (t.slot >= 0 && static_cast<size_t>(t.slot) < slots_.size()) {
      Slot& s = slots_[static_cast<size_t>(t.slot)];
      if (s.flags & InUse) {
        collisions_.remove(kInstanceBase + t.slot);
        s.flags &= ~static_cast<uint32_t>(InUse);
      }
    }
  }
  for (TrafficObject& t : traffic_) {
    if (t.voice != -1) {  // `FreeSoundVoice(voice, object)`
      if (freeVoice) freeVoice(t.voice);
      t.voice = -1;
    }
  }
  saveCameraObject();  // the camera object survives the area (`g_CameraSceneNode`)
  for (TrafficObject& t : traffic_) t = TrafficObject();
  slide_.clear();
  motor_.clear();
  trafficBuilt_ = false;
}

// `ReleaseObjectScene` for each of the 200 passers of `g_pPersoBankAlloc`: a taken slot's instance leaves the collision
// table and the slot is freed. Both callers (`LoadPersoControlBanks`, `FreePersoControl`) then reset
// `g_nControlledPersoIndex` to -1 if the passer table existed.
void PasserSystem::releasePassers() {
  ORIG_ADDR(0x00453df0);  // ReleaseObjectScene
  if (!passers_.empty()) controlledPersoIndex_ = -1;
  interactionTarget_ = -1;  // the original keeps a dangling pointer (only `UpdateTargetAnimation` clears it)
  for (Passer& p : passers_) {
    if (p.slot >= 0 && static_cast<size_t>(p.slot) < slots_.size()) {
      Slot& s = slots_[static_cast<size_t>(p.slot)];
      if (s.flags & InUse) {
        collisions_.remove(kInstanceBase + p.slot);
        s.flags &= ~static_cast<uint32_t>(InUse);
      }
    }
  }
  passers_.clear();
  psh_.clear();
  fsh_.clear();
}

// Draw order: `GetRandomEntryByType`, `SpawnPasser`, speed, `CreatePasserObject`. With passers, the controlled character
// is the class-1 one (`ResolveObjectPersoSlot`; in demo mode the original ignores the command and leaves the area id there:
// not covered). Not covered: `BuildObjectLodChains` (render data) and `CreateSoundBuffer` (sliding door noise).
bool PasserSystem::loadPersoControlBanks(const std::string& path, uint32_t areaId, const formats::Area& area) {
  loadShadowMesh();  // `InitShadowScene` loads the shadow once and for all; here, on first need
  ORIG_ADDR(0x00453450);  // LoadPersoControlBanks
  if (probe) probe(0x00453450);
  (void)areaId;
  file_.reset();
  if (probe) probe(0x004541e0);  // only `ReleasePasserControlScene` call (0x00453473); `FreePersoControl` inlines its own
  releaseTraffic();
  releasePassers();
  pool_.clear();
  slots_.clear();
  nodes_.clear();

  auto bytes = files_.read(path);
  if (!bytes.ok()) {
    fail(bytes.error());
    return false;
  }
  auto parsed = formats::parseOpt(bytes.value());
  if (!parsed.ok()) {
    fail(path + ": " + parsed.error());
    return false;
  }
  file_ = std::move(parsed.value());
  const formats::OptFile& opt = *file_;
  nodeHeads_.assign(opt.nodes.size(), -1);
  pointHeads_.assign(opt.points.size(), -1);
  laneHeads_.assign(opt.lanes.size(), -1);
  refCounts_.clear();
  for (const formats::OptRefCount& r : opt.refs) refCounts_.push_back(r.initial);
  eventIds_.clear();
  for (const formats::OptEvent& e : opt.events) eventIds_.push_back(e.id);
  collisionRecord_ = -1;
  collisionTimer_ = 0.0f;
  cameraFollow_ = -1;
  cameraFollowTimer_ = 0.0f;

  // The 240 slots and their list nodes: the free node searched from the start is always the one of the same rank.
  slots_.assign(kSlotCount, Slot());
  nodes_.assign(kSlotCount, ListNode());
  for (int i = 0; i < kSlotCount; ++i) {
    nodes_[static_cast<size_t>(i)] = ListNode{i, -1};
    slots_[static_cast<size_t>(i)].listNode = i;
  }

  if (opt.passersBegin < opt.slidersBegin) {
    controlledPersoIndex_ = resolveObjectPersoSlot ? resolveObjectPersoSlot(1) : -1;  // `ResolveObjectPersoSlot`, {1, ?, area}
    nameIndex_ = 0;
    altNameIndex_ = 0;
    // Men: only if class 1 of the bank has a type 9 animation (this test already draws).
    if (const formats::AniClass* bank = bankClass(1); bank && randomEntry(bank, 9)) {
      psh_ = loadSkins(kPshNames, area.pshBank, 0, kPasserLodDistances);
      // `ScaleAnimFrameCounts` (0x453e80): each model's quota becomes `quota * (100 / sum)` (integer division).
      if (probe) probe(0x00453e80);
      if (probe) probe(0x00453910);  // BuildObjectLodChains: render object data, not covered
      int sum = 0;
      for (const Skin& s : psh_) sum += s.quota;
      for (Skin& s : psh_) s.quota *= sum != 0 ? 100 / sum : 0;
    }
    // Women: `HasPersoBankRandomEntry(2)` (same draw).
    if (probe) probe(0x00453d50);  // HasPersoBankRandomEntry(2)
    if (const formats::AniClass* bank = bankClass(2); bank && randomEntry(bank, 9)) {
      fsh_ = loadSkins(kFshNames, area.fshBank, 0, kPasserLodDistances);
      if (probe) probe(0x00453e80);
      if (probe) probe(0x00453910);
      int sum = 0;
      for (const Skin& s : fsh_) sum += s.quota;
      for (Skin& s : fsh_) s.quota *= sum != 0 ? 100 / sum : 0;
    }
    if (!psh_.empty() || !fsh_.empty()) passers_.assign(kPasserCount, Passer());
    if ((!psh_.empty() || !fsh_.empty()) && opt.passersBegin != 0xFFFFFFFFu) {
      buildPathObjects(static_cast<int>(opt.slidersBegin - opt.passersBegin), static_cast<int>(opt.passersBegin), static_cast<int>(opt.spacing) * (5 - trafficSetting),
                       [this](int i) { return spawnPasser(i); }, 1);
      for (size_t i = 0; i < passers_.size(); ++i) {
        Passer& p = passers_[i];
        if (p.slot < 0) continue;
        Slot& s = slots_[static_cast<size_t>(p.slot)];
        if (!(s.flags & Active)) continue;
        s.matrix = transpose(basisMatrix(s.direction[0], 0.0f, s.direction[2]));
        const float radius = boundingRadius(p);
        const int draw = rand(kRandPasserSpeed);
        const float jitter = f(static_cast<double>(5 - draw % 10) * 0.05 - -1.0);
        const float speed = f(static_cast<double>(jitter) * radius);
        s.width = speed;
        p.animationSpeed = jitter;
        s.speed = speed;
      }
    }
  }
  if (opt.slidersBegin < opt.nodes.size()) {
    slide_ = loadSkins(kSlideNames, static_cast<uint32_t>(static_cast<int32_t>(area.slideBank)) | 1u, 1, kTrafficLodDistances, 0x04000000);
    motor_ = loadSkins(kMotorNames, static_cast<uint32_t>(static_cast<int32_t>(area.motorBank)), 0, kTrafficLodDistances);
    for (TrafficObject& t : traffic_) t = TrafficObject();
    if (!slide_.empty() || !motor_.empty()) {
      trafficBuilt_ = true;
      initializeTrafficScene();
    }
    if (trafficSoundLoaded) trafficSoundLoaded();  // `CreateSoundBuffer("SOUNDS\\sliderm01.wav")`
  }
  pool_.assign(opt.events.size(), Pending());
  return true;
}

// The passer animation's root displacement between frames 1 and `length - 1` (oriented by the slot matrix) is the
// distance covered in one animation cycle; the result is that distance (XZ plane) times 256 per frame.
float PasserSystem::boundingRadius(const Passer& p) const {
  ORIG_ADDR(0x00453d80);  // ComputePersoBoundingRadius
  if (probe) probe(0x00453d80);
  const Slot& s = slots_[static_cast<size_t>(p.slot)];
  if (!p.animation || !p.animation->hasBank) return 0.0f;
  const formats::AnimBank& bank = p.animation->bank;
  const formats::AnimTrack* track = nullptr;
  for (const formats::AnimTrack& t : bank.tracks) {
    if (!t.positionKeys.empty()) {
      track = &t;
      break;
    }
  }
  if (!track) return 0.0f;
  const Vec3 d = interpolateTrackPosition(*track, &s.matrix, 1.0f, f(static_cast<double>(p.frames) - 1.0));
  return f(std::sqrt(static_cast<double>(d[2]) * d[2] + static_cast<double>(d[0]) * d[0]) * 256.0 / p.frames);
}

// Walks each segment's points accumulating length; once the total exceeds `spacing * 39` (0x27), the factory creates an
// object there, oriented along the next segment, at the head of the list of the segment just travelled (the node's list
// for the first point). Only a creation resets the total: it carries over from one segment to the next.
void PasserSystem::buildPathObjects(int count, int firstNode, int spacing, const std::function<int(int)>& factory, int kind) {
  ORIG_ADDR(0x00453b40);  // BuildPathObjects
  if (probe) probe(0x00453b40);
  const formats::OptFile& opt = *file_;
  int made = 0;
  float acc = 0.0f;
  const float threshold = f(static_cast<double>(spacing) * 0x27);
  for (int n = 0; n < count; ++n) {
    const size_t nodeIndex = static_cast<size_t>(firstNode + n);
    formats::OptNode& node = file_->nodes[nodeIndex];
    Vec3 cur = node.position;
    int* head = &nodeHeads_[nodeIndex];
    for (int k = 0; k < static_cast<int8_t>(node.pointCount); ++k) {
      const size_t pointIndex = static_cast<size_t>(node.firstPoint + k);
      const Vec3 v = opt.points[pointIndex].vector;
      const float len = f(std::sqrt(static_cast<double>(v[2]) * v[2] + static_cast<double>(v[1]) * v[1] + static_cast<double>(v[0]) * v[0]));
      if (threshold < acc) {
        const int index = factory(made);
        if (index < 0) return;
        acc = 0.0f;
        Slot& s = slots_[static_cast<size_t>(kind == 1 ? passers_[static_cast<size_t>(index)].slot : traffic_[static_cast<size_t>(index)].slot)];
        s.position = cur;
        s.direction[0] = f(v[0] / len);
        s.direction[2] = f(v[2] / len);
        s.from = cur;
        s.pointIndex = k + 1;
        // Push front: the slot's node becomes the head, the old head its next.
        nodes_[static_cast<size_t>(s.listNode)].next = *head;
        *head = s.listNode;
        s.node = static_cast<int>(nodeIndex);
        s.visual[1] = cur[1];
        s.direction[1] = f(v[1] / len);
        s.remaining = f(static_cast<double>(len) * 256.0);
        s.visual[0] = f(cur[0] - static_cast<double>(f(v[0] / len)) * 117.0);
        s.visual[2] = f(cur[2] - static_cast<double>(f(v[2] / len)) * 117.0);
        if (node.laneCount == 0) node.laneCount = 1;
        pathCounter = (pathCounter + 1) & 0x7FFFFFFFu;
        s.lane = node.laneBase + static_cast<int>(pathCounter % static_cast<uint32_t>(static_cast<int8_t>(node.laneCount)));
        ++made;
        s.flags |= Active;
      }
      acc = f(static_cast<double>(acc) + len);
      cur = {f(static_cast<double>(v[0]) + cur[0]), f(static_cast<double>(v[1]) + cur[1]), f(static_cast<double>(v[2]) + cur[2])};
      head = &pointHeads_[pointIndex];
    }
  }
}

// Takes a free slot; the draw picks man or woman (forced if only one kind exists); the model is the first of the kind
// whose quota is not exhausted (else the first); the animation is drawn among the class bank's type 9 ones. The instance
// is registered in the collision table. Shadow (`CloneShadowNode`) and `Piedg` / `Piedd` nodes: see
// `game/passer_shadow` (posed by `update`).
int PasserSystem::spawnPasser(int index) {
  ORIG_ADDR(0x00453ed0);  // SpawnPasser
  if (probe) probe(0x00453ed0);
  if (index > 199) return -1;
  Passer& p = passers_[static_cast<size_t>(index)];
  const int slotIndex = allocateSlot();
  if (slotIndex < 0) return -1;
  p.slot = slotIndex;
  Slot& s = slots_[static_cast<size_t>(slotIndex)];
  s.flags |= InUse;
  s.kind = 1;
  s.owner = index;
  uint32_t kind = static_cast<uint32_t>(rand(kRandPasserKind)) & 1u;
  if (psh_.empty()) kind = 1;
  if (!fsh_.empty()) {
    // both kinds: the draw stands
  } else {
    kind = 0;
    if (psh_.empty()) return index;  // neither men nor women: the original returns the entry as is
  }
  std::vector<Skin>& skins = kind == 0 ? psh_ : fsh_;
  p.bankClass = kind == 0 ? 1 : 2;
  Skin* skin = nullptr;
  for (Skin& candidate : skins) {
    if (candidate.quota != 0) {
      --candidate.quota;
      skin = &candidate;
      break;
    }
  }
  if (!skin) skin = &skins.front();
  uint32_t& nameIndex = kind == 0 ? nameIndex_ : altNameIndex_;
  const char* const* names = kind == 0 ? kPrimaryNames : kAltNames;
  if (names[nameIndex] == nullptr) nameIndex = 0;
  p.name = names[nameIndex++];
  s.skin = skin;
  s.object = 1;
  s.attachSeq = ++attachCounter_;
  s.hostArea = kCrowdScene;  // `AttachObjectToScene`: the crowd's scene
  s.collisionIndex = collisions_.addDynamic(kInstanceBase + slotIndex);
  const formats::AniClass* bank = bankClass(p.bankClass);
  p.animation = randomEntry(bank, 9);
  if (p.animation && p.animation->hasBank) {
    p.frames = static_cast<float>(p.animation->bank.frameCount);
    s.animation = &p.animation->bank;
  }
  p.time = 1.0f;
  s.animationTime = 1.0f;
  p.travelled = 0.0f;
  s.localPosition = {s.position[0], f(static_cast<double>(s.position[1]) - p.lift), s.position[2]};
  const float radius = skin->radii[0];
  s.radius = f(static_cast<double>(radius) * 0.5);
  p.lift = radius;
  return index;
}

// Object 0, reserved for the camera, does not draw: it takes the first slider model (its second object) when the bank
// has one. The others draw car (slider models 1 and up, first whose quota is not exhausted) or motorbike. Not covered: the
// voice and render object data.
int PasserSystem::createTrafficObject(int index) {
  ORIG_ADDR(0x004544b0);  // CreatePasserObject
  if (probe) probe(0x004544b0);
  if (index > 0x27) return -1;
  TrafficObject& t = traffic_[static_cast<size_t>(index)];
  const int slotIndex = allocateSlot();
  if (slotIndex < 0) return -1;
  Slot& s = slots_[static_cast<size_t>(slotIndex)];
  s.flags |= InUse;
  s.kind = 2;
  s.owner = index;
  const Skin* skin = nullptr;
  int object = 1;
  if (index == 0 && !slide_.empty() && cameraObject_ != -1) return restoreCameraObject(index, slotIndex);
  if (index == 0 && !slide_.empty()) {
    skin = &slide_.front();
    object = 2;
    t.isSlider = 1;
    t.slot = slotIndex;
  } else {
    uint32_t pick = static_cast<uint32_t>(rand(kRandTrafficKind)) & 1u;
    if (motor_.empty()) pick = 1;
    const int sliderCount = static_cast<int>(slide_.size()) - 1;
    if (sliderCount < 1) {
      pick = 0;
      if (motor_.empty()) return -1;
    }
    t.slot = slotIndex;
    t.isSlider = 0;
    if (probe) probe(0x00454860);  // AttachObjectToScene (not the camera object)
    if (pick == 0) {
      for (Skin& candidate : motor_) {
        if (candidate.quota != 0) {
          --candidate.quota;
          skin = &candidate;
          break;
        }
      }
      if (!skin) skin = &motor_.front();
    } else {
      for (int i = 0; i < sliderCount; ++i) {
        Skin& candidate = slide_[static_cast<size_t>(1 + i)];
        if (candidate.quota != 0) {
          --candidate.quota;
          skin = &candidate;
          break;
        }
      }
      if (!skin) skin = &slide_[1];
    }
  }
  t.travelled = 5120.0f;
  s.speed = 256.0f;
  s.width = 256.0f;
  s.skin = skin;
  s.object = object;
  s.attachSeq = ++attachCounter_;
  s.hostArea = kCrowdScene;  // `AttachObjectToScene`: the crowd's scene
  s.collisionIndex = collisions_.addDynamic(kInstanceBase + slotIndex);
  t.voice = -1;
  const float radius = skin->radii[static_cast<size_t>(object - 1)];
  s.radius = f(static_cast<double>(radius) + radius);
  return index;
}

// Traffic objects are spread over the segments from the end of the passers' to the end of the file; each gets its basis
// matrix (axis: its full direction). The slider's put-back position (`g_flPasserPosX` & co) is the camera object's, if any.
void PasserSystem::initializeTrafficScene() {
  ORIG_ADDR(0x004543f0);  // InitializePasserControlScene
  if (probe) probe(0x004543f0);
  const formats::OptFile& opt = *file_;
  if (opt.slidersBegin == 0xFFFFFFFFu) return;
  buildPathObjects(static_cast<int>(opt.nodes.size() - opt.slidersBegin), static_cast<int>(opt.slidersBegin), static_cast<int>(opt.sliderSpacing),
                   [this](int i) { return createTrafficObject(i); }, 2);
  if (const Slot* camera = cameraSlot()) followPosition = camera->visual;  // `g_flPasserPosX` & co
  for (const TrafficObject& t : traffic_) {
    if (t.slot < 0) continue;
    Slot& s = slots_[static_cast<size_t>(t.slot)];
    if (s.flags & Active) s.matrix = transpose(basisMatrix(s.direction[0], s.direction[1], s.direction[2]));
  }
}

}  // namespace omikron::game

namespace omikron::game {

// `RenderObjectInstances` instances: every taken slot carrying a model, last attached first. The camera object instance
// toggled by `MarkObjectAsCameraTarget` (`cameraModel`, player aboard) carries the block's object 1 (`+0x04`, most
// polygons) without LOD chain (`instance+0x20` null).
std::vector<PasserSystem::RenderInstance> PasserSystem::renderInstances() const {
  std::vector<std::pair<uint32_t, int>> order;
  for (int i = 0; i < static_cast<int>(slots_.size()); ++i) {  // empty once traffic is freed
    const Slot& s = slots_[static_cast<size_t>(i)];
    if (!(s.flags & InUse) || !s.skin || !s.skin->tree || s.object < 1 || s.object > s.skin->objects) continue;
    if (s.hostArea != kCrowdScene) continue;  // attached to another scene (`hostedInstances`)
    order.emplace_back(s.attachSeq, i);
  }
  std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  std::vector<RenderInstance> out;
  out.reserve(order.size());
  for (const auto& [seq, i] : order) {
    const Slot& s = slots_[static_cast<size_t>(i)];
    RenderInstance r;
    r.skin = s.skin;
    r.model = s.skin->roots[static_cast<size_t>(s.cameraModel ? 0 : s.object - 1)];
    r.lodChain = !s.cameraModel;
    r.position = s.localPosition;
    r.matrix = &s.matrix;
    r.animation = s.animation;
    r.time = s.animationTime;
    r.slot = i;
    out.push_back(r);
  }
  return out;
}

std::vector<PasserSystem::RenderInstance> PasserSystem::hostedInstances(uint32_t areaId, bool active, const std::function<bool(uint32_t)>& loaded) const {
  std::vector<std::pair<uint32_t, const Slot*>> order;
  const auto consider = [&](const Slot& s) {
    if (s.hostArea == kCrowdScene || !s.skin || !s.skin->tree || s.object < 1 || s.object > s.skin->objects) return;
    if (s.hostArea == areaId || (active && !(loaded && loaded(s.hostArea)))) order.emplace_back(s.attachSeq, &s);
  };
  if (cameraObject_ == kSavedCamera && saved_) consider(saved_->slot);
  for (const Slot& s : slots_)
    if (s.flags & InUse) consider(s);
  std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  std::vector<RenderInstance> out;
  for (const auto& [seq, sp] : order) {
    const Slot& s = *sp;
    RenderInstance r;
    r.skin = s.skin;
    r.model = s.skin->roots[static_cast<size_t>(s.cameraModel ? 0 : s.object - 1)];
    r.lodChain = !s.cameraModel;
    r.position = s.localPosition;
    r.matrix = &s.matrix;
    r.animation = s.animation;
    r.time = s.animationTime;
    r.slot = saved_ && sp == &saved_->slot ? kSlotCount : static_cast<int>(sp - slots_.data());
    out.push_back(r);
  }
  return out;
}

void PasserSystem::attachCameraInstance(uint32_t areaId) {
  Slot* s = cameraSlotMutable();
  if (s == nullptr) return;
  s->hostArea = areaId;
  s->attachSeq = ++attachCounter_;
}

}  // namespace omikron::game
