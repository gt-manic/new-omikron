#include <doctest/doctest.h>

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/animation.h"
#include "formats/three_do.h"
#include "game/animation_math.h"
#include "game/animation_state.h"

using namespace omikron;
using namespace omikron::formats;
using namespace omikron::game;

namespace {

bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }
bool vnear(const Vec3& a, const Vec3& b, float eps = 1e-3f) { return near(a[0], b[0], eps) && near(a[1], b[1], eps) && near(a[2], b[2], eps); }

formats::Node makeNode(uint32_t trackId, int parent, Vec3 pivot, Vec3 offset) {
  formats::Node n;
  n.trackId = trackId;
  n.parent = parent;
  n.pivot[0] = pivot[0], n.pivot[1] = pivot[1], n.pivot[2] = pivot[2];
  n.restOffset[0] = offset[0], n.restOffset[1] = offset[1], n.restOffset[2] = offset[2];
  return n;
}

// Root (track 0) and a child (track 1) 2 units along X.
ThreeDoModel makeModel() {
  ThreeDoModel m;
  m.nodes.push_back(makeNode(0, -1, {0, 0, 0}, {0, 0, 0}));
  m.nodes.push_back(makeNode(1, 0, {2, 0, 0}, {2, 0, 0}));
  m.topNode = 0;
  return m;
}

Quat rz(float degrees) {
  const float h = degrees * 0.5f * 0.017453292519943295f;
  return {std::cos(h), 0, 0, std::sin(h)};
}

// Bank of `frames` frames: the root moves `step` along -Z per frame (key 0 = start position) and turns `degrees` around Z from
// key 1; the child turns `childDegrees`. `lift`: Y component of each translation key.
AnimBank makeBank(uint32_t frames, float step, float degrees, float childDegrees, float lift = 0.0f) {
  AnimBank b;
  b.frameCount = frames;
  AnimTrack root;
  root.trackId = 0;
  root.positionKeys.assign(frames + 1, Vec3{0, lift, -step});
  root.positionKeys[0] = {100, 100, 100};
  for (uint32_t k = 0; k <= frames; ++k) root.rotationKeys.push_back(rz(degrees * static_cast<float>(k)));
  AnimTrack child;
  child.trackId = 1;
  for (uint32_t k = 0; k <= frames; ++k) child.rotationKeys.push_back(rz(childDegrees * static_cast<float>(k)));
  b.tracks = {root, child};
  return b;
}

}  // namespace

TEST_CASE("Animation: play sets key 1 at time 1.0 and returns the first frame's displacement") {
  const ThreeDoModel model = makeModel();
  const AnimBank bank = makeBank(10, 3.0f, 5.0f, 1.0f);
  AnimationState state(model);
  const Vec3 d = state.play(bank);
  CHECK(state.time() == 1.0f);
  CHECK(state.prevTime() == 0.0f);
  CHECK(state.bank() == &bank);
  CHECK_FALSE(state.blending());
  CHECK(vnear(d, {0, 0, -3}));  // key 1: from frame 0 to 1
  const Mat3 expected = quaternionToMatrix(rz(5.0f));
  for (int i = 0; i < 9; ++i) CHECK(near(state.pose().localMatrices()[0][i], expected[i], 1e-6f));
}

TEST_CASE("Animation: update advances by dt and each frame sums the displacement over (prev, time)") {
  const ThreeDoModel model = makeModel();
  const AnimBank bank = makeBank(10, 3.0f, 0.0f, 0.0f);
  AnimationState state(model);
  state.play(bank);
  Vec3 total = {0, 0, 0}, d;
  for (int i = 0; i < 10; ++i) {  // [0,1], [1,2], ... [9,10]
    REQUIRE(state.update(1.0f, d));
    for (int c = 0; c < 3; ++c) total[c] += d[c];
  }
  CHECK(vnear(total, {0, 0, -30}));
  CHECK(state.time() == 11.0f);
  CHECK_FALSE(state.update(1.0f, d));  // time > duration: "value for current frame is too big"
}

