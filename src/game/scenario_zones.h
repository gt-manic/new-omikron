#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "formats/iam_scene.h"
#include "formats/iam_state.h"
#include "game/perso.h"
#include "game/scene_polygons.h"
#include "game/scene_slots.h"
#include "vm/tag_interpreter.h"

namespace omikron::game {

// Scenario block slots (`g_dwScenarioTagContextSlots`, 0x4E6B30, 16 slots of 16 bytes): a block is an action zone (quad of
// `IAM\SCENE` / `IAM\AREA`) the player stands in. `ActivateScenarioBlock` creates and refreshes them; `ScenarioEngine` consumes them
// (`UpdateScenarMode` mode 1: states 1 -> 3 -> 2 -> 5, tag contexts of modes 1 to 3).
class ScenarioBlocks {
 public:
  static constexpr int kCount = 16;
  struct Slot {
    vm::TagContext* context = nullptr;            // +0x00: zone script context (created at state 1), stale until freed, see `forgetContext`
    const formats::SceneZone* zone = nullptr;     // +0x04: the zone (the original stores `zone + 0x0C`, the polygon)
    int16_t state = 0;                            // +0x08: 0 free; 1 to create; 2 action pending; 3 active; 4, 5 single use
    int16_t tag = -1;                             // +0x0A: zone tag, bit 15 included (-1: free slot)
    int16_t sceneSlot = 0;                        // +0x0C: the zone's scene slot (0 or 1)
  };
  std::array<Slot, kCount> slots;
  int activeCount = 0;  // `g_nActiveScenarBlockCount`
  size_t overflows = 0;  // creations refused for lack of a free slot (the original then writes to address 0xA)

  // `ActivateScenarioBlock` (0x4067d0, command 7 of `ExecuteScenarOpcode`): if a slot already holds the zone's tag, state 3 becomes
  // 2 and 5 becomes 4; otherwise the first free slot takes the zone at state 1. Returns true like the original; false when all are taken.
  bool activate(const formats::SceneZone& zone, int sceneSlot);

  // `ResetSceneObjectTagContexts` (0x406730): all slots become free (null context, state 0, tag -1) and the count returns to zero.
  // The original also clears `g_nActiveTagScriptDepth` (`vm::TagVm::activeScriptDepth`, left to the caller). Zone and scene slot are kept.
  void reset();
  // `AdvanceTagContextState` (0x408220), parameter 4: the freed context (if tagged) is removed from the block slots citing it.
  void forgetContext(const vm::TagContext* ctx);
};

// A quad registered in the grid: the zone and where it comes from.
struct ZoneRef {
  int slot = 0;          // scene slot (0 or 1)
  bool linked = false;   // zone of the linked scene (otherwise of the area)
  size_t index = 0;      // index in the record's zone array
  const formats::SceneZone* zone = nullptr;
};

// `ScanScenarioZones` (0x467770) and what feeds it: collision polygons of the active zones (`AddSceneZonesToCollision`), the
// sort-and-cull grid (`ScenePolygonGrid`) and `ActivateScenarioBlock`. `scan` clears `Perso+0x51D`, culls the character's box
// (position +- radius) against the zone boxes, then for each visible zone containing the character in X and Z (`CheckPointInQuad`):
// command `CameraFromSceneEntity`, then, if the zone has no activation sector or the yaw is inside it, `ActivateScenarioBlock` and
// `Perso+0x51D` set.
class ScenarioZones {
 public:
  class Host {
   public:
    virtual ~Host() = default;
  // `ExecuteScenarCommand(CameraFromSceneEntity, ...)`: the player is in the zone's quad. The original reads the zone's camera entity
  // (`+0x42`, `SceneZone::reserved`: -1 in `IAM\SCENE` zones, a scene camera label in some `IAM\AREA` zones) and, if any, sets the
  // camera (mode 0xC).
    virtual void cameraFromSceneEntity(const ZoneRef&) {}
  // `g_bViewerMode`: `ExecuteScenarCommand` then does nothing (`Perso+0x51D` is still set).
    virtual bool demoMode() { return false; }
  };
  // Scenario commands emitted by `scan`, in order: (command 8 or 7, zone, scene slot).
  using Observer = std::function<void(int command, const ZoneRef&, int sceneSlot)>;

  explicit ScenarioZones(Host* host = nullptr) : host_(host ? host : &defaultHost_) {}
  void setHost(Host* host) { host_ = host ? host : &defaultHost_; }

  ScenePolygonGrid& grid() { return grid_; }
  const ScenePolygonGrid& grid() const { return grid_; }
  ScenarioBlocks blocks;
  void setObserver(Observer observer) { observer_ = std::move(observer); }

  // `AddSceneZonesToCollision` (0x406560), first half: removes every polygon, then adds those of the zones where `isActive(tag)`
  // (`GetScenarioFlag`), slot 0 then 1 (area zones, then linked scene). False when the grid is full (the original logs an error).
  bool rebuild(const SceneSlots& slots, const std::function<bool(int16_t tag)>& isActive);
  bool rebuild(const SceneSlots& slots, const formats::ScenarioState& scenario);
  // Second half: frees the tag contexts whose zone no longer exists in the slots (and empties their block slot).
  void purgeContexts(const SceneSlots& slots, vm::TagVm& vm);

  // `radius` is the float read from the root node of the character's model (`PersoSystem::polygonRadius`).
  void scan(Perso& perso, float radius);

  // Zones registered in the grid, in insertion order.
  const std::vector<ZoneRef>& zones() const { return refs_; }
  const std::vector<std::string>& errors() const { return errors_; }
  size_t scansWithoutRow() const { return scansWithoutRow_; }

 private:
  Host defaultHost_;
  Host* host_;
  ScenePolygonGrid grid_;
  std::vector<ZoneRef> refs_;  // polygon k + 1
  Observer observer_;
  std::vector<std::string> errors_;
  size_t scansWithoutRow_ = 0;
};

// `CheckPointInQuad` (0x48c880): is (x, z) inside the quad seen from above (ray crossing parity, vertices converted to floats)?
bool pointInQuad(const int32_t (&corners)[4][3], float x, float z);

// Orientation test of `ScanScenarioZones`: is the character's yaw (degrees) in the zone's activation sector? Zero width accepts any yaw.
bool facingAccepts(const formats::SceneZone& zone, float yaw);

}  // namespace omikron::game
