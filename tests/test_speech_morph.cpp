#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>

#include "core/game_files.h"
#include "formats/morph_3dm.h"
#include "game/animation_math.h"
#include "game/dialogue.h"
#include "game/skeleton_pose.h"
#include "game/speech_morph.h"
#include "perso_fixture.h"

using namespace omikron;
using namespace omikron::game;

namespace {

float norm(const std::array<float, 4>& q) { return std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]); }

}  // namespace

// `MORPH\03119E.3DM` (130 vertices, 19 tracks, 1962 frames): header, recomputed frame count and frame layout. Every quaternion is
// unit when the linked track is the root node's (here 2, as in 738 files of 777); with another linked track the read shifts by
// 12 bytes and the norms are wrong.
TEST_CASE("3DM: header and frame layout of a real file") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: real file skipped");
    return;
  }
  GameFiles files(gameDir);
  auto bytes = files.read("MORPH/03119E.3DM");
  REQUIRE(bytes.ok());
  auto parsed = formats::parseMorph3dm(bytes.value(), 2);
  REQUIRE(parsed.ok());
  const formats::Morph3dm& m = parsed.value();
  CHECK(m.frameSize == 368);
  CHECK(m.vertexCount == 130);
  CHECK(m.trackCount == 19);
  CHECK(m.frameBytes == 3804);
  CHECK(m.frameCount == 1962);
  CHECK(m.linkedTrack == 2);
  for (const size_t frame : {size_t{0}, size_t{1}, size_t{500}, size_t{1961}}) {
    for (size_t t = 0; t < m.trackCount; ++t) CHECK(norm(m.quaternion(frame, t)) == doctest::Approx(1.0f).epsilon(0.001));
  }
  const auto wrong = formats::parseMorph3dm(bytes.value(), 99, 5);  // no track matches: the previous index stays, here 5
  REQUIRE(wrong.ok());
  CHECK(wrong.value().linkedTrack == 5);
  bool allUnit = true;
  for (size_t t = 0; t < wrong.value().trackCount; ++t) allUnit = allUnit && std::fabs(norm(wrong.value().quaternion(10, t)) - 1.0f) < 0.001f;
  CHECK_FALSE(allUnit);
  // Vertices: positions and unit normals.
  for (size_t v = 0; v < m.vertexCount; ++v) {
    const auto s = m.vertex(100, v);
    CHECK(std::sqrt(s[3] * s[3] + s[4] * s[4] + s[5] * s[5]) == doctest::Approx(1.0f).epsilon(0.01));
  }
}

TEST_CASE("3DM: a file too short or with too many vertices or tracks is rejected") {
  CHECK_FALSE(formats::parseMorph3dm(std::vector<uint8_t>(8, 0), 0).ok());
  std::vector<uint8_t> big(16, 0);
  big[4] = 201;  // 201 vertices
  CHECK_FALSE(formats::parseMorph3dm(big, 0).ok());
  std::vector<uint8_t> tracks(16, 0);
  tracks[12] = 0x1F;  // 31 tracks
  CHECK_FALSE(formats::parseMorph3dm(tracks, 0).ok());
}