TEST_CASE("Animation: fractional dt and character orientation") {
  const ThreeDoModel model = makeModel();
  const AnimBank bank = makeBank(10, 3.0f, 0.0f, 0.0f);
  AnimationState state(model);
  state.setOrientation(orientationMatrix(0, 90, 0));  // forward -Z becomes +X
  state.play(bank);
  Vec3 d;
  REQUIRE(state.update(0.5f, d));  // first frame: interval (0, 1) = key 1; time = 1.5
  CHECK(vnear(d, {3.0f, 0, 0}));  // (0, 0, -3) . M(90°)
  CHECK(state.time() == 1.5f);
  REQUIRE(state.update(0.5f, d));  // (1, 1.5): 0.5 x key 2
  CHECK(vnear(d, {1.5f, 0, 0}));
  CHECK(state.time() == 2.0f);
  // the skeleton is oriented too: the child (offset (2, 0, 0)) turns with the root
  const auto bones = state.pose().bones();
  CHECK(near(bones[1].position[0], 0.0f, 1e-4f));
  CHECK(near(bones[1].position[2], 2.0f, 1e-4f));  // (2, 0, 0) . M(90°) = (0, 0, 2)
}

TEST_CASE("Animation: tick loops at the end and returns the same total each cycle") {
  const ThreeDoModel model = makeModel();
  const AnimBank bank = makeBank(6, 2.0f, 0.0f, 0.0f);
  AnimationState state(model);
  state.play(bank);
  int loops = 0;
  Vec3 cycle = {0, 0, 0};
  std::vector<float> perCycle;
  for (int i = 0; i < 40; ++i) {
    const auto t = state.tick(1.0f);
    if (t.looped) {
      perCycle.push_back(cycle[2]);
      cycle = {0, 0, 0};
      ++loops;
    }
    cycle[2] += t.delta[2];
  }
  CHECK(loops >= 4);
  for (float c : perCycle) CHECK(near(c, -12.0f, 1e-3f));  // 6 frames x 2
}

TEST_CASE("Blend: configure then update slerps from the source to the destination key, ratio = time / span") {
  const ThreeDoModel model = makeModel();
  const AnimBank a = makeBank(10, 3.0f, 4.0f, 2.0f, 1.0f), b = makeBank(8, 1.0f, -3.0f, 6.0f, 0.5f);
  AnimationState state(model);
  state.play(a);
  Vec3 d;
  for (int i = 0; i < 3; ++i) state.update(1.0f, d);  // time 4
  REQUIRE(state.configure(&a, 3.0f, &b, 1.0f, 5));
  state.setTime(1.0f);  // the driver sets the blend start time
  CHECK(state.blending());
  CHECK(state.bank() == &b);
  CHECK(state.prevTime() == 0.0f);
  CHECK(state.time() == 1.0f);  // the blend starts at the destination's start frame
  CHECK(state.blend().span == 5.0f);

  // time 1: ratio 0.2, alpha = trunc(0.2 x 255) = 51; interval (0, 1)
  REQUIRE(state.update(1.0f, d));
  CHECK(near(state.blend().ratio, 1.0f / 5.0f, 1e-6f));
  const Quat expectedRoot = slerpQuaternion(a.tracks[0].rotationKeys[3], b.tracks[0].rotationKeys[1], 51);
  const Mat3 em = quaternionToMatrix(expectedRoot);
  for (int i = 0; i < 9; ++i) CHECK(near(state.pose().localMatrices()[0][i], em[i], 1e-5f));
  // motion during the blend: (0, m4 x slope x (time - prev), 0); slope = (sum of b's Y up to 1 - sum of a's Y up to 3) / 5
  const float slope = (0.5f * 1 - 1.0f * 3) / 5.0f;
  CHECK(vnear(d, {0, slope * 1.0f * state.orientation()[4], 0}));
}

