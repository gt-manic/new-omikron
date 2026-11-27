#include "formats/camera_record.h"

#include <cstring>

#include "formats/iam_units.h"

namespace omikron::formats {

namespace {

#pragma pack(push, 1)
struct CameraDisk {
  int32_t position[3];  // +0x00
  int32_t target[3];    // +0x0C
  int16_t tag;          // +0x18
  uint16_t mode;        // +0x1A
  int16_t roll;         // +0x1C
  int16_t fov;          // +0x1E
  int16_t aimBindMode;  // +0x20
  int16_t pivotBindMode;
  int16_t aimSmoothing;
  int16_t positionSmoothing;
  int16_t angleSmoothing;
  int16_t reserved;
};
#pragma pack(pop)
static_assert(sizeof(CameraDisk) == kCameraRecordSize);
static_assert(offsetof(CameraDisk, tag) == 0x18);
static_assert(offsetof(CameraDisk, roll) == 0x1C);

}  // namespace

Result<CameraRecord> parseCameraRecord(std::span<const uint8_t> record) {
  if (record.size() < kCameraRecordSize) return fail("Camera: record too short");
  CameraDisk d;
  std::memcpy(&d, record.data(), sizeof(d));

  CameraRecord c;
  for (int a = 0; a < 3; ++a) {
    c.rawPosition[a] = d.position[a];
    c.rawTarget[a] = d.target[a];
    c.position[a] = convertCoordinate(d.position[a]);
    c.target[a] = convertCoordinate(d.target[a]);
  }
  c.tag = d.tag;
  c.mode = d.mode;
  c.rawRoll = d.roll;
  c.rawFov = d.fov;
  c.roll = convertAngle(d.roll);  // read signed (MOVSX) by the original
  c.fov = convertAngle(d.fov);
  c.aimBindMode = d.aimBindMode;
  c.pivotBindMode = d.pivotBindMode;
  c.aimSmoothing = d.aimSmoothing;
  c.positionSmoothing = d.positionSmoothing;
  c.angleSmoothing = d.angleSmoothing;
  c.reserved = d.reserved;
  return c;
}

}  // namespace omikron::formats
