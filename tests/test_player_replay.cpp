#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <cfloat>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/ctl.h"
#include "formats/three_do.h"
#include "game/animation_math.h"
#include "game/animation_state.h"
#include "game/character_control.h"
#include "game/character_physics.h"
#include "game/collision_math.h"
#include "game/character_update.h"
#include "game/placed_character.h"
#include "perso_fixture.h"
#include "trace_replay.h"

using namespace omikron;
using namespace omikron::game;

namespace {

float f32(const std::vector<uint8_t>& image, size_t off) {
  float v;
  std::memcpy(&v, &image[off], 4);
  return v;
}
uint32_t u32(const std::vector<uint8_t>& image, size_t off) {
  uint32_t v;
  std::memcpy(&v, &image[off], 4);
  return v;
}

// Replay host: hardware inputs come from the trace (one value per `PollInputDevices` call, 16 per control frame); the rest
// (camera, collisions, physics, UI, scripts) does nothing here. `MDACTION`: the proximity branches (object, slider, dialogue)
// are assumed to have taken the action, unless the trace shows a `CheckScenarioActive(4)` in the frame (caller
// `TryStartPersoMove`): then the search found nothing and the scenario answers "zones active" (no `AddZoneToScene` command
// follows in the trace, a zone script starts on the next frame).
struct ReplayHost : CharacterHost {
  bool scenarioCheckedThisFrame = false;  // the trace has a `CheckScenarioActive` in the replayed frame
  std::vector<uint32_t> scenarioQueryFrames;
  uint32_t frame = 0;
  bool actionNearby(Perso&) override { return !scenarioCheckedThisFrame; }
  bool scenarioActive4() override {
    scenarioQueryFrames.push_back(frame);
    return scenarioCheckedThisFrame;
  }
  std::deque<uint32_t> inputs;
  size_t polls = 0;
  uint32_t last = 0;
  uint32_t pollInputDevices() override {
    ++polls;
    if (!inputs.empty()) {
      last = inputs.front();
      inputs.pop_front();
    }
    return last;
  }
};

// What the trace says about a frame: player state at the end of the frame, control slot, inputs read, move messages run.
struct Observed {
  uint32_t frame = 0;
  float posX = 0, posY = 0, posZ = 0, yaw = 0, animTime = 0, prevAnimTime = 0;
  uint32_t state = 0;
  uint32_t slotFlags = 0;
  uint32_t slotLengthRaw = 0;  // integer in the original (+0x08)
  float slotPrev = 0, slotTime = 0;
  uint32_t actionCount = 0;
  std::vector<uint8_t> rawSlot;
  uint32_t clipPtr = 0, bankPtr = 0;  // control slot +0xB8 (current move) and character +0xB4 (bank list base)
  std::vector<uint32_t> inputs;
  std::vector<uint32_t> messages;  // MD message table indices
  bool scenarioChecked = false;    // a `CheckScenarioActive` (command 6) in the frame
  uint32_t persoFlags = 0;                 // +0x508
  float velX = 0, velY = 0, velZ = 0;      // +0xD8
  float gravity = 0, capsuleTop = 0;       // +0xE4, +0x108
  float boundMin = 0, boundMax = 0, savedX = 0, savedY = 0, savedZ = 0, groundLevel = 0, clampV = 0, capsuleMid = 0, fallAccum = 0, fallPeak = 0;  // +0xE8, +0x100, +0x104, +0x10C, +0x118, +0x11C
  uint8_t moveState = 0, headLook = 0, quadActivated = 0;  // +0x518, +0x519, +0x51D
  uint32_t controlFlags = 0;               // PlayerControlFlags region (`g_dwPlayerControlFlags`)
  uint32_t positionInterp = 0;             // PositionInterp region (`g_nPersoPositionInterpolating`)
  bool hasControlFlags = false, hasPositionInterp = false;
  bool valid = false;
  bool hasSlot = false;
  bool rebound = false;  // the player region was rebound during the frame (another character)
};

struct ReplaySpec {
  const char* traceName;
  const char* model;
  const char* ctl;
  uint32_t first, last;
  bool resync = false;  // physics: player state reloaded from the trace each frame (no accumulated error)
  const char* decor = nullptr;  // 3DO decor: enables physics; otherwise heights and gravity come from the trace
  uint32_t areaId = 0;
  std::vector<std::string> openNodes = {};  // decor nodes left out of collisions: doors scripts opened before the window
};

struct ReplayResult {
  uint32_t lastFrame = 0, matchedUntil = 0;
  size_t compared = 0, messagesSeen = 0, messagesExpected = 0, jumpVelocityChecks = 0, landingChecks = 0;
  std::vector<uint32_t> scenarioExpected, scenarioQueried;  // `CheckScenarioActive` frames: in the trace / queried by the port
  std::map<std::string, size_t> count;
  std::map<std::string, uint32_t> firstFrame;  // first mismatching frame for each quantity
  std::vector<std::string> samples;
};

// Feeds a trace's recorded inputs to the driver from `spec.first` (character just created: `start`) to `spec.last`, and compares
// the observed state each frame.
ReplayResult replayPlayer(const std::string& dir, const GameFiles& files, const ReplaySpec& spec, bool verbose, bool assistFlags = false) {
  ReplayResult res;
  std::string path;
  for (const auto& e : std::filesystem::recursive_directory_iterator(dir)) {
    if (e.is_regular_file() && e.path().filename() == spec.traceName) path = e.path().string();
  }
  if (path.empty()) return res;
  auto ctlBytes = files.read(std::string("ANIMS/") + spec.ctl);
  auto modelBytes = files.read(std::string("MESHES/PERSOS/") + spec.model);
  REQUIRE(ctlBytes.ok());
  REQUIRE(modelBytes.ok());
  auto ctl = formats::parseCtl(ctlBytes.value());
  auto model = formats::parseThreeDo(modelBytes.value());
  REQUIRE(ctl.ok());
  REQUIRE(model.ok());

  std::string header;
  replay::forEachRecord(path, &header, [](const replay::Rec&) {});
  const auto regions = replay::simRegions(header);
  int persoRegion = -1, slotsRegion = -1, controlRegion = -1, interpRegion = -1;
  for (const auto& r : regions) {
    if (r.label == "Perso") persoRegion = r.index;
    if (r.label == "ControlSlots") slotsRegion = r.index;
    if (r.label == "PlayerControlFlags") controlRegion = r.index;
    if (r.label == "PositionInterp") interpRegion = r.index;
  }
  REQUIRE(persoRegion >= 0);
  std::map<uint32_t, Observed> frames;
  replay::forEachSimFrame(path, [&](uint32_t frame, const std::map<int, std::vector<uint8_t>>& images, const std::vector<replay::Rec>& events) {
    Observed o;
    o.frame = frame;
    const auto p = images.find(persoRegion);
    const auto s = slotsRegion >= 0 ? images.find(slotsRegion) : images.end();
    if (p != images.end() && p->second.size() >= 0x520) {
      const auto& pi = p->second;
      o.posX = f32(pi, 0xF4), o.posY = f32(pi, 0xF8), o.posZ = f32(pi, 0xFC);
      o.yaw = f32(pi, 0x1A4);
      o.animTime = f32(pi, 0xBC), o.prevAnimTime = f32(pi, 0xC0);
      o.state = u32(pi, 0x194);
      o.bankPtr = u32(pi, 0xB4);
      o.persoFlags = u32(pi, 0x508);
      o.velX = f32(pi, 0xD8), o.velY = f32(pi, 0xDC), o.velZ = f32(pi, 0xE0);
      o.gravity = f32(pi, 0xE4), o.capsuleTop = f32(pi, 0x108);
      o.boundMin = f32(pi, 0x110), o.boundMax = f32(pi, 0x114);
      o.savedX = f32(pi, 0xE8), o.savedY = f32(pi, 0xEC), o.savedZ = f32(pi, 0xF0);
      o.groundLevel = f32(pi, 0x100), o.clampV = f32(pi, 0x104), o.capsuleMid = f32(pi, 0x10C), o.fallAccum = f32(pi, 0x118), o.fallPeak = f32(pi, 0x11C);
      o.moveState = pi[0x518], o.headLook = pi[0x519], o.quadActivated = pi[0x51D];
      const auto cf = controlRegion >= 0 ? images.find(controlRegion) : images.end();
      if (cf != images.end() && cf->second.size() >= 4) o.controlFlags = u32(cf->second, 0), o.hasControlFlags = true;
      const auto pf = interpRegion >= 0 ? images.find(interpRegion) : images.end();
      if (pf != images.end() && pf->second.size() >= 4) o.positionInterp = u32(pf->second, 0), o.hasPositionInterp = true;
      if (s != images.end() && s->second.size() >= 0xE4) {
        const auto& si = s->second;
        o.slotFlags = u32(si, 4);
        o.slotLengthRaw = u32(si, 8), o.slotPrev = f32(si, 0xC), o.slotTime = f32(si, 0x10);
        o.actionCount = u32(si, 0x18);
        o.clipPtr = u32(si, 0xB8);
        o.rawSlot = si;
        o.hasSlot = true;
      }
      o.valid = true;
    }
    std::vector<std::pair<uint32_t, uint32_t>> polls;
    for (const auto& r : events) {
      if (r.kind == 28 && static_cast<int>(r.w[0]) == persoRegion) o.rebound = true;
      if (r.kind == 15) polls.push_back({r.w[2], r.w[0]});
      if (r.kind == 19) o.messages.push_back(r.w[0]);
      if (r.kind == 20 && (r.w[0] & 0xFFFF) == 6) o.scenarioChecked = true;
    }
    std::sort(polls.begin(), polls.end());
    for (const auto& [rank, mask] : polls) o.inputs.push_back(mask);
    frames[frame] = std::move(o);
  });
  REQUIRE(frames.count(spec.first) == 1);
  REQUIRE(frames[spec.first].valid);

  // The world: game files provide the model; a single character, the player, in slot 0 of entry 0's node pool.
  GamePersoModelSource models(files);
  persotest::PersoWorld world(&models);
  GameDecorSource decors(files);
  if (spec.decor) {
    world.graph.setDecorSource(&decors);
    REQUIRE(world.graph.loadDecor(spec.areaId, spec.decor));
  }
  ReplayHost host;
  CharacterUpdater updater(world.persos, host);
  const int slot = 1;
  REQUIRE(world.persos.load(slot, spec.model, 0));
  world.persos.activate(slot);
  Perso& player = world.persos.at(slot);
  const Observed& first = frames[spec.first];
  world.persos.setPosition(slot, {first.posX, first.posY, first.posZ}, first.yaw);
  player.rotX = 0;
  REQUIRE(world.persos.attach(slot));
  player.state = static_cast<PersoState>(first.state);
  auto sharedCtl = std::make_shared<formats::CtlFile>(std::move(ctl.value()));
  REQUIRE(updater.startControl(slot, sharedCtl));
  updater.mdQueue.clear();  // the start move's message: the original has no player yet at that point
  CollisionWorld collisionWorld;
  std::unique_ptr<CharacterPhysics> physics;
  if (spec.decor) {
    SceneNodeTree& decorNodes = world.graph.entryNodes(0);
    for (const std::string& name : spec.openNodes) {
      const int n = decorNodes.find(name);
      REQUIRE(n >= 0);
      decorNodes.offsetPosition(n, {0.0f, -1.0e7f, 0.0f});
    }
    collisionWorld.addScene(&decorNodes);
    physics = std::make_unique<CharacterPhysics>(updater, world.graph, collisionWorld);
    updater.physics = physics.get();
  }
  const auto seedPhysics = [&](const Observed& o) {
    player.position = {o.posX, o.posY, o.posZ};
    player.saved = {o.savedX, o.savedY, o.savedZ};
    player.velocity = {o.velX, o.velY, o.velZ};
    player.groundLevel = o.groundLevel;
    player.clamp = o.clampV;
    player.capsuleTop = o.capsuleTop;
    player.capsuleMid = o.capsuleMid;
    player.fallAccum = o.fallAccum;
    player.fallPeak = o.fallPeak;
    player.moveState = o.moveState;
    player.gravity = o.gravity;
  };
  if (physics) seedPhysics(first);
  const formats::CtlFile& ctlFile = *sharedCtl;
  std::vector<Md> executed;
  updater.onMessage = [&](Md id, bool before, const Perso&) {
    if (before) executed.push_back(id);
  };
  AnimationState& anim = *player.anim;
  CharacterControl& control = *player.control;

  auto report = [&](const char* what, uint32_t frame, double expected, double got) {
    if (res.count[what]++ == 0) {
      res.firstFrame[what] = frame;
      char buf[160];
      std::snprintf(buf, sizeof buf, "frame %u %s expected %g got %g", frame, what, expected, got);
      res.samples.push_back(buf);
    }
  };
  const char* dump = std::getenv("OMIKRON_REPLAY_DUMP");
  // The original move pointer is the record address in the in-memory `.CTL` image: the base is derived from the initial state.
  const uint32_t ctlBase = frames[spec.first].clipPtr != 0 ? frames[spec.first].clipPtr - ctlFile.move(control.clip()).fileOffset : 0;
  auto moveAt = [&](uint32_t offset) -> const formats::CtlMove* {
    for (const auto& t : ctlFile.tables)
      for (const auto& m : t.moves)
        if (m.fileOffset == offset) return &m;
    return nullptr;
  };
  uint32_t previousFlags = frames[spec.first].hasSlot ? frames[spec.first].slotFlags : control.flags;
  uint32_t previousState = first.state;
  Observed previousObs = first;
  for (uint32_t f = spec.first; f <= spec.last; ++f) {
    const auto it = frames.find(f);
    if (it == frames.end() || !it->second.valid) continue;
    const Observed& o = it->second;
    if (f > spec.first && o.rebound) break;  // another character becomes the player
    res.lastFrame = f;
    if (o.inputs.empty()) {  // the driver did not run this frame
      if (o.hasSlot) previousFlags = o.slotFlags;
      previousState = o.state;
      continue;
    }
    // The "hidden" and "disabled" flags are set by scripts (`SetPersoControlHidden`...), outside the driver: taken from the trace.
    if (assistFlags) control.flags = (control.flags & ~(CharacterControl::kHidden | CharacterControl::kDisabled)) | (previousFlags & (CharacterControl::kHidden | CharacterControl::kDisabled));
    // What unported systems decide: player state on frame entry (the end of the previous one), physics (capsule height, gravity).
    player.state = static_cast<PersoState>(previousState);
    // `ScanScenarioZones` (scenario quads, not replayed) sets the flag at the end of the frame; the next `ApplyCharacterPhysics` reads it.
    if (physics) player.quadActivated = previousObs.quadActivated;
    if (physics && spec.resync && f > spec.first) {
      seedPhysics(previousObs);
      player.yaw = previousObs.yaw;
      player.worldMatrix = orientationMatrix(player.rotX, player.yaw, player.rotZ);
    }
    if (!physics) {
      player.capsuleTop = o.capsuleTop;
      player.gravity = o.gravity;
    }
    host.inputs.assign(o.inputs.begin(), o.inputs.end());
    host.frame = f;
    host.scenarioCheckedThisFrame = o.scenarioChecked;
    if (o.scenarioChecked) res.scenarioExpected.push_back(f);
    executed.clear();
    updater.update();
    const bool ok = true;
    if (!ok) report("update", f, 1, 0);
    ++res.compared;
    res.messagesSeen += executed.size();
    res.messagesExpected += o.messages.size();
    if (verbose && dump && std::getenv("OMIKRON_REPLAY_RAW") && !o.rawSlot.empty()) {
      uint32_t a = 0, b = 0;
      std::sscanf(dump, "%u,%u", &a, &b);
      if (f >= a && f <= b) {
        std::printf("   raw f%u:", f);
        for (size_t k = 0; k < 0xE4; k += 4) {
          if (k >= 0x1C && k < 0x5C) continue;
          std::printf(" %02zx=%x", k, u32(o.rawSlot, k));
        }
        std::printf("\n");
      }
    }
    if (verbose && dump) {
      uint32_t a = 0, b = 0;
      std::sscanf(dump, "%u,%u", &a, &b);
      if (f >= a && f <= b) {
        const formats::CtlMove& mv = ctlFile.move(control.clip());
        std::printf("f%u in=%x | exp: pos %.2f %.2f yaw %.2f t %.0f/%.0f slot t%.0f len %u fl %x | got: pos %.2f %.2f yaw %.2f t %.0f/%.0f slot t%.0f len %.0f fl %x | md exp %zu got %zu | %s\n", f,
                    o.inputs.back(), o.posX, o.posZ, o.yaw, o.animTime, o.prevAnimTime, o.slotTime, o.slotLengthRaw, o.slotFlags, player.position[0], player.position[2], player.yaw, anim.time(),
                    anim.prevTime(), control.time(), control.length(), control.flags, o.messages.size(), executed.size(), mv.name.c_str());
        if (std::getenv("OMIKRON_REPLAY_MOVES")) {
          std::printf("      clip %d/%d id %u flags %x blend %u phase %u hold %u prio %u bank %d inMask %x link %d/%d children:", control.clip().table, control.clip().index, mv.id, mv.flags, mv.blend,
                      mv.phase, mv.hold, mv.priority, mv.bank, mv.inputMask, control.link(control.clip()).table, control.link(control.clip()).index);
          for (int c : mv.children) {
            const formats::CtlMove& cm = ctlFile.tables[static_cast<size_t>(control.clip().table)].moves[static_cast<size_t>(c)];
            std::printf(" [%d %s id%u fl%x bl%u in%x w%g..%g]", c, cm.name.c_str(), cm.id, cm.flags, cm.blend, cm.inputMask, cm.windowStart, cm.windowEnd);
          }
          std::printf("\n");
        }
      }
    }
    auto near = [](double x, double y, double eps) { return std::fabs(x - y) <= eps; };
    if (physics && std::getenv("OMIKRON_REPLAY_PHYS")) {
      uint32_t lo = 0, hi = 0;
      std::sscanf(std::getenv("OMIKRON_REPLAY_PHYS"), "%u,%u", &lo, &hi);
      if (hi == 0) hi = 0xffffffffu;
      if (f >= lo && f <= hi) {
        std::printf("  bounds exp (%.4f %.4f) ours (%.4f %.4f)\n", o.boundMin, o.boundMax, player.boundMin, player.boundMax);
        std::printf("P%u pos exp (%.4f %.4f %.4f) ours (%.4f %.4f %.4f) | vel exp (%.4f %.4f %.4f) ours (%.4f %.4f %.4f) | ground exp %.4f ours %.4f | top exp %.4f ours %.4f | ms %d/%d fa %.3f/%.3f fp %.3f/%.3f\n", f,
                    o.posX, o.posY, o.posZ, player.position[0], player.position[1], player.position[2], o.velX, o.velY, o.velZ, player.velocity[0], player.velocity[1], player.velocity[2], o.groundLevel,
                    player.groundLevel, o.capsuleTop, player.capsuleTop, o.moveState, player.moveState, o.fallAccum, player.fallAccum, o.fallPeak, player.fallPeak);
      }
    }
    if (physics && f == spec.first) seedPhysics(o);  // pre-creation state unknown: restart from the observed state
    if (o.hasSlot) previousFlags = o.slotFlags;
    previousState = o.state;
    previousObs = o;
    if (!near(anim.time(), o.animTime, 1e-3)) report("animTime", f, o.animTime, anim.time());
    if (!near(anim.prevTime(), o.prevAnimTime, 1e-3)) report("prevAnimTime", f, o.prevAnimTime, anim.prevTime());
    const double posTol = std::getenv("OMIKRON_TOL") ? std::atof(std::getenv("OMIKRON_TOL")) : 0.05;
    if (!near(player.position[0], o.posX, posTol)) report("posX", f, o.posX, player.position[0]);
    if (!near(player.position[2], o.posZ, posTol)) report("posZ", f, o.posZ, player.position[2]);
    if (!near(player.yaw, o.yaw, 0.05)) report("yaw", f, o.yaw, player.yaw);
    if (o.hasSlot && ctlBase != 0 && control.clip().valid() && ctlFile.move(control.clip()).fileOffset != o.clipPtr - ctlBase) {
      const formats::CtlMove* theirs = moveAt(o.clipPtr - ctlBase);
      const formats::CtlMove& ours = ctlFile.move(control.clip());
      if (res.count["clip"]++ == 0) {
        res.firstFrame["clip"] = f;
        char buf[240];
        std::snprintf(buf, sizeof buf, "frame %u clip expected %s (id %u, blend %u) got %s (id %u, blend %u)", f, theirs ? theirs->name.c_str() : "?", theirs ? theirs->id : 0, theirs ? theirs->blend : 0,
                      ours.name.c_str(), ours.id, ours.blend);
        res.samples.push_back(buf);
      }
    }
    if (o.hasSlot) {
      if (!near(control.time(), o.slotTime, 1e-3)) report("slotTime", f, o.slotTime, control.time());
      if (static_cast<uint32_t>(control.length()) != o.slotLengthRaw) report("slotLength", f, o.slotLengthRaw, control.length());
      if (control.flags != o.slotFlags) report("slotFlags", f, o.slotFlags, control.flags);
    }
    if (physics && f > spec.first) {
      if (!near(player.position[1], o.posY, posTol)) report("posY", f, o.posY, player.position[1]);
      if (!near(player.groundLevel, o.groundLevel, 0.05)) report("groundLevel", f, o.groundLevel, player.groundLevel);
      if (!near(player.capsuleTop, o.capsuleTop, 0.05)) report("capsuleTop", f, o.capsuleTop, player.capsuleTop);
      if (!near(player.capsuleMid, o.capsuleMid, 0.05)) report("capsuleMid", f, o.capsuleMid, player.capsuleMid);
      if (!near(player.velocity[1], o.velY, 0.05)) report("velY", f, o.velY, player.velocity[1]);
      if (!near(player.velocity[0], o.velX, 0.05) || !near(player.velocity[2], o.velZ, 0.05)) report("velXZ", f, o.velX, player.velocity[0]);
      if (!near(player.fallAccum, o.fallAccum, 0.05)) report("fallAccum", f, o.fallAccum, player.fallAccum);
      if (player.moveState != o.moveState) report("moveStateP", f, o.moveState, player.moveState);
    }
    // Messages run: the same sequence, in the same order.
    bool sameMessages = executed.size() == o.messages.size();
    for (size_t i = 0; sameMessages && i < executed.size(); ++i) sameMessages = static_cast<uint32_t>(executed[i]) == o.messages[i];
    if (!sameMessages) report("messages", f, static_cast<double>(o.messages.size()), static_cast<double>(executed.size()));

    // Handler effects on the player and on the globals they write.
    if (static_cast<uint32_t>(player.state) != o.state) report("state", f, o.state, static_cast<double>(static_cast<int>(player.state)));
    if ((player.flags & 3u) != (o.persoFlags & 3u)) report("persoFlags", f, o.persoFlags & 3u, player.flags & 3u);
    if (player.headLook != o.headLook) report("headLook", f, o.headLook, player.headLook);
    if (o.hasControlFlags && updater.controller.flags != o.controlFlags) report("controlFlags", f, o.controlFlags, updater.controller.flags);
    if (o.hasPositionInterp && static_cast<uint32_t>(updater.md.positionInterpolating) != o.positionInterp) report("positionInterp", f, o.positionInterp, updater.md.positionInterpolating);
    for (Md id : executed) {
      if (id == Md::Jump01) {
        res.jumpVelocityChecks++;
        if (!near(player.velocity[0], o.velX, 1e-3) || !near(player.velocity[1], o.velY, 1e-3) || !near(player.velocity[2], o.velZ, 1e-3)) report("jumpVelocity", f, o.velY, player.velocity[1]);
      }
      if (id == Md::Jump03) {
        res.landingChecks++;
        if (player.moveState != o.moveState) report("landing", f, o.moveState, player.moveState);
      }
    }
  }
  res.scenarioQueried = host.scenarioQueryFrames;
  return res;
}

// Frames where the `Perso` region (the player) is rebound: another character becomes the player, or the player is created.
std::vector<uint32_t> playerRebinds(const std::string& dir, const char* traceName, uint32_t* lastFrame) {
  std::string path;
  for (const auto& e : std::filesystem::recursive_directory_iterator(dir)) {
    if (e.is_regular_file() && e.path().filename() == traceName) path = e.path().string();
  }
  std::vector<uint32_t> out;
  if (path.empty()) return out;
  std::string header;
  replay::forEachRecord(path, &header, [](const replay::Rec&) {});
  int persoRegion = -1;
  for (const auto& r : replay::simRegions(header)) {
    if (r.label == "Perso") persoRegion = r.index;
  }
  uint32_t seenLast = 0;
  replay::forEachRecord(path, nullptr, [&](const replay::Rec& r) {
    seenLast = r.frame;
    if (r.kind == 28 && static_cast<int>(r.w[0]) == persoRegion && r.w[1] != 0 && (out.empty() || out.back() != r.frame)) out.push_back(r.frame);
  });
  if (lastFrame) *lastFrame = seenLast;
  return out;
}

void printResult(const char* name, const ReplayResult& r) {
  std::cout << "REPLAY " << name << ": " << r.compared << " frames compared, " << r.messagesSeen << " messages produced, " << r.messagesExpected << " expected\n";
  for (const auto& [k, n] : r.count) std::cout << "  " << k << ": " << n << " mismatches, first at frame " << r.firstFrame.at(k) << "\n";
  for (const std::string& s : r.samples) std::cout << "    " << s << "\n";
}

}  // namespace

