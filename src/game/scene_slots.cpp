#include "game/scene_slots.h"

#include <algorithm>
#include <string>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

Error err(std::string message) { return Error{std::move(message)}; }

}  // namespace

// --- GameSceneSource -------------------------------------------------------------------------------------

Result<std::shared_ptr<formats::Area>> GameSceneSource::area(uint32_t areaId) {
  if (!areas_) {
    auto bytes = files_.read("IAM/AREA");
    if (!bytes.ok()) return fail(bytes.error());
    auto container = formats::IamContainer::parse(std::move(bytes.value()));
    if (!container.ok()) return fail(container.error());
    areas_.emplace(std::move(container.value()));
  }
  if (areaId >= areas_->count()) return fail("Scene slots: area " + std::to_string(areaId) + " not in IAM\\AREA");
  auto record = areas_->record(areaId);
  if (!record.ok()) return fail(record.error());
  auto parsed = formats::parseArea(record.value());
  if (!parsed.ok()) return fail(parsed.error());
  return std::make_shared<formats::Area>(std::move(parsed.value()));
}

Result<std::shared_ptr<formats::Scene>> GameSceneSource::scene(int32_t sceneId) {
  if (!scenes_) {
    auto bytes = files_.read("IAM/SCENE");
    if (!bytes.ok()) return fail(bytes.error());
    auto container = formats::IamContainer::parse(std::move(bytes.value()));
    if (!container.ok()) return fail(container.error());
    scenes_.emplace(std::move(container.value()));
  }
  if (sceneId < 0 || static_cast<size_t>(sceneId) >= scenes_->count()) {
    return fail("Scene slots: scene " + std::to_string(sceneId) + " not in IAM\\SCENE");
  }
  auto record = scenes_->record(static_cast<size_t>(sceneId));
  if (!record.ok()) return fail(record.error());
  auto parsed = formats::parseScene(record.value());
  if (!parsed.ok()) return fail(parsed.error());
  return std::make_shared<formats::Scene>(std::move(parsed.value()));
}

// --- SceneSlots -------------------------------------------------------------------------------------------

SceneSlots::SceneSlots(SceneSource& source, formats::ScenarioState& scenario, vm::TagVm& vm, SceneHooks* hooks)
    : source_(source), scenario_(scenario), vm_(vm), hooks_(hooks ? hooks : &defaultHooks_) {
  persoSlotIds.fill(-1);
  objectSlotIds.fill(-1);
}

// Registry part of `SeedScenarioStart` and `ResetObjectSlotIdTable` (0x4095b0, both callers run it first).
// The callers' `_DAT_0069bc68 = -1` write is not kept: nothing reads it.
void SceneSlots::reset() {
  ORIG_ADDR(0x0040e170);  // SeedScenarioStart
  ORIG_ADDR(0x004095b0);  // ResetObjectSlotIdTable
  vm_.clearPool();  // `ClearTagContextPool`: contexts point into records about to go
  for (Slot& s : slots_) s = Slot{};
  activeSlot = 0;
  previousAreaId = -1;
  loadStep = 0;
  persoSlotIds.fill(-1);
  objectSlotIds.fill(-1);
}

SceneSlots::Slot* SceneSlots::slotOfArea(uint32_t areaId) {
  if (areaId == kNoArea) return nullptr;
  for (Slot& s : slots_) {
    if (s.areaId == areaId) return &s;
  }
  return nullptr;
}

SceneSlots::Slot* SceneSlots::slotOfLinkedScene(int32_t linkedSceneId) {
  if (linkedSceneId == -1) return nullptr;
  for (Slot& s : slots_) {
    if (s.linkedSceneId == linkedSceneId) return &s;
  }
  return nullptr;
}

// Cameras are 0x2C-byte records with their id at +0x18. Per slot with a loaded area: the area's cameras, then the linked
// scene's if referenced; finally `IAM\GLOBAL`'s.
const formats::CameraRecord* SceneSlots::findCameraEntity(int16_t id) const {
  ORIG_ADDR(0x0040b220);  // FindEntityInSceneSlot
  for (const Slot& s : slots_) {
    if (s.areaId == kNoArea || !s.area) continue;
    for (const formats::CameraRecord& c : s.area->cameras) {
      if (c.tag == id) return &c;
    }
    if (s.linkedSceneId != -1 && s.linkedScene) {
      for (const formats::CameraRecord& c : s.linkedScene->cameras) {
        if (c.tag == id) return &c;
      }
    }
  }
  if (global_) {
    for (const formats::CameraRecord& c : global_->cameras) {
      if (c.tag == id) return &c;
    }
  }
  return nullptr;
}

