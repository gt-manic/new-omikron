#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <memory>
#include <tuple>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/animation_math.h"
#include "game/scene_graph.h"
#include "game/scene_nodes.h"
#include "game/scene_scripts.h"
#include "trace_replay.h"

using namespace omikron;
using namespace omikron::game;

namespace {

uint32_t bits(float v) { return std::bit_cast<uint32_t>(v); }

// A step object: a command chain (the first word of `codes` is the step itself), each with its parameters.
struct Spec {
  uint32_t code;
  std::vector<uint32_t> params;
  uint32_t limit = 1;  // one pass; 0xFFFFFFFF = unlimited (the command then never ends)
};

formats::Scx makeScene(const std::vector<std::vector<Spec>>& steps, int32_t loop = 1, std::vector<std::string> nodes = {"node"}) {
  formats::Scx s;
  formats::ScxObject o;
  o.name = "OBJ";
  o.id = 5;
  o.loopCount = loop;
  o.nodeNames = std::move(nodes);
  for (const auto& chain : steps) {
    // step = first element; the next ones are chained commands
    for (size_t k = 0; k < chain.size(); ++k) {
      formats::ScxCommand c;
      c.code = chain[k].code;
      c.paramCount = static_cast<uint32_t>(chain[k].params.size());
      c.firstParam = static_cast<uint32_t>(s.params.size());
      c.limit = chain[k].limit;
      s.params.insert(s.params.end(), chain[k].params.begin(), chain[k].params.end());
      if (k == 0) {
        c.next = chain.size() > 1 ? static_cast<int32_t>(o.commands.size()) : -1;
        o.steps.push_back(c);
      } else {
        c.next = k + 1 < chain.size() ? static_cast<int32_t>(o.commands.size() + 1) : -1;
        o.commands.push_back(c);
      }
    }
  }
  s.objects.push_back(std::move(o));
  return s;
}

// Plays the object: the number of `playScript` passes until it ends (layer 0), 0 if it does not end within `limit`.
int framesToFinish(SceneGraph& g, formats::Scx& s, int limit = 5000) {
  formats::ScxObject& o = s.objects[0];
  g.reinit(s, o);
  for (int i = 1; i <= limit; ++i) {
    const uint8_t r = g.playScript(s, o, 1.0f);
    if (r == 0xFF) return -1;
    if (o.layer == 0) return i;
  }
  return 0;
}

struct NoSource : ScxSource {
  Result<std::shared_ptr<const formats::Scx>> scx(const std::string&) override { return fail("none"); }
};

formats::ScxPathFile pathFile(std::initializer_list<uint32_t> durations) {
  formats::ScxPathFile f;
  for (uint32_t d : durations) {
    formats::ScxPath p;
    p.name = "P";
    p.duration = d;
    p.keys.resize(2);
    p.keys[1].time = d;
    f.push_back(p);
  }
  return f;
}

}  // namespace

TEST_CASE("Scene scripts: wait") {
  NoSource src;
  SceneScripts handlers;
  SceneGraph g(src, &handlers);
  // Wait of 5 frames: five passes (elapsed time reaches 5 on the fifth).
  formats::Scx s = makeScene({{{0x6000017, {bits(5.0f), bits(0.0f)}}}});
  CHECK(framesToFinish(g, s) == 5);  // the fifth pass reaches the duration; the one-pass limit is reached, the sequence ends
  CHECK(handlers.errors().empty());
  // Zero duration: the command ends at once.
  formats::Scx z = makeScene({{{0x6000017, {bits(0.0f), bits(0.0f)}}}});
  CHECK(framesToFinish(g, z) == 1);
  // Looping on the command (limit 3 passes): three waits.
  formats::Scx l = makeScene({{{0x6000017, {bits(2.0f), bits(0.0f)}, 3}}});
  CHECK(framesToFinish(g, l) == 3 * 2 + 1 - 1 + 0);
}