// First frame where one of the driver's own quantities (animation time, move, length, messages) differs from the original;
// position and heading also depend on physics (decor collisions, falls, `ApplyCharacterPhysics`), not replayed here.
uint32_t driverMatchedUntil(const ReplayResult& r, uint32_t fallback) {
  uint32_t until = fallback;
  for (const char* k : {"update", "animTime", "prevAnimTime", "clip", "slotTime", "slotLength", "slotFlags", "messages"}) {
    const auto it = r.firstFrame.find(k);
    if (it != r.firstFrame.end()) until = std::min(until, it->second);
  }
  return until;
}

// Session 6 trace (continuous walk in the snow, "Mahaleel" area, no mouse or combat) replayed in the driver: recorded inputs
// drive the player's `.CTL` (`H1AVNT`) and the resulting state (animation time, move, position, heading, control slot,
// messages) is compared at the end of each frame. The player is created at frame 518 (active character swap); driver, root
// motion and messages match until frame 1920 (the reopened start menu then blocks input through a script); position departs at
// frame 1383 (the player brushes a wall: decor collision, `ApplyCharacterPhysics`, not run here) and heading at frame 1474 (the
// stopped player spins under the same physics).
TEST_CASE("Player replay: session 6 player walks as in the original") {
  const char* tracesDir = std::getenv("OMIKRON_ORACLE_TRACES");
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!tracesDir || !gameDir) {
    MESSAGE("OMIKRON_ORACLE_TRACES or OMIKRON_GAME_DIR not set: player replay skipped");
    return;
  }
  const GameFiles files(gameDir);
  const ReplaySpec spec{"oracle_trace_20261006_151458.bin", "KRU_FN.3DO", "H1AVNT.CTL", 518, 1920};
  const ReplayResult r = replayPlayer(tracesDir, files, spec, std::getenv("OMIKRON_REPLAY_DUMP") != nullptr);
  if (r.compared == 0) {
    MESSAGE("session 6 trace missing: player replay skipped");
    return;
  }
  if (std::getenv("OMIKRON_REPLAY_REPORT")) printResult("session 6", r);
  CHECK(r.compared > 1300);
  CHECK(driverMatchedUntil(r, 1921) == 1921);  // the driver: no mismatch over 1,400 frames
  CHECK(r.messagesSeen == r.messagesExpected);
  CHECK(r.messagesSeen == 115);
  // The handlers of the 115 messages (MDROT000, MDWALK, MDRUN, MDSTOPR/W, MDSTAND...) leave exactly the observed state:
  // flags, head, control and jump globals.
  for (const char* k : {"persoFlags", "headLook", "controlFlags", "positionInterp", "jumpVelocity", "landing", "state"}) CHECK(r.count.count(k) == 0);
  const auto firstOf = [&](const char* k) { return r.firstFrame.count(k) ? r.firstFrame.at(k) : 0xFFFFFFFFu; };
  CHECK(firstOf("posX") == 1383);
  CHECK(firstOf("posZ") == 1383);
  CHECK(firstOf("yaw") == 1474);
  // Before the position gap, the player walks, turns and stops exactly as the original (root motion included, 0.05 tolerance).
  CHECK(r.count.count("posX") == 1);
  const ReplaySpec early{"oracle_trace_20261006_151458.bin", "KRU_FN.3DO", "H1AVNT.CTL", 518, 1382};
  const ReplayResult e = replayPlayer(tracesDir, files, early, false);
  CHECK(e.compared > 850);
  CHECK(e.count.empty());
}

