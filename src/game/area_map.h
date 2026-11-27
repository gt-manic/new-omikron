#pragma once

#include <cstdint>

namespace omikron::game::ui {

// Slider map tables (`DrawAreaLocationOverlay`, 0x49e6f0; Sneak background page, class 0x004df190), extracted from
// `Runtime.exe` by `tools/gen_area_map_tables.py` into `area_map_tables.cpp`.
//
// Cities (0x004df1f8, 0x34 bytes): id (+0x00, what `LoadSceneBackgroundImage` writes into the map element), name (+0x04,
// 32 bytes: the area's uppercase decor name, also `Images\<name>.bmp`) and map frame (+0x24 origin X, +0x28 origin Z,
// +0x2C scale X, +0x30 scale Z): world (x, z) lands at ((x - originX) * width / scaleX, (z - originZ) * height / scaleZ)
// in the element. Places (0x004df2c8, 0x2c bytes): name (32 bytes, in the game's five languages: the destination label
// after the city name) and position (+0x20 X, +0x24 Y unused, +0x28 Z); they replace the destination's shortkey.
constexpr int kMapZoneCount = 4, kMapPlaceCount = 15;

struct MapZone {
  int32_t id;
  char name[32];
  float originX, originZ, scaleX, scaleZ;
};
struct MapPlace {
  char name[32];
  float x, y, z;
};

extern const MapZone kMapZones[kMapZoneCount];
extern const MapPlace kMapPlaces[kMapPlaceCount];

}  // namespace omikron::game::ui