TEST_CASE("Scene scripts: move on a path") {
  NoSource src;
  SceneScripts handlers;
  SceneGraph g(src, &handlers);
  auto build = [&](float duration, uint32_t reverse, std::initializer_list<uint32_t> durations) {
    formats::Scx s = makeScene({{{0x3000008, {0, 0, 0, 1, reverse, 0, bits(duration), 0, 0, 0, 0, 0, 0, 0, 0}}}});
    s.pathFiles = std::make_shared<const std::vector<formats::ScxPathFile>>(std::vector<formats::ScxPathFile>{pathFile(durations)});
    return s;
  };
  // Duration of 10 frames: position advances by (path duration) / 10 per step and reaches the path duration on the tenth step.
  formats::Scx s = build(10.0f, 0, {50});
  CHECK(framesToFinish(g, s) == 10);
  // The path duration changes nothing while the step is exact in float (5 / 10 = 0.5; with 7 / 10 the sum of ten 0.7 steps in
  // single precision stays below 7 and an eleventh step is needed: so does the original).
  formats::Scx t = build(10.0f, 0, {5});
  CHECK(framesToFinish(g, t) == 10);
  // Zero duration: a single step takes the position to the end.
  formats::Scx z = build(0.0f, 0, {50});
  CHECK(framesToFinish(g, z) == 1);
  // In reverse, the position starts from the path duration and goes down to 0.
  formats::Scx r = build(10.0f, 1, {50});
  CHECK(framesToFinish(g, r) == 10);
  CHECK(handlers.errors().empty());
  // After the last iteration, the position restarts from 1.0 (forward).
  formats::Scx k = build(10.0f, 0, {50});
  k.objects[0].steps[0].limit = 2;  // two passes
  framesToFinish(g, k);
  // References outside the tables: script error, the sequence stops (0xFF).
  formats::Scx bad = build(10.0f, 0, {50});
  bad.params[bad.objects[0].steps[0].firstParam + 2] = 9;  // missing path
  CHECK(framesToFinish(g, bad) == -1);
  CHECK_FALSE(handlers.errors().empty());
}

// Effects wired to a node tree: node "node" exists in the current scene and, if needed, in the other one.
struct TreeEffects : ScriptEffects {
  SceneNodeTree tree, other;
  bool hasOther = false;
  bool block = false;
  std::vector<formats::Vec3> deltas;
  SceneNodeTree& sceneTree() override { return tree; }
  SceneNodeTree* otherSceneTree() override { return hasOther ? &other : nullptr; }
  int findNode(const std::string& name) override { return tree.find(name); }
  bool moveBlocked(const std::string&, const formats::Vec3& delta) override {
    deltas.push_back(delta);
    return block;
  }
};

bool nearMat3(const Mat3& a, const Mat3& b, float eps = 1e-3f) {
  for (size_t i = 0; i < 9; ++i)
    if (std::fabs(a[i] - b[i]) > eps) return false;
  return true;
}

bool nearV(const formats::Vec3& a, const formats::Vec3& b, float eps = 1e-3f) {
  return std::fabs(a[0] - b[0]) <= eps && std::fabs(a[1] - b[1]) <= eps && std::fabs(a[2] - b[2]) <= eps;
}

formats::ScxKey pathKey(uint32_t time, formats::Vec3 p) {
  formats::ScxKey k;
  k.time = time;
  for (size_t i = 0; i < 3; ++i) k.position[i] = p[i];
  k.rotation[0] = 1.0f;
  return k;
}

// An object that moves "node" on path 0 of file 0 (keys at time 0 and `end`, from `from` to `to`): move parameters.
formats::Scx moveScene(formats::Vec3 to, uint32_t end, float duration, uint32_t reverse, uint32_t relative, uint32_t limit = 1, formats::Vec3 angles = {0, 0, 0}, formats::Quat keyRotation = {1, 0, 0, 0}) {
  formats::Scx s = makeScene({{{0x3000008,
                                {0, 0, 0, 1, reverse, relative, bits(duration), 0, 0, 0, 0, 0, bits(angles[0]), bits(angles[1]), bits(angles[2])},
                                limit}}});
  formats::ScxPath path;
  path.name = "P";
  path.duration = end;
  path.keys = {pathKey(0, {0, 0, 0}), pathKey(end, to)};
  for (auto& key : path.keys)
    for (size_t i = 0; i < 4; ++i) key.rotation[i] = keyRotation[i];
  s.pathFiles = std::make_shared<const std::vector<formats::ScxPathFile>>(std::vector<formats::ScxPathFile>{formats::ScxPathFile{path}});
  return s;
}