// The other session traces (the player moves to another `Perso` array element with the area: each segment starts with a fresh
// player). The driver matches the original until an event that does not come from it: a script restarting control (session 2,
// frame 602), a dialogue gesture started by name (`H_Tak...`, sessions 3 and 7, frames 468 and 924), a script blocking control
// ("hidden" flag, session 4, frame 1838; `MDJUMP*` sets the landing blend length there, `SetInterpolationFrames`, which the
// ported handlers reproduce), the fall that puts the player in `KnockedDown` (session 5, frame 888). Thresholds are the frames
// currently reached.
TEST_CASE("Player replay: other sessions match until events outside the driver") {
  const char* tracesDir = std::getenv("OMIKRON_ORACLE_TRACES");
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!tracesDir || !gameDir) {
    MESSAGE("OMIKRON_ORACLE_TRACES or OMIKRON_GAME_DIR not set: player replay skipped");
    return;
  }
  const GameFiles files(gameDir);
  struct Expect {
    const char* trace;
    const char* name;
    uint32_t first, matchedUntil;
  };
  const Expect expectations[] = {
      {"oracle_trace_20261005_132352.bin", "session 2", 232, 602}, {"oracle_trace_20261005_151601.bin", "session 3", 314, 468}, {"oracle_trace_20261006_083519.bin", "session 4", 318, 1838},
      {"oracle_trace_20261006_133439.bin", "session 5", 317, 888},  {"oracle_trace_20261006_160352.bin", "session 7", 345, 924},
  };
  size_t checked = 0;
  for (const Expect& x : expectations) {
    uint32_t lastFrame = 0;
    const std::vector<uint32_t> rebinds = playerRebinds(tracesDir, x.trace, &lastFrame);
    for (size_t i = 0; i < rebinds.size(); ++i) {
      if (rebinds[i] != x.first) continue;
      const uint32_t last = i + 1 < rebinds.size() ? rebinds[i + 1] - 1 : lastFrame;
      // The player graph: its start length (frames of "H_Stand") tells the male type (53) from the female type (31).
      ReplayResult best;
      for (const ReplaySpec& spec : {ReplaySpec{x.trace, "KUM_FN.3DO", "H1AVNT.CTL", x.first, last}, ReplaySpec{x.trace, "FE1_FN.3DO", "F1AVNT.CTL", x.first, last}}) {
        const ReplayResult r = replayPlayer(tracesDir, files, spec, std::getenv("OMIKRON_REPLAY_DUMP") != nullptr, true);
        if (r.compared == 0) continue;
        const uint32_t reach = driverMatchedUntil(r, r.lastFrame + 1);
        if (best.compared == 0 || reach > best.matchedUntil) {
          best = r;
          best.matchedUntil = reach;
        }
      }
      if (best.compared == 0) continue;
      if (std::getenv("OMIKRON_REPLAY_REPORT")) printResult(x.name, best);
      ++checked;
      INFO(x.name << ": driver matches until frame " << best.matchedUntil << ", expected at least " << x.matchedUntil);
      CHECK(best.matchedUntil >= x.matchedUntil);
      // `MDACTION` -> `TryStartPersoMove` -> `CheckScenarioActive(4)`: the port queries the scenario on the frames where the
      // original did (session 7: 923, 3768, 4476), and none is missing before the driver gap.
      for (uint32_t fr : best.scenarioQueried) CHECK(std::count(best.scenarioExpected.begin(), best.scenarioExpected.end(), fr) == 1);
      for (uint32_t fr : best.scenarioExpected) {
        if (fr < best.matchedUntil) CHECK(std::count(best.scenarioQueried.begin(), best.scenarioQueried.end(), fr) == 1);
      }
      if (std::string(x.name) == "session 7") {
        CHECK(std::count(best.scenarioQueried.begin(), best.scenarioQueried.end(), 923u) == 1);
      }
      if (std::string(x.name) == "session 4") {
        // Four scripted jumps (`MDJUMP0A` -> `01` -> `02` -> `03`): takeoff (player velocity within 1e-3), position interpolation
        // flag every frame, landing stored in the move state byte; only the player triggers these handlers, before the frame 1838 gap.
        CHECK(best.jumpVelocityChecks == 4);
        CHECK(best.landingChecks == 4);
        for (const char* k : {"jumpVelocity", "landing", "positionInterp", "persoFlags", "headLook", "controlFlags"}) CHECK(best.count.count(k) == 0);
      }
    }
  }
  CHECK((checked == 5 || checked == 0));  // 0: traces missing on this machine
}


