#include <doctest/doctest.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/ctl.h"
#include "formats/three_do.h"
#include "game/character_control.h"
#include "game/placed_character.h"

using namespace omikron;
using namespace omikron::formats;
using namespace omikron::game;
namespace cf = omikron::formats::ctl_flag;

namespace {

constexpr uint32_t kNoInput = CharacterControl::kNoInput;

// --- synthetic graph: a single rig (root track 0 + child track 1), short banks ----------------------------------------------------

AnimBank makeBank(uint32_t frames, float step) {
  AnimBank b;
  b.frameCount = frames;
  AnimTrack root;
  root.trackId = 0;
  root.positionKeys.assign(frames + 1, Vec3{0, 0, -step});
  root.positionKeys[0] = {0, 0, 0};
  for (uint32_t k = 0; k <= frames; ++k) root.rotationKeys.push_back({1, 0, 0, 0});
  AnimTrack child;
  child.trackId = 1;
  for (uint32_t k = 0; k <= frames; ++k) child.rotationKeys.push_back({1, 0, 0, 0});
  b.tracks = {root, child};
  return b;
}

ThreeDoModel makeModel() {
  ThreeDoModel m;
  Node root;
  root.trackId = 0;
  root.parent = -1;
  Node child;
  child.trackId = 1;
  child.parent = 0;
  m.nodes = {root, child};
  m.topNode = 0;
  return m;
}

CtlMove makeMove(uint32_t id, const std::string& name, uint32_t flags, uint32_t mask, int bank) {
  CtlMove mv;
  mv.id = id;
  mv.name = name;
  mv.flags = flags;
  mv.inputMask = mask;
  mv.startFrame = 1.0f;
  mv.bank = bank;
  return mv;
}

// An "A_Moves" table (start bit 0):
//   0 Stand (start 0x20, QUEUE_DRIVEN, 10 frames): children 1 (I2), 2 (I3), 3 (I4); entry condition "I2 not held"
//   1 Walk  (QUEUE_DRIVEN, 6 frames, 3 per frame along -Z, message MDWALK): child 0 (Stand returns when I2 is released)
//   2 Spin  (INSTANT, 90 degree rotation per frame while I3 is held: the clip does not change)
//   3 Hop   (POLLED, 4 frames, SINGLE 45 degree rotation on exit): link -> 4; a QUEUE_DRIVEN clip loops instead and never follows its link
//   4 Relay (INSTANT, no effect): link -> 0; the driver follows the link at the end of Hop, through the instant node
CtlFile makeGraph() {
  CtlFile ctl;
  ctl.banks = {makeBank(10, 0.0f), makeBank(6, 3.0f), makeBank(4, 0.0f)};
  CtlTable t;
  t.id = 0x64;
  t.flags = 1;
  t.name = "A_Moves";
  CtlMove stand = makeMove(10, "Stand", cf::Start | cf::QueueDriven, 0x20000, 0);  // 0x20000 forbids I2
  CtlMove walk = makeMove(11, "Walk", cf::QueueDriven | cf::Message | cf::PopOnEnter, 0x04, 1);  // POP_ON_ENTER: the trigger input is dequeued
  walk.message = "MDWALK";
  CtlMove spin = makeMove(12, "", cf::Instant | cf::RotationOnce, 0x08, -1);
  spin.hasRotation = true;
  spin.rotation = {0, 0, {0, 90, 0}};
  CtlMove hop = makeMove(13, "Hop", cf::Polled | cf::RotationOnce, 0x10, 2);
  hop.hasRotation = true;
  hop.rotation = {0, 0, {0, 45, 0}};
  hop.link = {0, 4};
  CtlMove relay = makeMove(14, "", cf::Instant, 0, -1);
  relay.link = {0, 0};
  stand.children = {1, 2, 3};
  walk.children = {0};
  t.moves = {stand, walk, spin, hop, relay};
  ctl.tables.push_back(t);
  return ctl;
}

}  // namespace

