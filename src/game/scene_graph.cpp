#include "game/scene_graph.h"

#include <algorithm>
#include <cctype>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

constexpr uint16_t kActivityBits = 0x000F;

}  // namespace

Result<std::shared_ptr<const formats::Scx>> GameScxSource::scx(const std::string& fileName) {
  const std::string key = lower(fileName);
  for (const auto& [name, scene] : cache_) {
    if (name == key) return scene;
  }
  auto bytes = files_.read("SCPTDATA/" + fileName);
  if (!bytes.ok()) return fail(bytes.error());
  auto parsed = formats::parseScx(bytes.value());
  if (!parsed.ok()) return fail(fileName + ": " + parsed.error());
  auto shared = std::make_shared<const formats::Scx>(std::move(parsed.value()));
  cache_.emplace_back(key, shared);
  return shared;
}

Result<std::shared_ptr<const formats::ThreeDoModel>> GameDecorSource::decor(const std::string& fileName) {
  const std::string key = lower(fileName);
  std::erase_if(cache_, [](const auto& e) { return e.second.expired(); });
  for (const auto& [name, model] : cache_) {
    if (name == key) return model.lock();
  }
  auto bytes = files_.read("MESHES/DECORS/" + fileName);
  if (!bytes.ok()) return fail(bytes.error());
  auto parsed = formats::parseThreeDo(bytes.value());
  if (!parsed.ok()) return fail(fileName + ": " + parsed.error());
  parsed.value().path = "DECORS/" + fileName;
  auto shared = std::make_shared<const formats::ThreeDoModel>(std::move(parsed.value()));
  cache_.emplace_back(key, shared);
  return shared;
}

// Only occupied entries (non-zero state) count; the original returns a null pointer when nothing matches.
int SceneGraph::findEntry(uint32_t areaId) const {
  ORIG_ADDR(0x00419b70);  // FindSceneEntryById
  for (int i = 0; i < 2; ++i) {
    if (entries_[static_cast<size_t>(i)].state != 0 && entries_[static_cast<size_t>(i)].areaId == areaId) return i;
  }
  return -1;
}

int SceneGraph::findOtherEntry(uint32_t areaId) const {
  ORIG_ADDR(0x00419bf0);  // FindOtherSceneEntry
  for (int i = 0; i < 2; ++i) {
    if (entries_[static_cast<size_t>(i)].state != 0 && entries_[static_cast<size_t>(i)].areaId != areaId) return i;
  }
  return -1;
}

// Scene objects (its node array, as many as the `.3DO` has) are compared by name (16-bit hash then bytes: exact string
// equality). More than 0x400 objects in either scene: an error message and nothing is done. Uses `SuppressObjectRendering`
// (0x436e70) / `RestoreObjectRendering` (0x436ed0) in mode 4.
void SceneGraph::markDuplicateObjects(uint32_t reference, uint32_t target, bool hide) {
  ORIG_ADDR(0x004415c0);  // SuppressDuplicateSceneObjects
  ORIG_ADDR(0x00441340);  // RestoreDuplicateSceneObjects
  const int from = findEntry(reference), to = findEntry(target);
  if (from < 0 || to < 0) return;
  SceneNodeTree& a = entries_[static_cast<size_t>(from)].nodes;
  SceneNodeTree& b = entries_[static_cast<size_t>(to)].nodes;
  const size_t countA = a.sceneNodeCount(0), countB = b.sceneNodeCount(0);
  if (countA > 0x400 || countB > 0x400) return;  // "cant delete scene, too much objects"
  const int baseA = a.sceneBase(0), baseB = b.sceneBase(0);
  for (size_t i = 0; i < countA; ++i) {
    const std::string& name = a.node(baseA + static_cast<int>(i)).name;
    for (size_t k = 0; k < countB; ++k) {
      SceneNode& n = b.node(baseB + static_cast<int>(k));
      if (n.name != name) continue;
      if (hide) n.flags |= 0x40u;  // `SuppressObjectRendering(object, 4)`
      else n.flags &= ~0x40u;      // `RestoreObjectRendering(object, 4)`
    }
  }
}

