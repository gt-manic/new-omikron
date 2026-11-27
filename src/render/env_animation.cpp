#include "render/env_animation.h"

#include "core/orig_addr.h"

namespace omikron::render {

// Computed in double like the original's x87 code (0.0004 is a double constant), stored as float.
void EnvironmentAnimation::advance(float dt) {
  ORIG_ADDR(0x004200f0);  // RenderGameFrame (end)
  angle = static_cast<float>(static_cast<double>(dt) + static_cast<double>(dt) + static_cast<double>(angle));
  if (256.0 <= angle) angle = static_cast<float>(static_cast<double>(angle) - 256.0);
  centerU = static_cast<float>(static_cast<double>(centerU) + static_cast<double>(dt) * 0.0004);
  if (1.0 < centerU) centerU = static_cast<float>(static_cast<double>(centerU) - 1.0);
  centerV = static_cast<float>(static_cast<double>(centerV) + static_cast<double>(dt) * 0.0004);
  if (1.0 < centerV) centerV = static_cast<float>(static_cast<double>(centerV) - 1.0);
}

}  // namespace omikron::render
