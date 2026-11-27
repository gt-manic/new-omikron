#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "core/result.h"

namespace omikron::formats {

constexpr size_t kCameraRecordSize = 0x2C;

// Scene or dialogue camera (0x2C bytes on disk). The loader converts position, target, roll and fov: fields without the `raw`
// prefix are the converted values the engine reads, `raw` ones are the disk values.
struct CameraRecord {
  int32_t position[3] = {};     // engine units (1 m = 39.37)
  int32_t target[3] = {};       // (0, 0, 0) when the camera has no fixed target
  int32_t rawPosition[3] = {};  // meters x 256
  int32_t rawTarget[3] = {};
  int16_t tag = 0;              // +0x18, id looked up by `SetTagCameraEntity` and dialogues
  uint16_t mode = 0;            // +0x1A, 12 (CustomState) for almost all
  int16_t roll = 0;             // +0x1C, whole degrees (before normalization to [-180, 180])
  int16_t fov = 0;              // +0x1E, whole degrees
  int16_t rawRoll = 0;          // disk units, 4096 = 360 degrees
  int16_t rawFov = 0;
  int16_t aimBindMode = 0;      // +0x20, -1: world coordinates
  int16_t pivotBindMode = 0;    // +0x22
  int16_t aimSmoothing = 0;     // +0x24, frames
  int16_t positionSmoothing = 0;
  int16_t angleSmoothing = 0;
  int16_t reserved = 0;         // +0x2A, always 0
};

Result<CameraRecord> parseCameraRecord(std::span<const uint8_t> record);

}  // namespace omikron::formats