TEST_CASE("Blend: slope is computed once (bit 1 cleared) and the blend end restarts the new animation at 1.0") {
  const ThreeDoModel model = makeModel();
  const AnimBank a = makeBank(10, 3.0f, 4.0f, 2.0f, 1.0f), b = makeBank(8, 1.0f, -3.0f, 6.0f, 0.5f);
  AnimationState state(model);
  state.play(a);
  REQUIRE(state.configure(&a, 2.0f, &b, 1.0f, 3));
  state.setTime(1.0f);
  CHECK((state.blend().flags & kBlendFromBank) != 0);
  Vec3 d;
  state.time();
  REQUIRE(state.update(1.0f, d));
  CHECK((state.blend().flags & kBlendFromBank) == 0);
  const float slope = state.blend().slope;
  CHECK(near(slope, (0.5f * 1 - 1.0f * 2) / 3.0f, 1e-6f));

  // time 2: still blending; time 3 >= span: end
  auto t = state.tick(1.0f);
  CHECK_FALSE(t.blendEnded);
  CHECK(state.blending());
  t = state.tick(1.0f);
  CHECK(t.blendEnded);
  CHECK_FALSE(state.blending());
  CHECK(state.bank() == &b);
  // the new animation plays from its key 1
  const Mat3 key1 = quaternionToMatrix(b.tracks[0].rotationKeys[1]);
  CHECK(near(state.pose().localMatrices()[0][1], key1[1], 1e-5f));
}

TEST_CASE("Blend: a track missing from the source bank loses its binding and gets the identity matrix") {
  const ThreeDoModel model = makeModel();
  AnimBank a = makeBank(10, 3.0f, 4.0f, 2.0f), b = makeBank(8, 1.0f, -3.0f, 6.0f);
  a.tracks.pop_back();  // the source lacks track 1 (child)
  AnimationState state(model);
  state.play(a);
  REQUIRE(state.configure(&a, 1.0f, &b, 1.0f, 5));
  state.setTime(1.0f);
  Vec3 d;
  REQUIRE(state.update(1.0f, d));
  CHECK(state.pose().boundTrack(1) == nullptr);
  CHECK(state.pose().localMatrices()[1] == kIdentity3);
  CHECK(state.pose().boundTrack(0) != nullptr);
}

TEST_CASE("Blend: configure(span = 0) installs the bank without blending") {
  const ThreeDoModel model = makeModel();
  const AnimBank a = makeBank(10, 3.0f, 4.0f, 2.0f), b = makeBank(8, 1.0f, -3.0f, 6.0f);
  AnimationState state(model);
  state.play(a);
  CHECK(state.configure(&a, 1.0f, &b, 1.0f, 0));
  CHECK_FALSE(state.blending());
  CHECK(state.bank() == &b);
  CHECK(state.blend().span == 0.0f);
}