// Misnamed: returns the AREA record (`g_pSceneSlotData` or slot 1's) with this id.
formats::Area* SceneSlots::areaRecord(uint32_t areaId) const {
  ORIG_ADDR(0x0040b060);  // GetSceneRef
  if (areaId == kNoArea) return nullptr;
  if (areaId == slots_[0].areaId) return slots_[0].area.get();
  if (areaId == slots_[1].areaId) return slots_[1].area.get();
  return nullptr;
}

formats::Scene* SceneSlots::linkedSceneRecord(int32_t linkedSceneId) const {
  ORIG_ADDR(0x0040b160);  // MapLinkedSceneIdToRef
  if (linkedSceneId == -1) return nullptr;
  if (linkedSceneId == slots_[0].linkedSceneId) return slots_[0].linkedScene.get();
  if (linkedSceneId == slots_[1].linkedSceneId) return slots_[1].linkedScene.get();
  return nullptr;
}

// Misnamed: searches ZONES (0x44 bytes, tag at +0x40 read as short). Per slot whose area id is >= 0 (signed): the area's
// zones, then the linked scene's if its id is >= 0.
std::optional<SceneSlots::ZoneHit> SceneSlots::findZoneByTag(int32_t tag) const {
  ORIG_ADDR(0x00406760);  // FindSceneObjectByTag
  for (int i = 0; i < kSceneSlotCount; ++i) {
    const Slot& s = slots_[static_cast<size_t>(i)];
    if (static_cast<int32_t>(s.areaId) < 0) continue;
    if (s.area) {
      for (size_t k = 0; k < s.area->zones.size(); ++k) {
        if (static_cast<int16_t>(s.area->zones[k].tag) == tag) return ZoneHit{i, false, k, &s.area->zones[k]};
      }
    }
    if (s.linkedSceneId >= 0 && s.linkedScene) {
      for (size_t k = 0; k < s.linkedScene->zones.size(); ++k) {
        if (static_cast<int16_t>(s.linkedScene->zones[k].tag) == tag) return ZoneHit{i, true, k, &s.linkedScene->zones[k]};
      }
    }
  }
  return std::nullopt;
}

Result<int32_t> SceneSlots::linkedSceneOf(uint32_t areaId) const {
  const auto linked = scenario_.getAreaScene(static_cast<int>(areaId));
  if (!linked.ok()) return fail("Scene slots: area " + std::to_string(areaId) + " outside the area -> linked scene table");
  return static_cast<int32_t>(linked.value());
}

// The search part: the area's placements, then its linked scene's.
formats::ScenePlacement* SceneSlots::findPlacement(uint32_t areaId, int32_t objectId) {
  ORIG_ADDR(0x0040a910);  // HandleObjectSelectTag
  if (areaId == kNoArea) return nullptr;
  formats::Area* area = areaRecord(areaId);
  if (!area) return nullptr;
  for (formats::ScenePlacement& pl : area->placements) {
    if (pl.objectId == objectId) return &pl;
  }
  const auto linked = linkedSceneOf(areaId);
  if (!linked.ok() || linked.value() == -1) return nullptr;
  formats::Scene* scene = linkedSceneRecord(linked.value());
  if (!scene) return nullptr;
  for (formats::ScenePlacement& pl : scene->placements) {
    if (pl.objectId == objectId) return &pl;
  }
  return nullptr;
}

// First word of the area's 0x18-byte placements, then its linked scene's.
formats::ScenePlacement* SceneSlots::findPlacementBySlot(uint32_t areaId, int slotIndex) {
  ORIG_ADDR(0x0040a3c0);  // LookupSceneRecordById
  if (areaId == kNoArea) return nullptr;
  formats::Area* area = areaRecord(areaId);
  if (!area) return nullptr;
  for (formats::ScenePlacement& pl : area->placements) {
    if (pl.slot == slotIndex) return &pl;
  }
  const auto linked = linkedSceneOf(areaId);
  if (!linked.ok() || linked.value() == -1) return nullptr;
  formats::Scene* scene = linkedSceneRecord(linked.value());
  if (!scene) return nullptr;
  for (formats::ScenePlacement& pl : scene->placements) {
    if (pl.slot == slotIndex) return &pl;
  }
  return nullptr;
}

