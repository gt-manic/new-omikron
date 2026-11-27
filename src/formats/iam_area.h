#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>

#include "core/result.h"
#include "formats/iam_scene.h"

namespace omikron::formats {

// `IAM\AREA` record: a 0xB4-byte header, then the same 8 tables as `IAM\SCENE` shifted by 0x20, with the same unit
// conversions plus the shortkey one (`LoadAreaResource`, 0x40cc90). The tables live in the inherited `Scene`.
struct Area : Scene {
  std::array<int16_t, 16> shopStock{};  // +0x08, object list 3: IAM\OBJECT ids, -1 = empty
  std::string decor;      // +0x58, MESHES\DECORS\<name>.3DO
  std::string effects;    // +0x61, SCPTDATA\<name>.SCX
  std::string map2d;      // +0x6A, MAP2D\<name>.MPT
  std::string paths;      // +0x73, TRAJECTOIRES\<name>.OPT
  std::string animBank;   // +0x7C, ANIMS\<name>.ANI
  std::string sky;        // +0x85, MESHES\MISC\<name>.3DO
  int16_t music = 0;      // +0x8E, music track (0: none)
  uint32_t dayColors[4] = {};  // +0x90, 0x00BBGGRR (red in the low byte), one per quarter of the game day
  uint32_t clipDistance = 0;   // +0xA0, meters (0: default)
  uint32_t pshBank = 0;        // +0xA4, bit mask of "PSH" passer models
  uint32_t fshBank = 0;        // +0xA8, mask of "FSH" passers
  int16_t slideBank = 0;       // +0xAC, mask of sliders (vehicles)
  int16_t motorBank = 0;       // +0xAE, mask of motorbikes
  uint16_t renderMode = 0;     // +0xB0, weather mode (0 to 3)
  uint16_t renderByte = 0;     // +0xB2, 1: background follows the day / night cycle
};

constexpr size_t kAreaHeaderSize = 0xB4;

Result<Area> parseArea(std::span<const uint8_t> record);

}  // namespace omikron::formats
