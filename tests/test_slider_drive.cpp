#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/slider_drive.h"

// Slider manual driving (`UpdateCameraMotion` @ 0x004573e0) against the original machine code run in the emulator
// (`tools/gen_slider_motion_golden.py`): 300 isolated edge states and 40 chained runs (thrust, roll, heading, drift, drag,
// position, dismount). No game data is read.

using namespace omikron;
using namespace omikron::game;

namespace {

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::stringstream ss(s);
  std::string item;
  while (std::getline(ss, item, sep)) out.push_back(item);
  return out;
}

float num(const std::string& s) { return static_cast<float>(std::strtod(s.c_str(), nullptr)); }

uint32_t bitsOf(float v) {
  uint32_t b;
  std::memcpy(&b, &v, 4);
  return b;
}

void load(SliderDrive::State& s, const std::vector<std::string>& v) {
  s.input = static_cast<uint32_t>(std::strtoul(v[0].c_str(), nullptr, 10));
  s.countdown = std::atoi(v[1].c_str());
  s.timer = std::atoi(v[2].c_str());
  s.reverseLatch = std::atoi(v[3].c_str());
  s.speed = num(v[4]);
  s.velX = num(v[5]);
  s.velZ = num(v[6]);
  s.accel = num(v[7]);
  s.steerDrift = num(v[8]);
  s.yaw = num(v[9]);
  s.roll = num(v[10]);
  s.cruise = num(v[11]);
  s.posX = num(v[12]);
  s.posZ = num(v[13]);
  s.followY = num(v[14]);
}

}  // namespace