TEST_CASE("Blend: a resume (null source) starts from the frozen lastPose table toward the new destination") {
  const ThreeDoModel model = makeModel();
  const AnimBank a = makeBank(10, 3.0f, 4.0f, 2.0f, 1.0f), b = makeBank(8, 1.0f, -3.0f, 6.0f, 0.5f), c = makeBank(9, 2.0f, 10.0f, -5.0f, 0.25f);
  AnimationState state(model);
  state.play(a);
  REQUIRE(state.configure(&a, 3.0f, &b, 1.0f, 8));
  state.setTime(1.0f);
  Vec3 d;
  for (int i = 0; i < 3; ++i) REQUIRE(state.update(1.0f, d));  // three blend frames: lastPose follows the shown pose
  const Quat shown = state.blend().lastPose[0];
  const float timeAtSwitch = state.time();

  // resume: from the frozen pose to `c` over 4 frames, from frame 1 of `c`
  REQUIRE(state.configure(nullptr, timeAtSwitch, &c, 1.0f, 4));
  CHECK(state.blend().from == nullptr);
  CHECK(state.blend().to == &c);
  CHECK(state.bank() == &c);
  CHECK((state.blend().flags & kBlendNoWrite) != 0);
  CHECK((state.blend().flags & kBlendCapture) == 0);
  CHECK(state.prevTime() == 0.0f);
  const Quat frozen = state.blend().lastPose[0];
  for (int i = 0; i < 4; ++i) CHECK(near(frozen[i], shown[i], 1e-6f));  // the resume does not write the table

  float newTime = 0;
  REQUIRE(state.updateObject(1.0f, false, 1.0f, false, d, newTime));  // ratio = 1 / 4, alpha = 63
  const Quat expected = slerpQuaternion(frozen, c.tracks[0].rotationKeys[1], 63);
  const Mat3 em = quaternionToMatrix(expected);
  for (int i = 0; i < 9; ++i) CHECK(near(state.pose().localMatrices()[0][i], em[i], 1e-5f));
  CHECK(newTime == 2.0f);
}

TEST_CASE("Blend: a resume recomputes the vertical slope from the height reached (bit 3, InterpolateTrackDataDisplacement)") {
  // `ConfigurePersoAnimation` with a null source calls `ApplyAnimationFrameToHierarchy` with a real output vector: the capture goes
  // through `InterpolateTrackDataDisplacement` with bit 3, target, frame and span already the new ones. Without bit 1 the sum is
  // over the SOURCE track up to the new destination frame (0x471460).
  const ThreeDoModel model = makeModel();
  const AnimBank a = makeBank(10, 3.0f, 4.0f, 2.0f, 1.0f), b = makeBank(8, 1.0f, -3.0f, 6.0f, 0.5f), c = makeBank(9, 2.0f, 10.0f, -5.0f, 0.25f);
  AnimationState state(model);
  state.play(a);
  REQUIRE(state.configure(&a, 3.0f, &b, 1.0f, 8));
  state.setTime(1.0f);
  Vec3 d;
  for (int i = 0; i < 3; ++i) REQUIRE(state.update(1.0f, d));
  const float slope0 = state.blend().slope;
  CHECK(near(slope0, (0.5f * 1 - 1.0f * 3) / 8.0f, 1e-6f));
  CHECK(near(state.blend().sumSource, 3.0f, 1e-6f));
  const float elapsedAtSwitch = state.prevTime();  // `+0x4EC = +0xC0`

  REQUIRE(state.configure(nullptr, state.time(), &c, 2.0f, 4));
  CHECK(near(state.blend().elapsed, elapsedAtSwitch, 1e-6f));
  // sum of Y on `a`'s track (the source then) up to frame 2 (the new destination) = 2 x 1.0
  const float expected = (2.0f - (elapsedAtSwitch * slope0 + 3.0f)) / 4.0f;
  CHECK(near(state.blend().slope, expected, 1e-6f));
  CHECK_FALSE(near(state.blend().slope, slope0, 1e-3f));

  // next frames: no recompute (bits 1 and 3 cleared), displacement follows the new slope
  float newTime = 0;
  REQUIRE(state.updateObject(1.0f, false, 1.0f, false, d, newTime));
  CHECK(near(state.blend().slope, expected, 1e-6f));
  CHECK(vnear(d, {0, expected * 1.0f * state.orientation()[4], 0}));
}

