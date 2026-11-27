#include <doctest/doctest.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/animation.h"
#include "formats/three_do.h"
#include "game/skeleton_pose.h"

using namespace omikron;
using namespace omikron::formats;
using namespace omikron::game;

namespace {

constexpr float kHalfSqrt2 = 0.70710678f;

Node makeNode(uint32_t trackId, int parent, Vec3 pivot, Vec3 offset) {
  Node n;
  n.trackId = trackId;
  n.parent = parent;
  n.pivot[0] = pivot[0], n.pivot[1] = pivot[1], n.pivot[2] = pivot[2];
  n.restOffset[0] = offset[0], n.restOffset[1] = offset[1], n.restOffset[2] = offset[2];
  return n;
}

AnimTrack makeTrack(uint32_t id, std::vector<Quat> rot) {
  AnimTrack t;
  t.trackId = id;
  t.rotationKeys = std::move(rot);
  return t;
}

bool near(float a, float b, float eps = 1e-5f) { return std::fabs(a - b) <= eps; }

// Three chained nodes: 0 (root, pivot (0, 10, 0)) -> 1 (offset (5, 0, 0)) -> 2 (offset (0, 0, 3)). Stored in reverse order
// (child before parent) on purpose: the kinematics must not assume a node order.
ThreeDoModel makeChain() {
  ThreeDoModel m;
  m.nodes.push_back(makeNode(2, 1, {5, 10, 3}, {0, 0, 3}));  // grandchild
  m.nodes.push_back(makeNode(1, 2, {5, 10, 0}, {5, 0, 0}));  // child
  m.nodes.push_back(makeNode(0, -1, {0, 10, 0}, {0, 0, 0}));  // root
  m.topNode = 2;
  return m;
}

}  // namespace

TEST_CASE("Quaternion to matrix: identity, quarter turn, product") {
  const Mat3 id = quaternionToMatrix({1, 0, 0, 0});
  for (int i = 0; i < 9; ++i) CHECK(id[i] == kIdentity3[i]);

  // +90° rotation about Z (w = x = 0, z = sin 45°): m01 = -1, m10 = 1.
  const Mat3 rz = quaternionToMatrix({kHalfSqrt2, 0, 0, kHalfSqrt2});
  CHECK(near(rz[0], 0)); CHECK(near(rz[1], -1)); CHECK(near(rz[3], 1)); CHECK(near(rz[4], 0)); CHECK(near(rz[8], 1));

  // Row-vector convention: (1, 0, 0) . Rz = first row = (0, -1, 0).
  const Vec3 v = transform({1, 0, 0}, rz);
  CHECK(near(v[0], 0)); CHECK(near(v[1], -1)); CHECK(near(v[2], 0));

  // C = A . B (not B . A): Rz . Rx is not Rx . Rz.
  const Mat3 rx = quaternionToMatrix({kHalfSqrt2, kHalfSqrt2, 0, 0});
  const Mat3 ab = multiply(rz, rx), ba = multiply(rx, rz);
  bool same = true;
  for (int i = 0; i < 9; ++i) same = same && near(ab[i], ba[i]);
  CHECK_FALSE(same);
  const Mat3 withId = multiply(rz, kIdentity3);
  for (int i = 0; i < 9; ++i) CHECK(near(withId[i], rz[i]));
}

TEST_CASE("Pose: without animation each node sits at its rest pivot, whatever the node order") {
  const ThreeDoModel model = makeChain();
  const SkeletonPose pose(model);
  const auto bones = pose.bones();
  REQUIRE(bones.size() == 3);
  for (size_t i = 0; i < 3; ++i)
    for (int c = 0; c < 3; ++c) CHECK(near(bones[i].position[c], model.nodes[i].pivot[c]));
}

TEST_CASE("Pose: a root rotation carries the children (row-vector offset . parent W)") {
  const ThreeDoModel model = makeChain();
  AnimBank bank;
  bank.frameCount = 2;
  bank.tracks.push_back(makeTrack(0, {{1, 0, 0, 0}, {1, 0, 0, 0}, {kHalfSqrt2, 0, 0, kHalfSqrt2}}));  // root: Rz(90°) at key 2
  SkeletonPose pose(model);
  pose.applyFrame(bank, 2.7f);  // truncated key = 2
  const auto bones = pose.bones();
  // child: (5, 0, 0) . Rz(90°) = (0, -5, 0) -> position (0, 10, 0) + (0, -5, 0)
  CHECK(near(bones[1].position[0], 0)); CHECK(near(bones[1].position[1], 5)); CHECK(near(bones[1].position[2], 0));
  // grandchild: own matrix is identity (no track), W = I . W_child = Rz; offset (0, 0, 3) . Rz = (0, 0, 3)
  CHECK(near(bones[0].position[0], 0)); CHECK(near(bones[0].position[1], 5)); CHECK(near(bones[0].position[2], 3));
  CHECK(near(bones[0].rotation[1], -1));
}

