#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "core/result.h"
#include "formats/wre.h"
#include "render/ui_command_list.h"

namespace omikron::game {

// Shooting-screen radar (I2D 0x21 "SHOOT MECA" and 0x22 "SHOOT HUMAN", element 0x4C4388 shared by both): the area's
// `RADAR\<name>.WRE` wireframe map seen from above, rotated with the player's heading, the player (blue square) and the
// characters that fire (red squares), inside the element rectangle.
//
// `LoadMap2D` loads it with the navigation map (`LoadRadarMap`: only nine known areas, always switches it off); opcodes
// 0x92 `EnableTagRadar` / 0x93 `DisableTagRadar` and opening the mech screen switch it on; each screen sets the rectangle
// and camera distance. Nothing in the simulation depends on it: the "has fired" marks are only read by the radar.
class Radar {
 public:
  static constexpr int kSlots = 100;  // `GetPersoByIndex(0..99)` and the 100 "has fired" marks (`DAT_004eb678`)

  // Clip rectangle in screen pixels (`g_dwRadarClipLeft`, `g_nRadarClipTop`, `g_dwRadarClipRight`, `g_dwRadarClipBottom`).
  struct Clip {
    int32_t left = 0, top = 0, right = 0, bottom = 0;
  };
  // Element 0x4C4388 rectangle in 640 x 480 (`g_wRadarElementX/Y/Width/Height`, its first four words; each screen rewrites them).
  struct Element {
    int16_t x = 0x1C2, y = 8, width = 0xB4, height = 0xB4;
  };

  // Player (`g_pPlayerPerso` +0xF4..+0xFC, heading +0x1A4 in degrees) and active scene projection (`g_pActiveScene`
  // +0xE4 / +0xE8, viewport +0x19C / +0x19E).
  struct View {
    std::array<float, 3> player{};
    float yaw = 0;
    float scaleX = 0, scaleY = 0;
    uint16_t viewportWidth = 640, viewportHeight = 480;
  };
  // One character slot: scene state +0x51B, position +0xF4, state +0x194.
  struct Contact {
    uint8_t sceneState = 0;  // 2: linked to the scene
    bool player = false;     // the slot is `g_pPlayerPerso`
    int32_t state = 0;       // `PersoState`: 0 Idle, 3 Shooting
    std::array<float, 3> position{};
  };

  explicit Radar(bool& enabled) : enabled_(enabled) {}

  // `LoadRadarMap`: `mapName` is the navigation map ("SOUKT.MPT"), its last three characters become "WRE". Switches the
  // radar off; for one of the nine known areas (exact, case-sensitive match) sets the scale, reads `RADAR\<name>` and
  // clears the marks. An unreadable file leaves the radar without a map.
  void load(const std::string& mapName, const std::function<Result<std::vector<uint8_t>>(const std::string& path)>& read);
  // `FreeRadarMapFile` (0x42efe0).
  void free() { map_.reset(); }

  // Radar part of `InitializeShootMecaScreen`: switched on, element (0x1C8, 8, 0xAE, 0x83), camera at 275.59 units.
  void setupMecaScreen(int screenWidth, int screenHeight);
  // Radar part of `InitializeShootHumanScreen`: element (0x1C2, 8, 0xB4, 0xB4), camera at 354.33 units; the element is
  // shown (`SetObjectRenderFlags(0x4c4388, 0x40000001, 0)`).
  void setupHumanScreen(int screenWidth, int screenHeight);

  // Nothing when off or without a map. Otherwise segments (Gouraud lines, priority 4 to 6), player (6) and characters (5);
  // characters in state Shooting get their mark.
  void render(const View& view, const std::array<Contact, kSlots>& contacts, render::Ui2dList& list);

  // `RenderShootHealthGauge` hides the element (flag 0x40000001) when the radar is off or without a map.
  bool hidden() const { return !enabled_ || !map_; }

  bool enabled() const { return enabled_; }
  const formats::WreFile* map() const { return map_ ? &*map_ : nullptr; }
  float scale() const { return scale_; }
  float distance() const { return distance_; }
  const Clip& clip() const { return clip_; }
  const Element& element() const { return element_; }
  const std::array<uint32_t, kSlots>& marks() const { return marks_; }

  // For tests, which set these globals by hand.
  void setState(float scale, float distance, const Clip& clip) {
    scale_ = scale;
    distance_ = distance;
    clip_ = clip;
  }
  void setMap(formats::WreFile map) { map_ = std::move(map); }
  std::array<uint32_t, kSlots>& marks() { return marks_; }

 private:
  void setupElement(Element element, int screenWidth, int screenHeight);

  bool& enabled_;                         // `g_dwRadarEnabled` (also `World::radarEnabled`, written by opcodes 0x92 / 0x93)
  std::optional<formats::WreFile> map_;   // `g_pRadarMapFileData`
  float scale_ = 0;                       // `g_flRadarMapScale`: camera height above the player
  float distance_ = 236.22047f;           // `_DAT_004c4134`: camera distance behind the player (executable value before the first screen)
  Clip clip_;
  Element element_;
  std::array<uint32_t, kSlots> marks_{};  // `DAT_004eb678`: the character has fired (dark red while it stays Idle)
};

// `ClipAndQueue2DLine`: clips the segment to the rectangle and queues it (`Queue2DLineCommand`, flags 0x18).
void clipAndQueue2dLine(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color0, uint32_t color1, const Radar::Clip& clip, int priority, render::Ui2dList& list);
// `QueueClippedColorQuad`: solid rectangle (corners in any order) clamped to the clip, flags 4.
void queueClippedColorQuad(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint8_t r, uint8_t g, uint8_t b, uint8_t a, const Radar::Clip& clip, int priority, render::Ui2dList& list);

}  // namespace omikron::game
