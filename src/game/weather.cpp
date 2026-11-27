#include "game/weather.h"

#include <cmath>
#include <limits>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

constexpr int32_t kSwimming = 14;          // `PersoState::Swimming` (0xE)
constexpr int kRainExtent = 1000;          // `g_nWeatherFieldExtent` (0x4d0780, never written)
constexpr float kRainDirX = 0.5f;          // 0x4d0784
constexpr float kRainDirY = 0.866f;        // 0x4d0788
constexpr float kRainDirZ = 0.0f;          // `_DAT_00657b3c` (BSS, never written)
constexpr float kRainSpeed = 64.0f;        // 0x4d078c
constexpr float kThird = -0.33333334f;     // 0x4bcbfc
constexpr float kShelterHeight = 196.85039f;  // 5 m (0x4bcbe8)

// MSVCRT `_ftol` (thunk 0x4115a0): 64-bit truncating `FISTP`, low word kept. Infinity and NaN (zero interval on the
// first pass) give the indefinite integer 0x8000000000000000, hence 0.
int32_t ftol(double v) {
  if (!std::isfinite(v) || v >= 9223372036854775808.0 || v < -9223372036854775808.0) return 0;
  return static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint64_t>(static_cast<int64_t>(v))));
}

// x87 `FIDIV`: infinity or NaN on a zero divisor.
double fidiv(int32_t a, int32_t b) {
  if (b == 0) return a == 0 ? std::numeric_limits<double>::quiet_NaN() : (a > 0 ? std::numeric_limits<double>::infinity() : -std::numeric_limits<double>::infinity());
  return static_cast<double>(a) / static_cast<double>(b);
}

}  // namespace

uint8_t weatherLayerFlags(uint16_t renderMode) {
  ORIG_ADDR(0x0041d3f0);  // SetAreaSlotRenderFlags
  switch (renderMode) {
    case 1: return 0x02;
    case 2: return 0x04;
    case 3: return 0x08;
    default: return 0;
  }
}

// The segment rises 5 m from the scene camera (Y grows downward); an object hit is a shelter: rain or snow starting or
// falling goes to stop (state 4, interval 200), a clear sky postpones its deadline.
void Weather::checkShelter(const Vec3& eye) {
  ORIG_ADDR(0x00481200);  // CheckTriggerSegmentContact
  const Vec3 to = {eye[0], static_cast<float>(static_cast<double>(eye[1]) - kShelterHeight), eye[2]};
  if (!host.shelter || !host.shelter(eye, to)) return;
  const auto now = [&] { return host.elapsedTime ? host.elapsedTime() : 0u; };
  if (state_ == kSnow) {
    startTime_ = now();
    interval_ = 200;
    state_ = kStop;
  }
  if (state_ == kTransition) {
    startTime_ = now();
    interval_ = 200;
    state_ = kStop;
  }
  if (state_ == kClear) startTime_ = now();
}

// End of `RenderWeatherSnow` case 4 (0x4817f7-0x481852): X, Y then Z = `rand() % extent - extent / 2` per particle.
void Weather::regenerate(int extent) {
  const int half = extent / 2;
  for (int i = 0; i < kParticles; ++i) {
    x_[static_cast<size_t>(i)] = static_cast<float>(random.rand(kRandFieldX) % extent - half);
    y_[static_cast<size_t>(i)] = static_cast<float>(random.rand(kRandFieldY) % extent - half);
    z_[static_cast<size_t>(i)] = static_cast<float>(random.rand(kRandFieldZ) % extent - half);
  }
}

// Counts of states 1 and 4 are computed on the x87 stack (`FIDIV` then `_ftol`). Deadline comparisons are signed.
// In case 4 without bits 0x0A or 0x04 the extent is uninitialized stack; unreachable (a 0x0E bit is always set), nothing
// is regenerated here.
Weather::Drawing Weather::run(uint8_t flags, const Vec3& eye, const Vec3& target, int playerState) {
  ORIG_ADDR(0x004815d0);  // RenderWeatherSnow
  Drawing out;
  const uint32_t now = host.elapsedTime ? host.elapsedTime() : 0u;
  checkShelter(eye);
  const uint32_t start = startTime_;
  const int32_t elapsed = static_cast<int32_t>(now - start);
  switch (state_) {
    case kClear:
      count_ = 0;
      if (static_cast<int32_t>(startTime_ + static_cast<uint32_t>(interval_)) < static_cast<int32_t>(now)) {
        if (host.addZone) host.addZone(0x17);
        interval_ = 20000;
        state_ = kTransition;
        startTime_ = now;
      }
      break;
    case kTransition:
      count_ = ftol(fidiv(static_cast<int32_t>(static_cast<uint32_t>(elapsed) * 200u), interval_));
      if (static_cast<int32_t>(start + static_cast<uint32_t>(interval_)) < static_cast<int32_t>(now)) {
        startTime_ = now;
        const int r = random.rand(kRandSnowInterval);
        state_ = kSnow;
        interval_ = r % 60000 + 150000;
      }
      break;
    case kSnow:
      count_ = 200;
      if ((flags & 0x0A) != 0 && static_cast<int32_t>(startTime_ + static_cast<uint32_t>(interval_)) < static_cast<int32_t>(now)) {
        if (host.addZone) host.addZone(0x18);
        interval_ = 10000;
        state_ = kStop;
        startTime_ = now;
      }
      break;
    case kStop: {
      int extent = 0;
      if ((flags & 0x0A) == 0) {
        if ((flags & 0x04) == 0) break;
        state_ = kSnow;  // snow never stops
        extent = 400;
      } else {
        count_ = ftol((1.0 - fidiv(elapsed, interval_)) * 200.0);
        if (static_cast<int32_t>(start + static_cast<uint32_t>(interval_)) < static_cast<int32_t>(now)) {
          startTime_ = now;
          const int r = random.rand(kRandClearInterval);
          state_ = kClear;
          interval_ = r % 360000 + 480000;
        }
        extent = (flags & 0x08) != 0 ? 300 : kRainExtent;
      }
      regenerate(extent);
      break;
    }
    default:
      break;
  }
  if (playerState == -1 || playerState == kSwimming) {
    count_ = 0;
    state_ = kClear;
    return out;
  }
  if (count_ == 0) return out;
  if ((flags & 0x02) != 0)
    moveRain(eye, target, out);
  else if ((flags & 0x04) != 0)
    moveSnow(flags, eye, target, out);
  return out;
}