// Appends the scene to the chain; first each scene already there hides its duplicates (`SuppressDuplicateSceneObjects(scene,
// new)`): of an object in two loaded decors (a transition door), only the copy of the first scene is drawn. A scene already
// last is compared again without being added.
// Deviation: elsewhere in the chain the original reports an error and loses the chain (unreachable with two entries); nothing here.
void SceneGraph::chainInsert(uint32_t areaId) {
  ORIG_ADDR(0x00441170);  // InsertScene
  if (chain_.empty()) {
    chain_.push_back(areaId);
    return;
  }
  if (chain_.front() == areaId) return;
  const auto at = std::find(chain_.begin(), chain_.end(), areaId);
  if (at != chain_.end() && at + 1 != chain_.end()) return;
  for (const uint32_t scene : chain_) {
    if (scene != areaId) markDuplicateObjects(scene, areaId, true);
  }
  if (at == chain_.end()) chain_.push_back(areaId);
}

// Removing the head restores the duplicates of the next scene (`RestoreDuplicateSceneObjects(head, next)`); removing another
// scene calls `RestoreDuplicateSceneObjects(scene, head)`, which restores the HEAD's same-named objects, not its own (those
// `InsertScene` hid). The original's asymmetry, kept.
void SceneGraph::chainDelete(uint32_t areaId) {
  ORIG_ADDR(0x00441200);  // DeleteScene
  const auto at = std::find(chain_.begin(), chain_.end(), areaId);
  if (at == chain_.end()) return;
  if (at == chain_.begin()) {
    if (chain_.size() > 1) markDuplicateObjects(areaId, chain_[1], false);
  } else {
    markDuplicateObjects(areaId, chain_.front(), false);
  }
  chain_.erase(at);
}

// Objects bound to a tag context in the area: sequence stopped (`ResetSceneObjectFlags`), binding freed, and `TransitionScene`
// notifies the context (same loop in `LoadDecorMesh` and `RemoveSceneSlotFromSceneGraph`).
void SceneGraph::releaseBindings(uint32_t areaId) {
  for (size_t i = 0; i < kBindingCount; ++i) {
    Binding& b = bindings_[i];
    if (b.object && b.area == static_cast<int32_t>(areaId)) {
      b.object->flags &= 0xFFF0;  // `ResetSceneObjectFlags`
      b.object->layer = 0;
      b.object = nullptr;
      if (transitionScene) transitionScene(static_cast<int>(i));
    }
  }
}

// `Parse3DOScene`, setting `g_pMirrorNode`: each node whose object has flag 0x100000 becomes the mirror, in node order; the
// last wins, and a decor without a mirror keeps the previous one. Decors with one: `Aapkayl` (`AP_mirror`), `Abank`,
// `ACSasl1`, `ACSa5m`, `Lappinca`, `Qarene`.
void SceneGraph::parseMirror(int entryIndex) {
  ORIG_ADDR(0x0044df10);  // Parse3DOScene
  const Entry& e = entries_[static_cast<size_t>(entryIndex)];
  const formats::ThreeDoModel* model = e.nodes.sceneModel(0);
  if (!model) return;
  for (size_t i = 0; i < model->nodes.size(); ++i) {
    if (model->nodes[i].flags & 0x100000u) mirror_ = {entryIndex, e.nodes.sceneBase(0) + static_cast<int>(i), model->serial};
  }
}

const SceneGraph::MirrorNode* SceneGraph::activeMirror() const {
  if (mirror_.entry < 0) return nullptr;
  const Entry& e = entries_[static_cast<size_t>(mirror_.entry)];
  const formats::ThreeDoModel* model = e.state != 0 ? e.nodes.sceneModel(0) : nullptr;
  return model && model->serial == mirror_.serial ? &mirror_ : nullptr;
}

// The saved copy is never cleared (not even by `ReleaseSceneHandle`): restored after its decor is freed, it points to
// nothing (`activeMirror`).
void SceneGraph::setMirrorVisible(bool visible) {
  ORIG_ADDR(0x0041e1d0);  // SetMirrorNodeActive
  if (!visible) {
    if (mirror_.entry >= 0) {
      savedMirror_ = mirror_;
      mirror_ = {};
    }
  } else if (savedMirror_.entry >= 0) {
    mirror_ = savedMirror_;
  }
}