// The speech stream on a character skeleton: the forced pose, stopping, the end after the last frame and a missing file timing out after 5 s.
TEST_CASE("SpeechMorph: the frame pose replaces the animation pose and stays after stop") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: real file skipped");
    return;
  }
  GameFiles files(gameDir);
  persotest::PersoWorld w;
  w.spawn(0);
  Perso& p = w.persos.at(0);
  SceneNodeTree& tree = w.persos.entryNodes(p.homeEntry);
  const int child = tree.sceneBase(p.scene) + 1;  // "Os", track 1; the root node has track 0
  SpeechMorph speech(files, w.persos);
  REQUIRE(speech.start(0, "03119E.3DM", 1000));
  REQUIRE(speech.morph() != nullptr);
  CHECK(speech.morph()->linkedTrack == 0);  // the test model's root node track is 0
  CHECK_FALSE(speech.finished(1000));
  CHECK(speech.playing(1000));  // what the game clock follows (`FrameClock::Speech`)
  CHECK(speech.position(1000) == 0.0);
  CHECK(speech.position(2500) == doctest::Approx(45.0));
  speech.update(1000 + 1000);  // 30 frames later
  CHECK(speech.currentFrame() == 30);
  w.persos.syncPose(p);
  const Mat3 expected = quaternionToMatrix(speech.morph()->quaternion(30, 1));
  for (size_t i = 0; i < 9; ++i) CHECK(tree.node(child).localRotation[i] == doctest::Approx(expected[i]).epsilon(1e-5));
  speech.stop();
  CHECK_FALSE(speech.active());
  CHECK_FALSE(speech.playing(2000));
  // `StopSecondaryAudioStream` leaves the matrices the stream wrote: the skeleton keeps the last pose, not the animation's.
  w.persos.syncPose(p);
  for (size_t i = 0; i < 9; ++i) CHECK(tree.node(child).localRotation[i] == doctest::Approx(expected[i]).epsilon(1e-5));
  w.persos.prepareRender();
  for (size_t i = 0; i < 9; ++i) CHECK(tree.node(child).localRotation[i] == doctest::Approx(expected[i]).epsilon(1e-5));
  // The end: one frame after the last.
  REQUIRE(speech.start(0, "03119E.3DM", 0));
  CHECK_FALSE(speech.ended(1961 * 1000 / 30));
  CHECK(speech.ended(1962 * 1000 / 30));
  CHECK_FALSE(speech.finished(1962 * 1000 / 30));       // the output buffer drains: the stop comes one frame after the last frame
  CHECK(speech.finished(1963 * 1000 / 30));
  CHECK(speech.playing(1962 * 1000 / 30));
  CHECK_FALSE(speech.playing(1963 * 1000 / 30));
  speech.update(1000000);  // long after the end: the last frame
  CHECK(speech.currentFrame() == 1961);
  speech.stop();
  // A missing file: the stream is disabled and the speech times out 5 s later.
  REQUIRE(speech.start(0, "ZZZZZZ.3DM", 100));
  CHECK(speech.morph() == nullptr);
  CHECK_FALSE(speech.playing(200));  // no frames, nothing to follow
  CHECK_FALSE(speech.finished(5100));
  CHECK(speech.finished(5101));
}

// All character models: the root node track (the one with most triangles and quads) and the "Visage" vertex count, which the
// `.3DM` linked track and face rely on.
TEST_CASE("Corpus: root track and face of the character models") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  GameFiles files(gameDir);
  auto list = files.list("MESHES/PERSOS");
  REQUIRE(list.ok());
  std::map<uint32_t, int> rootTracks;
  std::map<uint32_t, int> faceVertices;
  for (const std::string& name : list.value()) {
    if (name.size() < 4 || (name.substr(name.size() - 4) != ".3DO" && name.substr(name.size() - 4) != ".3do")) continue;
    auto bytes = files.read("MESHES/PERSOS/" + name);
    if (!bytes.ok()) continue;
    auto model = formats::parseThreeDo(bytes.value());
    if (!model.ok()) continue;
    const formats::ThreeDoModel& m = model.value();
    size_t best = 0, bestCount = 0;
    bool any = false;
    for (size_t i = 0; i < m.nodes.size(); ++i) {
      if (m.nodes[i].parent != -1) continue;
      const size_t count = m.nodes[i].triangleCount + m.nodes[i].quadCount;
      if (!any || count > bestCount) best = i, bestCount = count, any = true;
    }
    if (!any) continue;
    ++rootTracks[m.nodes[best].trackId];
    for (const formats::Node& n : m.nodes)
      if (n.name.find("Visage") != std::string::npos) ++faceVertices[n.vertexCount];
  }
  for (const auto& [track, count] : rootTracks) MESSAGE("root track " << track << ": " << count << " models");
  for (const auto& [vertices, count] : faceVertices) MESSAGE("Visage with " << vertices << " vertices: " << count << " models");
  CHECK(rootTracks[2] > 100);  // the files' linked track is 2 in 738 of 777
  CHECK(faceVertices[130] > 20);
}