TEST_CASE("Scene scripts: move on a path sets the node") {
  NoSource src;
  TreeEffects fx;
  const int node = fx.tree.add("node");
  fx.tree.setWorldPosition(node, {5, 5, 5});
  SceneScripts handlers(&fx);
  SceneGraph g(src, &handlers);

  // Absolute, forward: the node is set to the path position at time 0, 1, 2... then, on the last step, to the last key.
  formats::Scx s = moveScene({10, 0, 20}, 10, 10.0f, 0, 0);
  formats::ScxObject& o = s.objects[0];
  g.reinit(s, o);
  CHECK(o.nodeHandles == std::vector<int32_t>{node});  // reinit resolves and keeps the handle
  g.playScript(s, o, 1.0f);
  CHECK(nearV(fx.tree.position(node), {0, 0, 0}));
  for (int i = 2; i <= 4; ++i) g.playScript(s, o, 1.0f);
  CHECK(nearV(fx.tree.position(node), {3, 0, 6}));  // fourth call: time 3
  for (int i = 5; i <= 10; ++i) g.playScript(s, o, 1.0f);
  CHECK(o.layer == 0);
  CHECK(nearV(fx.tree.position(node), {10, 0, 20}));
  CHECK(nearMat3(fx.tree.node(node).localRotation, kIdentity3));
  CHECK((fx.tree.node(node).flags & kNodeRotationSetFlag) != 0);
  CHECK(handlers.errors().empty());

  // Reverse: starts from the last key, ends on the first.
  formats::Scx r = moveScene({10, 0, 20}, 10, 10.0f, 1, 0);
  g.reinit(r, r.objects[0]);
  g.playScript(r, r.objects[0], 1.0f);
  CHECK(nearV(fx.tree.position(node), {10, 0, 20}));
  for (int i = 2; i <= 10; ++i) g.playScript(r, r.objects[0], 1.0f);
  CHECK(r.objects[0].layer == 0);
  CHECK(nearV(fx.tree.position(node), {0, 0, 0}));

  // Relative: offset by the node position at the first step (stored in parameters 9 to 11).
  fx.tree.setWorldPosition(node, {100, 0, 0});
  formats::Scx rel = moveScene({10, 0, 20}, 10, 10.0f, 0, 1);
  g.reinit(rel, rel.objects[0]);
  g.playScript(rel, rel.objects[0], 1.0f);
  CHECK(nearV(fx.tree.position(node), {100, 0, 0}));
  CHECK(rel.params[rel.objects[0].steps[0].firstParam + 9] == bits(100.0f));
  for (int i = 2; i <= 4; ++i) g.playScript(rel, rel.objects[0], 1.0f);
  CHECK(nearV(fx.tree.position(node), {103, 0, 6}));
  for (int i = 5; i <= 10; ++i) g.playScript(rel, rel.objects[0], 1.0f);
  CHECK(nearV(fx.tree.position(node), {110, 0, 20}));

  // Two relative passes: the second starts where the first ended (the origin is stored again).
  fx.tree.setWorldPosition(node, {100, 0, 0});
  formats::Scx twice = moveScene({10, 0, 20}, 10, 10.0f, 0, 1, 2);
  CHECK(framesToFinish(g, twice) == 19);  // 10 steps, then 9 (position restarts from 1.0)
  CHECK(nearV(fx.tree.position(node), {120, 0, 40}));
  CHECK(handlers.errors().empty());
}

TEST_CASE("Scene scripts: move rotates around the path start") {
  NoSource src;
  TreeEffects fx;
  const int node = fx.tree.add("node");
  SceneScripts handlers(&fx);
  SceneGraph g(src, &handlers);
  // 90° yaw: a move of 10 along X becomes a move of 10 along Z (row vector, `BuildRotationMatrix`).
  formats::Scx s = moveScene({10, 0, 0}, 10, 10.0f, 0, 0, 1, {0, 90, 0});
  g.reinit(s, s.objects[0]);
  for (int i = 1; i <= 6; ++i) g.playScript(s, s.objects[0], 1.0f);
  CHECK(nearV(fx.tree.position(node), {0, 0, 5}));
  for (int i = 7; i <= 10; ++i) g.playScript(s, s.objects[0], 1.0f);
  CHECK(nearV(fx.tree.position(node), {0, 0, 10}));
  // Keys do not rotate: the node matrix, conjugated by the same rotation, stays identity.
  CHECK(nearMat3(fx.tree.node(node).localRotation, kIdentity3));
  // A rotating key (90° around Y) gives a conjugated matrix that keeps it: R . M . R^-1 = M when they commute.
  const float h = std::sqrt(0.5f);
  formats::Scx k = moveScene({10, 0, 0}, 10, 10.0f, 0, 0, 1, {0, 0, 0}, {h, 0, h, 0});
  g.reinit(k, k.objects[0]);
  for (int i = 1; i <= 10; ++i) g.playScript(k, k.objects[0], 1.0f);
  CHECK(nearMat3(fx.tree.node(node).localRotation, buildRotationMatrix(0, 1.5707964f, 0)));
}