void SceneGraph::freeEntry(Entry& entry) {
  if (persos_) persos_->entryFreed(static_cast<int>(&entry - entries_.data()));
  // `ReleaseSceneHandle` (0x441a00): this decor's mirror node is no longer active.
  if (const formats::ThreeDoModel* m = entry.nodes.sceneModel(0); m && mirror_.entry == static_cast<int>(&entry - entries_.data()) && mirror_.serial == m->serial) mirror_ = {};
  // `LoadDecorMesh` and `RemoveSceneSlotFromSceneGraph`: `FreePersoControl` if the entry had loaded its paths.
  if (entry.pathsLoaded) {
    if (paths_) paths_->freePersoControl();
    entry.pathsLoaded = false;
  }
  entry.scene.reset();
  entry.decor.clear();
  entry.nodes = SceneNodeTree();
  entry.hasNodes = false;
  entry.sceneTime = 0;
  entry.state = 0;
}

void SceneGraph::loadAssets(int step, int slot, uint32_t areaId, const formats::Area& area, const formats::Scene* /*linkedScene*/) {
  if (step == 1) {
    // Step 1 appends ".3DO" to the decor name, step 2 ".SCX" to the effects name (`g_szModelFileExt`, `DAT_004c0d2c`).
    if (!loadDecor(areaId, area.decor + ".3DO")) fail("Scene graph: area " + std::to_string(areaId) + ": no free scene entry for the decor");
  } else if (step == 2) {
    addSceneSlot(areaId);
    setAsyncChunkSize(0);  // `SetAsyncLoadChunkSize(0)`
    if (!area.effects.empty()) loadEffects(areaId, area.effects + ".SCX");
  } else if (step == 3) {
    // `LoadMap2D(name + ".MPT")`: the navigation map replaces the previous one (one map at a time).
    if (!area.map2d.empty() && mapLoader) mapLoader(area.map2d + ".MPT", areaId);
  } else if (step == 4) {
    // `LoadSkyMesh(name + ".3DO")` when the area names a sky; otherwise the previous sky stays.
    if (!area.sky.empty() && miscMeshes_ && !sky_.load(*miscMeshes_, area.sky + ".3DO")) fail("Scene graph: area " + std::to_string(areaId) + ": cannot read sky " + area.sky);
  } else if (step == 5 && persos_) {
    persos_->instantiateSlot(slot, areaId);
  } else if (step == 6 && objects_) {
    objects_->loadSlot(slot, areaId);
  } else if (step == 7) {
    if (!area.animBank.empty() && paths_) paths_->loadAnimationBank(area.animBank + ".ANI");
  } else if (step == 8) {
    if (!area.paths.empty()) loadScenePaths(areaId, area);
  }
}

// Occupied entries that had loaded paths first free the crowd (`FreePersoControl`, once in practice: there is one crowd);
// then the area's crowd is loaded into the area's entry, which gets the +0x6C mark.
void SceneGraph::loadScenePaths(uint32_t areaId, const formats::Area& area) {
  ORIG_ADDR(0x0041b420);  // LoadScenePaths
  for (Entry& e : entries_) {
    if (e.state != 0 && e.pathsLoaded) {
      if (paths_) paths_->freePersoControl();
      e.pathsLoaded = false;
    }
  }
  const int index = findEntry(areaId);
  if (index < 0) return;
  if (paths_) paths_->loadScenePaths(area.paths + ".OPT", areaId, area);
  entries_[static_cast<size_t>(index)].pathsLoaded = true;
}