// Stream vertices are in the model's face frame: on a model whose "Visage" has 130 vertices, those of a `03119E` frame stay near the
// rest pose (the mouth moves a few centimetres, the face keeps its scale and place). Another frame would give gaps the size of the face.
TEST_CASE("3DM: frame vertices are in the frame of the model's Visage") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  GameFiles files(gameDir);
  auto morphBytes = files.read("MORPH/03119E.3DM");
  REQUIRE(morphBytes.ok());
  auto morph = formats::parseMorph3dm(morphBytes.value(), 2);
  REQUIRE(morph.ok());
  auto list = files.list("MESHES/PERSOS");
  REQUIRE(list.ok());
  int checked = 0;
  for (const std::string& name : list.value()) {
    if (name.size() < 4 || (name.substr(name.size() - 4) != ".3DO" && name.substr(name.size() - 4) != ".3do")) continue;
    auto bytes = files.read("MESHES/PERSOS/" + name);
    if (!bytes.ok()) continue;
    auto model = formats::parseThreeDo(bytes.value());
    if (!model.ok()) continue;
    const formats::ThreeDoModel& m = model.value();
    for (const formats::Node& n : m.nodes) {
      if (n.name.find("Visage") == std::string::npos || n.vertexCount != 130) continue;
      double sum = 0, extent = 0;
      float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
      for (uint32_t v = 0; v < n.vertexCount; ++v) {
        const formats::Vertex& rest = m.vertices[n.vertexStart + v];
        const auto s = morph.value().vertex(100, v);
        const double dx = s[0] - rest.x, dy = s[1] - rest.y, dz = s[2] - rest.z;
        sum += std::sqrt(dx * dx + dy * dy + dz * dz);
        const float r[3] = {rest.x, rest.y, rest.z};
        for (int a = 0; a < 3; ++a) lo[a] = std::min(lo[a], r[a]), hi[a] = std::max(hi[a], r[a]);
      }
      extent = std::sqrt(double(hi[0] - lo[0]) * (hi[0] - lo[0]) + double(hi[1] - lo[1]) * (hi[1] - lo[1]) + double(hi[2] - lo[2]) * (hi[2] - lo[2]));
      const double mean = sum / n.vertexCount;
      MESSAGE(name << ": mean gap " << mean << " for a face of " << extent);
      CHECK(mean < extent * 0.5);
      if (++checked >= 4) return;
    }
  }
  CHECK(checked > 0);
}


TEST_CASE("EulerToQuaternion and MultiplyQuaternion: pure yaw and product") {
  const formats::Quat yaw = eulerToQuaternion(0, static_cast<float>(M_PI) / 2, 0);
  CHECK(yaw[0] == doctest::Approx(std::cos(M_PI / 4)));
  CHECK(yaw[1] == doctest::Approx(0.0f));
  CHECK(yaw[2] == doctest::Approx(std::sin(M_PI / 4)));
  CHECK(yaw[3] == doctest::Approx(0.0f));
  const formats::Quat identity = {1, 0, 0, 0};
  const formats::Quat same = multiplyQuaternion(yaw, identity);
  for (size_t i = 0; i < 4; ++i) CHECK(same[i] == doctest::Approx(yaw[i]));
  const formats::Quat twice = multiplyQuaternion(yaw, yaw);  // two quarter turns: a half turn (0, 1, 0)
  CHECK(twice[0] == doctest::Approx(0.0f).epsilon(1e-6));
  CHECK(std::fabs(twice[2]) == doctest::Approx(1.0f));
}

// A character at rest turned by `yaw` degrees has no yaw to make up (`SetSecondaryStreamAngle` = model heading - character yaw = 0);
// a root pose turned by 40 degrees leaves 40.
TEST_CASE("SpeechMorph: linked track yaw is the model heading minus the character yaw") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) return;
  GameFiles files(gameDir);
  for (const float yaw : {0.0f, 30.0f, 90.0f, 180.0f, 270.0f, -45.0f}) {
    persotest::PersoWorld w;
    w.spawn(0, {0, 0, 0}, yaw);
    SpeechMorph speech(files, w.persos);
    REQUIRE(speech.start(0, "03119E.3DM", 0));
    float a = speech.angleDegrees();
    while (a > 180) a -= 360;
    while (a < -180) a += 360;
    CHECK(std::fabs(a) < 0.01f);
  }
}



// The yaw given to the linked track must restore the root node's heading: the yaw quaternion's matrix is `BuildRotationMatrix(0, angle, 0)`,
// and its heading (`atan2(-m8, -m6)` + 90 degrees) is the angle itself. Otherwise `StartPersoSpeechMorph` would double the animation's twist.
TEST_CASE("SpeechMorph: yaw quaternion and yaw matrix are the same rotation") {
  for (const float degrees : {-170.0f, -90.0f, -22.0f, 0.0f, 22.0f, 40.0f, 90.0f, 135.0f}) {
    const float radians = static_cast<float>(degrees * M_PI / 180.0);
    const Mat3 fromQuaternion = quaternionToMatrix(eulerToQuaternion(0, radians, 0));
    const Mat3 direct = buildRotationMatrix(0, radians, 0);
    for (size_t i = 0; i < 9; ++i) CHECK(fromQuaternion[i] == doctest::Approx(direct[i]).epsilon(1e-5).scale(1.0));
    const double heading = std::atan2(-direct[8], -direct[6]) * 180.0 / M_PI + 90.0;
    double d = heading - degrees;
    while (d > 180) d -= 360;
    while (d < -180) d += 360;
    CHECK(std::fabs(d) < 0.01);
  }
}