TEST_CASE("Pose: the key is max(trunc(frame), 1); applyFrame never shows key 0") {
  const ThreeDoModel model = makeChain();
  AnimBank bank;
  bank.tracks.push_back(makeTrack(0, {{1, 0, 0, 0}, {kHalfSqrt2, 0, 0, kHalfSqrt2}, {0, 0, 0, 1}}));
  SkeletonPose pose(model);

  pose.applyFrame(bank, 0.0f);  // clamped to 1.0
  CHECK(near(pose.localMatrices()[2][1], -1));
  pose.applyFrame(bank, 0.99f);
  CHECK(near(pose.localMatrices()[2][1], -1));
  pose.applyFrame(bank, 1.99f);
  CHECK(near(pose.localMatrices()[2][1], -1));
  pose.applyFrame(bank, 2.0f);  // Rz(180°)
  CHECK(near(pose.localMatrices()[2][0], -1));
  pose.applyKey(bank, 0);  // applyKey does reach key 0
  CHECK(near(pose.localMatrices()[2][0], 1));
}

TEST_CASE("Pose: missing key keeps the matrix; missing track is identity; id 0xFFFFFFFF is untouched") {
  ThreeDoModel model = makeChain();
  model.nodes[0].trackId = kAnimNoTrackId;  // the grandchild is never touched
  AnimBank bank;
  bank.tracks.push_back(makeTrack(0, {{1, 0, 0, 0}, {kHalfSqrt2, 0, 0, kHalfSqrt2}}));  // only 2 keys
  bank.tracks.push_back(makeTrack(kAnimNoTrackId, {{0, 1, 0, 0}, {0, 1, 0, 0}, {0, 1, 0, 0}}));
  SkeletonPose pose(model);

  pose.applyFrame(bank, 1.0f);
  CHECK(near(pose.localMatrices()[2][1], -1));
  pose.applyFrame(bank, 5.0f);  // past the keys: the previous frame's matrix stays
  CHECK(near(pose.localMatrices()[2][1], -1));
  CHECK(pose.localMatrices()[1] == kIdentity3);  // the child (id 1) has no track: identity
  CHECK(pose.localMatrices()[0] == kIdentity3);  // the grandchild has id 0xFFFFFFFF: untouched, so the initial identity

  pose.reset();
  CHECK(pose.localMatrices()[2] == kIdentity3);
}

namespace {

// Game character models and animation banks, for the rest-pose test.
bool endsWith(const std::string& s, const char* suffix) {
  const std::string x = suffix;
  if (s.size() < x.size()) return false;
  for (size_t i = 0; i < x.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(s[s.size() - x.size() + i])) != std::tolower(static_cast<unsigned char>(x[i]))) return false;
  return true;
}

}  // namespace

TEST_CASE("Corpus: animation key 0 gives back the model rest pivots (hierarchy, track ids and forward kinematics)") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);

  // Banks: one per (.ANI file, class), from the first animation that has one, plus the two .3DA files.
  struct Rig {
    std::string source;
    AnimBank bank;
  };
  std::vector<Rig> rigs;
  const auto anims = files.list("ANIMS");
  REQUIRE(anims.ok());
  for (const std::string& name : anims.value()) {
    if (endsWith(name, ".ani")) {
      const auto bytes = files.read("ANIMS/" + name);
      REQUIRE(bytes.ok());
      const auto ani = parseAni(bytes.value());
      REQUIRE(ani.ok());
      for (const AniClass& c : ani.value().classes)
        for (const AniAnimation& a : c.animations)
          if (a.hasBank) {
            rigs.push_back({name + "#" + std::to_string(c.id), a.bank});
            break;
          }
    } else if (endsWith(name, ".3da")) {
      const auto bytes = files.read("ANIMS/" + name);
      REQUIRE(bytes.ok());
      const auto bank = parse3da(bytes.value());
      REQUIRE(bank.ok());
      rigs.push_back({name, bank.value()});
    }
  }
  REQUIRE(!rigs.empty());

  size_t models = 0, pairs = 0, nodesChecked = 0, bad = 0;
  float worst = 0;
  std::string worstWhere;
  for (const char* dir : {"PERSOS", "OBJETS", "DECORS", "MISC"}) {
    const auto listing = files.list(std::string("MESHES/") + dir);
    if (!listing.ok()) continue;
    for (const std::string& name : listing.value()) {
      if (!endsWith(name, ".3do")) continue;
      const auto bytes = files.read(std::string("MESHES/") + dir + "/" + name);
      REQUIRE(bytes.ok());
      const auto model = parseThreeDo(bytes.value());
      if (!model.ok()) continue;  // GUNBL2, version 3
      ++models;
      for (const Rig& rig : rigs) {
        // Valid pair: every bank bone (editor spheres aside) animates a model node, and the other way round.
        size_t animated = 0;
        for (const Node& n : model.value().nodes)
          if (n.trackId != kAnimNoTrackId && rig.bank.findTrack(n.trackId)) ++animated;
        size_t bankBones = 0;
        for (const AnimTrack& t : rig.bank.tracks) bankBones += t.trackId != kAnimNoTrackId;
        if (animated < 5 || animated != bankBones) continue;

        // Class 6 of the three .ANI files that carry it (16-bone rig) has key 0 tilted by 0.85° on two bones in all 8 animations:
        // that rig's rest pose is not exactly key 0 (a data property, not a kinematics one). Tolerance: 1.
        const bool tilted = rig.source.size() > 2 && rig.source.compare(rig.source.size() - 2, 2, "#6") == 0;
        SkeletonPose pose(model.value());
        pose.applyKey(rig.bank, 0);
        const auto bones = pose.bones();
        ++pairs;
        for (size_t i = 0; i < bones.size(); ++i) {
          const Node& n = model.value().nodes[i];
          // The rest pivot stored in the file (`+0x24`) is the expected forward kinematics result at key 0.
          float err = 0;
          for (int c = 0; c < 3; ++c) err = std::max(err, std::fabs(bones[i].position[c] - n.pivot[c]));
          ++nodesChecked;
          if (!tilted && err > worst) {
            worst = err;
            worstWhere = std::string(dir) + "/" + name + " x " + rig.source + " / " + n.name;
          }
          if (err > (tilted ? 1.0f : 1e-3f)) ++bad;
        }
      }
    }
  }
  MESSAGE(models << " models, " << pairs << " valid model/bank pairs, " << nodesChecked << " nodes, max error " << worst << " (" << worstWhere
                 << "), " << bad << " out of tolerance");
  CHECK(pairs > 0);
  CHECK(bad == 0);
}