// Misnamed: matches the placement's 2-bit field index (+0x16), not its object id (+2, `findPlacement`).
formats::ScenePlacement* SceneSlots::findPlacementByFlags(uint32_t areaId, int flagsIndex) {
  ORIG_ADDR(0x0040a2c0);  // FindScenePlacementByFlagsIndex
  if (areaId == kNoArea) return nullptr;
  formats::Area* area = areaRecord(areaId);
  if (!area) return nullptr;
  for (formats::ScenePlacement& pl : area->placements) {
    if (pl.flagsIndex == flagsIndex) return &pl;
  }
  const auto linked = linkedSceneOf(areaId);
  if (!linked.ok() || linked.value() == -1) return nullptr;
  formats::Scene* scene = linkedSceneRecord(linked.value());
  if (!scene) return nullptr;
  for (formats::ScenePlacement& pl : scene->placements) {
    if (pl.flagsIndex == flagsIndex) return &pl;
  }
  return nullptr;
}

// Misnamed: returns the runtime slot (first word of the 20-byte entry) of the spawn whose character id (second word) matches.
// Deviation: the original dereferences a missing record when no slot holds the area; here, an error.
Result<int32_t> SceneSlots::resolvePersoSlot(int32_t persoId, uint32_t areaId) const {
  ORIG_ADDR(0x0040d760);  // ResolveTaggedObjectId
  if (areaId != kNoArea) {
    const formats::Area* area = areaRecord(areaId);
    if (!area) return fail("Scene slots: area " + std::to_string(areaId) + " not in any slot");
    for (const formats::SceneSpawn& spawn : area->spawns) {
      if (spawn.persoId == persoId) return static_cast<int32_t>(spawn.slot);
    }
    auto linked = linkedSceneOf(areaId);
    if (!linked.ok()) return fail(linked.error());
    if (linked.value() != -1) {
      const formats::Scene* scene = linkedSceneRecord(linked.value());
      if (!scene) return fail("Scene slots: linked scene " + std::to_string(linked.value()) + " not in any slot");
      for (const formats::SceneSpawn& spawn : scene->spawns) {
        if (spawn.persoId == persoId) return static_cast<int32_t>(spawn.slot);
      }
    }
  }
  if (persoId == -1) return -1;
  for (size_t i = 0; i < persoSlotIds.size(); ++i) {
    if (persoSlotIds[i] == persoId) return static_cast<int32_t>(i);
  }
  return -1;
}

// Both slots in order, those with a non-negative area id: the area's character records (+0x38, +0x50), then the linked
// scene's (+0x18, +0x30) if it exists (slot +0x0C). The first record of class `classId` (+0xB0) decides: its id (+0x110)
// is looked up in `g_nPersoSlotIds`; -1 if the id is -1 or absent. The original writes the result to `args[2]`.
int32_t SceneSlots::resolveObjectPersoSlot(int32_t classId) const {
  ORIG_ADDR(0x0040b7f0);  // ResolveObjectPersoSlot
  const auto slotOf = [this](const formats::ScenePerso& p) -> int32_t {
    if (p.id == -1) return -1;
    for (size_t i = 0; i < persoSlotIds.size(); ++i) {
      if (persoSlotIds[i] == p.id) return static_cast<int32_t>(i);
    }
    return -1;
  };
  for (const Slot& slot : slots_) {
    if (slot.areaId == kNoArea) continue;
    if (slot.area) {
      for (const formats::ScenePerso& p : slot.area->persos) {
        if (p.i32At(0xB0) == classId) return slotOf(p);
      }
    }
    if (slot.linkedSceneId >= 0 && slot.linkedScene) {
      for (const formats::ScenePerso& p : slot.linkedScene->persos) {
        if (p.i32At(0xB0) == classId) return slotOf(p);
      }
    }
  }
  return -1;
}