TEST_CASE("Character control: CheckAnimFlagsCompatible handles required, forbidden inputs and 0x80000000") {
  using C = CharacterControl;
  CHECK(C::compatible(0x04, 0x04));             // I2 required and present
  CHECK_FALSE(C::compatible(0x04, 0x00));       // I2 required and absent
  CHECK(C::compatible(0x04, 0x0C));             // extra inputs do not matter
  CHECK(C::compatible(0x04000004, 0x04));       // I2, and NOT I11 (bit 15 + 11 = 0x4000000)
  CHECK_FALSE(C::compatible(0x04000004, 0x804));  // I2 + I11: I11 is forbidden
  CHECK_FALSE(C::compatible(0x8000, 0x1));      // 0x8000 forbids I0
  CHECK(C::compatible(0x8000, 0x2));
  CHECK_FALSE(C::compatible(0x10000, 0x2));     // 0x10000 forbids I1
  CHECK_FALSE(C::compatible(0x10000000, 0x2000));  // 0x10000000 forbids I13
  CHECK(C::compatible(0x80000000, 0x2000));     // < 0x2001
  CHECK_FALSE(C::compatible(0x80000000, 0x2001));
  CHECK(C::compatible(0x40000000, 0x40000000));  // "no input": bit 30 is neither required (> bit 14) nor forbidden
  CHECK(C::compatible(0, 0x5555));               // no condition
}

TEST_CASE("Character control: ConvertDeviceInputToLogical maps logical inputs, mirror and configurable devices") {
  const CtlFile ctl = makeGraph();
  const ThreeDoModel model = makeModel();
  AnimationState anim(model);
  PlacedCharacter host;
  CharacterControl cc(ctl, anim, host);

  CHECK(cc.convertInput(0) == kNoInput);
  CHECK(cc.convertInput(0x04) == 0x04);
  CHECK(cc.convertInput(0x401) == 0x401);
  CHECK(cc.convertInput(0x2000) == 0x2000);
  cc.flags |= CharacterControl::kMirror;  // slot bit 3: inputs 0 and 1 are swapped
  CHECK(cc.convertInput(0x01) == 0x02);
  CHECK(cc.convertInput(0x02) == 0x01);
  CHECK(cc.convertInput(0x03) == 0x03);
  CHECK(cc.convertInput(0x04) == 0x04);  // the others are unchanged
  cc.flags &= ~CharacterControl::kMirror;
  cc.controlFlags[2] = 0x10000;  // logical input 2 is now hardware bit 16
  CHECK(cc.convertInput(0x04) == 0);
  CHECK(cc.convertInput(0x10000) == 0x04);
}