// Player physics (`FollowCharacterPath` -> `ApplyCharacterPhysics`: gravity, ground, landing, wall sliding and heading alignment)
// replayed on the area's 3DO decor, from the frame the player is created to the first frame that depends on state the replay does
// not reproduce. Two modes: "resync" reloads the player state from the trace each frame (one frame's error is not amplified by
// the next); "free" lets the error accumulate. Windows:
//  - session 2 (ACSLEV-2, `HO1_FN`): doors `CSPorte69d` / `CSPorte69g` are opened by a script before the window; at frame 352
//    the ground under the player is no longer the resting decor (door sill);
//  - session 3 (ARESTO14): three slides between a seat and a bench (heading not aligned: `ScanScenarioZones` set the quad flag);
//  - session 4 (ARESTO14): four scripted jumps, landings, slides; at frame 1527 a character (not replayed: `AddStaticCollision`
//    in the original's table) pushes the player;
//  - session 5 (STEMPLE, `PRO_FN`, female graph): until the script at frame 524;
//  - session 6 (Mahaleel, `KRU_FN`): 1,403 frames in the snow, identical in resync mode; in free mode a one-ulp error at frame
//    1497 (x87 vs double precision) is amplified by a near-parallel contact (near-parallel lines in `ComputeLineIntersection`) and
//    the path splits at frame 1511;
//  - session 7 (AAPKAYL): doors `Ap01dKit` and `Ap01Porte1` are open; at frame 897 the player is stopped by an object missing
//    from the resting decor.
TEST_CASE("Player replay: player physics matches the original") {
  const char* tracesDir = std::getenv("OMIKRON_ORACLE_TRACES");
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!tracesDir || !gameDir) {
    MESSAGE("OMIKRON_ORACLE_TRACES or OMIKRON_GAME_DIR not set: physics skipped");
    return;
  }
  const GameFiles files(gameDir);
  struct Case {
    const char* name;
    const char* trace;
    const char* model;
    const char* ctl;
    const char* decor;
    uint32_t first, resyncLast, freeLast;
    std::vector<std::string> open;
  };
  const Case cases[] = {
      {"session 2", "oracle_trace_20261005_132352.bin", "HO1_FN.3DO", "H1AVNT.CTL", "ACSLEV-2.3DO", 232, 351, 351, {"CSPorte69d", "CSPorte69g"}},
      {"session 3", "oracle_trace_20261005_151601.bin", "HO1_FN.3DO", "H1AVNT.CTL", "ARESTO14.3DO", 314, 467, 467, {}},
      {"session 4", "oracle_trace_20261006_083519.bin", "HO1_FN.3DO", "H1AVNT.CTL", "ARESTO14.3DO", 318, 1526, 1526, {}},
      {"session 5", "oracle_trace_20261006_133439.bin", "PRO_FN.3DO", "F1AVNT.CTL", "STEMPLE.3DO", 317, 523, 523, {}},
      {"session 6", "oracle_trace_20261006_151458.bin", "KRU_FN.3DO", "H1AVNT.CTL", "mahaleel.3DO", 518, 1920, 1510, {}},
      {"session 7", "oracle_trace_20261006_160352.bin", "HO1_FN.3DO", "H1AVNT.CTL", "AAPKAYL.3DO", 345, 896, 896, {"Ap01dKit", "Ap01Porte1"}},
  };
  size_t checked = 0;
  for (const Case& c : cases) {
    for (const bool resync : {true, false}) {
      ReplaySpec spec{c.trace, c.model, c.ctl, c.first, resync ? c.resyncLast : c.freeLast};
      spec.decor = c.decor;
      spec.resync = resync;
      spec.openNodes = c.open;
      const ReplayResult r = replayPlayer(tracesDir, files, spec, false, true);
      if (r.compared == 0) continue;  // trace missing on this machine
      ++checked;
      if (std::getenv("OMIKRON_REPLAY_REPORT")) printResult(c.name, r);
      INFO(c.name << (resync ? " (resync)" : " (free)"));
      CHECK(r.messagesSeen == r.messagesExpected);
      for (const char* k : {"posX", "posY", "posZ", "yaw", "velY", "velXZ", "groundLevel", "capsuleTop", "capsuleMid", "fallAccum", "moveStateP"}) {
        INFO("quantity " << k);
        CHECK(r.count.count(k) == 0);
      }
    }
  }
  CHECK((checked == 12 || checked == 0));
}