// Both slots with a non-negative area id, area record only (not the linked scene).
const formats::SceneShortKey* SceneSlots::findShortKey(int32_t addressId) const {
  ORIG_ADDR(0x0040e5e0);  // FindSceneRecordByShortKey
  for (const Slot& slot : slots_) {
    if (slot.areaId == kNoArea || !slot.area) continue;
    for (const formats::SceneShortKey& key : slot.area->shortKeys) {
      if (key.addressId == addressId) return &key;
    }
  }
  return nullptr;
}

// Same walk as `ResolveTaggedObjectId` but returns the entry itself. The area record is found by id (slot 0 first), then
// its linked scene by the scenario table id.
// Deviation: the original dereferences a missing record; here nullptr.
formats::SceneSpawn* SceneSlots::findSpawn(int sceneSlot, int32_t persoId) {
  ORIG_ADDR(0x0040d6a0);  // FindObjectInScene
  if (sceneSlot < 0 || sceneSlot >= kSceneSlotCount) return nullptr;
  const uint32_t areaId = slots_[static_cast<size_t>(sceneSlot)].areaId;
  if (areaId == kNoArea) return nullptr;
  if (formats::Area* area = areaRecord(areaId)) {
    for (formats::SceneSpawn& spawn : area->spawns) {
      if (spawn.persoId == persoId) return &spawn;
    }
  } else {
    return nullptr;
  }
  auto linked = linkedSceneOf(areaId);
  if (!linked.ok() || linked.value() == -1) return nullptr;
  if (formats::Scene* scene = linkedSceneRecord(linked.value())) {
    for (formats::SceneSpawn& spawn : scene->spawns) {
      if (spawn.persoId == persoId) return &spawn;
    }
  }
  return nullptr;
}

// Registry part; relocation and unit conversions are in `parseScene`.
Status SceneSlots::loadScene(int slot, int32_t linkedSceneId) {
  ORIG_ADDR(0x0040c120);  // LoadSceneResource
  auto scene = source_.scene(linkedSceneId);
  if (!scene.ok()) return err(scene.error());
  Slot& s = slots_[static_cast<size_t>(slot)];
  s.linkedScene = std::move(scene.value());
  s.linkedSceneId = linkedSceneId;
  return std::nullopt;
}

// Registry part. Frees the slot's old linked scene, but not its tag context.
Status SceneSlots::loadArea(uint32_t areaId, int slot) {
  ORIG_ADDR(0x0040cc90);  // LoadAreaResource
  auto linked = linkedSceneOf(areaId);
  if (!linked.ok()) return err(linked.error());
  auto area = source_.area(areaId);
  if (!area.ok()) return err(area.error());

  Slot& s = slots_[static_cast<size_t>(slot)];
  s.area = std::move(area.value());
  if (slot == activeSlot) hooks_->shopStockLoaded(*s.area);
  s.areaId = areaId;
  s.linkedScene.reset();
  if (linked.value() == -1) {
    s.linkedSceneId = -1;
  } else if (auto e = loadScene(slot, linked.value())) {
    return e;
  }
  loadStep = 1;
  return std::nullopt;
}

// Creates the context of a record's entry script (field +0x04) and pushes parameter 1: the script runs at the next
// context advance. The original stores the context pointer at record+0x00.
Status SceneSlots::createEntryContext(int slot, std::shared_ptr<formats::Scene> record, vm::TagContext*& out) {
  vm::TagContext* ctx = vm_.createContext(static_cast<uint8_t>(slot), record->record, record->entryScript);
  if (!ctx) return err("Scene slots: tag context pool full");
  out = ctx;
  vm_.addParam(*ctx, vm::kTagParamEntry1);
  return std::nullopt;
}

