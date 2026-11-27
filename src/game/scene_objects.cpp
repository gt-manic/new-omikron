#include "game/scene_objects.h"

#include <cctype>
#include <cfloat>
#include <cmath>

#include "core/orig_addr.h"
#include "game/animation_math.h"

namespace omikron::game {

namespace {

float f(double v) { return static_cast<float>(v); }

constexpr float kDegToRad = 0.017453292f;

}  // namespace

Result<std::shared_ptr<const formats::ThreeDoModel>> GameObjectModelSource::object(const std::string& fileName) {
  std::string key;
  for (char c : fileName) key += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  std::erase_if(cache_, [](const auto& e) { return e.second.expired(); });
  for (const auto& [name, model] : cache_) {
    if (name == key) return model.lock();
  }
  auto bytes = files_.read("MESHES/OBJETS/" + fileName);
  if (!bytes.ok()) return fail(bytes.error());
  auto parsed = formats::parseThreeDo(bytes.value());
  if (!parsed.ok()) return fail(fileName + " : " + parsed.error());
  parsed.value().path = "OBJETS/" + fileName;
  auto shared = std::make_shared<const formats::ThreeDoModel>(std::move(parsed.value()));
  cache_.emplace_back(key, shared);
  return shared;
}

formats::Vec3 SceneObjects::position(int index) {
  const Record& r = records_[static_cast<size_t>(index)];
  if (r.entry < 0 || r.node < 0) return {0, 0, 0};
  return tree(r.entry).position(r.node);
}

// Occupied scene slots in order: the area's object list (`+0x34`, `+0x4e`), then the linked scene's if any.
const formats::SceneObjectDef* SceneObjects::findDefinition(int id) const {
  ORIG_ADDR(0x00409f50);  // FindSceneEntityById
  for (int i = 0; i < kSceneSlotCount; ++i) {
    const SceneSlots::Slot& s = slots_.slot(i);
    if (s.areaId == kNoArea) continue;
    if (s.area) {
      for (const formats::SceneObjectDef& d : s.area->objects) {
        if (d.id == static_cast<uint16_t>(id)) return &d;
      }
    }
    if (s.linkedScene) {
      for (const formats::SceneObjectDef& d : s.linkedScene->objects) {
        if (d.id == static_cast<uint16_t>(id)) return &d;
      }
    }
  }
  return nullptr;
}

// The "tir" node is found by name in the model's scene, then detached (`DetachObjectFromParent`). Bit 0x200000 pins the main
// node: `HideObjectSubtreeUnlessPinned` skips it, so the player's weapon stays visible when shooting. Not ported:
// `ApplyObjectRenderFlags(node, 1, 8)` (subtree bit 0x80) and removals by Direct3D caps. The main node is the first node of the
// model's scene (`FindObjectNodeByName(scene, 0)`).
bool SceneObjects::loadModel(int index, const std::string& fileName, uint32_t areaId) {
  ORIG_ADDR(0x0041c980);  // LoadObjectModel
  const int entry = areaId == kNoArea ? -1 : graph_.findEntry(areaId);
  if (entry < 0) {
    fail("Scene objects: " + fileName + ": area " + std::to_string(areaId) + " has no scene entry");
    return false;
  }
  return loadModelInEntry(index, fileName, entry, areaId != kNoArea);
}

bool SceneObjects::loadModelInEntry(int index, const std::string& fileName, int entry, bool areaOwned) {
  if (!valid(index)) {
    fail("Scene objects: object " + std::to_string(index) + " out of range");
    return false;
  }
  auto model = models_.object(fileName);
  if (!model.ok()) {
    fail("Scene objects: " + fileName + ": " + model.error());
    return false;
  }
  Record& r = records_[static_cast<size_t>(index)];
  r = Record();
  SceneNodeTree& nodes = tree(entry);
  r.entry = entry;
  r.scene = nodes.addScene(model.value());
  r.node = nodes.sceneTop(r.scene);
  if (r.node >= 0) {
    nodes.node(r.node).lit = true;  // `RegisterObjectLight` (`LoadObjectModel` 0x0041CA4F)
    nodes.node(r.node).flags |= 0x200000u;
  }
  r.muzzle = nodes.find("tir", r.scene);
  if (r.muzzle >= 0) nodes.detach(r.muzzle);
  r.held = areaOwned ? 0 : 1;
  r.state = 1;
  return true;
}

int SceneObjects::spawn(int objectId, const std::string& fileName, int entry) {
  int slot = -1;
  for (size_t i = 0; i < slots_.objectSlotIds.size(); ++i) {
    if (slots_.objectSlotIds[i] == -1) {
      slots_.objectSlotIds[i] = static_cast<int16_t>(objectId);
      slot = static_cast<int>(i);
      break;
    }
  }
  if (slot < 0) return -1;
  if (!loadModelInEntry(slot, fileName, entry, false)) {
    slots_.objectSlotIds[static_cast<size_t>(slot)] = -1;
    return -1;
  }
  return slot;
}

int SceneObjects::spawnInArea(int objectId, const std::string& fileName, uint32_t areaId) {
  int slot = -1;
  for (size_t i = 0; i < slots_.objectSlotIds.size(); ++i) {
    if (slots_.objectSlotIds[i] == -1) {
      slots_.objectSlotIds[i] = static_cast<int16_t>(objectId);
      slot = static_cast<int>(i);
      break;
    }
  }
  if (slot < 0) return -1;
  if (!loadModel(slot, fileName, areaId)) {
    slots_.objectSlotIds[static_cast<size_t>(slot)] = -1;
    return -1;
  }
  return slot;
}

void SceneObjects::setTransform(int index, const formats::Vec3& position, const formats::Vec3& rotation) {
  ORIG_ADDR(0x0041cf50);  // SetSceneObjectTransform
  Record& r = records_[static_cast<size_t>(index)];
  r.position = position;
  r.rotation = rotation;
  if (r.node < 0) return;
  SceneNodeTree& nodes = tree(r.entry);
  nodes.setWorldPosition(r.node, position);
  SceneNode& n = nodes.node(r.node);
  n.external = buildRotationMatrix(f(rotation[0] * kDegToRad), f(rotation[1] * kDegToRad), f(rotation[2] * kDegToRad));
  n.hasExternal = true;
}

void SceneObjects::linkToScene(int index) {
  ORIG_ADDR(0x0041cbe0);  // LinkSceneChildToParent
  Record& r = records_[static_cast<size_t>(index)];
  if (r.node < 0) return;
  SceneNodeTree& nodes = tree(r.entry);
  nodes.detach(r.node);
  nodes.link(r.node, 0, -1);
  r.state = 2;
}

// Despite the name, Y points down in the game: the box maximum is the bottom of the model (`GetObjectBoundingBox`, 0x437d60).
float SceneObjects::boxTop(int index) {
  ORIG_ADDR(0x0041d050);  // ReadObjectBoundingBoxTop
  if (!valid(index)) return 0.0f;
  const Record& r = records_[static_cast<size_t>(index)];
  if (r.node < 0 || r.entry < 0) return 0.0f;
  const SceneNodeTree::Geometry g = tree(r.entry).geometry(r.node);
  return g.source ? g.source->boxMax[1] : 0.0f;
}

// For each placement with bit 1 of its 2-bit field: the first free slot of `g_wObjectSlotIdTable` gets the id, the placement keeps the
// index (`+0`), `<object name>.3DO` is loaded and placed, and bit 2 links it to the scene.
void SceneObjects::loadPlacements(uint32_t areaId, std::vector<formats::ScenePlacement>& placements) {
  ORIG_ADDR(0x00409fc0);  // LoadSceneObjects
  for (formats::ScenePlacement& pl : placements) {
    auto flag = scenario_.getTwoBitFlag(pl.flagsIndex);
    if (!flag.ok() || (flag.value() & 1) == 0) continue;
    int slot = -1;
    for (size_t i = 0; i < slots_.objectSlotIds.size(); ++i) {
      if (slots_.objectSlotIds[i] == -1) {
        slots_.objectSlotIds[i] = pl.objectId;
        slot = static_cast<int>(i);
        break;
      }
    }
    pl.slot = static_cast<int16_t>(slot);
    const formats::SceneObjectDef* def = findDefinition(pl.objectId);
    if (slot < 0 || def == nullptr) {
      fail("Scene objects: object " + std::to_string(pl.objectId) + (slot < 0 ? ": no free slot" : ": definition not found"));
      continue;
    }
    if (!loadModel(slot, def->name + ".3DO", areaId)) continue;
    setTransform(slot, {static_cast<float>(pl.position[0]), static_cast<float>(pl.position[1]), static_cast<float>(pl.position[2])},
                 {static_cast<float>(pl.rotation[0]), static_cast<float>(pl.rotation[1]), static_cast<float>(pl.rotation[2])});
    if ((flag.value() & 2) != 0) linkToScene(slot);
  }
}

void SceneObjects::loadObjects(uint32_t areaId, int32_t linkedSceneId, bool includeArea) {
  if (areaId == kNoArea) return;
  if (includeArea) {
    if (formats::Area* area = slots_.areaRecord(areaId)) loadPlacements(areaId, area->placements);
  }
  if (linkedSceneId != -1) {
    if (formats::Scene* scene = slots_.linkedSceneRecord(linkedSceneId)) loadPlacements(areaId, scene->placements);
  }
}

void SceneObjects::loadSlot(int slot, uint32_t areaId) {
  loadObjects(areaId, slots_.slot(slot).linkedSceneId, true);
}

// Placements with bit 1 set free their record and slot.
void SceneObjects::unloadPlacements(const std::vector<formats::ScenePlacement>& placements) {
  ORIG_ADDR(0x0040a200);  // UnloadSceneObjects
  for (const formats::ScenePlacement& pl : placements) {
    auto flag = scenario_.getTwoBitFlag(pl.flagsIndex);
    if (!flag.ok() || (flag.value() & 1) == 0) continue;
    const int slot = pl.slot;
    if (!valid(slot)) continue;
    unloadRecord(slot);
    slots_.objectSlotIds[static_cast<size_t>(slot)] = -1;
  }
}

void SceneObjects::unloadObjects(uint32_t areaId, int32_t linkedSceneId, bool includeArea) {
  if (includeArea && areaId != kNoArea) {
    if (formats::Area* area = slots_.areaRecord(areaId)) unloadPlacements(area->placements);
  }
  if (linkedSceneId != -1) {
    if (formats::Scene* scene = slots_.linkedSceneRecord(linkedSceneId)) unloadPlacements(scene->placements);
  }
}

// The node returns to its model's scene; the model's scene stays in the entry's node pool (freed with it).
void SceneObjects::unloadRecord(int index) {
  ORIG_ADDR(0x0041cb30);  // UnloadSceneObjectRecord
  if (!valid(index)) return;
  Record& r = records_[static_cast<size_t>(index)];
  if (r.node >= 0 && r.entry >= 0 && r.entry < 2) {
    SceneNodeTree& nodes = tree(r.entry);
    nodes.detach(r.node);
    nodes.link(r.node, -1, -1);
  }
  r.ownsNode = false;
  r.state = 0;
}

// `FindSceneRecordByTag` (0x40a340) looks for placement `id` in the active area, then in its linked scene.
bool SceneObjects::useInventoryItem(int index, ObjectLists& lists) {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode, case UseInventoryItem
  const int id = index >= 0 && static_cast<size_t>(index) < slots_.objectSlotIds.size() ? slots_.objectSlotIds[static_cast<size_t>(index)] : -1;  // GetInventorySlotItem
  const formats::SceneObjectDef* def = findDefinition(id);
  bool done;
  if (def == nullptr) {
    done = !lists.full(0);
    if (done) lists.insert(0, id);
  } else {
    ObjectLists::Header h;
    h.id = def->id;
    h.type = def->type;
    h.flags = def->flags;
    h.statId = def->statId;
    h.effectAmount = def->effectAmount;
    h.value = def->value;
    h.quantity = def->quantity;
    if (!lists.acceptsInsertion(0, h)) {
      done = true;
    } else {
      done = !lists.full(0);
      if (done) lists.insert(0, id);
    }
  }
  if (!done) return false;
  unloadRecord(index);
  if (index >= 0 && static_cast<size_t>(index) < slots_.objectSlotIds.size()) slots_.objectSlotIds[static_cast<size_t>(index)] = -1;
  const uint32_t areaId = slots_.slot(slots_.activeSlot).areaId;
  if (areaId == kNoArea) return true;
  formats::ScenePlacement* placement = nullptr;
  if (formats::Area* area = slots_.areaRecord(areaId)) {
    for (formats::ScenePlacement& pl : area->placements) {
      if (pl.objectId == id) {
        placement = &pl;
        break;
      }
    }
  }
  if (placement == nullptr) {
    auto linked = scenario_.getAreaScene(static_cast<int>(areaId));
    if (linked.ok() && linked.value() != -1) {
      if (formats::Scene* scene = slots_.linkedSceneRecord(linked.value())) {
        for (formats::ScenePlacement& pl : scene->placements) {
          if (pl.objectId == id) {
            placement = &pl;
            break;
          }
        }
      }
    }
  }
  if (placement == nullptr) return true;
  auto flag = scenario_.getTwoBitFlag(placement->flagsIndex);
  if (flag.ok() && (flag.value() & 1) != 0) {
    placement->slot = -1;
    scenario_.setTwoBitFlag(placement->flagsIndex, static_cast<uint8_t>(flag.value() & ~1));
  }
  return true;
}

// The first targetable object (state 2, not held) sets an initial best squared X/Z distance from the player's root node; the loop starts
// from it. An object farther than the best, or not beyond the distance kept between calls (`scratch`), or already targeted (`nearestId`),
// does not replace the candidate but may become the absolute nearest; any other closer object becomes the candidate. The candidate is
// returned if within 47.244 units, else the absolute nearest.
void SceneObjects::findNearest(Perso& player, int& index, float& distance, float& scratch, int nearestId) {
  ORIG_ADDR(0x0041c810);  // FindNearestSceneObject
  index = -1;
  const formats::Vec3 me = tree(player.homeEntry).position(player.root);
  const auto candidate = [&](int i) { return valid(i) && records_[static_cast<size_t>(i)].state == 2 && records_[static_cast<size_t>(i)].held == 0; };
  const auto squared = [&](int i) {
    const formats::Vec3 p = position(i);
    const float dx = f(static_cast<double>(p[0]) - me[0]);
    const float dz = f(static_cast<double>(p[2]) - me[2]);
    return f(static_cast<double>(dz) * dz + static_cast<double>(dx) * dx);
  };
  int i = 0;
  while (i < kCount && !candidate(i)) ++i;
  float nearestSq = 0.0f;  // `local_8` (uninitialized stack in the original when no object is placed: harmless, index stays -1)
  if (i < kCount) {
    index = i;
    nearestSq = squared(i);
  }
  distance = -1.0f;
  float best = nearestSq;
  int chosen = -1;
  if (i < kCount) {
    for (; i < kCount; ++i) {
      if (!candidate(i)) continue;
      const float c = squared(i);
      // `(best < c) || (c <= scratch) || (chosen = i, best = c, nearestId == i)`: when true, the candidate is unchanged.
      bool keep = false;
      if (best < c || c <= scratch) {
        keep = true;
      } else if (nearestId == i) {
        keep = true;
      }
      if (keep) {
        if (c < nearestSq) {
          index = i;
          nearestSq = c;
        }
      } else {
        chosen = i;
        best = c;
      }
    }
  }
  distance = f(std::sqrt(static_cast<double>(best)));
  if (chosen != -1 && distance <= 47.244095f) {
    index = chosen;
    scratch = best;
    return;
  }
  if (index != -1) {
    distance = f(std::sqrt(static_cast<double>(nearestSq)));
    scratch = nearestSq;
  }
}

// The node is linked to the character's left hand (`Perso+0x2c`) in its root node's scene, its external matrix removed; the record is held.
void SceneObjects::attach(Perso& p, int index) {
  ORIG_ADDR(0x0041c490);  // AttachObjectRecordToPersoRef
  if (!valid(index)) return;
  Record& r = records_[static_cast<size_t>(index)];
  p.objectRecord = index;
  r.held = 2;
  if (r.node < 0 || r.entry < 0) return;
  SceneNodeTree& nodes = tree(r.entry);
  nodes.detach(r.node);
  if (r.entry != p.homeEntry || p.root < 0) {
    fail("Scene objects: object " + std::to_string(index) + ": the character is not in the object's node pool");
    return;
  }
  nodes.link(r.node, nodes.node(p.root).owner, p.parts[PartMaing]);
  nodes.node(r.node).hasExternal = false;
}

void SceneObjects::relink(int index) {
  ORIG_ADDR(0x0041cc20);  // RelinkPersoMeshNode
  if (!valid(index)) return;
  Record& r = records_[static_cast<size_t>(index)];
  if (r.node < 0 || r.entry < 0) return;
  SceneNodeTree& nodes = tree(r.entry);
  nodes.detach(r.node);
  nodes.link(r.node, r.scene, -1);
  r.state = 1;
}

// Mode 0: the object returns to the character's scene at its placement position and orientation, and is targetable again. Non-zero
// mode frees the record (+0x5c and +0x5e to 0, node back to its model; the model's scene stays in the entry's pool, freed with it).
bool SceneObjects::detach(Perso& p, int mode) {
  ORIG_ADDR(0x0041c540);  // DetachObjectRecordFromPersoRef
  ORIG_ADDR(0x0041a140);  // DetachMeshRecordFromPerso, its twin by character slot
  const int index = p.objectRecord;
  if (!valid(index)) return false;
  Record& r = records_[static_cast<size_t>(index)];
  p.objectRecord = -1;
  if (r.node < 0 || r.entry < 0) return true;
  SceneNodeTree& nodes = tree(r.entry);
  nodes.detach(r.node);
  if (mode == 0) {
    nodes.link(r.node, 0, -1);
    nodes.resetTransform(r.node, 4);
    setTransform(index, r.position, r.rotation);
    r.held = 0;
    return true;
  }
  nodes.link(r.node, -1, -1);
  r.held = 0;
  r.ownsNode = false;
  r.state = 0;  // `+0x5e = 0`
  return true;
}

// Held-object part of `SwapActiveScene` (0x40e260), with `LookupSceneRecordById` (0x40a3c0) and the inlined part of `UnloadPersoScene`
// (0x41ad60). The mode follows `UnloadSceneObjects`, which then frees placements with bit 1 set: the object goes back there (mode 0);
// nobody would free the others, so the record is freed here (mode 1). The field is read signed, as in the binary.
void SceneObjects::dropForSceneSwap(Perso& p, uint32_t areaId) {
  if (!valid(p.objectRecord)) return;
  const formats::ScenePlacement* pl = slots_.findPlacementBySlot(areaId, p.objectRecord);
  int mode = 0;
  if (pl != nullptr) {
    const auto flag = scenario_.getTwoBitFlag(pl->flagsIndex);
    mode = flag.ok() && (flag.value() & 1) != 0 ? 0 : 1;
  }
  detach(p, mode);
}

// "tir" node link of `AddFireProjectile` (0x44d110): `LinkObjectToParent(*(record + 0xC), character scene, character +0x2C)` makes it the
// first child of the left hand; `ApplyToObjectChildren(root)` updates the character subtree and `node + 0x2C / 0x30 / 0x34` is the muzzle
// world position. A failed link (node already linked) is an error, with the original's message.
bool SceneObjects::linkMuzzle(Perso& p, formats::Vec3& position) {
  if (!valid(p.objectRecord)) return false;
  Record& r = records_[static_cast<size_t>(p.objectRecord)];
  if (r.muzzle < 0 || r.entry < 0 || r.entry != p.homeEntry || p.root < 0) return false;
  SceneNodeTree& nodes = tree(r.entry);
  if (!nodes.link(r.muzzle, nodes.node(p.root).owner, p.parts[PartMaing])) {
    fail("cant move object dans add Fire");
    return false;
  }
  nodes.applyTransforms(p.root);
  position = nodes.node(r.muzzle).renderPosition;
  return true;
}

void SceneObjects::unlinkMuzzle(Perso& p) {
  if (!valid(p.objectRecord)) return;
  const Record& r = records_[static_cast<size_t>(p.objectRecord)];
  if (r.muzzle < 0 || r.entry < 0) return;
  tree(r.entry).detach(r.muzzle);
}

std::string SceneObjects::heldName(const Perso& p) {
  if (!valid(p.objectRecord)) return {};
  const Record& r = records_[static_cast<size_t>(p.objectRecord)];
  if (r.node < 0 || r.entry < 0) return {};
  return tree(r.entry).node(r.node).name;
}

}  // namespace omikron::game