// Rain (bit 0x02): the first `count` particles move by 64 x (0.5, 0.866, 0), wrapping to -500 past +500; each leaves a
// 12-unit streak along that direction, in a field a third of the extent ahead of the camera (pre-move position).
// A negative count does nothing.
void Weather::moveRain(const Vec3& eye, const Vec3& target, Drawing& out) {
  const float dx = target[0] - eye[0], dy = target[1] - eye[1], dz = target[2] - eye[2];
  const float len = std::sqrt(dz * dz + dy * dy + dx * dx);
  const float extent = static_cast<float>(kRainExtent);
  const float half = static_cast<float>(kRainExtent / 2);
  for (int i = 0; i < count_ && i < kParticles; ++i) {
    float& x = x_[static_cast<size_t>(i)];
    float& y = y_[static_cast<size_t>(i)];
    float& z = z_[static_cast<size_t>(i)];
    const double px = (static_cast<double>(x) - static_cast<double>(dx * extent * kThird) / len) + eye[0];
    const double py = (static_cast<double>(y) - static_cast<double>(dy * extent * kThird) / len) + eye[1];
    const double pz = (static_cast<double>(z) - static_cast<double>(dz * extent * kThird) / len) + eye[2];
    const double nx = static_cast<double>(kRainSpeed) * kRainDirX + x;  // exact double sum, as on the x87 stack
    x = static_cast<float>(nx);
    if (half < nx) x = static_cast<float>(-kRainExtent) * 0.5f;
    const double ny = static_cast<double>(kRainSpeed) * kRainDirY + y;
    y = static_cast<float>(ny);
    if (half < ny) y = static_cast<float>(-kRainExtent) * 0.5f;
    const double nz = static_cast<double>(kRainSpeed) * kRainDirZ + z;
    z = static_cast<float>(nz);
    if (half < nz) z = static_cast<float>(-kRainExtent) * 0.5f;
    out.streaks.push_back({{px, py, pz}, {px - static_cast<double>(kRainDirX) * -12.0, py - static_cast<double>(kRainDirY) * -12.0, pz - static_cast<double>(kRainDirZ) * -12.0}});
  }
}

// All 200 particles move every pass (the count does not bound the batch): X -17.32, wrapping to +200 below -200; Y +6,
// wrapping to -200 past +200; Z still (wraps past +200). Steps are stored as floats (20 x -0.3 = -6.0). Each flake is a
// square of twice the projected half width of `edge` (8 units in X) around `at`; sand (never reached) uses 15, 30, 300.
void Weather::moveSnow(uint8_t flags, const Vec3& eye, const Vec3& target, Drawing& out) {
  ORIG_ADDR(0x00481d90);  // RenderSnowParticleBatch
  const bool snow = (flags & 0x04) != 0;
  out.sand = !snow;
  const int size = snow ? 8 : 15, step = snow ? 20 : 30, extent = snow ? 400 : 300;
  const float dx = target[0] - eye[0], dy = target[1] - eye[1], dz = target[2] - eye[2];
  const float len = std::sqrt(dz * dz + dy * dy + dx * dx);
  const float fextent = static_cast<float>(extent);
  const float low = static_cast<float>(-(extent / 2));
  const float half = static_cast<float>(extent / 2);
  const float ox = (dx * fextent * kThird) / len, oy = (dy * fextent * kThird) / len, oz = (dz * fextent * kThird) / len;
  const float stepX = static_cast<float>(static_cast<double>(step) * 0.866f);  // FSTP float [ESP+0x30]
  const float stepY = static_cast<float>(static_cast<double>(step) * -0.3f);   // FSTP float [ESP+0x58]
  for (int i = 0; i < kParticles; ++i) {
    float& x = x_[static_cast<size_t>(i)];
    float& y = y_[static_cast<size_t>(i)];
    float& z = z_[static_cast<size_t>(i)];
    const double px = (static_cast<double>(x) - ox) + eye[0];
    const double py = (static_cast<double>(y) - oy) + eye[1];
    const double pz = (static_cast<double>(z) - oz) + eye[2];
    const double nx = static_cast<double>(x) - stepX;
    x = static_cast<float>(nx);
    if (nx < low) x = fextent * 0.5f;
    const double ny = static_cast<double>(y) - stepY;
    y = static_cast<float>(ny);
    if (half < ny) y = static_cast<float>(-extent) * 0.5f;
    if (half < z) z = static_cast<float>(-extent) * 0.5f;
    out.flakes.push_back({{px, py, pz}, {static_cast<double>(size) + px, py, pz}});
  }
}

}  // namespace omikron::game