// During the call the active slot is `slot` and the previous area is `areaId`; afterwards the active slot is restored, and
// the previous area too unless it was -1, in which case it stays `areaId`.
Status SceneSlots::activate(uint32_t areaId, int slot) {
  ORIG_ADDR(0x0040bfb0);  // ActivateSceneSlot
  const int savedActive = activeSlot;
  const int32_t savedPrevious = previousAreaId;
  activeSlot = slot;
  previousAreaId = static_cast<int32_t>(areaId);

  Slot* owner = slotOfArea(areaId);
  if (!owner || !owner->area) return err("Scene slots: area " + std::to_string(areaId) + " not in any slot");
  if (auto e = createEntryContext(slot, owner->area, owner->areaContext)) return e;

  auto linked = linkedSceneOf(areaId);
  if (!linked.ok()) return err(linked.error());
  if (linked.value() != -1) {
    Slot* sceneOwner = slotOfLinkedScene(linked.value());
    if (!sceneOwner || !sceneOwner->linkedScene) return err("Scene slots: linked scene " + std::to_string(linked.value()) + " not in a slot");
    if (auto e = createEntryContext(slot, sceneOwner->linkedScene, sceneOwner->sceneContext)) return e;
  }
  activeSlot = savedActive;
  if (savedPrevious != -1) previousAreaId = savedPrevious;
  return std::nullopt;
}

// Frees the linked scene's entry context, the area's, then all contexts of the slot.
void SceneSlots::releaseTagContexts(int slot) {
  ORIG_ADDR(0x0040c090);  // ReleaseSceneTagContexts
  Slot& s = slots_[static_cast<size_t>(slot)];
  if (s.areaId != kNoArea) {
    auto linked = linkedSceneOf(s.areaId);
    if (linked.ok() && linked.value() > -1) {
      if (Slot* owner = slotOfLinkedScene(linked.value())) {
        vm_.freeContext(owner->sceneContext);
        owner->sceneContext = nullptr;
      }
    }
    if (Slot* owner = slotOfArea(s.areaId)) {
      vm_.freeContext(owner->areaContext);
      owner->areaContext = nullptr;
    }
  }
  // Drop references to the slot contexts the pool will free (before freeing: they are still read here).
  for (Slot& other : slots_) {
    if (other.areaContext && other.areaContext->sceneSlot == slot) other.areaContext = nullptr;
    if (other.sceneContext && other.sceneContext->sceneSlot == slot) other.sceneContext = nullptr;
  }
  vm_.freeContextsOfScene(static_cast<uint8_t>(slot));
}

// Like the original, frees only the area record: the linked scene record is kept, only its id is reset to -1.
void SceneSlots::release(int slot) {
  ORIG_ADDR(0x0040d850);  // ReleaseSceneSlotResources
  Slot& s = slots_[static_cast<size_t>(slot)];
  if (s.areaId != kNoArea) {
    releaseTagContexts(slot);
    hooks_->unloadSlotContent(s.areaId, s.linkedSceneId, true);
    s.area.reset();
  }
  s.areaId = kNoArea;
  s.linkedSceneId = -1;
}

// `SetAsyncLoadChunkSize(1)` before `LoadAreaResource`: the new decor is read in 128 KB blocks, one per frame.
// Deviation: `ReleaseSkyMesh` is called only if both areas are loaded; the original reads the other slot unchecked.
Status SceneSlots::switchAreaSlot(int slot, uint32_t areaId) {
  ORIG_ADDR(0x00402b70);  // SwitchAreaSlot
  Slot& s = slots_[static_cast<size_t>(slot)];
  if (s.areaId == areaId) {
    if (formats::Area* area = areaRecord(areaId)) hooks_->areaColorsRefreshed(areaId, *area);
    return std::nullopt;
  }
  if (s.areaId != kNoArea) {
    releaseTagContexts(slot);
    hooks_->unloadSlotContent(s.areaId, s.linkedSceneId, true);
    s.area.reset();
    s.areaId = kNoArea;
    s.linkedSceneId = -1;
  }
  hooks_->zonesChanged(slot);
  hooks_->setAsyncChunkSize(1);
  if (auto e = loadArea(areaId, slot)) return e;
  // `LoadAreaResource` ends with one `LoadSceneSlotAsync` turn: step 1 (async decor) runs here, during the opcode; the rest
  // once the reads finish.
  if (auto turn = loadSlotAsync(slot); !turn.ok()) return err(turn.error());

  const Slot& active = slots_[static_cast<size_t>(activeSlot)];
  const Slot& other = slots_[static_cast<size_t>(1 - activeSlot)];
  if (active.areaId != kNoArea && active.area && other.area && active.area->sky.empty() && other.area->sky.empty()) {
    hooks_->releaseAreaScene();
  }
  return std::nullopt;
}