// Takes the first free entry, else the first loaded one outside the chain (unloaded first); fails if both are in the chain.
// The entry gets state 2 at once; `AddSceneSlotToSceneGraph` inserts it into the chain at the next step.
bool SceneGraph::loadDecor(uint32_t areaId, const std::string& decor) {
  ORIG_ADDR(0x00419740);  // LoadDecorMesh
  for (uint8_t wanted = 0; wanted <= 1; ++wanted) {
    for (Entry& e : entries_) {
      if (e.state != wanted) continue;
      if (wanted != 0) {
        releaseBindings(e.areaId);
        chainDelete(e.areaId);
        freeEntry(e);
      }
      e.areaId = areaId;
      e.decor = decor;
      e.state = 2;
      e.loadOrder = ++decorLoads_;
      e.nodes = SceneNodeTree(formats::ThreeDoModel());  // scene 0 (empty) always exists: character models attach to it
      if (decors_) {
        // `Load3DSceneFile`, node tree only (no textures, lights, geometry).
        auto model = decors_->decor(decor);
        if (model.ok()) {
          e.nodes = SceneNodeTree(model.value());
          e.hasNodes = true;
          // Patch at the end of `Parse3DOScene` for `MESHES\\DECORS\\AAPKAYL.3DO` when the display mode is not 0: the subtree of
          // each listed node is hidden (bit 0x2).
          if (displayMode_ != 0 && formats::isAapkaylPath("MESHES\\DECORS\\" + decor)) {
            for (const int hidden : formats::aapkaylHiddenNodes(*model.value())) {
              e.nodes.walkSubtree(hidden, [&](int n) { e.nodes.node(n).flags |= 2u; });
            }
          }
        } else {
          fail("Scene graph: area " + std::to_string(areaId) + ": decor " + decor + ": " + model.error());
        }
      }
      // `Load3DSceneFile` outside mode 0: whole file queued (callback `Load3DSceneWithTextures`), then `SetAsyncLoadChunkSize(0)`.
      // A cancelled read (music queued before the end) leaves the original's decor unparsed; the engine keeps it and reports it.
      const int index = static_cast<int>(&e - entries_.data());
      if (asyncFiles && asyncFiles->mode() != 0) {
        const std::string path = "MESHES\\DECORS\\" + decor;
        const formats::ThreeDoModel* model = e.nodes.sceneModel(0);
        const uint64_t serial = model ? model->serial : 0;
        const auto parsed = [this, index, serial] {  // `Load3DSceneWithTextures`: `ResetAsyncFileSystem` then `Parse3DOScene`
          asyncFiles->reset();
          const formats::ThreeDoModel* m = entries_[static_cast<size_t>(index)].nodes.sceneModel(0);
          if (m && m->serial == serial) parseMirror(index);
        };
        if (asyncFiles->queueFile(path, parsed, [this, path] { fail("Scene graph: " + path + ": async read cancelled, the original never parses this decor"); }))
          asyncFiles->setChunkSize(0);
        else
          parseMirror(index);
      } else {
        parseMirror(index);  // `Parse3DOScene` in `Load3DSceneFile`, immediate read
      }
      return true;
    }
  }
  return false;
}

// Not ported: render list, 3D object position copy (`RestoreSceneObjectPositions`), bounding box and clipping distances.
void SceneGraph::addSceneSlot(uint32_t areaId) {
  ORIG_ADDR(0x004195c0);  // AddSceneSlotToSceneGraph
  if (findEntry(areaId) < 0) {
    fail("Scene graph: area " + std::to_string(areaId) + ": no scene entry to add to the chain");
    return;
  }
  chainInsert(areaId);
}

// The scripted scene (`LoadSCXScene` into the entry); the sibling `.SFX` file (`LoadEffectFile`, `BuildSceneSoundEmitters`)
// is not read here.
void SceneGraph::loadEffects(uint32_t areaId, const std::string& file) {
  ORIG_ADDR(0x0041b4e0);  // LoadSceneEffects
  const int index = findEntry(areaId);
  if (index < 0) {
    fail("Scene graph: area " + std::to_string(areaId) + ": no scene entry for the effects");
    return;
  }
  auto scx = source_.scx(file);
  if (!scx.ok()) {
    fail(scx.error());
    return;
  }
  Entry& entry = entries_[static_cast<size_t>(index)];
  entry.scene.reset();
  entry.scene.emplace(*scx.value());
  if (effectsLoaded) effectsLoaded(areaId, file, *entry.scene);
}

// `LoadTagLinkedScene`: `InstantiateScenePersoModels(area, linked scene, 0)`.
void SceneGraph::linkedSceneLoaded(uint32_t areaId, int32_t sceneId) {
  if (persos_) persos_->instantiate(areaId, sceneId, false);
  if (objects_) objects_->loadObjects(areaId, sceneId, false);  // `LoadSceneObjects(area, linked scene, 0)`
}