TEST_CASE("Player replay explorer: rank decors for oracle sessions") {
  const char* tracesDir = std::getenv("OMIKRON_ORACLE_TRACES");
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!tracesDir || !gameDir || !std::getenv("OMIKRON_PHYS_SCAN")) return;
  const GameFiles files(gameDir);
  GameSceneSource scenes(files);
  std::map<std::string, uint32_t> decors;
  for (uint32_t id = 0; id < 259; ++id) {
    auto a = scenes.area(id);
    if (a.ok() && !a.value()->decor.empty()) decors.emplace(a.value()->decor, id);
  }
  struct S {
    const char* trace;
    uint32_t first;
    const char* model;
    const char* ctl;
  };
  const S sessions[] = {{"oracle_trace_20261005_132352.bin", 232, "HO1_FN.3DO", "H1AVNT.CTL"}, {"oracle_trace_20261005_151601.bin", 314, "HO1_FN.3DO", "H1AVNT.CTL"},
                        {"oracle_trace_20261006_133439.bin", 317, "PRO_FN.3DO", "H1AVNT.CTL"}, {"oracle_trace_20261006_160352.bin", 345, "HO1_FN.3DO", "H1AVNT.CTL"}};
  for (const S& s : sessions) {
    std::vector<std::pair<size_t, std::string>> ranking;
    for (const auto& [decor, id] : decors) {
      ReplaySpec spec{s.trace, s.model, s.ctl, s.first, s.first + 12};
      std::string d = decor + ".3DO";
      spec.decor = d.c_str();
      spec.areaId = id;
      spec.resync = true;
      const ReplayResult r = replayPlayer(tracesDir, files, spec, false, true);
      size_t bad = 0;
      for (const char* k : {"groundLevel", "capsuleTop", "posY", "velY"}) bad += r.count.count(k) ? r.count.at(k) : 0;
      ranking.push_back({r.compared == 0 ? 100000 : bad, decor});
    }
    std::sort(ranking.begin(), ranking.end());
    std::printf("SESSION %s:", s.trace);
    for (size_t i = 0; i < 3 && i < ranking.size(); ++i) std::printf(" %s(%zu)", ranking[i].second.c_str(), ranking[i].first);
    std::printf("\n");
  }
}