TEST_CASE("Blend: a resume during a resume (source already null) keeps the slope") {
  // Deviation: the original dereferences a null source bank in `InterpolateTrackDataDisplacement`; the engine keeps the slope.
  const ThreeDoModel model = makeModel();
  const AnimBank a = makeBank(10, 3.0f, 4.0f, 2.0f, 1.0f), b = makeBank(8, 1.0f, -3.0f, 6.0f, 0.5f), c = makeBank(9, 2.0f, 10.0f, -5.0f, 0.25f);
  AnimationState state(model);
  state.play(a);
  REQUIRE(state.configure(&a, 3.0f, &b, 1.0f, 8));
  state.setTime(1.0f);
  Vec3 d;
  REQUIRE(state.update(1.0f, d));
  REQUIRE(state.configure(nullptr, state.time(), &c, 1.0f, 4));
  const float slope = state.blend().slope;
  REQUIRE(state.configure(nullptr, state.time(), &b, 1.0f, 6));
  CHECK(state.blend().slope == slope);
  CHECK(state.blend().to == &b);
  CHECK((state.blend().flags & kBlendCapture) == 0);
}

TEST_CASE("Animation: duration, speed divisor and animation finish") {
  const ThreeDoModel model = makeModel();
  const AnimBank a = makeBank(20, 1.0f, 0.0f, 0.0f);
  AnimationState state(model);
  state.setAnimation(a);
  CHECK(state.duration() == 20.0f);
  CHECK(state.animationLength(a) == 20);
  state.setAnimation(a, 6);  // (20 + 1 - 6) / 6: float for the duration, integer for GetAnimationLength
  CHECK(near(state.duration(), 15.0f / 6.0f, 1e-6f));
  CHECK(state.animationLength(a) == 2);
  state.setAnimation(a, 1);  // divisor <= 1: normal duration
  CHECK(state.duration() == 20.0f);

  // FinishObjectAnimation: time jumps to the clip end and the remaining displacement is applied
  state.play(a);
  Vec3 d;
  float t = 0;
  REQUIRE(state.updateObject(5.0f, false, 1.0f, false, d, t));
  CHECK(t == 6.0f);
  Vec3 rest;
  REQUIRE(state.finishObject(false, rest));
  CHECK(state.time() == 20.0f);
  CHECK(state.prevTime() == 20.0f);
  CHECK(vnear(rest, {0, 0, -15.0f}));  // (5, 20]: 15 frames of 1 along -Z
}

TEST_CASE("bindAnimation: 5-frame blend only for a non-player, other bank, same track count, no blend running") {
  const ThreeDoModel model = makeModel();
  const AnimBank a = makeBank(10, 3.0f, 4.0f, 2.0f), b = makeBank(8, 1.0f, -3.0f, 6.0f);
  AnimBank c = makeBank(8, 1.0f, 1.0f, 1.0f);
  c.tracks.pop_back();  // a different track count

  AnimationState npc(model);
  npc.play(a);
  Vec3 d;
  for (int i = 0; i < 4; ++i) npc.update(1.0f, d);  // time 5
  CHECK_FALSE(npc.bindAnimation(a, 1.0f));          // same bank
  CHECK(npc.bindAnimation(b, 1.0f));
  CHECK(npc.blending());
  CHECK(npc.blend().span == 5.0f);
  CHECK(npc.blend().destFrame == 1.0f);
  CHECK(npc.blend().frozenFrame == 4.0f);  // time - dt
  CHECK_FALSE(npc.bindAnimation(a, 1.0f));  // a blend is running: direct install
  CHECK_FALSE(npc.blending());
  CHECK(npc.bank() == &a);

  AnimationState other(model);
  other.play(a);
  CHECK_FALSE(other.bindAnimation(c, 1.0f));  // different track count
  CHECK_FALSE(other.blending());
  CHECK(other.bank() == &c);

  AnimationState player(model);
  player.isPlayer = true;
  player.play(a);
  CHECK_FALSE(player.bindAnimation(b, 1.0f));  // the player is never blended
  CHECK(player.bank() == &b);

  // the frozen value is clamped to [1, source duration]
  AnimationState late(model);
  late.play(a);
  Vec3 e;
  for (int i = 0; i < 30; ++i) late.update(1.0f, e);  // update fails past the duration, time stays clamped
  CHECK(late.bindAnimation(b, 1.0f));
  CHECK(late.blend().frozenFrame <= static_cast<float>(a.frameCount));
  CHECK(late.blend().frozenFrame >= 1.0f);
}