namespace {
double headingOf(const Mat3& m) { return std::atan2(-m[8], -m[6]) * 180.0 / M_PI + 90.0; }
}  // namespace

// A character whose animation twists the root by 40 degrees: once speech starts (stream with a neutral root track) the model heading is
// the one from before, not the character yaw. `SetSecondaryStreamAngle` makes this up; without it the character would snap straight.
TEST_CASE("SpeechMorph: the character keeps its heading when speech starts") {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "omikron_speech_test";
  fs::create_directories(dir / "MORPH");
  {
    std::vector<uint8_t> file;
    const auto put = [&](uint32_t v) { for (int i = 0; i < 4; ++i) file.push_back(static_cast<uint8_t>(v >> (8 * i))); };
    const auto putf = [&](float v) { uint32_t u; std::memcpy(&u, &v, 4); put(u); };
    put(0);  // frameSize 0, mono
    put(0);  // no vertex
    put(3);  // three frames
    put(2);  // two tracks: 0 (the test model's root, hence the linked track) and 1
    put(0);
    put(1);
    for (int f = 0; f < 3; ++f) {
      putf(0), putf(0), putf(0);               // linked track translation
      putf(1), putf(0), putf(0), putf(0);      // root quaternion: neutral
      putf(1), putf(0), putf(0), putf(0);      // track 1: neutral
    }
    std::ofstream out(dir / "MORPH" / "AAAAAA.3DM", std::ios::binary);
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
  }
  GameFiles files(dir);
  persotest::PersoWorld w;
  w.spawn(0, {0, 0, 0}, 0);
  Perso& p = w.persos.at(0);
  const float twist = static_cast<float>(40.0 * M_PI / 180.0);
  formats::AnimBank twisted;
  twisted.frameCount = 1;
  formats::AnimTrack root;
  root.trackId = 0;
  root.rotationKeys = {{1, 0, 0, 0}, eulerToQuaternion(0, twist, 0)};
  twisted.tracks = {root};
  p.anim->pose().applyFrame(twisted, 1.0f);
  w.persos.syncPose(p);
  const double before = headingOf(w.persos.rootWorldRotation(0));
  SpeechMorph speech(files, w.persos);
  REQUIRE(speech.start(0, "AAAAAA.3DM", 0));
  REQUIRE(speech.morph() != nullptr);
  CHECK(speech.angleDegrees() == doctest::Approx(40.0f).epsilon(1e-4));
  speech.update(33);
  w.persos.syncPose(p);
  const double after = headingOf(w.persos.rootWorldRotation(0));
  CHECK(after == doctest::Approx(before).epsilon(1e-6).scale(1.0));
  fs::remove_all(dir);
}