TEST_CASE("Player replay explorer: try a decor") {
  const char* tracesDir = std::getenv("OMIKRON_ORACLE_TRACES");
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  const char* trace = std::getenv("OMIKRON_TRY_TRACE");
  const char* decor = std::getenv("OMIKRON_TRY_DECOR");
  if (!tracesDir || !gameDir || !trace || !decor) return;
  const GameFiles files(gameDir);
  ReplaySpec spec{trace, std::getenv("OMIKRON_TRY_MODEL") ? std::getenv("OMIKRON_TRY_MODEL") : "KUM_FN.3DO", std::getenv("OMIKRON_TRY_CTL") ? std::getenv("OMIKRON_TRY_CTL") : "H1AVNT.CTL",
                  static_cast<uint32_t>(std::atoi(std::getenv("OMIKRON_TRY_FIRST"))), static_cast<uint32_t>(std::atoi(std::getenv("OMIKRON_TRY_LAST")))};
  spec.decor = decor;
  spec.areaId = 0;
  spec.resync = std::getenv("OMIKRON_RESYNC") != nullptr;
  if (const char* open = std::getenv("OMIKRON_TRY_OPEN")) {
    std::string list = open;
    size_t pos = 0;
    while (pos < list.size()) {
      size_t comma = list.find(',', pos);
      if (comma == std::string::npos) comma = list.size();
      spec.openNodes.push_back(list.substr(pos, comma - pos));
      pos = comma + 1;
    }
  }
  const ReplayResult r = replayPlayer(tracesDir, files, spec, std::getenv("OMIKRON_REPLAY_DUMP") != nullptr, true);
  printResult(trace, r);
}