TEST_CASE("Blend: the player never blends in commit") {
  const ThreeDoModel model = makeModel();
  const AnimBank a = makeBank(10, 3.0f, 4.0f, 2.0f), b = makeBank(8, 1.0f, -3.0f, 6.0f);
  AnimationState player(model);
  player.isPlayer = true;
  player.play(a);
  REQUIRE(player.configure(&a, 1.0f, &b, 1.0f, 5));
  Vec3 d;
  CHECK_FALSE(player.commit(1.0f, 2.0f, d));
  CHECK_FALSE(player.blending());
}

namespace {

bool endsWithNoCase(const std::string& s, const char* suffix) {
  const std::string x = suffix;
  if (s.size() < x.size()) return false;
  for (size_t i = 0; i < x.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(s[s.size() - x.size() + i])) != std::tolower(static_cast<unsigned char>(x[i]))) return false;
  return true;
}

bool finite(const std::vector<SkeletonPose::Bone>& bones) {
  for (const auto& b : bones) {
    for (float c : b.position)
      if (!std::isfinite(c)) return false;
    for (float c : b.rotation)
      if (!std::isfinite(c)) return false;
  }
  return true;
}

}  // namespace

TEST_CASE("Corpus: an animation cycle sums exactly its translation keys and a blend ends on the destination's key 1") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);

  // PERSOS models, loaded once.
  struct Candidate {
    std::string name;
    ThreeDoModel model;
  };
  std::vector<Candidate> models;
  const auto listing = files.list("MESHES/PERSOS");
  REQUIRE(listing.ok());
  for (const std::string& name : listing.value()) {
    if (!endsWithNoCase(name, ".3do")) continue;
    const auto bytes = files.read("MESHES/PERSOS/" + name);
    REQUIRE(bytes.ok());
    auto model = parseThreeDo(bytes.value());
    if (model.ok()) models.push_back({name, std::move(model.value())});
  }
  REQUIRE(!models.empty());

  // First model whose animated nodes are exactly the bank's bones (editor spheres excluded).
  auto modelFor = [&](const AnimBank& bank) -> const ThreeDoModel* {
    size_t bankBones = 0;
    for (const AnimTrack& t : bank.tracks) bankBones += t.trackId != kAnimNoTrackId;
    for (const Candidate& c : models) {
      size_t animated = 0;
      for (const formats::Node& n : c.model.nodes)
        if (n.trackId != kAnimNoTrackId && bank.findTrack(n.trackId)) ++animated;
      if (animated >= 5 && animated == bankBones && c.model.topNode >= 0 &&
          bank.findTrack(c.model.nodes[static_cast<size_t>(c.model.topNode)].trackId))
        return &c.model;
    }
    return nullptr;
  };

  size_t cycles = 0, fades = 0, banksTested = 0, movingCycles = 0;
  double worstCycle = 0;
  const auto anims = files.list("ANIMS");
  REQUIRE(anims.ok());
  for (const std::string& name : anims.value()) {
    if (!endsWithNoCase(name, ".ani")) continue;
    const auto bytes = files.read("ANIMS/" + name);
    REQUIRE(bytes.ok());
    const auto ani = parseAni(bytes.value());
    REQUIRE(ani.ok());
    for (const AniClass& cls : ani.value().classes) {
      std::vector<const AniAnimation*> withBank;
      for (const AniAnimation& a : cls.animations)
        if (a.hasBank && a.bank.frameCount >= 2) withBank.push_back(&a);
      if (withBank.empty()) continue;
      const ThreeDoModel* model = modelFor(withBank[0]->bank);
      if (!model) continue;

      for (const AniAnimation* a : withBank) {
        const AnimBank& bank = a->bank;
        const AnimTrack* rootTrack = bank.findTrack(model->nodes[static_cast<size_t>(model->topNode)].trackId);
        if (!rootTrack || rootTrack->positionKeys.size() < bank.frameCount + 1) continue;
        ++banksTested;

        // One cycle at dt = 1: `play` sets the first frame but the original does not apply its displacement (SetPersoMoveAnimation
        // keeps only the placement Y); the next `n` updates cover (0,1], (1,2], ... (n-1,n]: keys 1..n once each.
        AnimationState state(*model);
        state.play(bank);
        Vec3 total = {0, 0, 0};
        for (uint32_t i = 0; i < bank.frameCount; ++i) {
          const auto t = state.tick(1.0f);
          REQUIRE_MESSAGE(!t.looped, name << " class " << cls.id << ": looped too early at frame " << i);
          for (int c = 0; c < 3; ++c) total[c] += t.delta[c];
        }
        Vec3 expected = {0, 0, 0};
        for (uint32_t k = 1; k <= bank.frameCount; ++k)
          for (int c = 0; c < 3; ++c) expected[c] += rootTrack->positionKeys[k][c];
        for (int c = 0; c < 3; ++c) {
          worstCycle = std::max(worstCycle, static_cast<double>(std::fabs(total[c] - expected[c])));
          CHECK_MESSAGE(std::fabs(total[c] - expected[c]) <= 1e-3f * std::max(1.0f, std::fabs(expected[c])), name << " class " << cls.id << " id " << a->id << " axis " << c);
        }
        movingCycles += (std::fabs(expected[0]) + std::fabs(expected[1]) + std::fabs(expected[2])) > 1.0f;
        const auto wrap = state.tick(1.0f);
        CHECK_MESSAGE(wrap.looped, name << ": the cycle must loop after " << bank.frameCount << " frames");
        CHECK(finite(state.pose().bones()));
        ++cycles;
      }

      // Blend from the class's first animation to its last (same rig).
      if (withBank.size() >= 2) {
        const AnimBank& from = withBank.front()->bank;
        const AnimBank& to = withBank.back()->bank;
        AnimationState state(*model);
        state.play(from);
        Vec3 d;
        for (int i = 0; i < 3; ++i) state.update(1.0f, d);
        const float frozen = std::min(2.0f, static_cast<float>(from.frameCount));
        REQUIRE(state.configure(&from, frozen, &to, 1.0f, 5));
        state.setTime(1.0f);
        bool ended = false;
        for (int i = 0; i < 12 && !ended; ++i) {
          const auto t = state.tick(1.0f);
          if (state.blending()) {
            CHECK_MESSAGE(t.delta[0] == 0.0f, name << ": no horizontal displacement while blending");
            CHECK(t.delta[2] == 0.0f);
          }
          CHECK(finite(state.pose().bones()));
          ended = t.blendEnded;
        }
        CHECK_MESSAGE(ended, name << " class " << cls.id << ": the blend must end after its span");
        CHECK(state.bank() == &to);
        // after the blend ends: the pose is the destination's key 1 (for nodes whose binding survived)
        SkeletonPose reference(*model);
        reference.applyKey(to, 1);
        for (size_t n = 0; n < model->nodes.size(); ++n) {
          if (!state.pose().boundTrack(n)) continue;
          const Mat3& got = state.pose().localMatrices()[n];
          const Mat3& want = reference.localMatrices()[n];
          for (int i = 0; i < 9; ++i) CHECK_MESSAGE(near(got[i], want[i], 1e-4f), name << " node " << n);
        }
        ++fades;
      }
    }
  }
  MESSAGE(banksTested << " banks, " << cycles << " cycles (" << movingCycles << " moving), " << fades << " blends; worst cycle error " << worstCycle);
  CHECK(cycles > 50);
  CHECK(fades > 10);
}