TEST_CASE("Scene scripts: collision, node repeated in the other scene, move errors") {
  NoSource src;
  TreeEffects fx;
  const int node = fx.tree.add("node");
  fx.hasOther = true;
  const int clone = fx.other.add("node");
  SceneScripts handlers(&fx);
  SceneGraph g(src, &handlers);

  // The node with the same name in the other scene gets the same position and matrix.
  formats::Scx s = moveScene({10, 0, 20}, 10, 10.0f, 0, 0);
  CHECK(framesToFinish(g, s) == 10);
  CHECK(nearV(fx.other.position(clone), fx.tree.position(node)));
  CHECK(nearV(fx.other.position(clone), {10, 0, 20}));
  CHECK((fx.other.node(clone).flags & kNodeRotationSetFlag) != 0);

  // The collision callback is only queried for an object with bit 2 of +0x5C, not on its first step; when blocked it freezes
  // the node and the position.
  fx.hasOther = false;
  fx.tree.setWorldPosition(node, {5, 5, 5});
  formats::Scx b = moveScene({10, 0, 20}, 10, 10.0f, 0, 0);
  b.objects[0].active = 4;
  fx.block = true;
  g.reinit(b, b.objects[0]);
  for (int i = 1; i <= 5; ++i) g.playScript(b, b.objects[0], 1.0f);
  CHECK(nearV(fx.tree.position(node), {0, 0, 0}));  // set on the first step, frozen afterwards
  CHECK(fx.deltas.size() == 4);
  CHECK(nearV(fx.deltas[0], {1, 0, 2}));
  CHECK(b.params[b.objects[0].steps[0].firstParam + 7] == bits(1.0f));
  fx.block = false;
  g.playScript(b, b.objects[0], 1.0f);  // unblocked: restarts from position 1
  CHECK(nearV(fx.tree.position(node), {1, 0, 2}));
  // Without the bit, the callback is never queried.
  fx.deltas.clear();
  formats::Scx free = moveScene({10, 0, 20}, 10, 10.0f, 0, 0);
  CHECK(framesToFinish(g, free) == 10);
  CHECK(fx.deltas.empty());

  // The LAST node of that name in the walk is the one that moves.
  const int second = fx.tree.add("node");
  formats::Scx dup = moveScene({10, 0, 20}, 10, 10.0f, 0, 0);
  g.reinit(dup, dup.objects[0]);
  CHECK(dup.objects[0].nodeHandles == std::vector<int32_t>{second});

  // Spline: not ported, script error.
  formats::Scx spline = moveScene({10, 0, 20}, 10, 10.0f, 0, 0);
  spline.params[spline.objects[0].steps[0].firstParam + 3] = 2;
  const size_t before = handlers.errors().size();
  CHECK(framesToFinish(g, spline) == -1);
  CHECK(handlers.errors().size() > before);
  // Missing node: script error.
  formats::Scx lost = moveScene({10, 0, 20}, 10, 10.0f, 0, 0);
  lost.objects[0].nodeNames[0] = "absent";
  CHECK(framesToFinish(g, lost) == -1);
}

TEST_CASE("Scene scripts: scale acts on the node") {
  NoSource src;
  TreeEffects fx;
  const int node = fx.tree.add("node");
  SceneScripts handlers(&fx);
  SceneGraph g(src, &handlers);
  formats::Scx s = makeScene({{{0x3000023, {0, 4, bits(1.0f), bits(2.0f), bits(1.0f), bits(4.0f), bits(0.0f)}, 1}}});
  g.reinit(s, s.objects[0]);
  for (int i = 1; i <= 3; ++i) g.playScript(s, s.objects[0], 1.0f);
  CHECK(fx.tree.node(node).scale[0] == 1.5f);  // the ramp sets the current scale before advancing it: 1, 1.25, 1.5
  for (int i = 4; i <= 5; ++i) g.playScript(s, s.objects[0], 1.0f);
  CHECK(s.objects[0].layer == 0);
  CHECK(fx.tree.node(node).scale == formats::Vec3{2.0f, 1.0f, 1.0f});
  // Y and Z act on their axis.
  formats::Scx y = makeScene({{{0x3000024, {0, 4, bits(1.0f), bits(3.0f), bits(1.0f), bits(2.0f), bits(0.0f)}, 1}}});
  CHECK(framesToFinish(g, y) == 3);
  CHECK(fx.tree.node(node).scale == formats::Vec3{2.0f, 3.0f, 1.0f});
  // A mode other than 4 (node) and 8 (subtree) is an error ("SetObjectScaleX : bad parameter").
  formats::Scx bad = makeScene({{{0x3000023, {0, 5, bits(1.0f), bits(2.0f), bits(1.0f), bits(4.0f), bits(0.0f)}, 1}}});
  CHECK(framesToFinish(g, bad) == -1);
}