TEST_CASE("Player replay explorer: polygons under a point") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  const char* decor = std::getenv("OMIKRON_PT_DECOR");
  if (!gameDir || !decor) return;
  const GameFiles files(gameDir);
  GameDecorSource src(files);
  auto m = src.decor(decor);
  REQUIRE(m.ok());
  const float px = static_cast<float>(std::atof(std::getenv("OMIKRON_PT_X"))), pz = static_cast<float>(std::atof(std::getenv("OMIKRON_PT_Z")));
  const formats::ThreeDoModel& model = *m.value();
  for (size_t ni = 0; ni < model.nodes.size(); ++ni) {
    const formats::Node& n = model.nodes[ni];
    const float lx = px - n.pivot[0], lz = pz - n.pivot[2];
    for (uint32_t t = 0; t < n.triangleCount + n.quadCount; ++t) {
      const bool quad = t >= n.triangleCount;
      const formats::Triangle* tri = quad ? nullptr : &model.triangles[n.triangleStart + t];
      const formats::Quad* q = quad ? &model.quads[n.quadStart + (t - n.triangleCount)] : nullptr;
      const uint16_t* idx = quad ? q->v : tri->v;
      const float* nn = quad ? q->normal : tri->normal;
      const int cnt = quad ? 4 : 3;
      collision::VertexView vv{&model.vertices[n.vertexStart].x};
      if (collision::pointInPolygon(vv, idx, cnt, 0, 2, lx, lz)) {
        const float* v0 = vv.at(idx[0]);
        const float d = -(v0[0] * nn[0] + v0[1] * nn[1] + v0[2] * nn[2]);
        const float y = nn[1] != 0 ? -(nn[0] * lx + nn[2] * lz + d) / nn[1] : 0;
        std::printf("node %zu %s flags %x/%x polygon %s%u n(%.3f %.3f %.3f) y_local %.2f world y %.2f\n", ni, n.name.c_str(), n.flags, n.flagsAfterLoad, quad ? "q" : "t", quad ? t - n.triangleCount : t, nn[0], nn[1], nn[2], y, y + n.pivot[1]);
      }
    }
  }
}