// Command 9 `SwitchSceneSlot`. The argument is the id of the area switched to; the observed caller is
// `MoveCharacterWithCollision`.
bool SceneSlots::switchActiveSlot(int32_t areaId) {
  ORIG_ADDR(0x004067d0);  // ExecuteScenarOpcode
  previousAreaId = areaId;
  if (slots_[static_cast<size_t>(1 - activeSlot)].areaId == kNoArea) return false;
  hooks_->flipActiveSceneOrder();
  activeSlot = 1 - activeSlot;
  hooks_->zonesChanged(activeSlot);
  const Slot& s = slots_[static_cast<size_t>(activeSlot)];
  if (s.area && s.area->music != 0 && s.area->music != musicTrack) {
    hooks_->setAsyncChunkSize(2);  // music is read in 64 KB blocks
    hooks_->playAreaMusic(s.area->music);
    musicTrack = s.area->music;
    hooks_->setAsyncChunkSize(0);
  }
  if (s.area) hooks_->activeAreaObjectListChanged(*s.area);
  return true;
}

// 9-step machine; steps 1 to 8 load assets through `SceneHooks::loadAssets`.
Result<bool> SceneSlots::loadSlotAsync(int slot) {
  ORIG_ADDR(0x0040c7e0);  // LoadSceneSlotAsync
  Slot& s = slots_[static_cast<size_t>(slot)];
  if (!s.area) return false;
  const uint32_t areaId = s.areaId;
  if (loadStep == 0) return true;

  for (;;) {
    switch (loadStep) {
      case 1:
        hooks_->loadAssets(1, slot, areaId, *s.area, s.linkedScene.get());
        loadStep = 2;
        break;
      case 2: case 3: case 4: case 5: case 6: case 7: case 8:
        if (!hooks_->assetsLoaded()) return false;
        hooks_->loadAssets(loadStep, slot, areaId, *s.area, s.linkedScene.get());
        ++loadStep;
        break;
      case 9: {
        hooks_->areaSettingsApplied(slot, *s.area);
        // Same contexts as `ActivateSceneSlot`, active slot and previous area untouched (restored).
        if (auto e = activate(areaId, slot)) return fail(e->message);
        hooks_->zonesChanged(slot);
        loadStep = 0;
        return true;
      }
      default:
        return fail("Scene slots: unknown LoadSceneSlotAsync step " + std::to_string(loadStep));
    }
  }
}

// The three event tables have 8-byte entries (script, type): linked scene (+0x24 / +0x36), area (+0x44 / +0x56),
// `IAM\GLOBAL` (+0x08 / +0x18); the first holding the event wins. The type picks local variable 0: the character id of
// `persoParam` (types 0 to 3, 5 to 0xC) or the inventory object (types 4, 0x14, 0x19).
Status SceneSlots::addZone(int32_t eventId, int sceneSlot, int32_t persoParam) {
  ORIG_ADDR(0x00409420);  // AddZoneToScene
  if (sceneSlot < 0 || sceneSlot >= kSceneSlotCount) return err("Scene slots: invalid scene slot");
  const Slot& s = slots_[static_cast<size_t>(sceneSlot)];

  struct Found {
    uint32_t script;
    int16_t type;
    std::span<const uint8_t> code;
  };
  std::optional<Found> found;
  if (s.linkedSceneId != -1 && s.linkedScene) {
    for (const formats::SceneAddress& a : s.linkedScene->addresses) {
      if (static_cast<int16_t>(a.group) == eventId) {
        found = Found{a.scriptOffset, static_cast<int16_t>(a.group), s.linkedScene->record};
        break;
      }
    }
  }
  if (!found && s.areaId != kNoArea && s.area) {
    for (const formats::SceneAddress& a : s.area->addresses) {
      if (static_cast<int16_t>(a.group) == eventId) {
        found = Found{a.scriptOffset, static_cast<int16_t>(a.group), s.area->record};
        break;
      }
    }
  }
  if (!found && global_) {
    for (const formats::GlobalEventScript& g : global_->scripts) {
      if (g.type == eventId) {
        found = Found{g.scriptOffset, g.type, global_->record};
        break;
      }
    }
  }
  if (!found) return std::nullopt;  // unknown event: the original does nothing

  vm::TagContext* ctx = vm_.createContext(static_cast<uint8_t>(sceneSlot), found->code, found->script);
  if (!ctx) return err("Scene slots: tag context pool full");
  std::array<int16_t, 4> locals{static_cast<int16_t>(eventId), 0, 0, 0};
  switch (found->type) {
    case 0: case 1: case 2: case 3: case 5: case 6: case 7: case 8: case 9: case 10: case 11: case 12:
      locals[1] = hooks_->persoIdBySlot(persoParam);
      break;
    case 4: case 0x14: case 0x19:
      locals[1] = hooks_->inventorySlotItem(persoParam);
      break;
    default:
      break;
  }
  ctx->locals = locals;
  if (found->type == 0) vm_.lastZoneSlot = ctx->poolSlot;
  if (found->type != 0x19) {
    vm_.addParam(*ctx, vm::kTagParamEntry1);
    vm_.addParam(*ctx, vm::kTagParamFree);
    return std::nullopt;
  }
  ctx->cursor = found->script;
  ctx->state = vm::kTagStateRunning;
  auto run = vm_.run(*ctx);
  vm_.freeContext(ctx);
  if (!run.ok()) return err(run.error());
  return std::nullopt;
}