TEST_CASE("Character control: FindChildByAnimFlags handles order, exact mask, frame window, priorities and global moves") {
  CtlFile ctl;
  ctl.banks = {makeBank(10, 0.0f)};
  CtlTable t;
  t.flags = 1;
  CtlMove parent = makeMove(1, "P", cf::Start, 0, 0);
  CtlMove a = makeMove(2, "A", 0, 0x04, 0);          // I2
  CtlMove b = makeMove(3, "B", cf::ExactMask, 0x08, 0);  // exactly I3
  CtlMove c = makeMove(4, "C", 0, 0x04, 0);          // I2 too, after A
  CtlMove w = makeMove(5, "W", 0, 0x10, 0);          // frame window [3, 6)
  w.windowStart = 3;
  w.windowEnd = 6;
  CtlMove g = makeMove(6, "G", cf::TableGlobal, 0x20, 0);  // table "global"
  parent.children = {1, 2, 3, 4};
  t.moves = {parent, a, b, c, w, g};
  ctl.tables.push_back(t);

  const ThreeDoModel model = makeModel();
  AnimationState anim(model);
  PlacedCharacter host;
  CharacterControl cc(ctl, anim, host);
  const CtlRef P{0, 0};
  auto name = [&](CtlRef r) { return r.valid() ? ctl.move(r).name : std::string("-"); };

  CHECK(name(cc.findChild(P, 0x04, 0xFFFFFFFF, 0xFFFFFFFF, true)) == "A");  // the first compatible child
  CHECK(name(cc.findChild(P, 0x08, 0xFFFFFFFF, 0xFFFFFFFF, true)) == "B");  // exact: 0x08 only
  CHECK(name(cc.findChild(P, 0x0C, 0xFFFFFFFF, 0xFFFFFFFF, true)) == "A");   // 0x0C is not exactly 0x08; A (I2 present) wins
  CHECK(name(cc.findChild(P, 0x40, 0xFFFFFFFF, 0xFFFFFFFF, true)) == "-");
  CHECK(name(cc.findChild(P, 0x04, cf::ExactMask, 0xFFFFFFFF, true)) == "-");  // requires flag 0x80000: A and C lack it
  CHECK(name(cc.findChild(P, 0x08, cf::ExactMask, 0xFFFFFFFF, true)) == "B");

  // frame window: [3, 6) of the current frame (prevTime < end and start <= time)
  CHECK(name(cc.findChild(P, 0x10, 0xFFFFFFFF, 0xFFFFFFFF, false)) == "W");  // window ignored
  CHECK(name(cc.findChild(P, 0x10, 0xFFFFFFFF, 0xFFFFFFFF, true)) == "-");   // time 0: before the window

  // global moves: only with the parent's 0x2000 flag, and in the current clip's table
  CHECK(name(cc.findChild(P, 0x20, 0xFFFFFFFF, 0xFFFFFFFF, true)) == "-");
  ctl.tables[0].moves[0].flags |= cf::UseTableGlobals;
  CHECK(name(cc.findChild(P, 0x20, 0xFFFFFFFF, 0xFFFFFFFF, true)) == "-");  // no current clip: no fallback table
}

TEST_CASE("Character control: children walked in reverse (byte +0x4C bit 5) and duel priorities") {
  CtlFile ctl;
  ctl.banks = {makeBank(10, 0.0f)};
  CtlTable t;
  t.flags = 1;
  CtlMove parent = makeMove(1, "P", cf::Start, 0, 0);
  CtlMove a = makeMove(2, "A", 0, 0x04, 0);
  CtlMove b = makeMove(3, "B", 0, 0x04, 0);
  a.priority = 1;
  b.priority = 3;
  parent.children = {1, 2};
  t.moves = {parent, a, b};
  ctl.tables.push_back(t);
  const ThreeDoModel model = makeModel();
  AnimationState anim(model);
  PlacedCharacter host;
  CharacterControl cc(ctl, anim, host);
  const CtlRef P{0, 0};
  auto name = [&](CtlRef r) { return r.valid() ? ctl.move(r).name : std::string("-"); };

  CHECK(name(cc.findChild(P, 0x04, kNoInput | 0xFFFFFFFF, 0xFFFFFFFF, true)) == "A");
  ctl.tables[0].moves[0].mode |= 0x20;  // children in reverse
  CHECK(name(cc.findChild(P, 0x04, 0xFFFFFFFF, 0xFFFFFFFF, true)) == "B");
  ctl.tables[0].moves[0].mode &= ~0x20;

  cc.flags |= CharacterControl::kDuel;  // only children with priority <= the slot's (0)
  CHECK(name(cc.findChild(P, 0x04, 0xFFFFFFFF, 0xFFFFFFFF, true)) == "-");
  cc.priority = 1;
  CHECK(name(cc.findChild(P, 0x04, 0xFFFFFFFF, 0xFFFFFFFF, true)) == "A");  // equal priority: taken at once
  cc.priority = 3;
  CHECK(name(cc.findChild(P, 0x04, 0xFFFFFFFF, 0xFFFFFFFF, true)) == "B");  // B has the slot's priority
}