// `UpdateMusicStream` fades: at the start (first 30 frames of a 120-frame speech) the pose goes from the frozen animation frame to the
// stream's, in the middle it is the stream's, at the end it joins animation key 1. Node "Os" (track 1) turns 60 degrees in the animation
// at frame 2 (the start frame), 20 degrees at frame 1, and stays neutral in the stream.
TEST_CASE("SpeechMorph: fade in and out with the character animation") {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "omikron_speech_fade_test";
  fs::create_directories(dir / "MORPH");
  const auto yawDegrees = [](const Mat3& m) { return std::asin(std::clamp(m[2], -1.0f, 1.0f)) * 180.0 / M_PI; };
  {
    std::vector<uint8_t> file;
    const auto put = [&](uint32_t v) { for (int i = 0; i < 4; ++i) file.push_back(static_cast<uint8_t>(v >> (8 * i))); };
    const auto putf = [&](float v) { uint32_t u; std::memcpy(&u, &v, 4); put(u); };
    put(0), put(0), put(120), put(2), put(0), put(1);
    for (int f = 0; f < 120; ++f) {
      putf(0), putf(0), putf(0), putf(1), putf(0), putf(0), putf(0);  // linked track (0): zero translation, neutral quaternion
      putf(1), putf(0), putf(0), putf(0);                              // track 1: neutral
    }
    std::ofstream out(dir / "MORPH" / "BBBBBB.3DM", std::ios::binary);
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
  }
  GameFiles files(dir);
  persotest::PersoWorld w;
  w.spawn(0, {0, 0, 0}, 0);
  Perso& p = w.persos.at(0);
  formats::AnimBank character;
  character.frameCount = 3;
  formats::AnimTrack rootTrack, child;
  rootTrack.trackId = 0;
  rootTrack.rotationKeys = {{1, 0, 0, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}};
  child.trackId = 1;
  const auto yawQuat = [](double degrees) { return eulerToQuaternion(0, static_cast<float>(degrees * M_PI / 180.0), 0); };
  child.rotationKeys = {{1, 0, 0, 0}, yawQuat(20), yawQuat(60), yawQuat(60)};
  character.tracks = {rootTrack, child};
  p.anim->setBankField(&character);
  p.anim->setTime(2.0f);
  SceneNodeTree& tree = w.persos.entryNodes(p.homeEntry);
  const int childNode = tree.sceneBase(p.scene) + 1;
  SpeechMorph speech(files, w.persos);
  REQUIRE(speech.start(0, "BBBBBB.3DM", 0));
  const auto angleAt = [&](double frame) {
    speech.update(static_cast<uint32_t>(frame * 1000.0 / 30.0 + 0.5));
    w.persos.syncPose(p);
    return yawDegrees(tree.node(childNode).localRotation);
  };
  CHECK(angleAt(0) == doctest::Approx(60.0).epsilon(0.02));  // animation frozen at its start frame
  const double half = angleAt(15);                           // halfway through the fade in: between 60 and 0 degrees
  CHECK(half > 15.0);
  CHECK(half < 45.0);
  CHECK(angleAt(31) == doctest::Approx(0.0).scale(1.0).epsilon(0.5));  // stream only
  CHECK(angleAt(60) == doctest::Approx(0.0).scale(1.0).epsilon(0.5));
  CHECK(angleAt(89) == doctest::Approx(0.0).scale(1.0).epsilon(0.5));
  const double outroHalf = angleAt(105);  // halfway through the fade out: between the stream (0) and key 1 (20 degrees)
  CHECK(outroHalf > 3.0);
  CHECK(outroHalf < 17.0);
  CHECK(angleAt(119) == doctest::Approx(20.0).epsilon(0.05));  // almost animation key 1
  speech.stop();
  // Without an animation bank, never a fade: the stream pose from the first frame.
  p.anim->setBankField(nullptr);
  REQUIRE(speech.start(0, "BBBBBB.3DM", 0));
  CHECK(angleAt(0) == doctest::Approx(0.0).scale(1.0).epsilon(0.5));
  CHECK(angleAt(119) == doctest::Approx(0.0).scale(1.0).epsilon(0.5));
  // Voice "02E19A" has no fade out.
  fs::copy_file(dir / "MORPH" / "BBBBBB.3DM", dir / "MORPH" / "02E19A.3DM");
  speech.stop();
  p.anim->setBankField(&character);
  REQUIRE(speech.start(0, "02E19A.3dm", 0));
  CHECK(angleAt(119) == doctest::Approx(0.0).scale(1.0).epsilon(0.5));
  speech.stop();
  fs::remove_all(dir);
}

// `HasUnresolvedSceneReferences` (0x44b460, SceneObjectLoopsForever): a scene object looping forever, itself or through one of its
// commands, resumes its script when the speech ends.
TEST_CASE("SceneObjectLoopsForever: loop count and command limits") {
  formats::ScxObject object;
  CHECK_FALSE(loopsForever(nullptr));
  CHECK_FALSE(loopsForever(&object));  // one pass, no step
  object.loopCount = -1;
  CHECK(loopsForever(&object));
  object.loopCount = 1;
  formats::ScxCommand step, second;
  step.limit = 3;
  second.limit = 7;
  step.next = 0;
  object.steps = {step};
  object.commands = {second};
  CHECK_FALSE(loopsForever(&object));
  object.commands[0].limit = 0xFFFFFFFFu;  // a command in a step's chain loops forever
  CHECK(loopsForever(&object));
  object.commands[0].limit = 7;
  object.steps[0].limit = 0xFFFFFFFFu;  // the step head itself
  CHECK(loopsForever(&object));
  object.steps[0].limit = 3;
  formats::ScxCommand other;
  other.limit = 0xFFFFFFFFu;
  object.steps.push_back(other);  // another step
  CHECK(loopsForever(&object));
}