// For each slot holding the area: unloads the area's old linked scene (context, characters, objects), loads the new one
// and creates its entry context; then records the link in the scenario table.
Status SceneSlots::loadLinkedScene(uint32_t areaId, int32_t sceneId) {
  ORIG_ADDR(0x00403950);  // LoadTagLinkedScene
  auto old = linkedSceneOf(areaId);
  if (!old.ok()) return err(old.error());
  for (int i = 0; i < kSceneSlotCount; ++i) {
    Slot& s = slots_[static_cast<size_t>(i)];
    if (s.areaId != areaId) continue;
    if (old.value() != -1) {
      if (Slot* owner = slotOfLinkedScene(old.value())) {
        vm_.freeContext(owner->sceneContext);
        owner->sceneContext = nullptr;
      }
      hooks_->unloadSlotContent(areaId, old.value(), false);
    }
    if (auto e = loadScene(i, sceneId)) return e;
    hooks_->linkedSceneLoaded(areaId, sceneId);
    if (auto e = createEntryContext(i, s.linkedScene, s.sceneContext)) return e;
  }
  if (!scenario_.setAreaScene(static_cast<int>(areaId), static_cast<int16_t>(sceneId))) {
    return err("Scene slots: area " + std::to_string(areaId) + " outside the area -> linked scene table");
  }
  hooks_->zonesChanged(activeSlot);
  return std::nullopt;
}

// If the unloaded slot is the caller's, sets the caller's flag 8 (the script must no longer free the scene at block end).
// The original does not free the linked scene record here, yet its pointer ends up 0: done by an unidentified function.
Status SceneSlots::unloadLinkedScene(uint32_t areaId, vm::TagContext& caller) {
  ORIG_ADDR(0x00403af0);  // UnloadTagLinkedScene
  for (int i = 0; i < kSceneSlotCount; ++i) {
    Slot& s = slots_[static_cast<size_t>(i)];
    if (s.areaId != areaId) continue;
    auto linked = linkedSceneOf(areaId);
    if (!linked.ok()) return err(linked.error());
    if (linked.value() == -1) continue;
    if (Slot* owner = slotOfLinkedScene(linked.value())) {
      vm_.freeContext(owner->sceneContext);
      owner->sceneContext = nullptr;
    }
    hooks_->unloadSlotContent(areaId, linked.value(), false);
    s.linkedSceneId = -1;
    if (i == caller.sceneSlot) caller.flags |= vm::kTagFlagSceneSlot;
  }
  if (!scenario_.setAreaScene(static_cast<int>(areaId), -1)) {
    return err("Scene slots: area " + std::to_string(areaId) + " outside the area -> linked scene table");
  }
  hooks_->zonesChanged(activeSlot);
  return std::nullopt;
}

void SceneSlots::forgetContext(const vm::TagContext* ctx) {
  for (Slot& s : slots_) {
    if (s.areaContext == ctx) s.areaContext = nullptr;
    if (s.sceneContext == ctx) s.sceneContext = nullptr;
  }
}

}  // namespace omikron::game