TEST_CASE("Player replay explorer: model bounds") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir || !std::getenv("OMIKRON_SCAN_BOUNDS")) return;
  namespace fs = std::filesystem;
  for (const auto& e : fs::directory_iterator(fs::path(gameDir) / "MESHES" / "Persos")) {
    std::string ext = e.path().extension().string();
    for (char& c : ext) c = static_cast<char>(std::tolower(c));
    if (ext != ".3do") continue;
    std::ifstream in(e.path(), std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto m = formats::parseThreeDo(bytes);
    if (!m.ok()) continue;
    float lo = FLT_MAX, hi = -FLT_MAX;
    for (const auto& s : m.value().touchSpheres) {
      lo = std::min(lo, s.y - s.radius);
      hi = std::max(hi, s.y + s.radius);
    }
    std::printf("BOUNDS %s %zu %.4f %.4f\n", e.path().filename().string().c_str(), m.value().touchSpheres.size(), lo, hi);
  }
}

TEST_CASE("Player replay explorer: walls near a point") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  const char* decor = std::getenv("OMIKRON_WALL_DECOR");
  if (!gameDir || !decor) return;
  const GameFiles files(gameDir);
  GameDecorSource src(files);
  auto m = src.decor(decor);
  REQUIRE(m.ok());
  const float px = static_cast<float>(std::atof(std::getenv("OMIKRON_PT_X"))), pz = static_cast<float>(std::atof(std::getenv("OMIKRON_PT_Z")));
  const float radius = static_cast<float>(std::atof(std::getenv("OMIKRON_WALL_R")));
  const formats::ThreeDoModel& model = *m.value();
  for (size_t ni = 0; ni < model.nodes.size(); ++ni) {
    const formats::Node& n = model.nodes[ni];
    for (uint32_t t = 0; t < n.triangleCount + n.quadCount; ++t) {
      const bool quad = t >= n.triangleCount;
      const formats::Triangle* tri = quad ? nullptr : &model.triangles[n.triangleStart + t];
      const formats::Quad* q = quad ? &model.quads[n.quadStart + (t - n.triangleCount)] : nullptr;
      const uint16_t* idx = quad ? q->v : tri->v;
      const float* nn = quad ? q->normal : tri->normal;
      const int cnt = quad ? 4 : 3;
      collision::VertexView vv{&model.vertices[n.vertexStart].x};
      float near = FLT_MAX, ymin = FLT_MAX, ymax = -FLT_MAX;
      for (int k = 0; k < cnt; ++k) {
        const float* v = vv.at(idx[k]);
        near = std::min(near, std::hypot(v[0] + n.pivot[0] - px, v[2] + n.pivot[2] - pz));
        ymin = std::min(ymin, v[1] + n.pivot[1]);
        ymax = std::max(ymax, v[1] + n.pivot[1]);
      }
      if (near > radius || std::fabs(nn[1]) > 0.7f) continue;
      std::printf("node %zu %s flags %x/%x poly %s%u n(%.3f %.3f %.3f) y[%.1f %.1f] nearest %.1f\n", ni, n.name.c_str(), n.flags, n.flagsAfterLoad, quad ? "q" : "t", quad ? t - n.triangleCount : t, nn[0], nn[1], nn[2], ymin,
                  ymax, near);
    }
  }
}