TEST_CASE("Character control: start, clip loop, displacement, input -> move -> back") {
  const CtlFile ctl = makeGraph();
  const ThreeDoModel model = makeModel();
  AnimationState anim(model);
  PlacedCharacter host;
  CharacterControl cc(ctl, anim, host);

  REQUIRE(cc.start(true));
  CHECK(ctl.move(cc.clip()).name == "Stand");
  CHECK(cc.length() == 10.0f);
  CHECK(cc.time() == 2.0f);  // the first update plays frame 1 and advances by dt
  CHECK(cc.queue() == std::vector<uint32_t>{kNoInput});
  CHECK(anim.bank() == &ctl.banks[0]);
  CHECK(cc.repeatCount() == 0);

  // no input: the clip loops (clip end: SwitchControlMove(clip, clip))
  for (int i = 0; i < 30; ++i) REQUIRE(cc.update());
  CHECK(ctl.move(cc.clip()).name == "Stand");
  CHECK(cc.repeatCount() > 0);
  CHECK(host.messages.empty());

  // I2 held: Stand -> Walk, Walk's message is sent on entry, the character moves forward (animation -Z, heading 0)
  host.device = 0x04;
  bool walked = false;
  for (int i = 0; i < 12 && !walked; ++i) {
    REQUIRE(cc.update());
    walked = ctl.move(cc.clip()).name == "Walk";
  }
  CHECK(walked);
  REQUIRE(host.messages.size() == 1);
  CHECK(host.messages[0] == "MDWALK");
  CHECK(cc.length() == 6.0f);
  for (int i = 0; i < 12; ++i) REQUIRE(cc.update());
  CHECK(host.position[2] < -20.0f);
  CHECK(std::fabs(host.position[0]) < 1e-3f);
  const float z = host.position[2];

  // input released: back to Stand ("no input" condition)
  host.device = 0;
  bool back = false;
  for (int i = 0; i < 20 && !back; ++i) {
    REQUIRE(cc.update());
    back = ctl.move(cc.clip()).name == "Stand";
  }
  CHECK(back);
  for (int i = 0; i < 10; ++i) REQUIRE(cc.update());
  CHECK(std::fabs(host.position[2] - z) < 10.0f);  // Stand no longer moves (at most the end of the Walk clip)
}

// `SwitchControlMove` ends a clip only if `length < time`: at dt = 1.0 time lands exactly on the length and the last key's displacement
// is lost (one frame without a step per loop). `finishOnExactEnd` (game window) fixes this; false by default.
TEST_CASE("Character control: the loop frame of a clip keeps its step (finishOnExactEnd)") {
  const auto zeroSteps = [](bool finishOnExactEnd, float* total) {
    CtlFile ctl = makeGraph();
    ctl.banks[1].tracks[0].positionKeys[1] = {0, 0, 0};  // like the real walk banks: key 1 is the start pose, with no displacement
    const ThreeDoModel model = makeModel();
    AnimationState anim(model);
    PlacedCharacter host;
    CharacterControl cc(ctl, anim, host);
    cc.finishOnExactEnd = finishOnExactEnd;
    REQUIRE(cc.start(true));
    host.device = 0x04;
    bool walking = false;
    for (int i = 0; i < 12 && !walking; ++i) {
      REQUIRE(cc.update());
      walking = ctl.move(cc.clip()).name == "Walk";
    }
    REQUIRE(walking);
    for (int i = 0; i < 2; ++i) REQUIRE(cc.update());  // the first Walk loop starts at frame 1: look at the following ones
    const float start = host.position[2];
    int zero = 0;
    for (int i = 0; i < 30; ++i) {
      const float before = host.position[2];
      REQUIRE(cc.update());
      if (host.position[2] == before) ++zero;
    }
    *total = start - host.position[2];
    return zero;
  };
  float original = 0, smooth = 0;
  CHECK(zeroSteps(false, &original) > 0);  // the original: a zero step on every loop
  CHECK(zeroSteps(true, &smooth) == 0);
  CHECK(smooth > original);  // the lost final key is restored
}

