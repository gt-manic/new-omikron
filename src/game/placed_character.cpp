#include "game/placed_character.h"

namespace omikron::game {

// `ApplyPersoTranslation` (0x45c2f0): no effect when `g_flFrameDeltaTime` is 0; the vector is rotated by the orientation matrix
// (`TransformVectorByMatrix`), then added to the position AND the scene node.
void PlacedCharacter::translate(const formats::Vec3& v) {
  if (dt == 0.0f) return;
  const formats::Vec3 w = transform(v, orientation());
  for (int a = 0; a < 3; ++a) {
    position[a] += w[a];
    nodeOffset[a] += w[a];
  }
}

void PlacedCharacter::wrap() {
  // The original's loops (`while (360 < v) v -= 360; while (v < 0) v += 360`) on the x angle and yaw; the z angle is not wrapped.
  for (float* v : {&rotX, &yaw}) {
    while (360.0f < *v) *v -= 360.0f;
    while (*v < 0.0f) *v += 360.0f;
  }
}

// `AddObjectRotation` (0x45c1b0): no effect when `g_flFrameDeltaTime` is 0.
void PlacedCharacter::addRotation(const formats::Vec3& d) {
  if (dt == 0.0f) return;
  rotX += d[0];
  yaw += d[1];
  rotZ += d[2];
  wrap();
}

// `ApplyObjectRotation` (0x45c080): degrees per frame, times `dt`.
void PlacedCharacter::rotatePerFrame(const formats::Vec3& d) {
  rotX += d[0] * dt;
  yaw += d[1] * dt;
  rotZ += d[2] * dt;
  wrap();
}

// `UpdateObjectAnimation` (active state): `flPosX` and `flPosZ` get the displacement, the scene node all of it (`OffsetObjectPosition`).
void PlacedCharacter::moved(const formats::Vec3& delta) {
  position[0] += delta[0];
  position[2] += delta[2];
  for (int a = 0; a < 3; ++a) nodeOffset[a] += delta[a];
}

}  // namespace omikron::game