// After `DeleteScene`, the sky is released (inline `ReleaseSkyMesh`) if its node is not attached to the new active scene:
// removing the neighbour keeps it, removing the scene the frame attached it to (both slots on return to menu) frees it.
// Deviation: without an entry for the area, the original works on the last table entry; nothing here.
void SceneGraph::unloadSlotContent(uint32_t areaId, int32_t linkedSceneId, bool persosAndObjects) {
  ORIG_ADDR(0x00419890);  // RemoveSceneSlotFromSceneGraph
  // `UnloadScenePersos` precedes this in `ReleaseSceneSlotResources`; with the flag at 0 (linked scene only), the area stays.
  if (persos_) persos_->unloadScene(areaId, linkedSceneId, persosAndObjects);
  if (objects_) objects_->unloadObjects(areaId, linkedSceneId, persosAndObjects);  // `UnloadSceneObjects` (with the area flag)
  // Without the flag (linked scene only, opcodes 0x47 / 0x48) the area entry stays: `UnloadTagLinkedScene` and
  // `LoadTagLinkedScene` do not call `RemoveSceneSlotFromSceneGraph`.
  if (!persosAndObjects) return;
  const int index = findEntry(areaId);
  if (index < 0) return;
  Entry& entry = entries_[static_cast<size_t>(index)];
  chainDelete(areaId);
  if (sky_.loaded() && !sky_.linkedTo(chain_.empty() ? -1 : static_cast<int64_t>(chain_.front()))) sky_.release();  // `g_pActiveScene != *(g_pSkyNode + 0x24)`
  releaseBindings(areaId);
  if (effectsUnloaded) effectsUnloaded(areaId);  // `ReleaseCharacterEffectResources` (bindings and chain first, scene after)
  freeEntry(entry);
}

// Without an entry for the area: nothing.
void SceneGraph::addSceneToActiveList(int32_t areaId) {
  ORIG_ADDR(0x00419af0);  // AddSceneToActiveList
  const int index = findEntry(static_cast<uint32_t>(areaId));
  if (index < 0) return;
  Entry& e = entries_[static_cast<size_t>(index)];
  if (e.state != 2) {
    chainInsert(e.areaId);
    e.state = 2;
  }
}

void SceneGraph::removeSceneFromActiveList(int32_t areaId) {
  ORIG_ADDR(0x00419a90);  // RemoveSceneFromActiveList
  const int index = findEntry(static_cast<uint32_t>(areaId));
  if (index < 0) return;
  Entry& e = entries_[static_cast<size_t>(index)];
  if (e.state != 1) {
    chainDelete(e.areaId);
    e.state = 1;
  }
}

// With `ReverseSceneChain` (0x4412a0).
void SceneGraph::flipActiveSceneOrder() {
  ORIG_ADDR(0x00419b50);  // FlipActiveSceneOrder
  std::reverse(chain_.begin(), chain_.end());
}

// Deviation: without an entry for the area or an object with that id, the original dereferences null; an error here.
void SceneGraph::activateSceneObject(int32_t objectId, int32_t areaId, int32_t tableSlot, int32_t flag) {
  ORIG_ADDR(0x0041dc10);  // ActivateSceneObjectById
  const int index = findEntry(static_cast<uint32_t>(areaId));
  if (index < 0 || !entries_[static_cast<size_t>(index)].scene) {
    fail("Scene graph: activating object " + std::to_string(objectId) + ": no scripted scene for area " + std::to_string(areaId));
    return;
  }
  Entry& entry = entries_[static_cast<size_t>(index)];
  formats::Scx& scene = *entry.scene;
  formats::ScxObject* object = nullptr;
  for (formats::ScxObject& o : scene.objects) {
    if (o.id == static_cast<int16_t>(objectId)) {
      object = &o;
      break;
    }
  }
  if (!object) {
    fail("Scene graph: activation: object " + std::to_string(objectId) + " is not in the scene of area " + std::to_string(areaId));
    return;
  }
  if (tableSlot != -1 && (tableSlot < 0 || static_cast<size_t>(tableSlot) >= kBindingCount)) {
    fail("Scene graph: activation: table slot " + std::to_string(tableSlot) + " outside the scene object table");
    return;
  }
  currentScene = entry.areaId;
  const int other = findOtherEntry(entry.areaId);
  otherScene = other < 0 ? kNoArea : entries_[static_cast<size_t>(other)].areaId;
  reinit(scene, *object);
  if (tableSlot != -1) bindings_[static_cast<size_t>(tableSlot)] = Binding{flag, areaId, object};
  object->active = static_cast<uint8_t>(static_cast<uint8_t>(flag) << 2 | (object->active & 0xFB));
  if (objectPathsActivated) objectPathsActivated(object->id);
}

formats::ScxObject* SceneGraph::findObject(int32_t objectId, int32_t areaId) {
  ORIG_ADDR(0x0044cd10);  // FindObjectById
  const int index = findEntry(static_cast<uint32_t>(areaId));
  if (index < 0 || !entries_[static_cast<size_t>(index)].scene) return nullptr;
  for (formats::ScxObject& o : entries_[static_cast<size_t>(index)].scene->objects) {
    if (o.id == static_cast<int16_t>(objectId)) return &o;
  }
  return nullptr;
}