TEST_CASE("Character control: instant node (effect without clip change), rotation on exit, link through an instant node") {
  const CtlFile ctl = makeGraph();
  const ThreeDoModel model = makeModel();
  AnimationState anim(model);
  PlacedCharacter host;
  CharacterControl cc(ctl, anim, host);
  REQUIRE(cc.start(true));
  for (int i = 0; i < 3; ++i) REQUIRE(cc.update());

  // I3 held: the instant node Spin turns the character 90 degrees EVERY FRAME (`ApplyObjectRotation`, dt = 1) without leaving Stand: this
  // is the "MDROT000" of continuous turns (the frame's local input counter is reset on each driver call)
  host.device = 0x08;
  for (int i = 1; i <= 5; ++i) {
    REQUIRE(cc.update());
    CHECK(ctl.move(cc.clip()).name == "Stand");
    float expectedYaw = 90.0f * static_cast<float>(i);
    while (expectedYaw > 360.0f) expectedYaw -= 360.0f;  // the original wraps into [0, 360]: 360 stays 360
    CHECK(host.yaw == doctest::Approx(expectedYaw));
  }
  host.device = 0;
  const float held = host.yaw;
  for (int i = 0; i < 3; ++i) REQUIRE(cc.update());
  CHECK(host.yaw == doctest::Approx(held));  // input released: no more rotation
  const float yaw0 = host.yaw;

  // I4: Stand -> Hop (4 frames); at its end, the single 45 degree exit rotation, then the link through instant node Relay back to Stand
  host.device = 0x10;
  bool hopping = false;
  for (int i = 0; i < 6 && !hopping; ++i) {
    REQUIRE(cc.update());
    hopping = ctl.move(cc.clip()).name == "Hop";
  }
  REQUIRE(hopping);
  CHECK(cc.length() == 4.0f);
  CHECK(host.yaw == doctest::Approx(yaw0));  // not yet: the rotation happens on exit
  host.device = 0;
  bool back = false;
  for (int i = 0; i < 12 && !back; ++i) {
    REQUIRE(cc.update());
    back = ctl.move(cc.clip()).name == "Stand";
  }
  CHECK(back);
  CHECK(host.yaw == doctest::Approx(std::fmod(yaw0 + 45.0f, 360.0f)));
}

TEST_CASE("Character control: a pause (dt = 0) neither moves nor turns, a frozen clip (0x200) keeps its animation") {
  const CtlFile ctl = makeGraph();
  const ThreeDoModel model = makeModel();
  AnimationState anim(model);
  PlacedCharacter host;
  CharacterControl cc(ctl, anim, host);
  REQUIRE(cc.start(true));
  host.device = 0x04;
  for (int i = 0; i < 12; ++i) REQUIRE(cc.update());
  REQUIRE(ctl.move(cc.clip()).name == "Walk");
  host.dt = 0.0f;
  REQUIRE(cc.update());  // the interval set by the previous frame is applied one last time (time no longer advances)
  const float z = host.position[2];
  for (int i = 0; i < 5; ++i) REQUIRE(cc.update());
  CHECK(host.position[2] == z);

  cc.flags |= CharacterControl::kFrozen;  // MovementFrozen: playback no longer touches the animation
  host.dt = 1.0f;
  const float time = cc.time();
  for (int i = 0; i < 5; ++i) REQUIRE(cc.update());
  CHECK(cc.time() == time);
  CHECK(host.position[2] == z);
}

TEST_CASE("Character control: disabled inputs (flag 0x80) keep the queue at \"no input\"") {
  const CtlFile ctl = makeGraph();
  const ThreeDoModel model = makeModel();
  AnimationState anim(model);
  PlacedCharacter host;
  CharacterControl cc(ctl, anim, host);
  REQUIRE(cc.start(true));
  cc.flags |= CharacterControl::kDisabled;
  host.device = 0x04;
  for (int i = 0; i < 20; ++i) REQUIRE(cc.update());
  CHECK(ctl.move(cc.clip()).name == "Stand");
  CHECK(cc.queue() == std::vector<uint32_t>{kNoInput});
}

namespace {

bool endsWithNoCase(const std::string& s, const char* suffix) {
  const std::string x = suffix;
  if (s.size() < x.size()) return false;
  for (size_t i = 0; i < x.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(s[s.size() - x.size() + i])) != std::tolower(static_cast<unsigned char>(x[i]))) return false;
  return true;
}

