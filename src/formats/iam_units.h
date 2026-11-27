#pragma once

#include <cstdint>

namespace omikron::formats {

// Unit conversions applied at load time by `LoadSceneResource` (0x40c120) and `LoadDialogFile` (0x401800) to
// coordinates and angles stored on disk. Constants are those of `Runtime.exe` (0x4bc008..0x4bc020, 0x4bc030..0x4bc048).

// Disk coordinate (meters x 256) -> engine units (1 m = 39.37):
// `ftol(raw x 100 x (1/256) x 0.3937007874015748 - 1.0)`, truncated toward zero.
int32_t convertCoordinate(int32_t raw);

// Disk angle (4096 = 360°) -> integer degrees: `ftol(raw x 0.087890625)`. The caller reads the disk word signed or
// unsigned, as the original does depending on the field.
int16_t convertAngle(int32_t raw);

// Zone corner y: coordinate conversion, then - 9 (the polygon is lowered by 9 units).
int32_t convertZoneCornerY(int32_t raw);

}  // namespace omikron::formats