void SceneGraph::resetObject(int32_t objectId, int32_t areaId) {
  ORIG_ADDR(0x0044aa20);  // ResetSceneObjectFlags
  if (formats::ScxObject* o = findObject(objectId, areaId)) {
    o->flags &= 0xFFF0;
    o->layer = 0;
  }
}

// `FindScriptFunction(object, 0x2000000)` returns the first command of family 0x02......, walking steps then their chains;
// `Script_GetNumParam(command, 0)` gives the parameter naming the node (0 for 0x2000004, 0x200002A and 0x2000026), and
// `Script_ModifyObject1` writes the node into the object's handle table at that index (if in range). Without a body command,
// or for a code `Script_GetNumParam` does not know, the original reports a script error and leaves the table alone.
formats::ScxObject* SceneGraph::bindObjectToNode(int32_t objectId, int32_t areaId, int nodeHandle, int tableSlot) {
  ORIG_ADDR(0x0041ba80);  // SwapSceneObject
  ORIG_ADDR(0x0044b6d0);  // FindScriptFunction
  ORIG_ADDR(0x0044bb70);  // Script_ModifyObject1
  const int index = findEntry(static_cast<uint32_t>(areaId));
  if (index < 0 || !entries_[static_cast<size_t>(index)].scene) {
    fail("SwapSceneObject: no scripted scene for area " + std::to_string(areaId));
    return nullptr;
  }
  Entry& entry = entries_[static_cast<size_t>(index)];
  formats::Scx& scene = *entry.scene;
  formats::ScxObject* object = findObject(objectId, areaId);
  if (!object) {
    fail("SwapSceneObject: object " + std::to_string(objectId) + " is not in the scene of area " + std::to_string(areaId));
    return nullptr;
  }
  const formats::ScxCommand* body = nullptr;
  for (const formats::ScxCommand& step : object->steps) {
    for (const formats::ScxCommand* c = &step; c && !body; c = c->next >= 0 ? &object->commands[static_cast<size_t>(c->next)] : nullptr) {
      if ((c->code & 0xFFFF0000u) == 0x02000000u) body = c;
    }
    if (body) break;
  }
  if (!body) {
    fail("SwapSceneObject: object " + std::to_string(objectId) + " has no body command");
  } else if (body->code != 0x2000004 && body->code != 0x200002A && body->code != 0x2000026) {
    fail("SwapSceneObject: Script_GetNumParam does not know command 0x" + std::to_string(body->code));
  } else if (body->firstParam >= scene.params.size()) {
    fail("SwapSceneObject: node parameter outside the pool");
  } else {
    const uint32_t node = scene.params[body->firstParam];
    if (node < object->nodeNames.size()) {
      if (object->nodeHandles.size() < object->nodeNames.size()) object->nodeHandles.resize(object->nodeNames.size(), -1);
      object->nodeHandles[node] = nodeHandle;
    }
  }
  currentScene = entry.areaId;  // SetCurrentScene / SetOtherScene
  const int other = findOtherEntry(entry.areaId);
  otherScene = other < 0 ? kNoArea : entries_[static_cast<size_t>(other)].areaId;
  reinit(scene, *object);
  if (tableSlot != -1) {
    if (tableSlot < 0 || static_cast<size_t>(tableSlot) >= kBindingCount) {
      fail("SwapSceneObject: table slot " + std::to_string(tableSlot) + " outside the scene object table");
    } else {
      bindings_[static_cast<size_t>(tableSlot)] = Binding{0, areaId, object};
    }
  }
  object->active &= 0xFB;
  if (objectPathsActivated) objectPathsActivated(object->id);
  return object;
}

// Any of the object's four bytes +0x5E to +0x61 (camera editing keys set by `LinkCameraEditingToScript`; zero until cameras
// are loaded).
bool SceneGraph::objectHasPlayerSlotFlags(int32_t objectId, int32_t areaId) {
  ORIG_ADDR(0x0041d9c0);  // CheckObjectPlayerSlotFlags
  const int index = findEntry(static_cast<uint32_t>(areaId));
  if (index < 0 || !entries_[static_cast<size_t>(index)].scene) return false;
  for (const formats::ScxObject& o : entries_[static_cast<size_t>(index)].scene->objects) {
    if (o.id != static_cast<int16_t>(objectId)) continue;
    for (uint8_t key : o.cameraKeys) {
      if (key != 0) return true;
    }
    return false;
  }
  return false;
}