TEST_CASE("Scene scripts: body animation") {
  NoSource src;
  SceneScripts handlers;
  SceneGraph g(src, &handlers);
  auto build = [&](uint32_t frames, uint32_t limit) {
    formats::Scx s = makeScene({{{0x2000004, {0, 0, 0, bits(1.0f), 0, 0, 0, 0, 0, 0}, limit}}});
    s.animInfo.push_back({frames, 0});
    return s;
  };
  // The frame starts at 1 and advances by 1 per step: the 10-frame bank plays in 10 steps, the eleventh passes the end and
  // finishes (limit 1).
  formats::Scx s = build(10, 1);
  CHECK(framesToFinish(g, s) == 10);
  // Two passes: the second restarts from 0 + remainder + 1 = 2 (no chaining: the current step is the first), i.e. 9 steps.
  formats::Scx d = build(10, 2);
  CHECK(framesToFinish(g, d) == 10 + 9);
  // The start frame continues the last command of the PREVIOUS STEP (`FindLastAnimationNode` on steps + current x 0x18 - 0x18),
  // not the object's last step: step 0 stopped at frame 12 of a 10-frame bank, step 1 starts at 12 - 10 + 1 = 3 and
  // records 4 after its first step.
  formats::Scx two = makeScene({{{0x2000004, {0, 0, 0, bits(1.0f), 0, 0, 0, 0, 0, 0}, 1}}, {{0x2000004, {0, 1, 0, bits(1.0f), 0, 0, 0, 0, 0, 0}, 1}}});
  two.animInfo.push_back({10, 0});
  two.animInfo.push_back({4, 0});
  g.reinit(two, two.objects[0]);
  two.objects[0].currentStep = 1;
  two.params[two.objects[0].steps[0].firstParam + 3] = bits(12.0f);
  g.playScript(two, two.objects[0], 1.0f);
  CHECK(two.params[two.objects[0].steps[1].firstParam + 3] == bits(4.0f));
  formats::Scx bad = build(10, 1);
  bad.params[bad.objects[0].steps[0].firstParam + 1] = 4;  // missing bank
  CHECK(framesToFinish(g, bad) == -1);
}

TEST_CASE("Scene scripts: scale and sounds") {
  NoSource src;
  SceneScripts handlers;
  SceneGraph g(src, &handlers);
  formats::Scx s = makeScene({{{0x3000023, {0, 4, bits(1.0f), bits(2.0f), bits(1.0f), bits(4.0f), bits(0.0f)}, 1}}});
  CHECK(framesToFinish(g, s) == 4 + 1);
  CHECK(handlers.errors().empty());
  formats::Scx noDuration = makeScene({{{0x3000023, {0, 4, bits(1.0f), bits(2.0f), bits(1.0f), bits(0.0f), bits(0.0f)}, 1}}});
  g.reinit(noDuration, noDuration.objects[0]);
  CHECK_FALSE(handlers.errors().empty());  // "zero scale duration"

  // Sounds do not hold the sequence: a step with only a sound ends on the first step; PlaySound plays once per pass.
  struct Log : ScriptEffects {
    std::vector<std::string> log;
    int playSound(size_t wav, bool loop, const std::string& node) override {
      log.push_back("play " + std::to_string(wav) + (loop ? " loop" : "") + " " + node);
      return 3;
    }
  } effects;
  SceneScripts withEffects(&effects);
  SceneGraph g2(src, &withEffects);
  formats::Scx snd = makeScene({{{0x5000014, {0, 1, 0, 0}}}});
  snd.wavs.resize(1);
  CHECK(framesToFinish(g2, snd) == 1);
  CHECK(effects.log == std::vector<std::string>{"play 0 loop node"});
  CHECK(snd.params[snd.objects[0].steps[0].firstParam + 2] == 1);  // "already played"
  // Replayed: the lock is reopened by the reinit.
  CHECK(framesToFinish(g2, snd) == 1);
  CHECK(effects.log.size() == 2);

  // Synced sound: holds the sequence until the given time (object time), then plays and returns voice + 1.
  formats::Scx sync = makeScene({{{0x5000015, {0, bits(3.0f), 0, 0, 0xFFFFFFFFu}}}});
  sync.wavs.resize(1);
  effects.log.clear();
  CHECK(framesToFinish(g2, sync) == 4);  // times 0, 1, 2 wait; at 3 it plays and the command stops holding
  CHECK(effects.log == std::vector<std::string>{"play 0 "});
  CHECK(sync.params[sync.objects[0].steps[0].firstParam + 3] == 4);
}

