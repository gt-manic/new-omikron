#include "game/head_aim.h"

#include <cmath>

#include "core/orig_addr.h"
#include "game/animation_math.h"
#include "game/perso.h"

namespace omikron::game {

namespace {

constexpr double kRadToDeg = 57.29577951308232;  // the double at 0x004bc8b8

}  // namespace

// Input angles >= 180 are shifted by -360 (Y stays on the x87 stack, hence double), then clamped (X ±40, Y ±70; an unordered
// value takes the low bound, as x87 compares do). The character's angles, also brought into (-180, 180), advance by 0.125 x dt
// of the gap without overshooting the target (overshoot is tested on the extended value, before float rounding; the Y gap is
// rounded to float before the multiply, the X gap is not). Brought back into [0, 360), they build matrix `+0x144`.
void setCharacterHeadAim(Perso& p, float angleX, float angleY, float dt) {
  ORIG_ADDR(0x00468b50);  // SetCharacterHeadAim
  float x = angleX;
  if (x >= 180.0f) x = static_cast<float>(static_cast<double>(x) - 360.0);
  double y = angleY;
  if (angleY >= 180.0f) y = static_cast<double>(angleY) - 360.0;
  float& a = p.target[0];
  float& b = p.target[1];
  if (a >= 180.0f) a = static_cast<float>(static_cast<double>(a) - 360.0);
  if (b >= 180.0f) b = static_cast<float>(static_cast<double>(b) - 360.0);
  if (!(x >= -40.0f)) x = -40.0f;
  if (x > 40.0f) x = 40.0f;
  if (y > 70.0) y = 70.0;
  if (!(y >= -70.0)) y = -70.0;

  const bool risingX = !(a >= x);
  const float stepY = static_cast<float>(y - static_cast<double>(b));
  const double nextX = (static_cast<double>(x) - static_cast<double>(a)) * 0.125 * static_cast<double>(dt) + static_cast<double>(a);
  a = static_cast<float>(nextX);
  if (risingX ? nextX > static_cast<double>(x) : !(nextX >= static_cast<double>(x))) a = x;

  const bool risingY = y > static_cast<double>(b);
  const double nextY = static_cast<double>(stepY) * 0.125 * static_cast<double>(dt) + static_cast<double>(b);
  b = static_cast<float>(nextY);
  if (risingY ? nextY > y : !(nextY >= y)) b = static_cast<float>(y);

  if (!(a >= 0.0f)) a = static_cast<float>(static_cast<double>(a) + 360.0);
  if (!(b >= 0.0f)) b = static_cast<float>(static_cast<double>(b) + 360.0);
  p.headMatrix = orientationMatrix(a, b, p.target[2]);
}

// Part of `UpdateAllCharacters` (0x4681c0). The head's forward is (0, 0, -1) rotated by its world matrix (`TransformVectorByMatrix`,
// components rounded to float); everything else stays on the x87 stack: X = forward elevation - target elevation,
// Y = 180 - (forward azimuth atan2(z, x) + 90 + atan2(dx, dz)), in degrees.
HeadAimAngles headAimToward(const Mat3& headRotation, const formats::Vec3& headPosition, const formats::Vec3& targetHeadPosition) {
  const formats::Vec3 forward = transformVectorByMatrix(0.0f, 0.0f, -1.0f, headRotation);
  const double fx = forward[0], fy = forward[1], fz = forward[2];
  const double dx = static_cast<double>(targetHeadPosition[0]) - static_cast<double>(headPosition[0]);
  const double dy = static_cast<double>(targetHeadPosition[1]) - static_cast<double>(headPosition[1]);
  const double dz = static_cast<double>(targetHeadPosition[2]) - static_cast<double>(headPosition[2]);
  const double forwardElevation = std::atan2(fy, std::sqrt(fx * fx + fz * fz));
  const double targetElevation = std::atan2(dy, std::sqrt(dx * dx + dz * dz));
  HeadAimAngles out;
  out.angleX = static_cast<float>(-(targetElevation * kRadToDeg) - -(forwardElevation * kRadToDeg));
  const double forwardAzimuth = std::atan2(fz, fx);
  const double targetAzimuth = std::atan2(dx, dz);
  out.angleY = static_cast<float>(180.0 - ((forwardAzimuth * kRadToDeg - -90.0) + targetAzimuth * kRadToDeg));
  return out;
}

}  // namespace omikron::game