// `Script_Reinit_*` are behind `ScriptHandlers`. Run counters are cleared for objects of the persistent pool
// (`FindLoadedSceneObjectByTime` only finds temporary instances).
void SceneGraph::reinit(formats::Scx& scene, formats::ScxObject& object) {
  ORIG_ADDR(0x0044a7e0);  // ProcessSceneScriptReinit
  if ((object.flags & kActivityBits) != 0) return;
  if (object.partner >= 0 && (scene.objects[static_cast<size_t>(object.partner)].flags & kActivityBits) != 0) return;
  object.layer = 1;
  object.flags &= 0xFFF0;
  object.currentStep = 0;
  object.iteration = 0;
  object.time = 0;
  for (formats::ScxCommand& step : object.steps) {
    // The chain head is the step itself; the rest are commands.
    formats::ScxCommand* c = &step;
    while (c) {
      c->counter = 0;
      handlers_->reinit(scene, object, *c);
      c = c->next >= 0 ? &object.commands[static_cast<size_t>(c->next)] : nullptr;
    }
  }
}

// With `ComputeCameraFrameDelta` (0x49ec10). Rounding follows x87 (extended products and sums, stored as floats). The
// editing's takes are chained (each take's last key time offsets the next); the pair of consecutive keys around the time
// gives the eight values (position, target, roll, fov) by linear interpolation of their states.
bool SceneGraph::playCameraEditing(const formats::ScxCameraFile& file, const formats::ScxCameraEditing& editing, float time) {
  ORIG_ADDR(0x0049ece0);  // PlayCameraEditing
  const auto f = [](double v) { return static_cast<double>(static_cast<float>(v)); };
  if (!(time < static_cast<float>(editing.duration))) return true;
  double offset = 0;
  const formats::ScxCameraKey* a = nullptr;
  const formats::ScxCameraKey* b = nullptr;
  double base = 0;
  for (size_t t = 0; t < editing.takes.size() && !a; ++t) {
    const std::vector<uint32_t>& keys = file.takes[editing.takes[t]].keys;
    if (keys.empty()) continue;
    for (size_t k = 0; k + 1 < keys.size(); ++k) {
      const formats::ScxCameraKey& k0 = file.keys[keys[k]];
      const formats::ScxCameraKey& k1 = file.keys[keys[k + 1]];
      if (f(static_cast<double>(k0.time) + offset) <= time && time < f(static_cast<double>(k1.time) + offset)) {
        a = &k0;
        b = &k1;
        base = offset;
        break;
      }
    }
    offset = f(static_cast<double>(file.keys[keys.back()].time) + offset);
  }
  if (!a) return false;
  const formats::ScxCameraState& sa = file.states[a->state];
  const formats::ScxCameraState& sb = file.states[b->state];
  const double span = f(static_cast<double>(b->time) - a->time);
  const double elapsed = f(f(static_cast<double>(time) - base) - a->time);
  const auto lerp = [&](float from, float to) { return static_cast<float>(f(static_cast<double>(f((static_cast<double>(to) - from) / span)) * elapsed + from)); };
  SceneCamera& c = sceneCamera_;
  for (size_t i = 0; i < 3; ++i) {
    c.position[i] = lerp(sa.position[i], sb.position[i]);
    c.target[i] = lerp(sa.target[i], sb.target[i]);
  }
  c.roll = lerp(sa.roll, sb.roll);
  c.fov = lerp(sa.fov, sb.fov);
  return true;
}

