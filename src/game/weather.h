#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "formats/animation.h"
#include "game/random_source.h"

namespace omikron::game {

// Weather: a four-phase machine that `RenderSceneLayerCommand` (0x4812e0) runs AFTER drawing each chained scene whose
// command byte `+0x50` has a weather bit (0x02 rain, 0x04 snow, 0x08 weather without drawing: area `renderMode` 1 / 2 / 3),
// so at 2D list flush, neighbour (priority 0) before current (priority 1). Detail level 2 only. Emits zone events 0x17
// (start) and 0x18 (end), draws from the main-thread `rand()` and moves a 200-particle field. Its state is never reset
// (neither new game nor load): it lives as long as the process.
class Weather {
 public:
  using Vec3 = formats::Vec3;
  enum : int32_t { kClear = 0, kTransition = 1, kSnow = 2, kStop = 4 };  // `WeatherState`
  static constexpr int kParticles = 200;
  // `rand()` callers (the address after the call, which identifies the call in traces).
  static constexpr uint32_t kRandSnowInterval = 0x4816DD;  // state 1 -> 2: 150000 + rand() % 60000
  static constexpr uint32_t kRandClearInterval = 0x4817C4;  // state 4 -> 0: 480000 + rand() % 360000
  static constexpr uint32_t kRandFieldX = 0x48180A, kRandFieldY = 0x481822, kRandFieldZ = 0x481836;  // field regeneration (state 4)

  struct Host {
    std::function<uint32_t()> elapsedTime;                       // `GetElapsedTime`
    std::function<bool(const Vec3& from, const Vec3& to)> shelter;  // `IntersectSegmentObjects` (5 m segment above the camera)
    std::function<void(int zone)> addZone;                        // `ExecuteScenarCommand(AddZoneToScene, zone)`
  };

  // What a pass leaves to draw, in world space: rain streaks (`Render2DPolygon`, gray 0xC0C0C0) or flakes (`Images\snow.bmp`,
  // 64 x 64, color-keyed; `Images\sand.bmp` for sand, never reached); `edge` gives the screen size (half width = half the
  // projected distance to `at`). Doubles: the original keeps them on the x87 stack until the camera transform.
  using Point = std::array<double, 3>;
  struct Streak {
    Point a, b;
  };
  struct Flake {
    Point at, edge;
  };
  struct Drawing {
    std::vector<Streak> streaks;
    std::vector<Flake> flakes;
    bool sand = false;
    uint32_t fogColor = 0;  // layer `scene+0x150` (0x00BBGGRR, passed raw as D3DCOLOR): streak head color; set by the caller
  };

  RandomSource random;
  Host host;

  // One `RenderWeatherSnow` pass for a layer whose `+0x50` byte is `flags` (at least one of 0x0E), seen from `eye` to `target`
  // (command camera `scene+0x178`: `+0x14` position, `+0x20` target). `playerState` is -1 without a player.
  // The caller checks the detail level.
  Drawing run(uint8_t flags, const Vec3& eye, const Vec3& target, int playerState);

  int32_t state() const { return state_; }
  uint32_t startTime() const { return startTime_; }
  int32_t interval() const { return interval_; }
  int32_t count() const { return count_; }
  // X at 0x4cfe20, Y at 0x4d0140 (`g_flSnowParticleY`), Z at 0x4d0460.
  const std::array<float, kParticles>& fieldX() const { return x_; }
  const std::array<float, kParticles>& fieldY() const { return y_; }
  const std::array<float, kParticles>& fieldZ() const { return z_; }
  // For tests.
  void restore(int32_t state, uint32_t start, int32_t interval, int32_t count) {
    state_ = state;
    startTime_ = start;
    interval_ = interval;
    count_ = count;
  }

 private:
  void checkShelter(const Vec3& eye);
  void regenerate(int extent);
  void moveRain(const Vec3& eye, const Vec3& target, Drawing& out);
  void moveSnow(uint8_t flags, const Vec3& eye, const Vec3& target, Drawing& out);

  // `.data` initial values: `g_dwWeatherState` = 4, the rest 0.
  int32_t state_ = kStop;
  uint32_t startTime_ = 0;  // `g_dwWeatherStateStartTime` (0x4cfe14)
  int32_t interval_ = 0;    // `g_dwWeatherPhaseInterval` (0x4cfe18)
  int32_t count_ = 0;       // `g_nSnowParticleCount` (0x4cfe1c)
  std::array<float, kParticles> x_{}, y_{}, z_{};
};

// Weather bits of a layer command byte (`QueueSceneChainLayers`, 0x479c20) from its area `renderMode`:
// 1, 2, 3 -> scene flags 0x10000, 0x20000, 0x40000 -> bits 0x02, 0x04, 0x08.
uint8_t weatherLayerFlags(uint16_t renderMode);

// Flake image ids for the display host (`g_pSnowTexture`, `g_pSandTexture`, loaded on the first weather pass).
constexpr int kSnowImage = 0x180, kSandImage = 0x181;

}  // namespace omikron::game