std::string nameOf(const CtlFile& ctl, CtlRef r) {
  if (!r.valid()) return "-";
  const std::string& n = ctl.move(r).name;
  return n.empty() ? "<transit>" : n;
}

struct World {
  CtlFile ctl;
  ThreeDoModel model;
};

}  // namespace

TEST_CASE("Character control: H1Avnt walk, stop, run, U-turn and side step on the real graph") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto ctlBytes = files.read("ANIMS/H1Avnt.CTL");
  REQUIRE(ctlBytes.ok());
  auto ctl = parseCtl(ctlBytes.value());
  REQUIRE(ctl.ok());
  const auto modelBytes = files.read("MESHES/PERSOS/KAI_FN.3DO");
  REQUIRE(modelBytes.ok());
  auto model = parseThreeDo(modelBytes.value());
  REQUIRE(model.ok());

  AnimationState anim(model.value());
  PlacedCharacter host;
  CharacterControl cc(ctl.value(), anim, host);
  REQUIRE(cc.start(true));
  CHECK(nameOf(ctl.value(), cc.clip()) == "H_Stand");
  CHECK(cc.length() == 53.0f);

  auto run = [&](uint32_t device, int frames) {
    host.device = device;
    std::vector<std::string> names = {nameOf(ctl.value(), cc.clip())};
    for (int i = 0; i < frames; ++i) {
      host.syncOrientation(anim);
      REQUIRE_MESSAGE(cc.update(), "frame " << i << " of input " << device);
      const std::string n = nameOf(ctl.value(), cc.clip());
      if (names.empty() || names.back() != n) names.push_back(n);
    }
    return names;
  };

  // walk: H_Stand -> H_Sd-Wk -> H_Walk
  const auto walk = run(0x04, 40);
  REQUIRE(walk.size() >= 3);
  CHECK(walk[0] == "H_Stand");
  CHECK(walk[1] == "H_Sd-Wk");
  CHECK(walk[2] == "H_Walk");
  CHECK(host.position[2] < -50.0f);  // forward is -Z, a few meters in 40 frames
  CHECK(std::fabs(host.position[0]) < 1.0f);
  CHECK(host.yaw == 0.0f);
  CHECK(host.messages.size() >= 2);
  CHECK(host.messages[0] == "MDSTAND");
  CHECK(host.messages[1] == "MDWALK");

  // stop: a transit node, H_Wk-Sd, then H_Stand
  const auto stop = run(0, 40);
  REQUIRE(stop.size() >= 3);
  CHECK(stop[0] == "H_Walk");
  CHECK(stop[1] == "<transit>");
  CHECK(stop[2] == "H_Wk-Sd");
  CHECK(stop.back() == "H_Stand");
  bool stopMessage = false;
  for (const std::string& msg : host.messages) stopMessage = stopMessage || msg == "MDSTOPW";
  CHECK(stopMessage);

  // run: I11
  const auto runNames = run(0x800, 40);
  REQUIRE(runNames.size() >= 3);
  CHECK(runNames[1] == "H_Sd-Run");
  CHECK(runNames[2] == "H_Run");
  const float z = host.position[2];
  run(0, 40);
  CHECK(host.position[2] < z);  // it kept moving until the stop

  // U-turn: I3 + I10, the single 180 degree rotation of move H_Sd-180
  const float yaw0 = host.yaw;
  const auto turn = run(0x408, 40);
  REQUIRE(turn.size() >= 2);
  CHECK(turn[1] == "H_Sd-180");
  CHECK(turn.back() == "H_Stand");
  CHECK(std::fabs(std::fmod(host.yaw - yaw0 + 360.0f, 360.0f) - 180.0f) < 1e-3f);
  run(0, 30);

  // side step: I0 + I10 (left) then I1 + I10 (right): both return to H_Stand and move sideways
  const float x = host.position[0];
  const auto left = run(0x401, 24);
  REQUIRE(left.size() >= 2);
  CHECK(left[1] == "H_LStep");
  run(0, 30);
  CHECK(std::fabs(host.position[0] - x) + std::fabs(host.position[2]) > 0.0f);
  const auto right = run(0x402, 24);
  REQUIRE(right.size() >= 2);
  CHECK(right[1] == "H_RStep");
}

