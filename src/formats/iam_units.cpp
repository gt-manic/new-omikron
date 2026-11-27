#include "formats/iam_units.h"

#include "core/orig_addr.h"

namespace omikron::formats {

int32_t convertCoordinate(int32_t raw) {
  ORIG_ADDR(0x0040c120);  // LoadSceneResource (conversion), same in LoadDialogFile (0x401800)
  // LEA / SHL: raw x 100 in 32 bits; FILD; x 1/256; x 0.3937...; - 1.0; _ftol. Same order, in double.
  double v = static_cast<double>(static_cast<int32_t>(static_cast<uint32_t>(raw) * 100u));
  v *= 0.00390625;
  v *= 0.39370078740157477;
  v -= 1.0;
  return static_cast<int32_t>(v);
}

int16_t convertAngle(int32_t raw) {
  ORIG_ADDR(0x0040c120);  // LoadSceneResource (conversion)
  return static_cast<int16_t>(static_cast<int32_t>(static_cast<double>(raw) * 0.087890625));
}

int32_t convertZoneCornerY(int32_t raw) { return convertCoordinate(raw) - 9; }

}  // namespace omikron::formats
