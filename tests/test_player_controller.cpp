#include <doctest/doctest.h>

#include <cmath>
#include <cstring>

#include "game/perso.h"
#include "game/player_controller.h"

using namespace omikron::game;

namespace {

class RecordingHost : public PlayerController::Host {
 public:
  CameraOffset offset;
  float moved[3] = {};
  void setCameraOffset(const CameraOffset& o) override { offset = o; }
  void offsetNode(const Perso&, float dx, float dy, float dz) override { moved[0] += dx, moved[1] += dy, moved[2] += dz; }
};

uint32_t bitsOf(float v) {
  uint32_t b;
  std::memcpy(&b, &v, 4);
  return b;
}

}  // namespace

// One mouse pixel at sensitivity 20 gives yaw -0.2 = 0xbe4ccccc: the 0.01 constant is a 4-byte float.
TEST_CASE("PlayerController: one mouse pixel turns yaw by -0.2 (float constant)") {
  Perso p;
  PlayerController c;
  c.controlled = &p;
  c.rotateByMouse(1, 0, 1.0f, false);
  CHECK(bitsOf(p.yaw) == 0xbe4ccccc);
}

TEST_CASE("PlayerController: initialize reads the speed table and the stats") {
  Perso p;
  p.boundMax = 41.0f;
  PlayerController c;
  PlayerController::InitStats stats;
  stats.speedStat = 60;  // record (60, 10, 8)
  stats.jumpStat = 3;
  stats.yawStat = 0;
  stats.classStat = 5;
  stats.cameraOffset = {1.0f, 2.0f, 3.0f};
  c.initialize(p, 30.0f, stats);
  CHECK(c.controlled == &p);
  CHECK(c.cameraSpeed == doctest::Approx(((10 * 30) / 100 + 5) * 1.3f));  // 8 x 1.3
  CHECK(c.deceleration == doctest::Approx(c.cameraSpeed * 0.2f));
  CHECK(c.inputAccel == doctest::Approx(8 * 0.043333333f));
  CHECK(c.jumpPower == doctest::Approx(3 * 0.39f));
  CHECK(c.maxYawRate == 3.0f);               // a zero stat keeps the default
  CHECK((c.flags & PlayerController::kNoPitch) != 0);  // class 5 locks pitch
  CHECK(c.bodyHeight == 41.0f);
}

TEST_CASE("PlayerController: without input the character stays put and the camera offset follows pitch") {
  Perso p;
  PlayerController c;
  PlayerController::InitStats stats;
  stats.speedStat = 100;
  stats.cameraOffset = {0.0f, 5.0f, 10.0f};
  c.initialize(p, 30.0f, stats);
  c.pitchDegrees = 30.0f;
  RecordingHost host;
  c.update(p, 1.0f, host);
  CHECK(host.offset.x == 0.0f);
  CHECK(host.offset.y == doctest::Approx(5.0 + 10.0 * std::sin(30.0 * 0.017453292519943295)));
  CHECK(host.offset.z == doctest::Approx(10.0 * std::cos(30.0 * 0.017453292519943295)));
  CHECK(host.moved[0] == 0.0f);
  CHECK(host.moved[2] == 0.0f);
  CHECK(p.position[0] == 0.0f);
}