// Sprite family: `Script_PlayScript` dispatches none of its handlers (except `MorphPaletteSprite`, absent from the data), so a
// step made of these commands ends on the first pass without changing anything; only their `Script_Reinit_*` (called by
// `ProcessSceneScriptReinit`) act: parameter state and reference checks.
TEST_CASE("Scene scripts: sprite commands do not play, only their reinits act") {
  NoSource src;
  SceneScripts handlers;
  SceneGraph g(src, &handlers);
  const auto sprite = [](formats::Scx& s) {
    s.sprites.resize(2);
    s.sprites[0].name = "SPR0";
    s.sprites[1].name = "SPR1";
  };
  const auto param = [](formats::Scx& s, size_t i) { return s.params[s.objects[0].steps[0].firstParam + i]; };

  // Display3DSprite (60 frames in the dead handler): the step ends on the first pass, elapsed time stays what reinit set (0).
  formats::Scx show = makeScene({{{0x4000028, {0, 0, bits(60.0f), bits(7.0f), 0, 0}, 0xFFFFFFFFu}}});
  sprite(show);
  CHECK(framesToFinish(g, show) == 1);
  CHECK(param(show, 3) == 0);
  CHECK(handlers.errors().empty());
  // Zero display duration, or sprite missing from the table: reinit errors (without stopping the sequence).
  formats::Scx noDuration = makeScene({{{0x4000028, {0, 0, bits(0.0f), 0, 0, 0}}}});
  sprite(noDuration);
  g.reinit(noDuration, noDuration.objects[0]);
  CHECK(handlers.errors().size() == 1);
  formats::Scx missing = makeScene({{{0x4000028, {2, 0, bits(60.0f), 0, 0, 0}}}});
  sprite(missing);
  g.reinit(missing, missing.objects[0]);
  CHECK(handlers.errors().size() == 2);

  // Scale and rotation: current scale (3) takes the start value (1), elapsed time (5) restarts from 0; the step ends on the
  // first pass.
  for (const uint32_t code : {0x400001Bu, 0x400001Cu, 0x400001Du}) {
    formats::Scx scale = makeScene({{{code, {1, bits(0.5f), bits(2.0f), bits(9.0f), bits(60.0f), bits(33.0f)}}}});
    sprite(scale);
    CHECK(framesToFinish(g, scale) == 1);
    CHECK(param(scale, 3) == bits(0.5f));
    CHECK(param(scale, 5) == 0);
    CHECK(param(scale, 1) == bits(0.5f));
    CHECK(param(scale, 2) == bits(2.0f));  // the end value is untouched
  }
  CHECK(handlers.errors().size() == 2);
  formats::Scx badScale = makeScene({{{0x400001B, {5, bits(1.0f), bits(2.0f), 0, bits(60.0f), 0}}}});
  sprite(badScale);
  g.reinit(badScale, badScale.objects[0]);
  CHECK(handlers.errors().size() == 3);

  // Type, image, palettes: neither played nor reinitialized.
  for (const uint32_t code : {0x400000Cu, 0x4000029u, 0x400001Fu, 0x400001Eu}) {
    formats::Scx plain = makeScene({{{code, {0, 4, 0, 0, 0, 0}}}});
    sprite(plain);
    const std::vector<uint32_t> before = plain.params;
    CHECK(framesToFinish(g, plain) == 1);
    CHECK(plain.params == before);
  }
  CHECK(handlers.errors().size() == 3);
}