TEST_CASE("Corpus: pose matches the reference decoder (weighted sum of positions and matrices, single-precision tolerance)") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  std::ifstream golden(std::string(OMIKRON_TEST_DATA_DIR) + "/pose_golden.tsv");
  REQUIRE(golden.good());
  const GameFiles files(gameDir);

  std::map<std::string, AnimBank> banks;  // source -> bank
  auto bankOf = [&](const std::string& source) -> const AnimBank* {
    const auto found = banks.find(source);
    if (found != banks.end()) return &found->second;
    const size_t hash = source.find('#');
    const std::string file = source.substr(0, hash);
    const auto bytes = files.read("ANIMS/" + file);
    if (!bytes.ok()) return nullptr;
    if (hash == std::string::npos) {
      auto bank = parse3da(bytes.value());
      if (!bank.ok()) return nullptr;
      return &(banks[source] = std::move(bank.value()));
    }
    const auto ani = parseAni(bytes.value());
    if (!ani.ok()) return nullptr;
    const AniClass* cls = ani.value().findClass(static_cast<uint32_t>(std::stoul(source.substr(hash + 1))));
    if (!cls) return nullptr;
    for (const AniAnimation& a : cls->animations)
      if (a.hasBank) return &(banks[source] = a.bank);
    return nullptr;
  };

  std::string line;
  size_t cases = 0;
  double worstPos = 0, worstRot = 0;
  while (std::getline(golden, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream in(line);
    std::string modelName, source, key, sx, sy, sz, sr;
    std::getline(in, modelName, '\t');
    std::getline(in, source, '\t');
    std::getline(in, key, '\t');
    std::getline(in, sx, '\t');
    std::getline(in, sy, '\t');
    std::getline(in, sz, '\t');
    std::getline(in, sr, '\t');

    const AnimBank* bank = bankOf(source);
    REQUIRE_MESSAGE(bank != nullptr, source);
    const auto bytes = files.read("MESHES/PERSOS/" + modelName);
    REQUIRE_MESSAGE(bytes.ok(), modelName);
    const auto model = parseThreeDo(bytes.value());
    REQUIRE_MESSAGE(model.ok(), modelName);

    SkeletonPose pose(model.value());
    pose.applyKey(*bank, std::stoul(key));
    const auto bones = pose.bones();
    double pos[3] = {0, 0, 0}, rot = 0;
    for (size_t i = 0; i < bones.size(); ++i) {
      for (int c = 0; c < 3; ++c) pos[c] += static_cast<double>(i + 1) * bones[i].position[c];
      for (int e = 0; e < 9; ++e) rot += static_cast<double>(i + 1) * bones[i].rotation[e];
    }
    const double expected[3] = {std::stod(sx), std::stod(sy), std::stod(sz)};
    for (int c = 0; c < 3; ++c) {
      const double tol = 1e-5 * std::max(1.0, std::fabs(expected[c])) + 1e-3;
      worstPos = std::max(worstPos, std::fabs(pos[c] - expected[c]));
      CHECK_MESSAGE(std::fabs(pos[c] - expected[c]) <= tol,
                    modelName << " x " << source << " key " << key << " axis " << c << ": " << pos[c] << " instead of " << expected[c]);
    }
    const double expectedRot = std::stod(sr);
    worstRot = std::max(worstRot, std::fabs(rot - expectedRot));
    CHECK_MESSAGE(std::fabs(rot - expectedRot) <= 1e-5 * std::max(1.0, std::fabs(expectedRot)) + 1e-3,
                  modelName << " x " << source << " key " << key << " matrices: " << rot << " instead of " << expectedRot);
    ++cases;
  }
  MESSAGE(cases << " poses compared; max position error " << worstPos << ", matrix error " << worstRot);
  CHECK(cases > 100);
}