// An object whose scene has a camera file plays the editing of the first non-zero key of its bytes +0x5E to +0x61, starting
// at the variant in flag bits 8 to 11 (`BYTE_00903ae0` is always 5: search from that variant). While the object's time is
// before the editing's end, the scene camera is set and counts as one more activity; once done, the next variant takes over
// the following frame. Camera commands 0x1000001 / 0x1000002 (played only when the camera file lacks the editing) appear in
// no game file.
uint8_t SceneGraph::playScript(formats::Scx& scene, formats::ScxObject& o, float dt) {
  ORIG_ADDR(0x0044c860);  // Script_PlayScript
  if (o.layer == 0) return 2;
  if (o.partner >= 0 && o.lock == 0) {
    o.flags &= 0xFFF0;
    o.layer = 0;
    return 4;
  }
  uint8_t cameraActivity = 0;
  const formats::ScxCameraFile* camera = scene.camera.get();
  if (camera) {
    uint32_t variant = (o.flags >> 8) & 0xF;
    // `BYTE_00903ae0 == 5`: first variant (current to 4th) with a key; past the last, variant 0 (the byte read for index 4
    // is the one after the keys).
    while (variant < 4 && o.cameraKeys[variant] == 0) ++variant;
    if (variant == 4) variant = 0;
    const uint8_t key = o.cameraKeys[variant];
    if (key != 0) {
      const formats::ScxCameraEditing* editing = camera->findEditing(key);
      if (editing) {
        if (o.time < static_cast<float>(editing->duration)) {
          playCameraEditing(*camera, *editing, o.time);
          for (Entry& e : entries_) {
            if (e.areaId == currentScene && e.state != 0) e.cameraActive = true;
          }
          cameraActivity = 1;
        } else {
          const uint32_t next = variant + 1 == 4 ? 0 : variant + 1;
          o.flags = static_cast<uint16_t>((o.flags & 0xF0FF) | (next << 8));
        }
      }
    }
  }
  uint8_t acted = 0;
  if (o.steps.empty()) {
    if (cameraActivity == 0) {
      o.flags &= 0xFFF0;
      return 0;
    }
  } else {
    formats::ScxCommand* c = &o.steps[o.currentStep];
    while (c) {
      if (c->counter < c->limit || c->limit == 0xFFFFFFFFu) {
        if (c->code != 0x1000001 && c->code != 0x1000002) {
          const uint8_t r = handlers_->play(scene, o, *c, dt);
          if (r == 0xFF) return 0xFF;
          acted |= r;
        }
      }
      c = c->next >= 0 ? &o.commands[static_cast<size_t>(c->next)] : nullptr;
    }
    if (acted == 0) {
      if (o.currentStep + 1 < o.steps.size()) {
        ++o.currentStep;
        acted = 1;
      } else {
        ++o.iteration;
        if (o.loopCount == -1 || o.iteration < static_cast<uint32_t>(o.loopCount)) {
          o.flags &= 0xFFF0;
          reinit(scene, o);
          acted = 1;
        } else {
          acted = 0;
        }
      }
    }
  }
  acted = static_cast<uint8_t>(acted + cameraActivity);
  o.time += dt;
  if (acted == 0) {
    if (o.partner >= 0) {
      o.lock = 0;
      scene.objects[static_cast<size_t>(o.partner)].lock = 1;
    }
    o.flags &= 0xFFF0;
    o.layer = 0;
  }
  o.flags |= acted;
  if (acted != 0) o.flags |= 0x1000;
  return acted;
}

// With the graph part of `RenderGameFrame` (0x420360): loop over entries, then over the scene object table.
void SceneGraph::update(float dt) {
  ORIG_ADDR(0x0044cc50);  // PlaySceneScripts
  for (Entry& e : entries_) {
    if (e.state == 0) continue;
    currentScene = e.areaId;
    const int other = findOtherEntry(e.areaId);
    otherScene = other < 0 ? kNoArea : entries_[static_cast<size_t>(other)].areaId;
    e.cameraActive = false;  // `SetSceneActiveCamera(scene, 0)`
    if (e.scene) {
      for (formats::ScxObject& o : e.scene->objects) {
        if (playScript(*e.scene, o, dt) == 0xFF) break;
      }
    }
    e.sceneTime += dt;
    // `g_pSceneActiveCamera = GetSceneActiveCamera(scene)` for the active scene.
    if (activeEntry() >= 0 && &entries_[static_cast<size_t>(activeEntry())] == &e) sceneCameraActive_ = e.cameraActive;
  }
  // The following render updates child node positions (`TransformObjectPosition`).
  for (Entry& e : entries_) {
    if (e.state != 0 && e.hasNodes) e.nodes.propagatePositions();
  }
  for (size_t i = 0; i < kBindingCount; ++i) {
    Binding& b = bindings_[i];
    if (b.object && b.object->layer == 0) {
      b.object = nullptr;
      if (transitionScene) transitionScene(static_cast<int>(i));
    }
  }
}

}  // namespace omikron::game