// Oracle: object script durations, including linked pair relays. Each trace is replayed end to end: `activate` events (24)
// start the object (area, id, table slot) in its area's scripted scene, scripts play once per frame with their real 3DP paths,
// and the `TransitionScene` calls the original makes at the end of these scripts (scenario command 3, called by
// `RenderGameFrame` at +0x3BE) must fall on the same frames, for the same slots, in the same order. Optional:
// OMIKRON_ORACLE_TRACES and OMIKRON_GAME_DIR.
// Only exception, the player, absent from this bench: an object activated with flag 1 (bit 2 of +0x5C) whose script moves a
// node (`Script_MoveObjectOnPath`, 0x3000008) queries on each step (except the very first going forward) the callback
// `MoveObjectOnPathWithCollision` (0x4691b0), which returns 1 when the move hits the player; on that step the path
// position does not advance and the script ends one frame later. Such a `TransitionScene` replayed a few frames ahead of
// the original, on the same slot, is counted separately (e.g. a door the player is walking through).
TEST_CASE("Scene scripts oracle: object scripts end on the frames where the original calls TransitionScene") {
  const char* tracesDir = std::getenv("OMIKRON_ORACLE_TRACES");
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!tracesDir || !gameDir) {
    MESSAGE("OMIKRON_ORACLE_TRACES or OMIKRON_GAME_DIR not set: oracle check skipped");
    return;
  }
  const GameFiles files(gameDir);
  GameSceneSource source(files);
  GameScxSource scxSource(files);

  struct Ev {
    bool activation;
    uint32_t frame;
    int32_t object, area, table, flag;  // activation; otherwise `table` = TransitionScene slot
  };
  size_t traces = 0, activations = 0, expected = 0, matched = 0, mismatched = 0, unexplained = 0;
  std::vector<std::string> samples, delayedByPlayer;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(tracesDir)) {
    const std::string name = entry.path().filename().string();
    if (!entry.is_regular_file() || name.rfind("oracle_trace_", 0) != 0 || entry.path().extension() != ".bin") continue;
    // Replays at another step (`Dt05`, `Dt2`) drifted from their recording: the player blocks doors there that this
    // collision-free replay closes. They are checked by the full engine replay (tests/test_game_start.cpp).
    if (!replay::traceStep(entry.path().string()).constantOne()) continue;
    std::vector<Ev> events;
    replay::forEachRecord(entry.path().string(), nullptr, [&](const replay::Rec& r) {
      if (r.kind == 24) {
        events.push_back({true, r.frame, static_cast<int32_t>(r.w[0]), static_cast<int32_t>(r.w[1]), static_cast<int32_t>(r.w[2]), static_cast<int32_t>(r.w[3])});
      } else if (r.kind == 20 && (r.w[0] & 0xFFFF) == 3 && r.w[5] == 0x4204AE) {  // the `RenderGameFrame` loop
        events.push_back({false, r.frame, 0, 0, static_cast<int32_t>(r.w[1]), 0});
      }
    });
    bool any = false;
    for (const Ev& e : events) any = any || e.activation;
    if (!any) continue;
    ++traces;

    // One scene per area, at most two at a time (the least recently activated is unloaded, as the game does on area change).
    SceneScripts handlers;
    std::map<int32_t, std::unique_ptr<SceneGraph>> graphs;
    std::vector<int32_t> recent;
    std::vector<std::tuple<uint32_t, int, int32_t>> simulated;  // (frame, slot, area)
    std::vector<std::tuple<uint32_t, int, bool>> bindings;      // (frame, slot, move subject to the player collision callback)
    uint32_t current = events.front().frame;
    auto advanceTo = [&](uint32_t frame) {
      while (current < frame) {
        for (auto& [id, g] : graphs) g->update(1.0f);
        ++current;
      }
    };
    for (const Ev& e : events) {
      // A `TransitionScene` from step 4 of `RenderGameFrame` comes after `PlaySceneScripts` and itself calls
      // `UpdateAreaTransition` (`ExecuteScenarOpcode`, command 3), which activates the next object: activations that follow
      // it in the same frame see that frame's scripts already played (an object ends, passes the pair lock to the next
      // object, which is then activated and plays on).
      if (!e.activation) {
        advanceTo(e.frame + 1);
        continue;
      }
      advanceTo(e.frame);
      auto it = graphs.find(e.area);
      if (it == graphs.end()) {
        if (recent.size() >= 2) {
          graphs.erase(recent.front());
          recent.erase(recent.begin());
        }
        auto record = source.area(static_cast<uint32_t>(e.area));
        REQUIRE(record.ok());
        auto g = std::make_unique<SceneGraph>(scxSource, &handlers);
        const int32_t areaId = e.area;
        g->transitionScene = [&simulated, &current, areaId](int slot) { simulated.push_back({current, slot, areaId}); };
        REQUIRE(g->loadDecor(static_cast<uint32_t>(e.area), "x"));
        g->addSceneSlot(static_cast<uint32_t>(e.area));
        g->loadEffects(static_cast<uint32_t>(e.area), record.value()->effects + ".SCX");
        it = graphs.emplace(e.area, std::move(g)).first;
        recent.push_back(e.area);
      } else {
        recent.erase(std::find(recent.begin(), recent.end(), e.area));
        recent.push_back(e.area);
      }
      ++activations;
      it->second->activateSceneObject(e.object, e.area, e.table, e.flag);
      if (e.table != -1) {
        bool moves = false;
        if (const formats::ScxObject* o = it->second->findObject(e.object, e.area)) {
          for (const formats::ScxCommand& step : o->steps) {
            for (const formats::ScxCommand* c = &step; c && !moves; c = c->next >= 0 ? &o->commands[static_cast<size_t>(c->next)] : nullptr) moves = c->code == 0x3000008;
          }
        }
        bindings.push_back({e.frame, e.table, (e.flag & 1) != 0 && moves});
      }
    }
    advanceTo(current + 300);

    // Comparison: same frames, same slots, same order (TransitionScenes of one slot in one frame are unique).
    std::vector<std::pair<uint32_t, int>> observed, predicted;
    for (const Ev& e : events) {
      if (!e.activation) observed.push_back({e.frame, e.table});
    }
    for (const auto& [frame, slot, area] : simulated) predicted.push_back({frame, slot});
    std::sort(observed.begin(), observed.end());
    std::sort(predicted.begin(), predicted.end());
    expected += observed.size();
    // The game also binds objects to contexts through functions other than `ActivateSceneObjectById`
    // (`ActivateSceneObjectByName`, `SwapSceneObject`, `BindPersoToSceneObject` write the same table) that the oracle does not
    // observe: only slots bound by an observed activation are compared, and, among their `TransitionScene`, none that the
    // simulation starts may be missing from the original.
    std::set<int> boundSlots;
    for (const Ev& e : events) {
      if (e.activation && e.table != -1) boundSlots.insert(e.table);
    }
    std::vector<std::pair<uint32_t, int>> obsBound;
    for (const auto& o : observed) {
      if (boundSlots.count(o.second)) obsBound.push_back(o);
    }
    {
      std::vector<std::pair<uint32_t, int>> onlyObserved, onlyPredicted;
      std::set_difference(obsBound.begin(), obsBound.end(), predicted.begin(), predicted.end(), std::back_inserter(onlyObserved));
      std::set_difference(predicted.begin(), predicted.end(), obsBound.begin(), obsBound.end(), std::back_inserter(onlyPredicted));
      // Collision callback delay: the slot's last activation before the replayed end is subject to it, and the original ends
      // on the same slot later, before any new activation of that slot. The delay is unbounded: the player can stay in a
      // doorway (the full engine replay, which simulates the callback, finds the original frame).
      const size_t delayedBefore = delayedByPlayer.size();
      for (auto p = onlyPredicted.begin(); p != onlyPredicted.end();) {
        const std::tuple<uint32_t, int, bool>* last = nullptr;
        uint32_t nextActivation = UINT32_MAX;
        for (const auto& b : bindings) {
          if (std::get<1>(b) != p->second) continue;
          if (std::get<0>(b) <= p->first) last = &b;
          else nextActivation = std::min(nextActivation, std::get<0>(b));
        }
        auto o = std::find_if(onlyObserved.begin(), onlyObserved.end(), [&](const auto& x) {
          return x.second == p->second && x.first > p->first && x.first <= nextActivation;
        });
        if (last && std::get<2>(*last) && o != onlyObserved.end()) {
          delayedByPlayer.push_back(name + ": (" + std::to_string(p->first) + "," + std::to_string(p->second) + ") replayed, (" +
                                    std::to_string(o->first) + "," + std::to_string(o->second) + ") observed");
          onlyObserved.erase(o);
          p = onlyPredicted.erase(p);
        } else {
          ++p;
        }
      }
      unexplained += onlyObserved.size();
      matched += obsBound.size() - onlyObserved.size() - (delayedByPlayer.size() - delayedBefore);
      if (!onlyPredicted.empty()) {
        ++mismatched;
      std::string text = name + ": " + std::to_string(onlyObserved.size()) + " observed only:";
      for (size_t k = 0; k < onlyObserved.size() && k < 6; ++k) text += " (" + std::to_string(onlyObserved[k].first) + "," + std::to_string(onlyObserved[k].second) + ")";
      text += "; " + std::to_string(onlyPredicted.size()) + " replayed only:";
      for (size_t k = 0; k < onlyPredicted.size() && k < 6; ++k) text += " (" + std::to_string(onlyPredicted[k].first) + "," + std::to_string(onlyPredicted[k].second) + ")";
        samples.push_back(text);
      }
    }
  }
  MESSAGE(traces << " trace(s), " << activations << " activations, " << expected << " TransitionScene observed (" << matched
                 << " replayed identically, " << unexplained << " not explained by an observed activation), " << mismatched
                 << " trace(s) with a simulated TransitionScene the original did not call");
  for (const auto& t : samples) MESSAGE(t);
  MESSAGE(delayedByPlayer.size() << " TransitionScene delayed by the player collision callback (not simulated here)");
  for (const auto& t : delayedByPlayer) MESSAGE(t);
  CHECK(traces >= 4);
  CHECK(matched > 150);
  CHECK(mismatched == 0);
}