TEST_CASE("Character control: the 7 .CTL graphs survive 600 frames of pseudo-random input without a driver error") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);

  std::vector<std::pair<std::string, ThreeDoModel>> models;
  const auto listing = files.list("MESHES/PERSOS");
  REQUIRE(listing.ok());
  for (const std::string& name : listing.value()) {
    if (!endsWithNoCase(name, ".3do")) continue;
    const auto bytes = files.read("MESHES/PERSOS/" + name);
    REQUIRE(bytes.ok());
    auto model = parseThreeDo(bytes.value());
    if (model.ok()) models.emplace_back(name, std::move(model.value()));
  }
  REQUIRE(!models.empty());

  size_t files7 = 0, frames = 0, transitions = 0, distinct = 0;
  const auto anims = files.list("ANIMS");
  REQUIRE(anims.ok());
  for (const std::string& file : anims.value()) {
    if (!endsWithNoCase(file, ".ctl")) continue;
    const auto bytes = files.read("ANIMS/" + file);
    REQUIRE(bytes.ok());
    auto parsed = parseCtl(bytes.value());
    REQUIRE_MESSAGE(parsed.ok(), file);
    const CtlFile& ctl = parsed.value();
    const int table = ctl.firstTable();
    REQUIRE(table >= 0);
    const CtlRef startRef = ctl.startMove(table);
    REQUIRE(startRef.valid());
    const AnimBank& startBank = ctl.banks[static_cast<size_t>(ctl.move(startRef).bank)];

    // First model whose animated nodes are exactly the start bank's bones.
    const ThreeDoModel* model = nullptr;
    size_t bones = 0;
    for (const AnimTrack& t : startBank.tracks) bones += t.trackId != kAnimNoTrackId;
    for (const auto& [name, m] : models) {
      size_t animated = 0;
      for (const Node& n : m.nodes)
        if (n.trackId != kAnimNoTrackId && startBank.findTrack(n.trackId)) ++animated;
      if (animated >= 5 && animated == bones && m.topNode >= 0) {
        model = &m;
        break;
      }
    }
    if (!model) continue;

    AnimationState anim(*model);
    PlacedCharacter host;
    CharacterControl cc(ctl, anim, host);
    REQUIRE_MESSAGE(cc.start(true), file);
    ++files7;

    uint32_t seed = 12345u;
    auto next = [&]() {
      seed = seed * 1103515245u + 12345u;
      return (seed >> 16) & 0x7FFF;
    };
    uint32_t device = 0;
    CtlRef last = cc.clip();
    std::vector<CtlRef> seen;
    for (int i = 0; i < 600; ++i) {
      if (next() % 12 == 0) device = next() & 0x2C0F;  // logical inputs 0..3, 10, 11, 13 on and off
      if (next() % 5 == 0) device = 0;
      host.device = device;
      host.syncOrientation(anim);
      REQUIRE_MESSAGE(cc.update(), file << " frame " << i << " input " << device << " clip " << nameOf(ctl, cc.clip()));
      REQUIRE_MESSAGE(cc.clip().valid(), file);
      REQUIRE_MESSAGE(cc.queue().size() <= 16, file);
      const bool finite = std::isfinite(host.position[0]) && std::isfinite(host.position[2]) && std::isfinite(host.yaw);
      REQUIRE_MESSAGE(finite, file << " frame " << i);
      if (!(cc.clip() == last)) {
        ++transitions;
        last = cc.clip();
        if (std::find(seen.begin(), seen.end(), last) == seen.end()) seen.push_back(last);
      }
      ++frames;
    }
    distinct += seen.size();
    MESSAGE(file << " (" << model->nodes.size() << " nodes): " << seen.size() << " distinct moves visited");
  }
  MESSAGE(files7 << " graphs, " << frames << " frames, " << transitions << " move changes, " << distinct << " distinct moves visited");
  CHECK(files7 >= 4);
  CHECK(transitions > 100);
}