TEST_CASE("Slider: UpdateCameraMotion matches the machine code (x86emu golden)") {
  std::ifstream golden(std::string(OMIKRON_TEST_DATA_DIR) + "/slider_motion_golden.tsv");
  REQUIRE(golden.good());
  const GameFiles files("/nonexistent");
  GamePersoModelSource models(files);
  CollisionEntries entries;
  PasserSystem passers(files, models, entries);
  TrafficCameraHost host;  // no player: dismounting only records the stop
  SliderDrive drive(passers, host);
  std::string line;
  size_t cases = 0, attached = 0, mismatches = 0;
  while (std::getline(golden, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto cols = split(line, '\t');
    REQUIRE(cols.size() == 5);
    const float dt = num(cols[2]);
    const auto in = split(cols[3], ',');
    const auto out = split(cols[4], ',');
    REQUIRE(in.size() == 15);
    REQUIRE(out.size() == 16);
    SliderDrive::State& s = drive.state();
    s = SliderDrive::State{};
    s.released = false;
    load(s, in);
    drive.updateMotion(dt);
    SliderDrive::State expected;
    load(expected, out);
    const bool wasAttached = out[15] == "1";
    const float got[] = {s.speed, s.velX, s.velZ, s.accel, s.steerDrift, s.yaw, s.roll, s.cruise, s.posX, s.posZ, s.followY};
    const float want[] = {expected.speed, expected.velX, expected.velZ, expected.accel, expected.steerDrift, expected.yaw, expected.roll, expected.cruise, expected.posX, expected.posZ, expected.followY};
    bool ok = s.reverseLatch == expected.reverseLatch && s.released == wasAttached;
    for (size_t i = 0; i < std::size(got); ++i) ok = ok && bitsOf(got[i]) == bitsOf(want[i]);
    if (!ok && ++mismatches <= 10) {
      INFO(cols[0] << " " << cols[1]);
      INFO("speed " << s.speed << " / " << expected.speed << ", vx " << s.velX << " / " << expected.velX << ", vz " << s.velZ << " / " << expected.velZ);
      INFO("thrust " << s.accel << " / " << expected.accel << ", drift " << s.steerDrift << " / " << expected.steerDrift << ", heading " << s.yaw << " / " << expected.yaw);
      INFO("roll " << s.roll << " / " << expected.roll << ", cruise " << s.cruise << " / " << expected.cruise << ", latch " << s.reverseLatch << " / " << expected.reverseLatch);
      INFO("x " << s.posX << " / " << expected.posX << ", z " << s.posZ << " / " << expected.posZ << ", dismount " << s.released << " / " << wasAttached);
      CHECK(ok);
    }
    attached += wasAttached ? 1 : 0;
    ++cases;
  }
  CHECK(cases == 2068);
  CHECK(attached >= 10);
  CHECK(mismatches == 0);
}

namespace {

SliderDrive::Vec3 vec3(const std::string& s) {
  const auto v = split(s, ',');
  return {num(v[0]), num(v[1]), num(v[2])};
}

}  // namespace

// `UpdateCameraFollow` @ 0x00458600 and all its callees (`ResolveCameraCollision`, `ComputeCameraObstacleDistance`,
// `FindCameraSightBlocker`, `AdjustCameraFollowObstruction`, `UpdateAutoCamera`, `FindClearCameraPos`, `ComputeCameraObstruction`)
// against the machine code (`tools/gen_slider_follow_golden.py`): 600 synthetic setups of traffic, passers, ground answers and
// walls; ground queries and traced segments must match, in the same order.
TEST_CASE("Slider: UpdateCameraFollow matches the machine code (x86emu golden)") {
  std::ifstream golden(std::string(OMIKRON_TEST_DATA_DIR) + "/slider_follow_golden.tsv");
  REQUIRE(golden.good());
  const GameFiles files("/nonexistent");
  GamePersoModelSource models(files);
  CollisionEntries entries;
  PasserSystem passers(files, models, entries);
  TrafficCameraHost host;
  std::string line;
  size_t cases = 0, mismatches = 0, collisions = 0;
  while (std::getline(golden, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto c = split(line, '\t');
    REQUIRE(c.size() == 14);
    SliderDrive drive(passers, host);
    const float dt = num(c[1]);
    const auto in = split(c[2], ',');
    SliderDrive::State& s = drive.state();
    s.released = false;
    s.posX = num(in[0]);
    s.followY = num(in[1]);
    s.posZ = num(in[2]);
    s.velX = num(in[3]);
    s.velZ = num(in[4]);
    s.speed = num(in[5]);
    s.yaw = num(in[6]);
    s.timer = std::atoi(in[7].c_str());
    s.countdown = std::atoi(in[8].c_str());
    s.bob = num(in[9]);
    s.yawRate = num(in[10]);
    s.autoOffX = num(in[11]);
    s.autoOffZ = num(in[12]);
    s.laneNormalX = num(in[13]);
    s.laneNormalZ = num(in[14]);
    const auto mv = split(c[7], ',');
    REQUIRE(mv.size() == 9);
    Mat3 matrix;
    for (size_t k = 0; k < 9; ++k) matrix[k] = num(mv[k]);
    drive.cameraMatrix = [&](Mat3& m) {
      m = matrix;
      return true;
    };
    struct Hit {
      bool hit;
      float x, z;
    };
    std::vector<Hit> hits;
    for (const auto& h : split(c[8], ';')) {
      const auto f = split(h, ':');
      hits.push_back({f[0] == "1", num(f[1]), num(f[2])});
    }
    std::vector<std::array<float, 6>> traced;
    drive.segment = [&](const SliderDrive::Vec3& a, const SliderDrive::Vec3& b, SliderDrive::Vec3& out) {
      traced.push_back({a[0], a[1], a[2], b[0], b[1], b[2]});
      if (traced.size() > hits.size() || !hits[traced.size() - 1].hit) return false;
      out = {hits[traced.size() - 1].x, a[1], hits[traced.size() - 1].z};
      return true;
    };
    s.target = std::atoi(c[3].c_str());
    struct Entry {
      bool present = false, model = false;
      SliderDrive::Body body;
    };
    std::vector<Entry> traffic(40);
    if (c[4] != "-") {
      for (const auto& t : split(c[4], ';')) {
        const auto f = split(t, ':');
        Entry& e = traffic[static_cast<size_t>(std::atoi(f[0].c_str()))];
        e.present = true;
        e.body.position = vec3(f[1]);
        e.body.direction = vec3(f[2]);
        e.body.width = num(f[3]);
        e.model = f[4] != "-";
        e.body.radius = e.model ? num(f[4]) : 0.0f;
      }
    }
    std::vector<SliderDrive::Body> walkers;
    const bool passerTable = c[5] != "none";
    if (passerTable && c[5] != "-") {
      for (const auto& p : split(c[5], ';')) {
        const auto f = split(p, ':');
        SliderDrive::Body b;
        b.position = vec3(f[0]);
        b.direction = vec3(f[1]);
        walkers.push_back(b);
      }
    }
    struct Answer {
      bool hit;
      std::string name;
      float distance;
    };
    std::vector<Answer> answers;
    for (const auto& a : split(c[6], ';')) {
      const auto f = split(a, ':');
      answers.push_back({f[0] == "1", f[1], num(f[2])});
    }
    std::vector<SliderDrive::Vec3> asked;
    drive.pick = [&](float x, float y, float z, SliderDrive::Ground& out) {
      asked.push_back({x, y, z});
      if (asked.size() > answers.size() || !answers[asked.size() - 1].hit) return false;
      out.name = answers[asked.size() - 1].name;
      out.distance = answers[asked.size() - 1].distance;
      return true;
    };
    drive.trafficBody = [&](int i, SliderDrive::Body& out) {
      const Entry& e = traffic[static_cast<size_t>(i)];
      if (!e.present || !e.model) return false;
      out = e.body;
      return true;
    };
    drive.setTrafficWidth = [&](int i, float w) { traffic[static_cast<size_t>(i)].body.width = w; };
    drive.passerBody = [&](int i, SliderDrive::Body& out) {
      if (!passerTable || static_cast<size_t>(i) >= walkers.size()) return false;
      out = walkers[static_cast<size_t>(i)];
      return true;
    };
    drive.targetRadius = [&] { return traffic[static_cast<size_t>(s.target)].body.radius; };
    drive.updateFollow(dt);

    const auto out = split(c[9], ',');
    REQUIRE(out.size() == 15);
    const float got[] = {s.posX, s.followY, s.posZ, s.velX, s.velZ, s.speed, s.yaw, s.bob, s.yawRate, s.autoOffX, s.autoOffZ, s.laneNormalX, s.laneNormalZ};
    const float want[] = {num(out[0]), num(out[1]), num(out[2]), num(out[3]), num(out[4]), num(out[5]), num(out[6]), num(out[9]),
                          num(out[10]), num(out[11]), num(out[12]), num(out[13]), num(out[14])};
    bool ok = s.timer == std::atoi(out[7].c_str()) && s.countdown == std::atoi(out[8].c_str());
    for (size_t i = 0; i < std::size(got); ++i) ok = ok && bitsOf(got[i]) == bitsOf(want[i]);
    const int collision = std::atoi(c[10].c_str());
    ok = ok && s.collisionTarget == collision;
    const auto widths = split(c[11], ',');
    for (size_t i = 0; i < 40; ++i)
      if (traffic[i].present) ok = ok && bitsOf(traffic[i].body.width) == bitsOf(num(widths[i]));
    std::vector<SliderDrive::Vec3> expectedAsked;
    if (c[12] != "-")
      for (const auto& a : split(c[12], ';')) expectedAsked.push_back(vec3(a));
    ok = ok && asked.size() == expectedAsked.size();
    for (size_t i = 0; ok && i < asked.size(); ++i)
      for (size_t k = 0; k < 3; ++k) ok = ok && bitsOf(asked[i][k]) == bitsOf(expectedAsked[i][k]);
    std::vector<std::vector<std::string>> expectedTraced;
    if (c[13] != "-")
      for (const auto& t : split(c[13], ';')) expectedTraced.push_back(split(t, ','));
    ok = ok && traced.size() == expectedTraced.size();
    for (size_t i = 0; ok && i < traced.size(); ++i)
      for (size_t k = 0; k < 6; ++k) ok = ok && bitsOf(traced[i][k]) == bitsOf(num(expectedTraced[i][k]));
    if (!ok && ++mismatches <= 10) {
      INFO("case " << c[0]);
      INFO("x " << s.posX << " / " << want[0] << ", y " << s.followY << " / " << want[1] << ", z " << s.posZ << " / " << want[2]);
      INFO("vx " << s.velX << " / " << want[3] << ", vz " << s.velZ << " / " << want[4] << ", speed " << s.speed << " / " << want[5] << ", bob " << s.bob << " / " << want[7]);
      INFO("timer " << s.timer << " / " << out[7] << ", pushback " << s.countdown << " / " << out[8] << ", collision " << s.collisionTarget << " / " << collision);
      INFO("heading " << s.yaw << " / " << want[6] << ", yaw rate " << s.yawRate << " / " << want[8] << ", offset " << s.autoOffX << " / " << want[9] << ", " << s.autoOffZ << " / " << want[10]);
      INFO("ground queries " << asked.size() << " / " << expectedAsked.size() << ", segments " << traced.size() << " / " << expectedTraced.size());
      CHECK(ok);
    }
    collisions += collision >= 0 ? 1 : 0;
    ++cases;
  }
  CHECK(cases == 600);
  CHECK(collisions > 100);
  CHECK(mismatches == 0);
}

namespace {

void loadSteer(SliderDrive::State& s, const std::vector<std::string>& v) {
  s.posX = num(v[0]);
  s.followY = num(v[1]);
  s.posZ = num(v[2]);
  s.velX = num(v[3]);
  s.velZ = num(v[4]);
  s.speed = num(v[5]);
  s.yaw = num(v[6]);
  s.timer = std::atoi(v[7].c_str());
  s.countdown = std::atoi(v[8].c_str());
  s.yawRate = num(v[9]);
  s.autoOffX = num(v[10]);
  s.autoOffZ = num(v[11]);
  s.laneNormalX = num(v[12]);
  s.laneNormalZ = num(v[13]);
}

}  // namespace

// `UpdateAutoCamera` @ 0x00458c70 (with `FindClearCameraPos` @ 0x00459810) and `ComputeCameraObstruction` @ 0x00459bd0 against the
// machine code (`tools/gen_slider_steer_golden.py`): synthetic grounds (lane or not, none), walls (hit segments) and camera object
// matrix; ground queries and traced segments must match, in the same order. In "stack" cases (one side hit, where the original
// reads unwritten stack) the emulator was given the value the engine uses.
TEST_CASE("Slider: UpdateAutoCamera and ComputeCameraObstruction match the machine code (x86emu golden)") {
  std::ifstream golden(std::string(OMIKRON_TEST_DATA_DIR) + "/slider_steer_golden.tsv");
  REQUIRE(golden.good());
  const GameFiles files("/nonexistent");
  GamePersoModelSource models(files);
  CollisionEntries entries;
  PasserSystem passers(files, models, entries);
  TrafficCameraHost host;
  std::string line;
  size_t cases = 0, mismatches = 0, full = 0, gaps = 0;
  while (std::getline(golden, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto c = split(line, '\t');
    REQUIRE(c.size() == 10);
    SliderDrive drive(passers, host);
    SliderDrive::State& s = drive.state();
    s.released = false;
    const auto in = split(c[2], ',');
    REQUIRE(in.size() == 14);
    loadSteer(s, in);
    const auto mv = split(c[3], ',');
    REQUIRE(mv.size() == 9);
    Mat3 matrix;
    for (size_t k = 0; k < 9; ++k) matrix[k] = num(mv[k]);
    drive.cameraMatrix = [&](Mat3& out) {
      out = matrix;
      return true;
    };
    struct Answer {
      bool hit;
      std::string name;
      float distance;
    };
    std::vector<Answer> answers;
    for (const auto& a : split(c[4], ';')) {
      const auto f = split(a, ':');
      answers.push_back({f[0] == "1", f.size() > 1 ? f[1] : std::string(), num(f.size() > 2 ? f[2] : "0")});
    }
    std::vector<SliderDrive::Vec3> asked;
    drive.pick = [&](float x, float y, float z, SliderDrive::Ground& out) {
      asked.push_back({x, y, z});
      const Answer a = asked.size() <= answers.size() ? answers[asked.size() - 1] : Answer{true, "Xfin", 0.0f};
      if (!a.hit) return false;
      out.name = a.name;
      out.distance = a.distance;
      return true;
    };
    struct Hit {
      bool hit;
      float x, z;
    };
    std::vector<Hit> hits;
    for (const auto& h : split(c[5], ';')) {
      const auto f = split(h, ':');
      hits.push_back({f[0] == "1", num(f[1]), num(f[2])});
    }
    std::vector<std::array<float, 6>> traced;
    drive.segment = [&](const SliderDrive::Vec3& a, const SliderDrive::Vec3& b, SliderDrive::Vec3& out) {
      traced.push_back({a[0], a[1], a[2], b[0], b[1], b[2]});
      const Hit& h = hits[traced.size() - 1];
      if (!h.hit) return false;
      out = {h.x, a[1], h.z};
      return true;
    };
    if (c[0] == "auto") drive.updateAutoCamera();
    else drive.computeObstruction();

    SliderDrive::State expected;
    const auto out = split(c[6], ',');
    loadSteer(expected, out);
    const float got[] = {s.posX, s.followY, s.posZ, s.velX, s.velZ, s.speed, s.yaw, s.yawRate, s.autoOffX, s.autoOffZ, s.laneNormalX, s.laneNormalZ};
    const float want[] = {expected.posX, expected.followY, expected.posZ, expected.velX, expected.velZ, expected.speed, expected.yaw, expected.yawRate,
                          expected.autoOffX, expected.autoOffZ, expected.laneNormalX, expected.laneNormalZ};
    bool ok = s.timer == expected.timer && s.countdown == expected.countdown;
    for (size_t i = 0; i < std::size(got); ++i) ok = ok && bitsOf(got[i]) == bitsOf(want[i]);
    std::vector<SliderDrive::Vec3> expectedAsked;
    if (c[7] != "-")
      for (const auto& a : split(c[7], ';')) expectedAsked.push_back(vec3(a));
    ok = ok && asked.size() == expectedAsked.size();
    for (size_t i = 0; ok && i < asked.size(); ++i)
      for (size_t k = 0; k < 3; ++k) ok = ok && bitsOf(asked[i][k]) == bitsOf(expectedAsked[i][k]);
    std::vector<std::vector<std::string>> expectedTraced;
    if (c[8] != "-")
      for (const auto& t : split(c[8], ';')) expectedTraced.push_back(split(t, ','));
    ok = ok && traced.size() == expectedTraced.size();
    for (size_t i = 0; ok && i < traced.size(); ++i)
      for (size_t k = 0; k < 6; ++k) ok = ok && bitsOf(traced[i][k]) == bitsOf(num(expectedTraced[i][k]));
    if (!ok && ++mismatches <= 10) {
      INFO(c[0] << " case " << c[1] << " stack " << c[9]);
      INFO("x " << s.posX << " / " << want[0] << ", z " << s.posZ << " / " << want[2] << ", vx " << s.velX << " / " << want[3] << ", vz " << s.velZ << " / " << want[4]);
      INFO("speed " << s.speed << " / " << want[5] << ", heading " << s.yaw << " / " << want[6] << ", yaw rate " << s.yawRate << " / " << want[7]);
      INFO("offset " << s.autoOffX << " / " << want[8] << ", " << s.autoOffZ << " / " << want[9] << ", normal " << s.laneNormalX << " / " << want[10] << ", " << s.laneNormalZ << " / " << want[11]);
      INFO("timer " << s.timer << " / " << expected.timer << ", pushback " << s.countdown << " / " << expected.countdown);
      INFO("ground queries " << asked.size() << " / " << expectedAsked.size() << ", segments " << traced.size() << " / " << expectedTraced.size());
      CHECK(ok);
    }
    full += c[0] == "auto" && expectedAsked.size() >= 7 ? 1 : 0;
    gaps += c[9] != "-1" ? 1 : 0;
    ++cases;
  }
  CHECK(cases == 1600);
  CHECK(full > 300);
  CHECK(gaps > 50);
  CHECK(mismatches == 0);
}
