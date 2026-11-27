#include "game/scenario_zones.h"

#include <cmath>

#include "core/orig_addr.h"

namespace omikron::game {

// Command 7 of `ExecuteScenarOpcode`. The tag is compared as `short` (bit 15, "single use", is part of it). The `switch` `break`
// returns 1 like the other commands.
// Deviation: the original does not check for a free slot (it writes to address 0xA); here the creation is refused and counted.
bool ScenarioBlocks::activate(const formats::SceneZone& zone, int sceneSlot) {
  ORIG_ADDR(0x004067d0);  // ActivateScenarioBlock
  const int16_t tag = static_cast<int16_t>(zone.tag);
  for (Slot& s : slots) {
    if (s.tag != tag) continue;
    if (s.state == 3) s.state = 2;
    if (s.state == 5) s.state = 4;
    return true;
  }
  for (Slot& s : slots) {
    if (s.tag != -1) continue;
    s.tag = tag;
    s.state = 1;
    s.zone = &zone;
    s.sceneSlot = static_cast<int16_t>(sceneSlot);
    ++activeCount;
    return true;
  }
  ++overflows;
  return false;
}

// Writes neither the zone nor the scene slot.
void ScenarioBlocks::reset() {
  ORIG_ADDR(0x00406730);  // ResetSceneObjectTagContexts
  for (Slot& s : slots) {
    s.context = nullptr;
    s.state = 0;
    s.tag = -1;
  }
  activeCount = 0;
}

// `AdvanceTagContextState` (0x408220), parameter 4: only the context pointer is cleared (slot state and tag are unchanged).
void ScenarioBlocks::forgetContext(const vm::TagContext* ctx) {
  for (Slot& s : slots) {
    if (s.context == ctx) s.context = nullptr;
  }
}

// Parity of the edges crossing the ray towards -X from the point, in X and Z (vertex Y is not read). Integer vertices go through
// `FILD`; edge bounds pass through float words (24-bit rounding) and products are computed in extended precision, exact in double.
// Only the first `prevZ` is the exact integer (not yet stored as float): no effect while coordinates fit in 24 bits.
bool pointInQuad(const int32_t (&c)[4][3], float x, float z) {
  ORIG_ADDR(0x0048c880);  // CheckPointInQuad
  bool inside = false;
  float prevX = static_cast<float>(c[3][0]);
  double prevZ = static_cast<double>(c[3][2]);
  for (int i = 0; i < 4; ++i) {
    const double curXExact = static_cast<double>(c[i][0]);
    const float curX = static_cast<float>(c[i][0]);
    const float curZ = static_cast<float>(c[i][2]);
    double minX, maxX, zAtMin, zAtMax;
    if (curXExact <= static_cast<double>(prevX) || std::isnan(prevX)) {
      minX = curX;
      maxX = prevX;
      zAtMin = curZ;
      zAtMax = prevZ;
    } else {
      minX = prevX;
      maxX = curX;
      zAtMin = static_cast<double>(static_cast<float>(prevZ));  // stored as float
      zAtMax = curZ;
    }
    const bool below = curX < x;
    const bool notRight = x <= prevX || std::isnan(x) || std::isnan(prevX);
    if (below == notRight) {
      const double a = (maxX - minX) * (static_cast<double>(z) - zAtMin);
      const double b = (static_cast<double>(x) - minX) * (zAtMax - zAtMin);
      if (a < b) inside = !inside;
    }
    prevX = curX;
    prevZ = curZ;
  }
  return inside;
}

// Orientation test of `ScanScenarioZones` (0x467833..0x4678e4). Sector [center - half, center + half] in integer degrees; outside
// [0, 360] the sector is shifted by 360 (low edge negative and yaw >= 180) or the yaw is (high edge above 360 and yaw < 180).
// x87 comparisons: a NaN yaw is refused.
bool facingAccepts(const formats::SceneZone& zone, float yaw) {
  const uint16_t width = static_cast<uint16_t>(zone.facingWidth);
  if (width == 0) return true;
  const int half = width >> 1;
  const int center = static_cast<uint16_t>(zone.facingAngle);
  int lo = center - half;
  int hi = half + center;
  double y = yaw;
  const bool below180 = yaw < 180.0f || std::isnan(yaw);
  if (lo < 0) {
    if (!below180) {
      lo += 360;
      hi += 360;
    }
  } else if (hi > 360 && below180) {
    y = static_cast<double>(yaw) - -360.0;
  }
  if (std::isnan(y) || y < static_cast<double>(lo)) return false;
  return !(y > static_cast<double>(hi));
}

// Triggered from `World::Listener::zonesChanged` and `SceneHooks::zonesChanged`. Each scene slot (0 then 1) holding an area adds its
// active zones, then those of its linked scene; the polygon bit is the slot number.
bool ScenarioZones::rebuild(const SceneSlots& slots, const std::function<bool(int16_t tag)>& isActive) {
  ORIG_ADDR(0x00406560);  // AddSceneZonesToCollision, first half
  grid_.removeAll();
  refs_.clear();
  auto add = [&](int slot, bool linked, const std::vector<formats::SceneZone>& zones) {
    for (size_t k = 0; k < zones.size(); ++k) {
      if (!isActive(static_cast<int16_t>(zones[k].tag))) continue;
      refs_.push_back(ZoneRef{slot, linked, k, &zones[k]});
      if (!grid_.addPolygon(static_cast<uint32_t>(refs_.size()), zones[k].corners, static_cast<uint32_t>(slot))) {
        grid_.removeAll();
        refs_.clear();
        errors_.push_back("cant add zone !");
        return false;
      }
    }
    return true;
  };
  for (int s = 0; s < kSceneSlotCount; ++s) {
    const SceneSlots::Slot& slot = slots.slot(s);
    if (slot.areaId == kNoArea || !slot.area) continue;
    if (!add(s, false, slot.area->zones)) return false;
    if (slot.linkedSceneId != -1 && slot.linkedScene && !add(s, true, slot.linkedScene->zones)) return false;
  }
  return true;
}

bool ScenarioZones::rebuild(const SceneSlots& slots, const formats::ScenarioState& scenario) {
  return rebuild(slots, [&](int16_t tag) {
    const auto flag = scenario.getScenarioFlag(static_cast<uint32_t>(static_cast<int32_t>(tag)));
    return flag.ok() && flag.value() != 0;
  });
}

void ScenarioZones::purgeContexts(const SceneSlots& slots, vm::TagVm& vm) {
  ORIG_ADDR(0x00406560);  // AddSceneZonesToCollision, second half
  for (size_t i = 0; i < vm::kTagPoolSize; ++i) {
    vm::TagContext* ctx = vm.context(i);
    if (!ctx || ctx->tagId == -1) continue;
    if (slots.findZoneByTag(ctx->tagId)) continue;
    for (ScenarioBlocks::Slot& s : blocks.slots) {
      if (s.context != ctx) continue;
      s.context = nullptr;
      s.tag = -1;
      --blocks.activeCount;
      s.state = 0;
      if (blocks.activeCount < 0) blocks.activeCount = 0;
    }
    vm.freeContext(ctx);
  }
}

// Called by `FollowCharacterPath` (walk states), `CheckCharacterControl` (deaths), `UpdateScriptStateMachine`, `UpdateCutsceneSequence`
// and `UpdateCameraSystem`. Debug counters (`g_bDebugObjectCapture`) are left out.
// Deviation: for a character without a polygon row (all but the player: `Perso+0x50C` is -1) the original reads memory before its
// row table; here the flag is cleared and nothing is tested.
void ScenarioZones::scan(Perso& perso, float radius) {
  ORIG_ADDR(0x00467770);  // ScanScenarioZones
  perso.quadActivated = 0;
  if (perso.polygonRow < 0 || perso.polygonRow >= grid_.capacity()) {
    ++scansWithoutRow_;
    return;
  }
  const float position[3] = {perso.position[0], perso.position[1], perso.position[2]};
  int cursor = grid_.sortAndCull(perso.polygonRow, position, radius);
  uint32_t polygon = 0, bit = 0;
  const bool demo = host_->demoMode();
  while (grid_.next(cursor, polygon, bit)) {
    const ZoneRef& ref = refs_[polygon - 1];
    if (!pointInQuad(ref.zone->corners, position[0], position[2])) continue;
    if (observer_) observer_(8, ref, static_cast<int>(bit));
    if (!demo) host_->cameraFromSceneEntity(ref);
    if (!facingAccepts(*ref.zone, perso.yaw)) continue;
    if (observer_) observer_(7, ref, static_cast<int>(bit));
    if (!demo) blocks.activate(*ref.zone, static_cast<int>(bit));
    perso.quadActivated = 1;
  }
}

}  // namespace omikron::game
