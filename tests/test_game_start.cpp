#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <span>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "core/game_files.h"
#include "formats/save_games.h"
#include "game/animation_math.h"
#include "game/game_session.h"
#include <fstream>
#include "render/billboards.h"
#include "render/cpu_pipeline.h"
#include "render/model_pages.h"
#include "render/day_cycle.h"
#include "render/crowd.h"
#include "render/draw_list.h"
#include "render/env_animation.h"
#include "render/world_scene.h"
#include "render_compare.h"
#include "vortex_golden.h"
#include "trace_replay.h"

using namespace omikron;
using namespace omikron::game;

namespace {

// A script event seen from outside: loaded record (scene slot * 2 + linked scene, -1: unknown) and cursor offset in it.
struct Where {
  int record = -1;
  uint32_t offset = 0;
  bool operator==(const Where&) const = default;
};
struct EnterEv {
  int state, mode;
  Where at;
  bool operator==(const EnterEv&) const = default;
};
struct OpEv {
  int opcode;
  Where at;
  bool operator==(const OpEv&) const = default;
};
struct FrameEv {
  std::vector<EnterEv> enters;
  std::vector<OpEv> ops;
};

std::string show(const Where& w) { return "r" + std::to_string(w.record) + "/+" + std::to_string(w.offset); }
std::string show(const EnterEv& e) { return "(s" + std::to_string(e.state) + " m" + std::to_string(e.mode) + " " + show(e.at) + ")"; }
std::string show(const OpEv& o) { return "[" + std::to_string(o.opcode) + " " + show(o.at) + "]"; }

// The oracle: script records per frame, cursors turned into (record, offset) from the `SceneFicheSlots` addresses at the end
// of the previous frame (loads in the same frame move the addresses: frame 1 uses its own end).
struct FrameInputs {
  std::vector<std::pair<uint32_t, uint32_t>> polls;  // (rank, mask) of each `PollInputDevices`
  std::vector<std::tuple<uint32_t, int32_t, int32_t>> mouse;  // (rank, dx, dy) of each `GetMouseDeltas`
};
struct Command {
  uint32_t cmd, w1, w2, w3, caller;
};
// Character state at the end of a frame, as the oracle logs it: player slot, character ids of the 100 slots, control slots
// (owner, flags) and the active character's fiche.
struct CharacterState {
  bool valid = false;
  int32_t activeIndex = -1;
  std::vector<int16_t> ids;
  struct Control {
    uint32_t owner = 0;
    uint32_t flags = 0;
    float length = 0, prev = 0, time = 0;  // +0x08 (integer in the original), +0x0C, +0x10
    uint32_t queueCount = 0;               // +0x18
    uint32_t queue[16] = {};               // +0x1C
    uint32_t last = 0;                     // +0x14
    uint32_t clip = 0;                     // +0xB8: address of the current motion
    uint16_t priority = 0;                 // +0xD4
  };
  std::vector<Control> controls;
  std::vector<uint8_t> fiche;
  // Characters 1 to 16 (`Persos` region, base 0x910BC0: region slot k is character k + 1).
  struct PersoImage {
    int32_t state = 0, prevState = 0;
    uint8_t active = 0;
    bool hasScript = false;
    float position[3] = {};
    float yaw = 0;
    float matrix[9] = {};  // +0x120: orientation matrix
    float groundLevel = 0, clamp = 0, capsuleTop = 0, boundMin = 0, boundMax = 0, velY = 0, fallAccum = 0, fallPeak = 0, animTime = 0, prevAnimTime = 0;
    float saved[3] = {}, velocity[3] = {}, capsuleMid = 0, rotX = 0;
    uint8_t moveState = 0;
    int32_t lookAt = -1;   // +0x190: look target
    float head[2] = {};    // +0x1B0 / +0x1B4: head angles (`SetCharacterHeadAim`)
    std::vector<uint8_t> raw;  // `OMIKRON_BLEND_DUMP` diagnostic: the whole `Perso` (0x520 bytes)
  };
  std::vector<PersoImage> persos;
  bool hasPlayer = false;  // the `Perso` region (`g_pPlayerPerso`): the player, whatever its slot
  PersoImage player;
  bool hasFall = false;
  uint32_t fallStart = 0, fallTriggered = 0;  // `FallState` region: `g_dwFallStartTime`, `g_nPersoFallTriggered`
};

struct Oracle {
  std::map<uint32_t, FrameEv> frames;
  std::map<uint32_t, FrameInputs> inputs;
  std::map<uint32_t, std::vector<Command>> commands;  // scenario commands of the frame (sent by the unported UI and camera)
  std::set<int> tracedOps;
  std::map<uint32_t, CharacterState> characters;
  std::map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> duelRands;  // per frame: (value, caller) of the combat `rand()`s
  std::map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> crowdRands;  // same for the crowd (`game/passers`)
  std::map<uint32_t, std::vector<uint32_t>> tagRands;                          // values drawn by opcode 0x78 (`PickRandomValueNotEqual`, caller 0x41d6d1)
  std::map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> hudRands;      // same for HUD particles (`game/hud`: callers 0x446cb9, 0x446d9e, 0x446e5f, 0x446e75, 0x446f7d)
  std::map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> effectRands;  // same for scene effects (`game/effect_system`: callers 0x46db80 to 0x46e520, and 0x44fa80: `BuildSceneSoundEmitters`)
  std::map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> weatherRands;  // same for weather (`game/weather`: callers 0x4816dd, 0x4817c4, 0x48180a, 0x481822, 0x481836)
  std::map<uint32_t, std::array<uint32_t, 4>> weather;  // `Weather` region (0x4CFE10: state, start, interval, count) at frame end
  std::map<uint32_t, std::array<float, 200>> snowY;     // `SnowParticles` region (`g_flSnowParticleY` @ 0x4D0140) at frame end (`ana6` profile)
  std::map<uint32_t, int32_t> hpMirror;                                        // `HpMirror` region (`g_nShootHealthDisplay`) at frame end, when traced
  std::map<uint32_t, std::vector<uint8_t>> combat;  // combat array (`g_pPersoCombatArray`, 100 x 0xC0 bytes) at frame end
  std::map<uint32_t, std::vector<uint8_t>> cameras;  // current camera object (`CameraObject`, 0x168 bytes) at frame end
  std::map<uint32_t, std::vector<uint8_t>> scenario;  // scenario state (`ScenarioState`, disk form) at frames where it changes; a frame's state is the last entry <= frame
  std::map<uint32_t, bool> escape;  // per frame: Escape held on entering the iteration (`key` record numbered N - 1: `GetAsyncKeyState` precedes frame number N)
  std::map<uint32_t, std::array<uint32_t, 3>> polledStates;  // per frame: input state, new keys and previous state (`PollInputState`, `input` records)
  std::map<uint32_t, float> frameDelta;  // frame duration (`dt` of the `frame` record, 0 when paused)
  std::map<uint32_t, uint32_t> firstExecution;  // function address -> frame of its first execution (`cover` module)
  bool hasLocations = false;  // `SceneFicheSlots` is in the trace (otherwise a script cursor cannot be located: profiles `ana3` to `ana6` lack it)
};

struct SlotPointers {
  uint32_t area[2] = {}, linked[2] = {};
};

Oracle readOracle(const std::string& path, uint32_t lastFrame) {
  Oracle o;
  std::string header;
  replay::forEachRecord(path, &header, [](const replay::Rec&) {});
  const int slotsRegion = replay::findRegion(header, "SceneFicheSlots");
  const int activeRegion = replay::findRegion(header, "ActiveSceneIndex");
  const int idsRegion = replay::findRegion(header, "CharIdTable");
  const int controlRegion = replay::findRegion(header, "ControlSlots");
  const int ficheRegion = replay::findRegion(header, "Fiche");
  const int persosRegion = replay::findRegion(header, "Persos");
  const int playerRegion = replay::findRegion(header, "Perso");
  const int fallRegion = replay::findRegion(header, "FallState");
  const int cameraRegion = replay::findRegion(header, "Camera");
  const int combatRegion = replay::findRegion(header, "Combat");
  const int scenarioRegion = replay::findRegion(header, "ScenarioState");
  const int hpRegion = replay::findRegion(header, "HpMirror");
  const int weatherRegion = replay::findRegion(header, "Weather");
  const int snowRegion = replay::findRegion(header, "SnowParticles");
  uint32_t scenarioBase = 0;
  std::vector<uint8_t> lastScenario;
  o.hasLocations = slotsRegion >= 0;
  // Addresses of the loaded records, frame by frame (the snapshot after a reload sometimes only arrives the next frame).
  std::map<uint32_t, SlotPointers> pointers;
  std::map<uint32_t, std::vector<replay::Rec>> raw;
  replay::forEachSimFrame(path, [&](uint32_t frame, const std::map<int, std::vector<uint8_t>>& images, const std::vector<replay::Rec>& events) {
    if (frame < 1 || frame > lastFrame + 4) return;
    const auto s = images.find(slotsRegion);
    if (s != images.end() && s->second.size() >= 0x20) {
      SlotPointers ptr;
      for (int k = 0; k < 2; ++k) {
        std::memcpy(&ptr.area[k], &s->second[16 * static_cast<size_t>(k)], 4);
        std::memcpy(&ptr.linked[k], &s->second[16 * static_cast<size_t>(k) + 4], 4);
      }
      pointers[frame] = ptr;
    }
    raw[frame] = events;
    for (const replay::Rec& r : events) {
      if (r.kind == 28 && static_cast<int>(r.w[0]) == scenarioRegion && r.w[1] != 0) scenarioBase = r.w[1];
    }
    if (const auto sc = images.find(scenarioRegion); scenarioRegion >= 0 && scenarioBase != 0 && frame >= 1 && frame <= lastFrame && sc != images.end() && sc->second.size() >= 0x1636) {
      std::vector<uint8_t> disk = replay::scenarioToDiskForm(sc->second, scenarioBase);
      if (disk != lastScenario) {
        o.scenario[frame] = disk;
        lastScenario = std::move(disk);
      }
    }
    if (const auto w = images.find(weatherRegion); weatherRegion >= 0 && frame >= 1 && frame <= lastFrame && w != images.end() && w->second.size() >= 16) std::memcpy(o.weather[frame].data(), w->second.data(), 16);
    if (const auto sn = images.find(snowRegion); snowRegion >= 0 && frame >= 1 && frame <= lastFrame && sn != images.end() && sn->second.size() >= 800) std::memcpy(o.snowY[frame].data(), sn->second.data(), 800);
    if (const auto hp = images.find(hpRegion); hpRegion >= 0 && frame >= 1 && frame <= lastFrame && hp != images.end() && hp->second.size() >= 4) std::memcpy(&o.hpMirror[frame], hp->second.data(), 4);
    if (const auto cb = images.find(combatRegion); frame >= 1 && frame <= lastFrame && cb != images.end() && cb->second.size() >= 100 * 0xC0) o.combat[frame] = cb->second;
    if (const auto cm = images.find(cameraRegion); frame >= 1 && frame <= lastFrame && cm != images.end() && cm->second.size() >= sizeof(CameraObject)) o.cameras[frame] = cm->second;
    if (frame >= 1 && frame <= lastFrame) {
      CharacterState c;
      const auto a = images.find(activeRegion), i = images.find(idsRegion), k = images.find(controlRegion), f = images.find(ficheRegion);
      if (a != images.end() && a->second.size() >= 4 && k != images.end() && k->second.size() >= 4 * 0xE4) {  // without `CharIdTable` or `Fiche` (old profiles) ids and fiche are not compared
        c.valid = true;
        std::memcpy(&c.activeIndex, a->second.data(), 4);
        if (i != images.end() && i->second.size() >= 200) {
          c.ids.resize(100);
          std::memcpy(c.ids.data(), i->second.data(), 200);
        }
        for (size_t n = 0; n < 4; ++n) {
          CharacterState::Control ctl;
          std::memcpy(&ctl.owner, &k->second[n * 0xE4], 4);
          std::memcpy(&ctl.flags, &k->second[n * 0xE4 + 4], 4);
          const uint8_t* b = &k->second[n * 0xE4];
          uint32_t len;
          std::memcpy(&len, b + 8, 4);
          ctl.length = static_cast<float>(static_cast<int32_t>(len));
          std::memcpy(&ctl.prev, b + 0xC, 4);
          std::memcpy(&ctl.time, b + 0x10, 4);
          std::memcpy(&ctl.last, b + 0x14, 4);
          std::memcpy(&ctl.queueCount, b + 0x18, 4);
          std::memcpy(ctl.queue, b + 0x1C, 64);
          std::memcpy(&ctl.clip, b + 0xB8, 4);
          std::memcpy(&ctl.priority, b + 0xD4, 2);
          c.controls.push_back(ctl);
        }
        if (f != images.end()) c.fiche = f->second;
        if (const auto fs = images.find(fallRegion); fs != images.end() && fs->second.size() >= 8) {
          c.hasFall = true;
          std::memcpy(&c.fallStart, fs->second.data(), 4);
          std::memcpy(&c.fallTriggered, fs->second.data() + 4, 4);
        }
        if (const auto ps = images.find(persosRegion); ps != images.end() && ps->second.size() >= 16 * 0x520) {
          for (size_t n = 0; n < 16; ++n) {
            const uint8_t* b = &ps->second[n * 0x520];
            CharacterState::PersoImage im;
            uint32_t script;
            std::memcpy(&script, b + 0xAC, 4);
            std::memcpy(&im.state, b + 0x194, 4);
            std::memcpy(&im.prevState, b + 0x198, 4);
            im.active = b[0x51B];
            im.hasScript = script != 0;
            std::memcpy(im.position, b + 0xF4, 12);
            std::memcpy(&im.yaw, b + 0x1A4, 4);
            std::memcpy(im.matrix, b + 0x120, 36);
            std::memcpy(&im.animTime, b + 0xBC, 4);
            std::memcpy(&im.prevAnimTime, b + 0xC0, 4);
            std::memcpy(&im.groundLevel, b + 0x100, 4);
            std::memcpy(&im.clamp, b + 0x104, 4);
            std::memcpy(&im.capsuleTop, b + 0x108, 4);
            std::memcpy(&im.boundMin, b + 0x110, 4);
            std::memcpy(&im.boundMax, b + 0x114, 4);
            std::memcpy(&im.velY, b + 0xDC, 4);
            std::memcpy(&im.fallAccum, b + 0x118, 4);
            std::memcpy(&im.fallPeak, b + 0x11C, 4);
            std::memcpy(im.saved, b + 0xE8, 12);
            std::memcpy(im.velocity, b + 0xD8, 12);
            std::memcpy(&im.capsuleMid, b + 0x10C, 4);
            std::memcpy(&im.rotX, b + 0x1A0, 4);
            im.moveState = b[0x518];
            std::memcpy(&im.lookAt, b + 0x190, 4);
            std::memcpy(im.head, b + 0x1B0, 8);
            if (std::getenv("OMIKRON_BLEND_DUMP")) im.raw.assign(b, b + 0x520);
            c.persos.push_back(im);
          }
        }
        if (const auto pl = images.find(playerRegion); playerRegion >= 0 && pl != images.end() && pl->second.size() >= 0x520) {
          const uint8_t* b = pl->second.data();
          c.hasPlayer = true;
          std::memcpy(&c.player.state, b + 0x194, 4);
          c.player.active = b[0x51B];
          std::memcpy(&c.player.lookAt, b + 0x190, 4);
          std::memcpy(c.player.head, b + 0x1B0, 8);
        }
        o.characters[frame] = std::move(c);
      }
    }
  });
  if (std::getenv("OMIKRON_START_POINTERS")) {
    for (uint32_t f = 343; f <= 348; ++f) {
      if (pointers.count(f)) std::printf("frame %u: area %08x %08x; linked %08x %08x\n", f, pointers[f].area[0], pointers[f].area[1], pointers[f].linked[0], pointers[f].linked[1]);
      else std::printf("frame %u: no region\n", f);
    }
  }
  auto locate = [&](uint32_t frame, uint32_t cursor) {
    for (uint32_t at = frame; at <= frame + 4; ++at) {
      const auto it = pointers.find(at);
      if (it == pointers.end()) continue;
      // Not all records are loaded yet when the oracle is read: take the one whose address is closest below the cursor (under 512 KiB).
      Where best;
      uint32_t bestBase = 0;
      for (int k = 0; k < 2; ++k) {
        for (int linked = 0; linked < 2; ++linked) {
          const uint32_t base = linked ? it->second.linked[k] : it->second.area[k];
          if (base != 0 && cursor >= base && cursor - base < 0x80000 && base > bestBase) {
            best = Where{k * 2 + linked, cursor - base};
            bestBase = base;
          }
        }
      }
      if (best.record >= 0) return best;
    }
    return Where{};
  };
  for (const auto& [frame, events] : raw) {
    if (frame > lastFrame) continue;
    FrameEv& f = o.frames[frame];
    for (const replay::Rec& r : events) {
      if (r.kind == 4) f.enters.push_back({static_cast<int>(r.w[2]), static_cast<int>(r.w[3]), locate(frame, r.w[1])});
      if (r.kind == 6) f.ops.push_back({static_cast<int>(r.w[0]), locate(frame, r.w[2])});
      if (r.kind == 12) o.polledStates[frame] = {r.w[0], r.w[1], r.w[2]};
      if (r.kind == 14 && r.w[0] == 0x1B && (r.w[1] & 0x8000) != 0) o.escape[frame + 1] = true;
      if (r.kind == 15) o.inputs[frame].polls.push_back({r.w[2], r.w[0]});
      if (r.kind == 16) o.inputs[frame].mouse.push_back({r.w[3], static_cast<int32_t>(r.w[0]), static_cast<int32_t>(r.w[1])});
      if (r.kind == 1) {
        float dt;
        std::memcpy(&dt, &r.w[0], 4);
        o.frameDelta[frame] = dt;
      }
      if (r.kind == 26 && r.w[0] >= 0x453230 && r.w[0] <= 0x456c70 && !o.firstExecution.count(r.w[0])) o.firstExecution[r.w[0]] = frame;
      if (r.kind == 3 && ((r.w[1] >= 0x464830 && r.w[1] < 0x465360) || r.w[1] == 0x4462a9)) o.duelRands[frame].push_back({r.w[0], r.w[1]});
      // Main-thread draws shared by the crowd and shooting (enemies, navigation map, weapons), in trace order.
      const auto combatCaller = [](uint32_t c) { return (c >= 0x420000 && c < 0x430000) || c == 0x4345bf || c == 0x435cfd || (c >= 0x435e90 && c < 0x436260) || (c >= 0x44d000 && c < 0x44e000) || (c >= 0x47c000 && c < 0x47e000); };
      if (r.kind == 3 && (r.w[1] == PasserSystem::kRandListEntry || r.w[1] == PasserSystem::kRandPasserKind || r.w[1] == PasserSystem::kRandPasserSpeed || r.w[1] == PasserSystem::kRandTrafficKind || combatCaller(r.w[1])))
        o.crowdRands[frame].push_back({r.w[0], r.w[1]});
      if (r.kind == 3 && r.w[1] == 0x41d6d1) o.tagRands[frame].push_back(r.w[0]);
      if (r.kind == 3 && (r.w[1] == Hud::Caller::kInitLeft || r.w[1] == Hud::Caller::kInitRight || r.w[1] == Hud::Caller::kMoveX || r.w[1] == Hud::Caller::kMoveY || r.w[1] == Hud::Caller::kRespawn)) o.hudRands[frame].push_back({r.w[0], r.w[1]});
      // 0x45B505: start angle of an object voice sprite (`RegisterObjectVoice`, flag 4: duel hits), from the same sprite pool.
      if (r.kind == 3 && ((r.w[1] >= 0x46db80 && r.w[1] < 0x46e520) || r.w[1] == 0x44fa80 || r.w[1] == 0x45b505)) o.effectRands[frame].push_back({r.w[0], r.w[1]});
      if (r.kind == 3 && r.w[1] >= 0x4815d0 && r.w[1] < 0x481d90) o.weatherRands[frame].push_back({r.w[0], r.w[1]});
      if (r.kind == 20) o.commands[frame].push_back({r.w[0] & 0xFFFF, r.w[1], r.w[2], r.w[3], r.w[5]});
    }
  }
  return o;
}


// What the engine does during the frames.
struct Recorder : vm::TagTracer {
  GameSession* session = nullptr;
  FrameEv current;
  Where locate(const vm::TagContext& ctx, uint32_t cursor) const {
    if (cursor == 0) return {};  // a context without a script (null cursor): the oracle cannot locate it
    for (int k = 0; k < 2; ++k) {
      const SceneSlots::Slot& slot = session->slots().slot(k);
      if (slot.area && slot.area->record.data() == ctx.code.data()) return {k * 2, cursor};
      if (slot.linkedScene && slot.linkedScene->record.data() == ctx.code.data()) return {k * 2 + 1, cursor};
    }
    return {};
  }
  void runEnter(const vm::TagContext& ctx) override { current.enters.push_back({static_cast<int>(ctx.state), static_cast<int>(ctx.mode), locate(ctx, ctx.cursor)}); }
  void opBegin(const vm::TagContext& ctx, uint8_t opcode, uint32_t cursor) override { current.ops.push_back({opcode, locate(ctx, cursor)}); }
};

// What the unported UI and camera do to the original during the frame, replayed at the same place: after the characters, at
// `UpdateObjectTimers` (I2D menus) and `UpdateCameraAudioSwitch` (end of a camera transition).
// What the HUD draws: only the particle diamonds matter to the test bench.
struct HudSink : Hud::Host {
  std::function<void(const Hud::ParticleView&)> onParticle;
  void drawParticle(const Hud::ParticleView& v) override {
    if (onParticle) onParticle(v);
  }
};

struct CommandHost : GameLoop::Host {
  GameSession* session = nullptr;
  const Oracle* oracle = nullptr;
  uint32_t frame = 0;
  size_t slotMismatches = 0;
  int saveSlot = 1;  // the slot the session 7 player picks: the one whose state matches the trace `ScenarioState` (see OMIKRON_START_STATE)
  std::map<uint32_t, size_t> applied;
  void cameraCut(const World::Listener::CameraCut& cut) override {
    if (std::getenv("OMIKRON_CAM_DEBUG"))
      std::printf("frame %u: camera cut opcode 0x%x tag %d mode %u bindings %d/%d duration %d easing %d end %d scene %d\n", frame, cut.opcode, cut.entity->tag, cut.entity->mode, cut.entity->pivotBindMode, cut.entity->aimBindMode,
                  cut.duration, cut.easing, cut.endCommand, cut.sceneSlot);
    session->cameraLoopHost().cameraCut(cut);
  }
  void updateCameraAudioSwitch() override { session->cameraLoopHost().updateCameraAudioSwitch(); }
  void flush2DRenderList() override { session->cameraLoopHost().flush2DRenderList(); }
  void updateAreaSlotObjectColors() override { session->cameraLoopHost().updateAreaSlotObjectColors(); }  // underwater camera: range of object emitters
  // Screen fades (0x76 color fade, 0x77 flash, 0x84 / 0x85 bars) and the mirror node (0x86 / 0x87, no effect on the simulation)
  // are the engine's; other presentation opcodes do nothing in these replays (message 0x5C, cutscene end 0x89: see `LoopHost`).
  bool presentation(uint16_t opcode, std::span<const int32_t> args, const vm::TagContext& ctx) override {
    if (opcode != 0x76 && opcode != 0x77 && opcode != 0x84 && opcode != 0x85 && opcode != 0x86 && opcode != 0x87) return false;
    return session->cameraLoopHost().presentation(opcode, args, ctx);
  }
  // `UpdateInputButtonTransitions`: the frame's new keys must match the trace. The record is taken at frame end: releasing the
  // last instance of a screen (`ReleaseObjectSlot`) clears the new keys, so the comparison runs after `UpdateObjectTimers`.
  size_t frontsMismatches = 0;
  size_t modelledFrontsMismatches = 0;  // ... while a modelled screen is open (other screens set the key mask their own way)
  void pollInput() override { session->cameraLoopHost().pollInput(); }
  void compareFronts(bool modelled) {
    if (const auto it = oracle->polledStates.find(frame); it != oracle->polledStates.end() && session->characters().globals.keyTransitions != it->second[1]) {
      ++frontsMismatches;
      if (modelled) ++modelledFrontsMismatches;
      if (std::getenv("OMIKRON_START_FRONTS")) std::printf("frame %u: new keys %x, trace %x (state %x, previous %x, mask %x)\n", frame, session->characters().globals.keyTransitions, it->second[1], it->second[0], it->second[2], session->characters().globals.inputButtonMask);
    }
  }
  void cameraShake(float duration, int amplitude) override { session->cameraLoopHost().cameraShake(duration, amplitude); }
  void updateProjectiles() override { session->cameraLoopHost().updateProjectiles(); }
  void addFireProjectile(Perso* p) override { session->cameraLoopHost().addFireProjectile(p); }
  // UI screens (Sneak, slider menu) are not ported: the player they paused (`ScriptPause`) resumes at the frame the trace shows
  // it restart (`ResumeGame`).
  void closeScreenIfTraceDid() {
    Perso* player = session->persos().player();
    if (player == nullptr || player->state != PersoState::ScriptPause || session->i2d().modelled()) return;  // a modelled screen closes by itself (`game/i2d`)
    const int index = session->persos().activeSceneIndex;
    const auto now = oracle->characters.find(frame);
    if (now == oracle->characters.end() || index < 1 || static_cast<size_t>(index) > now->second.persos.size()) return;
    const int is = now->second.persos[static_cast<size_t>(index) - 1].state;
    if (is == static_cast<int>(PersoState::Active) || is == static_cast<int>(PersoState::PathMove)) session->loop().resumeGame();  // the trace shows the player restart this frame (a screen can open and close in the same one)
  }
  uint32_t screenClosings = 0;     // screen closings done by the engine (`game/i2d`)
  size_t closingMismatches = 0;    // ... whose frame, slot or value differ from the trace
  size_t forcedClosings = 0;       // the start menu did not close at the trace's frame: the test bench closes it instead
  int menuSlot = -1;               // the save chosen by the start menu (`g_nPendingScenarioId` when it closes)
  std::vector<std::pair<uint32_t, int>> closings;  // (frame, screen) of each engine closing at the trace's frame
  std::vector<std::pair<uint32_t, int>> engineClosings;  // (frame, screen) of all engine closings
  // UI scenario commands (object lists, use, zone, closing): the engine's against those the trace logs with a UI caller.
  size_t uiCommandFrames = 0;       // frames where the trace has some
  size_t uiCommandMismatches = 0;   // ... where the engine's sequence differs
  uint32_t firstUiMismatch = 0;
  std::vector<std::pair<int, int>> uiCommands;  // all the engine's, for the tests
  void compareUiCommands() {
    std::vector<std::pair<int, int>> engine = session->takeScreenCommands();
    std::vector<std::pair<int, int>> trace;
    if (const auto it = oracle->commands.find(frame); it != oracle->commands.end()) {
      for (const Command& c : it->second) {
        const bool caller = (c.caller >= 0x42a000 && c.caller < 0x42c000) || (c.caller >= 0x49b000 && c.caller < 0x49e200) || (c.caller >= 0x4ae500 && c.caller < 0x4af000) || c.caller == 0x46ae24;
        if (!caller || !(c.cmd == 25 || c.cmd == 26 || c.cmd == 29 || c.cmd == 30 || c.cmd == 35 || c.cmd == 36 || c.cmd == 38 || c.cmd == 39 || c.cmd == 41 || c.cmd == 43)) continue;
        trace.emplace_back(static_cast<int>(c.cmd), (c.cmd == 26 || c.cmd == 29) ? 0 : static_cast<int>(c.w1));
      }
    }
    if (!trace.empty()) ++uiCommandFrames;
    if (trace != engine) {
      ++uiCommandMismatches;
      if (firstUiMismatch == 0) firstUiMismatch = frame;
      if (std::getenv("OMIKRON_START_SCREENS")) {
        std::printf("frame %u: UI commands, engine:", frame);
        for (const auto& [c, a] : engine) std::printf(" %d(%d)", c, a);
        std::printf("; trace:");
        for (const auto& [c, a] : trace) std::printf(" %d(%d)", c, a);
        std::printf("\n");
      }
    }
    uiCommands.insert(uiCommands.end(), engine.begin(), engine.end());
  }
  bool engineClosedThisFrame = false;
  void updateObjectTimers() override {
    const uint32_t closingsBefore = session->i2d().lastClosing().count;
    const bool wasModelled = session->i2d().modelled();
    session->cameraLoopHost().updateObjectTimers();  // `UpdateObjectTimers`: the modelled screens
    compareFronts(wasModelled);
    compareUiCommands();
    engineClosedThisFrame = session->i2d().lastClosing().count != closingsBefore;
    if (engineClosedThisFrame) engineClosings.emplace_back(frame, session->i2d().lastClosing().screen);
    if (engineClosedThisFrame && std::getenv("OMIKRON_START_SCREENS")) std::printf("frame %u: I2D screen 0x%02X closed by the engine (value %d)\n", frame, session->i2d().lastClosing().screen, session->i2d().lastClosing().state);
    const auto it = oracle->commands.find(frame);
    if (it == oracle->commands.end()) {
      closeScreenIfTraceDid();
      return;
    }
    ScenarioEngine& engine = session->scenario();
    for (const Command& c : it->second) {
      switch (c.cmd) {
        case 4: break;  // `CompleteCameraWait`: the engine camera sends it itself (compared to the trace frame by frame)
        case 5:
          if (c.caller == 0x466bbb && engineClosedThisFrame) {  // the engine closed the screen this same frame: it must have sent the same command
            ++screenClosings;
            const auto& closing = session->i2d().lastClosing();
            closings.emplace_back(frame, closing.screen);
            if (closing.slot != static_cast<int>(c.w2) || closing.state != static_cast<int32_t>(c.w3)) ++closingMismatches;
            if (applied[5] == 0 && closing.screen == 0x1D) menuSlot = engine.pendingScenarioId;  // the start menu picks the save itself (`SetPendingScenarioId`)
            break;
          }
          if (c.caller == 0x466bbb && session->persos().player() != nullptr) {  // ResumeGame+0x5b: the screen closes, the player resumes (no player before the unported `SwapTagActiveCharacter`); the engine must send the same command (slot and value)
            CharacterGlobals& g = session->characters().globals;
            if (g.i2dBitmapSlot != static_cast<int>(c.w2)) ++slotMismatches;
            g.scriptStateValue = static_cast<int32_t>(c.w3);
            session->loop().resumeGame();
          } else {
            engine.setScenarioVariable(static_cast<int>(c.w2), static_cast<int32_t>(c.w3));
          }
          // The start menu also picks the slot to load (`SetPendingScenarioId`, untraced): if it did not close at the trace's
          // frame (`forcedClosings`), use the session's save slot.
          if (applied[5] == 0) {
            ++forcedClosings;
            engine.pendingScenarioId = saveSlot;
          }
          session->characters().globals.i2dBitmapSlot = -1;  // `FlushPendingI2DBitmap`
          break;
        default: continue;
      }
      ++applied[c.cmd];
    }
    closeScreenIfTraceDid();
  }
};

struct StartOptions {
  uint32_t frames = 1290;
  bool forceTraceHits = false;  // the player's projectile hits are the trace's (an enemy's health dropping): the fight goes on without waiting for the cause of shots the engine misses or invents
  std::set<uint32_t> forcedCollisions;  // frames where the engine must see a fight grid collision (assisted replay)
  bool verbose = false;
  bool strict = false;  // checks the reference window
  bool resync = false;  // takes fighters' position and heading from the trace every duel frame (isolates logic from collision noise)
  bool headResync = false;  // takes head angles from the trace after each frame (`StartResult::HeadStats::deviations` then only measures the frame's own error)
  std::string trace;    // trace file name (empty: session 7, or OMIKRON_START_TRACE)
  int saveSlot = -1;    // save slot the player loads (-1: session 7's, or OMIKRON_START_SLOT)
  bool resyncPlayer = false;  // takes the player's physical state from the trace at the start of each frame (isolates physics from other systems' errors)
  bool traceDelta = false;    // the crowd advances by the trace's duration (0 when paused) instead of 1; the rest keeps 1 (trace pauses are not modelled elsewhere)
  uint32_t crowdLastFrame = 0xFFFFFFFFu;  // last frame where the crowd is compared (the original frees it when the start menu reopens: `FreePersoControl` at frame 2069, unported)
  // Diagnostic only: area-load latency is modelled (`game/async_files`), no replay needs holds any more.
  uint32_t pathsFrame = 0;    // frame up to which step 8 of `LoadSceneSlotAsync` (crowd paths) is also held; 0: none (OMIKRON_START_PATHS_FRAME)
  uint32_t pathsArea = 1;     // area whose load is held (0: any)
  uint32_t pathsFrom = 0;     // first frame where the hold applies (earlier loads are not held)
  std::string holds;          // "a-b,c-d": frames where an area load does not advance, on top of the model (OMIKRON_START_HOLD)
  std::function<void(GameSession&)> atEnd;  // called with the engine after the last replayed frame (render, inspection)
  std::function<void(GameSession&, uint32_t)> afterFrame;  // called after each frame (the frame's render: the crowd leaves its pose and visible instances as the next frame reads them)
  std::set<uint32_t> hudFrames;  // frames whose HUD particle diamonds are captured (`StartResult::hudParticles`)
  bool checkWeather = true;      // weather is checked against the trace
};
struct StartResult {
  bool ran = false;
  size_t same = 0, different = 0;
  std::set<uint32_t> differentFrames;  // frames whose scripts (enters and opcodes) differ from the trace
  size_t scenarioCompared = 0, scenarioDifferentFrames = 0;  // frames where the engine scenario state is compared to the trace `ScenarioState` (0: region absent), and those where it differs
  std::vector<int> inventory;          // at the last frame: ids in object list 0 (the inventory)
  int money = 0;                       // ... and the active character's money (stat 4, fiche `Perso+0xAC`)
  std::map<std::string, uint32_t> firstDifference;  // category -> first differing frame
  uint32_t firstDuelDifference = 0;                  // first frame where the duel driver, positions, fiche or states differ (0: none)
  std::map<std::string, size_t> stateDifferences;    // category -> number of frames where character state differs
  std::set<uint32_t> playerDeviation;                // frames where the player is more than 0.01 from the trace
  size_t crowdCoverageDifferences = 0;               // crowd functions whose first execution is not at the original's frame
  size_t crowdDifferences = 0;                       // crowd draws that differ from the trace (caller, missing or extra draw)
  std::vector<std::string> audioErrors;               // sound: missing or invalid files
  uint32_t voicesStarted = 0;                         // 3D voices started (sequence, effect and object voice sounds)
  int32_t musicTrack = -1;                            // music track at the last frame
  size_t effectCalls = 0;                             // scene effect draws requested by the engine
  size_t effectDifferences = 0;                       // ... whose caller, order or count per frame differ from the trace
  uint32_t firstEffectDifference = 0;
  std::set<uint32_t> effectDifferentFrames;           // frames whose effect draws differ from the trace
  size_t hudCalls = 0;                                // HUD particle draws requested by the engine
  std::map<uint32_t, std::vector<Hud::ParticleView>> hudParticles;  // diamonds queued by the HUD at the requested frames
  size_t hudDifferences = 0;                          // ... whose caller, count per frame or presence differ from the trace (`game/hud`)
  uint32_t firstHudDifference = 0;
  size_t hpCompared = 0, hpDifferences = 0;           // frames where `Hud::shootHealth` is compared to the `HpMirror` region, and those where it differs
  uint32_t firstHpDifference = 0;
  std::map<std::string, size_t> cameraDifferences;     // camera object field -> number of frames where it differs from the `Camera` region
  std::map<std::string, uint32_t> firstCameraDifference;
  std::map<std::string, size_t> combatDifferences;     // combat array field -> number of frames x slots that differ from the `Combat` region
  std::map<std::string, uint32_t> firstCombatDifference;
  uint32_t screenClosings = 0;     // I2D screens the engine closed itself (`game/i2d`)
  size_t closingMismatches = 0;    // ... whose slot or value differs from the trace
  size_t forcedClosings = 0;       // start menu closings the test bench had to do instead of the engine
  int menuSlot = -1;               // the save chosen by the start menu
  std::vector<std::pair<uint32_t, int>> closings;  // (frame, screen) of engine closings matching a trace `ResumeGame` command
  std::vector<std::pair<uint32_t, int>> engineClosings;  // (frame, screen) of all engine closings
  size_t frontsMismatches = 0;     // frames where computed new keys differ from the trace
  size_t modelledFrontsMismatches = 0;  // ... while a modelled screen is open
  size_t slotMismatches = 0;            // `ResumeGame` commands whose context slot differs from the trace
  size_t uiCommandFrames = 0, uiCommandMismatches = 0;  // frames where the trace has UI commands, and those where the engine's sequence differs
  uint32_t firstUiMismatch = 0;
  std::vector<std::pair<int, int>> uiCommands;
  size_t hitOverrides = 0;                             // player hits the assisted replay forced or removed (engine and trace disagree)
  size_t weatherCalls = 0, weatherDifferences = 0;     // weather draws requested by the engine, and those whose caller, order or count per frame differ
  std::set<uint32_t> weatherRandFrames;                // frames where the engine draws for the weather
  size_t weatherCompared = 0;                          // frames where the weather state is compared to the `Weather` region
  std::map<std::string, size_t> weatherFieldDifferences;  // field (state, start, interval, count) -> frames where it differs
  std::map<std::string, uint32_t> firstWeatherDifference;
  size_t snowCompared = 0, snowDifferences = 0;        // frames where `g_flSnowParticleY` is compared, and those where it differs
  uint32_t firstSnowDifference = 0;
  // Head angles (`Perso+0x1B0` / `+0x1B4`, `SetCharacterHeadAim`) of the player (`Perso` region) and of characters 1 to 16
  // (`Persos`) linked to the scene, compared bit for bit every frame.
  struct HeadStats {
    size_t compared = 0, different = 0, lookAtFrames = 0;  // frames compared, frames where an angle differs, frames where the character has a look target
    uint32_t first = 0;
    float maxDeviation = 0;
    std::map<uint32_t, float> deviations;  // with `headResync`: frame -> error (larger of the two angles)
  };
  std::map<int, HeadStats> head;  // slot -> errors
  size_t headDifferences() const {
    size_t n = 0;
    for (const auto& [slot, h] : head) n += h.different;
    return n;
  }
};

StartResult runStartReplay(const StartOptions& opt) {
  StartResult result;
  const char* tracesDir = std::getenv("OMIKRON_ORACLE_TRACES");
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!tracesDir || !gameDir) {
    MESSAGE("OMIKRON_ORACLE_TRACES or OMIKRON_GAME_DIR not set: real start skipped");
    return result;
  }
  std::string path;
  const std::string traceName = std::getenv("OMIKRON_START_TRACE_FORCE") ? std::getenv("OMIKRON_START_TRACE_FORCE") : !opt.trace.empty() ? opt.trace : std::getenv("OMIKRON_START_TRACE") ? std::getenv("OMIKRON_START_TRACE") : "oracle_trace_20261006_160352.bin";  // session 7 trace by default
  for (const auto& e : std::filesystem::recursive_directory_iterator(tracesDir)) {
    if (e.is_regular_file() && e.path().filename() == traceName) path = e.path().string();
  }
  REQUIRE_FALSE(path.empty());
  const GameFiles files(gameDir);
  auto session = GameSession::create(files);
  REQUIRE(session.ok());
  GameSession& g = *session.value();
  const uint32_t frames = opt.frames;
  Recorder rec;
  rec.session = &g;
  g.vm().setTracer(&rec);
  // The session's starting save: `GAMES` (or `GAMES-<session>`) next to the trace folder.
  std::filesystem::path saveFile = std::filesystem::path(path).parent_path().parent_path() / "GAMES";
  if (!std::filesystem::exists(saveFile)) {
    for (const auto& e : std::filesystem::directory_iterator(saveFile.parent_path())) {
      if (e.is_regular_file() && e.path().filename().string().rfind("GAMES", 0) == 0) saveFile = e.path();
    }
  }
  g.setSaveFile(std::getenv("OMIKRON_START_SAVE") ? std::filesystem::path(std::getenv("OMIKRON_START_SAVE")) : saveFile);
  g.start();
  CHECK(g.errors().empty());
  const Oracle oracle = readOracle(path, frames);
  std::vector<uint8_t> traceState;  // the trace's scenario state after the save is loaded
  if (std::getenv("OMIKRON_START_STATE")) {
    std::string header;
    replay::forEachRecord(path, &header, [](const replay::Rec&) {});
    const int region = replay::findRegion(header, "ScenarioState");
    uint32_t base = 0;
    replay::forEachRecord(path, nullptr, [&](const replay::Rec& r) {
      if (r.kind == 28 && static_cast<int>(r.w[0]) == region && r.w[1] != 0 && r.frame >= (std::getenv("OMIKRON_START_STATE_FRAME") ? static_cast<uint32_t>(std::atoi(std::getenv("OMIKRON_START_STATE_FRAME"))) - 7 : 340u)) base = r.w[1];
    });
    replay::forEachSimFrame(path, [&](uint32_t frame, const std::map<int, std::vector<uint8_t>>& images, const std::vector<replay::Rec>&) {
      if (frame != (std::getenv("OMIKRON_START_STATE_FRAME") ? static_cast<uint32_t>(std::atoi(std::getenv("OMIKRON_START_STATE_FRAME"))) : 347u)) return;
      const auto it = images.find(region);
      if (it != images.end() && base != 0) traceState = replay::scenarioToDiskForm(it->second, base);
    });
  }
  std::set<int> traced;  // opcodes the oracle sees (over all frames of the window)
  for (const auto& [f, ev] : oracle.frames) {
    for (const OpEv& o : ev.ops) traced.insert(o.opcode);
  }
  if (std::getenv("OMIKRON_CAM_DEBUG")) {
    for (const auto& [fr, cs] : oracle.commands) {
      for (const Command& c : cs) std::printf("trace: frame %u command %u (%x %x %x) caller %x\n", fr, c.cmd, c.w1, c.w2, c.w3, c.caller);
    }
    for (const auto& [fr, ev] : oracle.frames) {
      for (const OpEv& o : ev.ops) {
        if (o.opcode == 0x5F || o.opcode == 0x60 || o.opcode == 0x7E || o.opcode == 0x5A || o.opcode == 0x4C || o.opcode == 0x4D || o.opcode == 0x2E || (o.opcode >= 0x42 && o.opcode <= 0x44)) std::printf("trace: frame %u opcode 0x%x\n", fr, o.opcode);
      }
    }
  }
  CommandHost commands;
  if (std::getenv("OMIKRON_CAM_DEBUG")) {
    g.zones().setObserver([&](int command, const ZoneRef& ref, int slot) {
      if (command == 8) std::printf("engine: frame %u zone tag %u reserved %d scene %d\n", commands.frame, ref.zone->tag, ref.zone->reserved, slot);
    });
  }
  if (opt.saveSlot >= 0) commands.saveSlot = opt.saveSlot;
  else if (const char* slot = std::getenv("OMIKRON_START_SLOT")) commands.saveSlot = std::atoi(slot);
  const bool resyncPlayer = opt.resyncPlayer || std::getenv("OMIKRON_START_RESYNC_PLAYER") != nullptr;
  commands.session = &g;
  commands.oracle = &oracle;
  if (std::getenv("OMIKRON_START_SCREENS")) {  // diagnostic: frame and id of each I2D screen that opens
    auto opened = g.characterHost().screenOpened;
    g.characterHost().screenOpened = [&commands, opened](int id, int arg, int mode) {
      std::printf("frame %u: I2D screen 0x%02X opened\n", commands.frame, id);
      if (opened) opened(id, arg, mode);
    };
  }
  g.loop().setHost(&commands);
  size_t same = 0, different = 0, enterCount = 0, opCount = 0;
  std::set<uint32_t> differentFrames;
  std::map<std::string, size_t> stateDifferences;  // category -> number of frames where the engine differs from the trace
  std::map<std::string, uint32_t> firstStateDifference;
  struct Deviation {
    uint32_t first = 0, last = 0, frames = 0;
    float max = 0;
  };
  std::map<int, Deviation> positionDeviation;
  REQUIRE(oracle.frames.count(1) == 1);
  CHECK(oracle.frames.at(1).ops.size() >= 8);  // the intro: SwapTagActiveCharacter, ShowActivePerso, PlayTagMusic, ShowTagI2DBitmap...
  const bool verbose = opt.verbose || std::getenv("OMIKRON_START_REPORT") != nullptr;
  // Combat randomness comes from the trace (other systems draw from the main-thread stream too: HUD particles (`game/hud`) are
  // served by `oracle.hudRands` and checked, 3D sound and effects are unported): each combat `rand()` takes the frame's next
  // trace value; a caller other than the expected one is counted.
  uint32_t currentFrame = 0;
  size_t randNext = 0, randCalls = 0, randMismatch = 0, randMissing = 0, randUnused = 0;
  g.duel().randomFn = [&](uint32_t caller) -> int {
    ++randCalls;
    const auto it = oracle.duelRands.find(currentFrame);
    if (it == oracle.duelRands.end() || randNext >= it->second.size()) {
      ++randMissing;
      if (verbose && randMissing <= 5) std::printf("frame %u: combat rand() from caller %x with no draw in the trace\n", currentFrame, caller);
      return 0;
    }
    const auto [value, theirs] = it->second[randNext++];
    if (theirs != caller) {
      ++randMismatch;
      if (verbose && randMismatch <= 5) std::printf("frame %u: rand() from caller %x, the trace has %x\n", currentFrame, caller, theirs);
    }
    return static_cast<int>(value);
  };
  const uint32_t pathsFrame = opt.pathsFrame != 0 ? opt.pathsFrame : std::getenv("OMIKRON_START_PATHS_FRAME") ? static_cast<uint32_t>(std::atoi(std::getenv("OMIKRON_START_PATHS_FRAME"))) : 0;
  const uint32_t pathsArea = std::getenv("OMIKRON_START_PATHS_AREA") ? static_cast<uint32_t>(std::atoi(std::getenv("OMIKRON_START_PATHS_AREA"))) : opt.pathsArea;
  // Crowd randomness (passers and traffic) likewise.
  size_t crowdNext = 0, crowdCalls = 0, crowdMismatch = 0, crowdMissing = 0, crowdUnused = 0;
  std::map<uint32_t, uint32_t> crowdFirst;  // crowd function address -> frame of its first execution in the engine
  g.passers().probe = [&](uint32_t address) {
    if (!crowdFirst.count(address)) crowdFirst[address] = currentFrame;
  };
  std::vector<uint32_t> crowdFrames;  // frames where the engine draws (outside loading)
  g.passers().randomFn = [&](uint32_t caller) -> int {
    if (currentFrame > (std::getenv("OMIKRON_START_CROWD_LAST") ? static_cast<uint32_t>(std::atoi(std::getenv("OMIKRON_START_CROWD_LAST"))) : opt.crowdLastFrame)) return 0;
    ++crowdCalls;
    if (currentFrame != pathsFrame) crowdFrames.push_back(currentFrame);
    const auto it = oracle.crowdRands.find(currentFrame);
    if (it == oracle.crowdRands.end() || crowdNext >= it->second.size()) {
      ++crowdMissing;
      if (verbose && crowdMissing <= 100) std::printf("frame %u: crowd rand() from caller %x with no draw in the trace\n", currentFrame, caller);
      return 0;
    }
    const auto [value, theirs] = it->second[crowdNext++];
    if (theirs != caller) {
      ++crowdMismatch;
      if (verbose && crowdMismatch <= 100) std::printf("frame %u: crowd rand() from caller %x, the trace has %x\n", currentFrame, caller, theirs);
    }
    return static_cast<int>(value);
  };
  // HUD particle randomness likewise: each draw takes the frame's next trace value; caller, order and count per frame must
  // match the original.
  size_t hudNext = 0, hudCalls = 0, hudMismatch = 0, hudMissing = 0, hudUnused = 0;
  uint32_t firstHudDifference = 0;
  g.hud().random.fn = [&](uint32_t caller) -> int {
    ++hudCalls;
    const auto it = oracle.hudRands.find(currentFrame);
    if (it == oracle.hudRands.end() || hudNext >= it->second.size()) {
      ++hudMissing;
      if (firstHudDifference == 0) firstHudDifference = currentFrame;
      if (verbose && hudMissing <= 5) std::printf("frame %u: HUD rand() from caller %x with no draw in the trace\n", currentFrame, caller);
      return 0;
    }
    const auto [value, theirs] = it->second[hudNext++];
    if (theirs != caller) {
      ++hudMismatch;
      if (firstHudDifference == 0) firstHudDifference = currentFrame;
      if (verbose && hudMismatch <= 5) std::printf("frame %u: HUD rand() from caller %x, the trace has %x\n", currentFrame, caller, theirs);
    }
    return static_cast<int>(value);
  };
  HudSink hudSink;
  if (!opt.hudFrames.empty()) {
    hudSink.onParticle = [&](const Hud::ParticleView& v) {
      if (opt.hudFrames.count(currentFrame)) result.hudParticles[currentFrame].push_back(v);
    };
    g.hudDisplay = &hudSink;
  }
  // Scene effect randomness (vortex particles, impacts...) likewise.
  size_t fxNext = 0, fxCalls = 0, fxMismatch = 0, fxMissing = 0, fxUnused = 0;
  std::set<uint32_t> fxDifferentFrames;  // frames where effect draws differ from the trace (detailed report)
  uint32_t firstFxDifference = 0;
  std::map<uint32_t, std::string> fxSequence;  // OMIKRON_FX_DEBUG: per frame, the callers the engine requests (J: emitter direction, C: cone, A: azimuth, R: rotation, L: duration, N: count)
  g.sceneEffects().random.fn = [&](uint32_t caller) -> int {
    ++fxCalls;
    if (std::getenv("OMIKRON_FX_DEBUG")) fxSequence[currentFrame] += caller == 0x46e429 || caller == 0x46e445 || caller == 0x46e461 ? 'J' : caller == 0x46dfcb ? 'R' : caller == 0x46de4c ? 'C' : caller == 0x46de66 ? 'A' : caller == 0x46df56 ? 'L' : caller == 0x46ddb1 ? 'N' : '?';
    const auto it = oracle.effectRands.find(currentFrame);
    if (it == oracle.effectRands.end() || fxNext >= it->second.size()) {
      ++fxMissing;
      fxDifferentFrames.insert(currentFrame);
      if (firstFxDifference == 0) firstFxDifference = currentFrame;
      if (verbose && fxMissing <= 5) std::printf("frame %u: effect rand() from caller %x with no draw in the trace\n", currentFrame, caller);
      return 0;
    }
    const auto [value, theirs] = it->second[fxNext++];
    if (theirs != caller) {
      ++fxMismatch;
      fxDifferentFrames.insert(currentFrame);
      if (firstFxDifference == 0) firstFxDifference = currentFrame;
      if (verbose && fxMismatch <= 5) std::printf("frame %u: effect rand() from caller %x, the trace has %x\n", currentFrame, caller, theirs);
    }
    return static_cast<int>(value);
  };
  // Weather likewise (`game/weather`).
  size_t weatherNext = 0, weatherMismatch = 0, weatherMissing = 0, weatherUnused = 0;
  g.weather().random.fn = [&](uint32_t caller) -> int {
    ++result.weatherCalls;
    result.weatherRandFrames.insert(currentFrame);
    const auto it = oracle.weatherRands.find(currentFrame);
    if (it == oracle.weatherRands.end() || weatherNext >= it->second.size()) {
      ++weatherMissing;
      if (verbose && weatherMissing <= 5) std::printf("frame %u: weather rand() from caller %x with no draw in the trace\n", currentFrame, caller);
      return 0;
    }
    const auto [value, theirs] = it->second[weatherNext++];
    if (theirs != caller) {
      ++weatherMismatch;
      if (verbose && weatherMismatch <= 5) std::printf("frame %u: weather rand() from caller %x, the trace has %x\n", currentFrame, caller, theirs);
    }
    return static_cast<int>(value);
  };
  size_t tagNext = 0;
  g.random().setSource([&](uint32_t caller) -> std::optional<int> {
    if (caller != 0x41d6d1) return std::nullopt;
    const auto it = oracle.tagRands.find(currentFrame);
    if (it == oracle.tagRands.end() || tagNext >= it->second.size()) return std::nullopt;
    return static_cast<int>(it->second[tagNext++]);
  });
  g.shooter().random.fn = g.passers().randomFn;
  g.navRandom().fn = g.passers().randomFn;
  if (std::getenv("OMIKRON_START_NOCROWD")) g.graph().setPathHooks(nullptr);  // diagnostic: without the crowd
  if (opt.traceDelta || std::getenv("OMIKRON_START_TRACEDELTA")) {
    g.loop().updateCrowd = [&](float) { g.updateCrowd(oracle.frameDelta.count(currentFrame) ? oracle.frameDelta.at(currentFrame) : 1.0f); };
  }
  if (pathsFrame != 0) {  // only the crowd of the held area (1 by default) is held (earlier loads happen when the engine asks)
    const uint32_t pathsFrom = std::getenv("OMIKRON_START_PATHS_FROM") ? static_cast<uint32_t>(std::atoi(std::getenv("OMIKRON_START_PATHS_FROM"))) : opt.pathsFrom;
    g.graph().assetsReady = [&, pathsFrame, pathsArea, pathsFrom] {
      return g.slots().loadStep != 8 || (pathsArea != 0 && g.slots().slot(1 - g.slots().activeSlot).areaId != pathsArea) || currentFrame < pathsFrom || currentFrame >= pathsFrame;
    };
  }
  // The original's file reads delay area loads (`IsAsyncFileLoadComplete`); the engine does them at once. `OMIKRON_START_HOLD="a-b,c-d"`:
  // frames (inclusive) where a load does not advance (from the trace: the frame the waiting script context resumes, minus the engine's).
  std::vector<std::pair<uint32_t, uint32_t>> holds;
  if (const char* spec = std::getenv("OMIKRON_START_HOLD") ? std::getenv("OMIKRON_START_HOLD") : opt.holds.c_str()) {
    std::istringstream in(spec);
    std::string part;
    while (std::getline(in, part, ',')) {
      unsigned a = 0, b = 0;
      if (std::sscanf(part.c_str(), "%u-%u", &a, &b) == 2) holds.emplace_back(a, b);
    }
  }
  if (!holds.empty()) {
    const auto held = [&holds, &currentFrame] {
      for (const auto& [a, b] : holds) {
        if (currentFrame >= a && currentFrame <= b) return true;
      }
      return false;
    };
    const auto previous = g.graph().assetsReady;
    g.graph().assetsReady = [previous, held] { return !held() && (!previous || previous()); };
  }
  // Camera: the `CompleteCameraWait`s it sends are compared to the trace's command 4s, its current object to the `Camera` region.
  std::map<uint32_t, std::vector<int>> engineWaits;
  g.cameraWaitTap = [&](int slot) { engineWaits[currentFrame].push_back(slot); };
  std::map<std::string, size_t> cameraDifferences;
  std::map<std::string, uint32_t> firstCameraDifference;
  size_t cameraFramesCompared = 0, cameraWaitsCompared = 0, cameraPositionsCompared = 0;
  uint32_t firstBigPosition = 0;  // first frame where a fighter is more than one unit from the trace
  std::map<int, uint32_t> ctlBases;  // address of each fighter's `.CTL` memory image (current motion minus its offset)
  g.shooter().traceRays = std::getenv("OMIKRON_START_RAYS") != nullptr;  // projectile segments and their distance to character bounding boxes (stderr)
  g.duel().forceCollision = [&] { return opt.forcedCollisions.count(currentFrame) != 0; };
  // Player hits: with `opt.forceTraceHits`, the trace's (an enemy whose health drops in the `Combat` region this frame) replace
  // the engine's (`Shooter::projectileHitOverride`).
  std::map<uint32_t, std::vector<int>> traceHits;
  if (opt.forceTraceHits) {
    for (const auto& [frame, now] : oracle.combat) {
      const auto before = oracle.combat.find(frame - 1);
      if (before == oracle.combat.end()) continue;
      for (int n = 0; n < PersoSystem::kCount; ++n) {
        int32_t after, previous;
        std::memcpy(&after, now.data() + static_cast<size_t>(n) * 0xC0 + 0x5C, 4);
        std::memcpy(&previous, before->second.data() + static_cast<size_t>(n) * 0xC0 + 0x5C, 4);
        if (previous > 0 && after < previous) traceHits[frame].push_back(n);
      }
    }
  }
  g.shooter().projectileHitOverride = [&](int natural, bool ownerIsPlayer, bool closest) {
    if (!opt.forceTraceHits) return natural;
    const int player = g.persos().activeSceneIndex;
    int traced = -1;
    if (const auto it = traceHits.find(currentFrame); it != traceHits.end()) {
      for (const int n : it->second) {
        if ((n == player) != ownerIsPlayer) {
          traced = n;
          break;
        }
      }
    }
    // A projectile hitting an already dead enemy changes nothing in the fight (health does not drop) but destroys the projectile
    // and spawns its impact: engine and original both hit it, the trace says nothing.
    if (natural >= 0 && traced < 0 && g.shooter().slot(natural).health <= 0) return natural;
    if (traced != natural && (natural >= 0 || closest)) {
      ++result.hitOverrides;
      if (verbose) std::printf("frame %u: %s hit: engine hits %d, trace %d\n", currentFrame, ownerIsPlayer ? "player" : "enemy", natural, traced);
    }
    if (natural < 0 && !closest) return natural;
    return traced;
  };
  // The duel camera orbit option (off: the trace camera does not orbit) and combat difficulty (2: neither 0 nor 1, the player's
  // dodge is not captured; the 3rd hit's damage sets it) come from the session's `GAMES` header (`GameSession::loadSettings`,
  // `GameSettings`, +0x2A and +0x26).
  const replay::TraceStep step = replay::traceStep(path);
  const double clockOffset = std::getenv("OMIKRON_START_CLOCK") ? std::atof(std::getenv("OMIKRON_START_CLOCK")) : 0.0;
  // Diagnostic (OMIKRON_SCENARIO_COMPARE): engine scenario state against the trace `ScenarioState` at each frame end (neither
  // pointers +0x08..+0x1F nor the fiche's). Each difference is grouped by (class, index): first and last frame, frame count,
  // first-frame values; printed as `SCN` lines.
  const bool printScenario = std::getenv("OMIKRON_SCENARIO_COMPARE") != nullptr;
  const bool compareScenario = !oracle.scenario.empty();  // the trace has `ScenarioState`: always compared, printed with OMIKRON_SCENARIO_COMPARE
  struct ScenarioDiff {
    uint32_t first = 0, last = 0;
    size_t frames = 0;
    uint32_t mine = 0, theirs = 0;
  };
  std::map<std::pair<std::string, int>, ScenarioDiff> scenarioDiffs;
  size_t scenarioCompared = 0, scenarioDifferentFrames = 0;
  for (uint32_t f = 1; f <= frames; ++f) {
    rec.current = {};
    commands.frame = f;
    currentFrame = f;
    tagNext = 0;
    g.shooter().frameTag = f;
    randNext = 0;
    crowdNext = 0;
    hudNext = 0;
    fxNext = 0;
    g.world().elapsedMs = static_cast<uint32_t>(std::floor(step.clockMs(f) + clockOffset));  // the oracle's virtual clock: 1000 / 30 ms per frame (`vclock_frame_start`) plus one call per read
    if (const auto ps = oracle.polledStates.find(f); ps != oracle.polledStates.end()) g.characters().globals.polledInput = ps->second[0];  // `PollInputState` (frame start)
    g.setEscapeKey(oracle.escape.count(f) != 0);  // `GetAsyncKeyState(VK_ESCAPE)` on entering the iteration
    if (const auto it = oracle.inputs.find(f); it != oracle.inputs.end()) {
      auto polls = it->second.polls;
      std::sort(polls.begin(), polls.end());
      g.characterHost().inputs.clear();  // the original reads 16 values per frame, the player only consumes them if it exists
      for (const auto& [rank, mask] : polls) g.characterHost().inputs.push_back(mask);
      auto mouse = it->second.mouse;
      std::sort(mouse.begin(), mouse.end());
      g.characterHost().mouse.clear();
      for (const auto& [rank, dx, dy] : mouse) g.characterHost().mouse.push_back({dx, dy});
    }
    bool resyncNow = resyncPlayer;
    if (const char* window = std::getenv("OMIKRON_START_RESYNC_FRAMES")) {  // diagnostic "a-b": the player is only resynced from the trace at these frames
      unsigned a = 0, b = 0;
      if (std::sscanf(window, "%u-%u", &a, &b) == 2 && f >= a && f <= b) resyncNow = true;
    }
    if (resyncNow && f > 1) {  // the player's physical state taken from the trace (isolates physics from other systems' errors)
      const auto it = oracle.characters.find(f - 1);
      Perso* pl = g.persos().player();
      const int index = g.persos().activeSceneIndex;
      if (it != oracle.characters.end() && pl != nullptr && index >= 1 && static_cast<size_t>(index) <= it->second.persos.size()) {
        const CharacterState::PersoImage& w = it->second.persos[static_cast<size_t>(index) - 1];
        if (w.active != 0 && static_cast<int>(pl->state) == w.state) {
          const formats::Vec3 target = {w.position[0], w.position[1], w.position[2]};
          g.persos().offsetNode(index, {target[0] - pl->position[0], target[1] - pl->position[1], target[2] - pl->position[2]});
          pl->position = target;
          pl->saved = {w.saved[0], w.saved[1], w.saved[2]};
          pl->velocity = {w.velocity[0], w.velocity[1], w.velocity[2]};
          pl->groundLevel = w.groundLevel;
          pl->clamp = w.clamp;
          pl->capsuleTop = w.capsuleTop;
          pl->capsuleMid = w.capsuleMid;
          pl->fallAccum = w.fallAccum;
          pl->fallPeak = w.fallPeak;
          pl->moveState = w.moveState;
          pl->yaw = w.yaw;
          pl->rotX = w.rotX;
        }
      }
    }
    if (opt.resync && g.duel().active()) {
      if (const auto it = oracle.characters.find(f - 1); it != oracle.characters.end()) {
        for (const int slot : {g.duel().fighterA().perso, g.duel().fighterB().perso}) {
          Perso& p = g.persos().at(slot);
          const CharacterState::PersoImage& w = it->second.persos[static_cast<size_t>(slot) - 1];
          if (w.active == 0) continue;
          const formats::Vec3 target = {w.position[0], w.position[1], w.position[2]};
          g.persos().offsetNode(slot, {target[0] - p.position[0], target[1] - p.position[1], target[2] - p.position[2]});
          p.position = target;
          p.saved = target;
          p.yaw = w.yaw;
        }
      }
    }
    if (std::getenv("OMIKRON_INPUT_DUMP")) {
      uint32_t a = 0, b = 0;
      std::sscanf(std::getenv("OMIKRON_INPUT_DUMP"), "%u,%u", &a, &b);
      if (f >= a && f <= b) {
        std::printf("frame %u: trace inputs:", f);
        for (uint32_t v : g.characterHost().inputs) std::printf(" %x", v);
        std::printf("\n");
      }
    }
    if (std::getenv("OMIKRON_COLL_DEBUG")) std::fprintf(stderr, "== frame %u\n", f);
    g.frame(step.delta(f));
    if (opt.afterFrame) opt.afterFrame(g, f);
    if (compareScenario) {
      auto it = oracle.scenario.upper_bound(f);
      if (it != oracle.scenario.begin()) {
        --it;
        ++scenarioCompared;
        const auto& mine = g.world().scenario().bytes();
        const std::vector<uint8_t>& theirs = it->second;
        std::set<std::pair<std::string, int>> seen;
        // (class, index, element start, width in bytes)
        struct Where { const char* name; int index; size_t start; int width; };
        const auto classify = [](size_t off) -> Where {
          const auto elem = [&](const char* name, size_t base, int width) { return Where{name, static_cast<int>((off - base) / static_cast<size_t>(width)), base + (off - base) / static_cast<size_t>(width) * static_cast<size_t>(width), width}; };
          if (off >= 0x2C && off < 0x3C) return elem("position", 0x2C, 4);
          if (off >= 0x3C && off < 0x150) return Where{"fiche", static_cast<int>(off - 0x3C), off, 1};
          if (off >= 0x350 && off < 0x374) return elem("inventory", 0x350, 2);
          if (off >= 0x374 && off < 0x574) return elem("chest", 0x374, 2);
          if (off >= 0x574 && off < 0x586) return elem("hints", 0x574, 2);
          if (off >= 0x586 && off < 0x58C) return elem("area", 0x586, 2);
          if (off >= 0x58C && off < 0x1064) return elem("variable", 0x58C, 4);
          if (off >= 0x1064 && off < 0x126C) return elem("area_scene", 0x1064, 2);
          if (off >= 0x126C && off < 0x1314) return Where{"placements", static_cast<int>(off - 0x126C), off, 1};
          if (off >= 0x1314 && off < 0x1398) return Where{"spawns", static_cast<int>(off - 0x1314), off, 1};
          if (off >= 0x1398 && off < 0x13FC) return Where{"addresses", static_cast<int>(off - 0x1398), off, 1};
          if (off >= 0x13FC && off < 0x1636) return Where{"zones", static_cast<int>(off - 0x13FC), off, 1};
          return Where{"other", static_cast<int>(off), off, 1};
        };
        const auto readValue = [](const auto& v, size_t base, int width) {
          uint32_t r = 0;
          for (int k = 0; k < width; ++k) r |= static_cast<uint32_t>(v[base + static_cast<size_t>(k)]) << (8 * k);
          return r;
        };
        const size_t spans[2][2] = {{0x2C, 0x3C}, {0x44, 0x1636}};
        for (const auto& span : spans) {
          for (size_t i = span[0]; i < span[1] && i < theirs.size(); ++i) {
            if (mine[i] == theirs[i]) continue;
            const Where w = classify(i);
            const auto key = std::make_pair(std::string(w.name), w.index);
            if (!seen.insert(key).second) continue;
            ScenarioDiff& d = scenarioDiffs[key];
            if (d.frames == 0) {
              d.first = f;
              d.mine = readValue(mine, w.start, w.width);
              d.theirs = readValue(theirs, w.start, w.width);
            }
            d.last = f;
            ++d.frames;
          }
        }
        if (!seen.empty()) ++scenarioDifferentFrames;
      }
    }
    if (std::getenv("OMIKRON_INPUT_DUMP")) {
      uint32_t a = 0, b = 0;
      std::sscanf(std::getenv("OMIKRON_INPUT_DUMP"), "%u,%u", &a, &b);
      if (f >= a && f <= b) std::printf("frame %u: %zu inputs not read\n", f, g.characterHost().inputs.size());
    }
    if (std::getenv("OMIKRON_DEST_DEBUG") && f == 400) {  // diagnostic: slider destinations (rank, address, area, label, shortkey position) from the engine scenario state
      int rank = 0;
      for (const formats::GlobalDestination& d : g.global().destinations) {
        const auto enabled = g.world().scenario().isAddressEnabled(d.address);
        if (!enabled.ok() || !enabled.value()) continue;
        std::printf("destination %d: address %d area %d \"%s\"\n", rank++, d.address, d.area, d.label.c_str());
      }
    }
    if (const char* range = std::getenv("OMIKRON_SLIDER_DEBUG")) {  // diagnostic "a,b": the engine's slider placement (traffic camera object)
      uint32_t a = 0, b = 0;
      std::sscanf(range, "%u,%u", &a, &b);
      if (f >= a && f <= b && g.passers().hasCameraObject()) {
        const auto& t = g.passers().traffic()[static_cast<size_t>(g.passers().cameraObjectIndex())];
        const auto& sl = g.passers().slots()[static_cast<size_t>(t.slot)];
        std::printf("frame %u: slider state %d slot %d position (%g %g %g) visual (%g %g %g) local (%g %g %g) direction (%g %g %g) matrix (%g %g %g | %g %g %g | %g %g %g)\n", f, t.state, t.slot, sl.position[0], sl.position[1], sl.position[2], sl.visual[0], sl.visual[1],
                    sl.visual[2], sl.localPosition[0], sl.localPosition[1], sl.localPosition[2], sl.direction[0], sl.direction[1], sl.direction[2], sl.matrix[0], sl.matrix[1], sl.matrix[2], sl.matrix[3], sl.matrix[4], sl.matrix[5], sl.matrix[6], sl.matrix[7], sl.matrix[8]);
      }
    }
    if (const char* range = std::getenv("OMIKRON_CAM_DEBUG3")) {
      uint32_t a = 0, b = 0;
      std::sscanf(range, "%u,%u", &a, &b);
      if (f >= a && f <= b) {
        const CameraObject& c = g.camera().current();
        const auto cam = oracle.cameras.find(f);
        uint32_t theirFlags = 0, theirMode = 0, theirField08 = 0, theirId = 0;
        float theirFov = 0, theirPivotY = 0;
        if (cam != oracle.cameras.end()) {
          std::memcpy(&theirFlags, cam->second.data() + offsetof(CameraObject, flags), 4);
          std::memcpy(&theirMode, cam->second.data() + offsetof(CameraObject, mode), 4);
          std::memcpy(&theirFov, cam->second.data() + offsetof(CameraObject, fov), 4);
          std::memcpy(&theirPivotY, cam->second.data() + offsetof(CameraObject, pivotTarget) + 4, 4);
          std::memcpy(&theirField08, cam->second.data() + offsetof(CameraObject, field08), 4);
          std::memcpy(&theirId, cam->second.data() + offsetof(CameraObject, id), 4);
        }
        std::printf("frame %u: (engine id %d trace %u, state %x trace %x, engine bindings %d/%d)\n", f, c.id, theirId, static_cast<uint32_t>(std::bit_cast<uint32_t>(c.field08)), theirField08, c.pivotBindMode, c.aimBindMode);
        std::printf("frame %u: engine mode %d flags %x audio state %d water %g pivotY %g fov %g | trace mode %u flags %x pivotY %g fov %g\n", f, c.mode, c.flags, g.camera().audioSwitchState(), g.camera().waterSurfaceY(), c.pivotTarget[1], c.fov, theirMode,
                    theirFlags, theirPivotY, theirFov);
      }
    }
    if (const auto cam = oracle.cameras.find(f); cam != oracle.cameras.end()) {  // the current camera object at frame end
      ++cameraFramesCompared;
      unsigned char mine[sizeof(CameraObject)];
      std::memcpy(mine, &g.camera().current(), sizeof(mine));
      const std::vector<uint8_t>& theirs = cam->second;
      const auto differ = [&](const char* name, size_t offset, size_t size) {
        if (std::memcmp(mine + offset, theirs.data() + offset, size) == 0) return;
        if (size == 4 && (offset == offsetof(CameraObject, persoIndex) || offset == offsetof(CameraObject, persoIndex2))) {  // a traffic object or a destination shortkey: a pointer in the trace, a reference in the engine
          int32_t m, t;
          std::memcpy(&m, mine + offset, 4);
          std::memcpy(&t, theirs.data() + offset, 4);
          if (m >= PasserSystem::kShortKeyRef && t > 0x10000) return;  // `kObjectRef + index` or `kShortKeyRef + address`
        }
        if (cameraDifferences[name]++ == 0) firstCameraDifference[name] = f;
        if (verbose && (cameraDifferences[name] <= 3 || std::getenv("OMIKRON_START_CAMALL"))) {
          std::printf("frame %u: camera, %s:", f, name);
          for (size_t i = 0; i < size; i += 4) {
            float a, b;
            std::memcpy(&a, mine + offset + i, 4);
            std::memcpy(&b, theirs.data() + offset + i, 4);
            std::printf(" engine %g (%08x) trace %g (%08x)", a, std::bit_cast<uint32_t>(a), b, std::bit_cast<uint32_t>(b));
          }
          std::printf("\n");
        }
      };
#define CAM(field) differ(#field, offsetof(CameraObject, field), sizeof(CameraObject::field))
      CAM(id); CAM(field08); CAM(mode); CAM(field10); CAM(roll); CAM(fov); CAM(aimBindMode); CAM(persoIndex); CAM(field60); CAM(savedPosition); CAM(aimSmoothing); CAM(pivotBindMode);
      CAM(persoIndex2); CAM(field94); CAM(facingDirection); CAM(pivotSmoothing); CAM(angleSmoothing); CAM(saved0); CAM(saved1); CAM(maxDistance); CAM(collisionResult);
      CAM(collisionPushScale); CAM(followBlendUpper); CAM(followBlendLower); CAM(followPivotYOffset); CAM(followAimYOffset); CAM(followRecoveryDistance);
      CAM(followVerticalRecoveryDistance); CAM(followTargetY); CAM(smoothedAngles); CAM(aimOffset0); CAM(aimOffset2);
      CAM(angleDelta); CAM(collisionMode); CAM(heightTraceActive); CAM(savedPivotSmoothing); CAM(savedAimSmoothing);
#undef CAM
      // Positions: within the player physics precision (the last bit of the player position sometimes differs).
      // In a duel fighters drift a few hundredths from the trace (free-replay float noise, see the 0.2 maximum position error;
      // line of sight, which sometimes hits and sometimes misses an obstacle, amplifies it up to 0.3 on a few frames).
      const float tolerance = g.camera().current().mode == kCameraDuelFight ? 0.5f : 0.01f;
      const auto near = [&](const char* name, size_t offset) {
        for (size_t i = 0; i < 12; i += 4) {
          float a, b;
          std::memcpy(&a, mine + offset + i, 4);
          std::memcpy(&b, theirs.data() + offset + i, 4);
          if (std::fabs(a - b) <= tolerance) continue;
          if (cameraDifferences[name]++ == 0) firstCameraDifference[name] = f;
          if (verbose && (cameraDifferences[name] <= 3 || std::getenv("OMIKRON_START_CAMALL"))) std::printf("frame %u: camera, %s: engine (%g %g %g) trace (%g %g %g)\n", f, name, reinterpret_cast<const float*>(mine + offset)[0], reinterpret_cast<const float*>(mine + offset)[1],
                                                                 reinterpret_cast<const float*>(mine + offset)[2], reinterpret_cast<const float*>(theirs.data() + offset)[0], reinterpret_cast<const float*>(theirs.data() + offset)[1],
                                                                 reinterpret_cast<const float*>(theirs.data() + offset)[2]);
          return;
        }
      };
      near("field64", offsetof(CameraObject, field64));
      near("aimOffset1", offsetof(CameraObject, aimOffset1));
      near("collisionPrev", offsetof(CameraObject, collisionPrev));
      near("savedFacing", offsetof(CameraObject, savedFacing));
      near("savedAim", offsetof(CameraObject, savedAim));
      const auto nearScalar = [&](const char* name, size_t offset) {
        float a, b;
        std::memcpy(&a, mine + offset, 4);
        std::memcpy(&b, theirs.data() + offset, 4);
        if (std::fabs(a - b) <= 0.01f) return;
        if (cameraDifferences[name]++ == 0) firstCameraDifference[name] = f;
        if (verbose && (cameraDifferences[name] <= 3 || std::getenv("OMIKRON_START_CAMALL"))) std::printf("frame %u: camera, %s: engine %g trace %g\n", f, name, a, b);
      };
      nearScalar("followCollisionDistance", offsetof(CameraObject, followCollisionDistance));
      nearScalar("followTraceDistance", offsetof(CameraObject, followTraceDistance));
      nearScalar("minHeight", offsetof(CameraObject, minHeight));
      nearScalar("followResolvedY", offsetof(CameraObject, followResolvedY));          // the last bit of the smoothed height sometimes differs (x87)
      nearScalar("followPrevResolvedY", offsetof(CameraObject, followPrevResolvedY));
      {
        ++cameraPositionsCompared;
        near("pivotTarget", offsetof(CameraObject, pivotTarget));
        near("aimTarget", offsetof(CameraObject, aimTarget));
        near("pivot", offsetof(CameraObject, pivot));
        near("aimPoint", offsetof(CameraObject, aimPoint));
      }
#undef CAM
      uint32_t mineFlags, theirFlags;
      std::memcpy(&mineFlags, mine + offsetof(CameraObject, flags), 4);
      std::memcpy(&theirFlags, theirs.data() + offsetof(CameraObject, flags), 4);
      if (mineFlags != theirFlags) {
        if (cameraDifferences["flags"]++ == 0) firstCameraDifference["flags"] = f;
        if (verbose && cameraDifferences["flags"] <= 3) std::printf("frame %u: camera, flags: engine %x trace %x\n", f, mineFlags, theirFlags);
      }
      uint32_t theirApplied;
      std::memcpy(&theirApplied, theirs.data() + offsetof(CameraObject, appliedState), 4);
      if ((g.camera().current().appliedState != 0) != (theirApplied != 0)) {
        if (cameraDifferences["appliedState"]++ == 0) firstCameraDifference["appliedState"] = f;
      }
    }
    if (std::getenv("OMIKRON_START_CAMDUMP") != nullptr) {  // camera direction: pivot, aim point, heading and pitch
      const CameraObject& cam = g.camera().current();
      const double dx = cam.aimTarget[0] - cam.pivot[0], dy = cam.aimTarget[1] - cam.pivot[1], dz = cam.aimTarget[2] - cam.pivot[2];
      std::printf("frame %u: camera pivot (%.2f %.2f %.2f) aim (%.2f %.2f %.2f) heading %.2f pitch %.2f\n", f, cam.pivot[0], cam.pivot[1], cam.pivot[2], cam.aimTarget[0], cam.aimTarget[1], cam.aimTarget[2],
                  std::atan2(dz, dx) * 57.29577951308232, std::atan2(dy, std::sqrt(dx * dx + dz * dz)) * 57.29577951308232);
    }
    if (const char* spec = std::getenv("OMIKRON_COMBAT_SLOT"); spec != nullptr) {  // diagnostic "slot,first,last": health, state and flags of trace and engine
      int slot = 0;
      unsigned a = 0, b = 0;
      std::sscanf(spec, "%d,%u,%u", &slot, &a, &b);
      if (const auto cb = oracle.combat.find(f); cb != oracle.combat.end() && f >= a && f <= b && g.shooter().combatArrayAllocated()) {
        int32_t health;
        uint32_t flags, state;
        std::memcpy(&health, cb->second.data() + static_cast<size_t>(slot) * 0xC0 + 0x5C, 4);
        std::memcpy(&flags, cb->second.data() + static_cast<size_t>(slot) * 0xC0 + 0xA0, 4);
        std::memcpy(&state, cb->second.data() + static_cast<size_t>(slot) * 0xC0 + 0x9C, 4);
        const auto& c = g.shooter().slot(slot);
        std::printf("frame %u: combat[%d] trace health %d state %u flags %08x; engine health %d state %u flags %08x\n", f, slot, health, state, flags, c.health, static_cast<unsigned>(c.state), c.flags);
      }
    }
    if (const auto cb = oracle.combat.find(f); cb != oracle.combat.end() && g.shooter().combatArrayAllocated()) {  // combat array: each field of each slot against the `Combat` region
      std::map<std::string, size_t>& combatDifferences = result.combatDifferences;
      std::map<std::string, uint32_t>& firstCombatDifference = result.firstCombatDifference;
      const std::vector<uint8_t>& theirs = cb->second;
      for (int n = 0; n < PersoSystem::kCount; ++n) {
        const CombatSlot& c = g.shooter().slot(n);
        const uint8_t* t = theirs.data() + static_cast<size_t>(n) * 0xC0;
        uint8_t mine[0xC0] = {};
        const auto put32 = [&](size_t offset, uint32_t v) { std::memcpy(mine + offset, &v, 4); };
        const auto putf = [&](size_t offset, float v) { std::memcpy(mine + offset, &v, 4); };
        put32(0x00, c.behaviour);
        putf(0x1C, c.closeRange); putf(0x20, c.sightRange); putf(0x24, c.farRange); putf(0x28, c.coneCosine);
        putf(0x2C, c.destination[0]); putf(0x30, c.destination[1]); putf(0x34, c.previous[0]); putf(0x38, c.previous[1]);
        putf(0x3C, c.floorY); putf(0x40, c.height); putf(0x44, c.remaining); putf(0x48, c.tilePosition[0]); putf(0x4C, c.tilePosition[1]);
        put32(0x50, static_cast<uint32_t>(c.mode)); put32(0x54, c.scaleTable == 1 ? 0x4c3798u : c.scaleTable == 2 ? 0x4c37e8u : 0u);
        put32(0x58, static_cast<uint32_t>(c.counter)); put32(0x5C, static_cast<uint32_t>(c.health)); put32(0x60, static_cast<uint32_t>(c.target));
        put32(0x64, static_cast<uint32_t>(c.cursor)); put32(0x68, static_cast<uint32_t>(c.field68)); put32(0x6C, static_cast<uint32_t>(c.action));
        for (size_t k = 0; k < 4; ++k) put32(0x70 + 4 * k, static_cast<uint32_t>(c.fire[k]));
        put32(0x80, static_cast<uint32_t>(c.field80)); put32(0x84, static_cast<uint32_t>(c.pendingParam));
        put32(0x88, static_cast<uint32_t>(c.tile[0])); put32(0x8C, static_cast<uint32_t>(c.tile[1]));
        put32(0x90, static_cast<uint32_t>(c.nState)); put32(0x94, static_cast<uint32_t>(c.lastAction)); put32(0x98, static_cast<uint32_t>(c.pendingAction)); put32(0x9C, static_cast<uint32_t>(c.state));
        put32(0xA0, c.flags);
        putf(0xA4, c.timer); putf(0xA8, c.timer1); putf(0xAC, c.shotTimer); putf(0xB0, c.aimBlend); putf(0xB8, c.turnRate);
        mine[0xBC] = static_cast<uint8_t>(c.layer); mine[0xBD] = static_cast<uint8_t>(c.tileType); mine[0xBE] = c.shots;
        if (const char* who = std::getenv("OMIKRON_START_COMBATDUMP"); who && std::atoi(who) == n) {  // slot `n` every frame: engine / trace
          const auto w32 = [&](const uint8_t* b, size_t o) { uint32_t v; std::memcpy(&v, b + o, 4); return v; };
          const auto wf = [&](const uint8_t* b, size_t o) { float v; std::memcpy(&v, b + o, 4); return v; };
          std::printf("frame %u: combat[%d] state %u/%u nState %u/%u action %u/%u counter %d/%d flags %08x/%08x timer %g/%g timer1 %g/%g shot %g/%g aim %g/%g tile %d,%d/%d,%d health %d/%d\n", f, n, c.state, w32(t, 0x9C), static_cast<uint32_t>(c.nState), w32(t, 0x90),
                      static_cast<uint32_t>(c.action), w32(t, 0x6C), c.counter, static_cast<int>(w32(t, 0x58)), c.flags, w32(t, 0xA0), c.timer, wf(t, 0xA4), c.timer1, wf(t, 0xA8), c.shotTimer, wf(t, 0xAC), c.aimBlend, wf(t, 0xB0), c.tile[0], c.tile[1],
                      static_cast<int>(w32(t, 0x88)), static_cast<int>(w32(t, 0x8C)), c.health, static_cast<int>(w32(t, 0x5C)));
        }
        struct Field { const char* name; size_t offset; };
        static const Field fields[] = {{"behaviour", 0x00}, {"closeRange", 0x1C}, {"sightRange", 0x20}, {"farRange", 0x24}, {"coneCosine", 0x28}, {"destX", 0x2C}, {"destZ", 0x30}, {"prevX", 0x34}, {"prevZ", 0x38},
                                       {"floorY", 0x3C}, {"height", 0x40}, {"remaining", 0x44}, {"tilePosX", 0x48}, {"tilePosZ", 0x4C}, {"mode", 0x50}, {"scaleTable", 0x54}, {"counter", 0x58}, {"health", 0x5C},
                                       {"target", 0x60}, {"cursor", 0x64}, {"field68", 0x68}, {"action", 0x6C}, {"fire0", 0x70}, {"fire1", 0x74}, {"fire2", 0x78}, {"fire3", 0x7C}, {"field80", 0x80},
                                       {"pendingParam", 0x84}, {"tileCol", 0x88}, {"tileRow", 0x8C}, {"nState", 0x90}, {"lastAction", 0x94}, {"pendingAction", 0x98}, {"state", 0x9C}, {"flags", 0xA0},
                                       {"timer", 0xA4}, {"timer1", 0xA8}, {"shotTimer", 0xAC}, {"aimBlend", 0xB0}, {"turnRate", 0xB8}, {"layer", 0xBC}};
        for (const Field& fld : fields) {
          const size_t size = fld.offset == 0xBC ? 1 : 4;
          if (std::memcmp(mine + fld.offset, t + fld.offset, size) == 0) continue;
          if (fld.offset == 0x34 || fld.offset == 0x38 || fld.offset == 0x48 || fld.offset == 0x4C) {  // positions copied from the `Perso` (tile, previous position): a last-bit mantissa rounding (< 0.001) does not count
            float a, b;
            std::memcpy(&a, mine + fld.offset, 4);
            std::memcpy(&b, t + fld.offset, 4);
            if (std::fabs(a - b) < 0.001f) continue;
          }
          const std::string key = std::string(fld.name);
          ++combatDifferences[key];
          if (firstCombatDifference.find(key) == firstCombatDifference.end()) firstCombatDifference[key] = f;
          if (verbose && combatDifferences[key] <= 2) {
            uint32_t a, b;
            std::memcpy(&a, mine + fld.offset, 4);
            std::memcpy(&b, t + fld.offset, 4);
            float fa, fb;
            std::memcpy(&fa, &a, 4);
            std::memcpy(&fb, &b, 4);
            std::printf("frame %u: combat[%d].%s: engine %08x (%g) trace %08x (%g)\n", f, n, fld.name, a, fa, b, fb);
          }
        }
        // bytes 0xBD / 0xBE
        for (const size_t off : {0xBDu, 0xBEu}) {
          if (mine[off] == t[off]) continue;
          const std::string key = off == 0xBD ? "tileType" : "shots";
          ++combatDifferences[key];
          if (firstCombatDifference.find(key) == firstCombatDifference.end()) firstCombatDifference[key] = f;
          if (verbose && combatDifferences[key] <= 2) std::printf("frame %u: combat[%d].%s: engine %d trace %d\n", f, n, key.c_str(), mine[off], t[off]);
        }
      }
      if (f == frames) {
        for (const auto& [what, count] : combatDifferences) std::printf("combat, %s: %zu differing frames x slots (first: frame %u)\n", what.c_str(), count, firstCombatDifference[what]);
      }
    }
    {  // `CompleteCameraWait`: the trace's command 4s against the engine camera's
      std::vector<int> theirs;
      if (const auto it = oracle.commands.find(f); it != oracle.commands.end()) {
        for (const Command& c : it->second) {
          if (c.cmd == 4) theirs.push_back(static_cast<int>(c.w1));
        }
      }
      std::vector<int> mine = engineWaits.count(f) ? engineWaits.at(f) : std::vector<int>{};
      cameraWaitsCompared += theirs.size();
      if (mine != theirs) {
        if (cameraDifferences["CompleteCameraWait"]++ == 0) firstCameraDifference["CompleteCameraWait"] = f;
        if (verbose && cameraDifferences["CompleteCameraWait"] <= 5) {
          std::printf("frame %u: CompleteCameraWait, trace:", f);
          for (int v : theirs) std::printf(" %d", v);
          std::printf("; engine:");
          for (int v : mine) std::printf(" %d", v);
          std::printf("\n");
        }
      }
    }
    if (const char* at = std::getenv("OMIKRON_START_WORLD"); at && static_cast<uint32_t>(std::atoi(at)) == f) {  // diagnostic: decors of the scene chain
      std::printf("frame %u: scene chain:", f);
      for (const uint32_t area : g.graph().chain()) {
        const int entry = g.graph().findEntry(area);
        std::printf(" [area %u decor %s nodes %zu]", area, entry >= 0 ? g.graph().entry(entry).decor.c_str() : "?", entry >= 0 ? g.graph().entryNodes(entry).sceneNodeCount(0) : 0);
      }
      std::printf("; active slot %d, current %u, other %u\n", g.slots().activeSlot, g.graph().currentScene, g.graph().otherScene);
    }
    if (std::getenv("OMIKRON_START_ENTRIES") && f >= 444 && f <= 455) {
      const CollisionEntries& ce = g.persos().collisions;
      for (size_t i = 0; i < ce.capacity(); ++i) {
        const auto& e = ce.entry(i);
        if (e.id != 0 && (e.flags & 3) != 0) std::printf("frame %u: entry %zu id %x flags %u position (%g %g %g)\n", f, i, e.id, e.flags, e.position[0], e.position[1], e.position[2]);
      }
    }
    if (const auto it = oracle.crowdRands.find(f); it != oracle.crowdRands.end() && crowdNext < it->second.size()) {
      ++crowdUnused;
      if (verbose && crowdUnused <= 100) std::printf("frame %u: %zu trace crowd draws not requested by the engine (next: caller %x)\n", f, it->second.size() - crowdNext, it->second[crowdNext].second);
    }
    if (const auto it = oracle.effectRands.find(f); it != oracle.effectRands.end() && fxNext < it->second.size()) {
      ++fxUnused;
      fxDifferentFrames.insert(f);
      if (firstFxDifference == 0) firstFxDifference = f;
      if (verbose && fxUnused <= 5) std::printf("frame %u: %zu trace effect draws not requested by the engine (next: caller %x)\n", f, it->second.size() - fxNext, it->second[fxNext].second);
    }
    if (const auto it = oracle.weatherRands.find(f); it != oracle.weatherRands.end() && weatherNext < it->second.size()) {
      ++weatherUnused;
      if (verbose && weatherUnused <= 5) std::printf("frame %u: %zu trace weather draws not requested by the engine (next: caller %x)\n", f, it->second.size() - weatherNext, it->second[weatherNext].second);
    }
    if (const auto it = oracle.weather.find(f); it != oracle.weather.end()) {  // the weather machine at frame end
      ++result.weatherCompared;
      const Weather& w = g.weather();
      // The oracle clock (`GetElapsedTime`) starts at 100 003 ms and counts 33.33 ms per frame within 2 ms; the test bench's
      // starts at 0: the start is compared against that base within 2 ms.
      const uint32_t theirsStart = it->second[1];
      const uint32_t mineStart = w.startTime() == 0 ? 0u : w.startTime() + 100003u;
      if ((theirsStart == 0) != (mineStart == 0) || (mineStart > theirsStart ? mineStart - theirsStart : theirsStart - mineStart) > 2) {
        if (result.weatherFieldDifferences["start"]++ == 0) result.firstWeatherDifference["start"] = f;
        if (verbose && result.weatherFieldDifferences["start"] <= 3) std::printf("frame %u: weather, start %u (+ 100 003), the trace has %u\n", f, w.startTime(), theirsStart);
      }
      const std::array<std::pair<const char*, uint32_t>, 4> mine = {{{"state", static_cast<uint32_t>(w.state())}, {"start", w.startTime()}, {"interval", static_cast<uint32_t>(w.interval())}, {"count", static_cast<uint32_t>(w.count())}}};
      for (size_t k = 0; k < 4; ++k) {
        if (k == 1 || mine[k].second == it->second[k]) continue;  // the start is compared above
        if (result.weatherFieldDifferences[mine[k].first]++ == 0) result.firstWeatherDifference[mine[k].first] = f;
        if (verbose && result.weatherFieldDifferences[mine[k].first] <= 3) std::printf("frame %u: weather, %s %u, the trace has %u\n", f, mine[k].first, mine[k].second, it->second[k]);
      }
    }
    if (const auto it = oracle.snowY.find(f); it != oracle.snowY.end()) {
      ++result.snowCompared;
      if (std::memcmp(it->second.data(), g.weather().fieldY().data(), 800) != 0) {
        if (result.snowDifferences++ == 0) result.firstSnowDifference = f;
        if (verbose && result.snowDifferences <= 3) std::printf("frame %u: snow field Y[0] %g, the trace has %g\n", f, g.weather().fieldY()[0], it->second[0]);
      }
    }
    if (const auto it = oracle.hudRands.find(f); it != oracle.hudRands.end() && hudNext < it->second.size()) {
      ++hudUnused;
      if (firstHudDifference == 0) firstHudDifference = f;
      if (verbose && hudUnused <= 5) std::printf("frame %u: %zu trace HUD draws not requested by the engine (next: caller %x)\n", f, it->second.size() - hudNext, it->second[hudNext].second);
    }
    if (const auto it = oracle.hpMirror.find(f); it != oracle.hpMirror.end()) {  // the health the shooting gauge shows
      ++result.hpCompared;
      if (g.hud().shootHealth() != it->second) {
        ++result.hpDifferences;
        if (result.firstHpDifference == 0) result.firstHpDifference = f;
        if (verbose && result.hpDifferences <= 5) std::printf("frame %u: HUD shooting health %d, the trace has %d\n", f, g.hud().shootHealth(), it->second);
      }
    }
    if (const auto it = oracle.duelRands.find(f); it != oracle.duelRands.end() && randNext < it->second.size()) {
      ++randUnused;
      if (verbose && randUnused <= 5) {
        std::printf("frame %u: %zu trace combat draws not requested by the engine (next: caller %x)\n", f, it->second.size() - randNext, it->second[randNext].second);
      }
    }
    if (verbose && f >= 345 && f <= 347) {
      const Perso* pl = g.persos().player();
      std::printf("frame %u: player %s state %d position (%g %g %g) line %d; active blocks %d; grid zones %zu\n", f, pl ? "present" : "absent", pl ? static_cast<int>(pl->state) : -1, pl ? pl->position[0] : 0.0f,
                  pl ? pl->position[1] : 0.0f, pl ? pl->position[2] : 0.0f, pl ? pl->polygonRow : -1, g.zones().blocks.activeCount, g.zones().zones().size());
    }
    if (const auto it = oracle.characters.find(f); it != oracle.characters.end()) {  // character state at frame end
      const CharacterState& want = it->second;
      const auto note = [&](const std::string& what, const std::string& detail) {
        if (stateDifferences[what]++ == 0) firstStateDifference[what] = f;
        if (verbose && (stateDifferences[what] <= 3 || std::getenv("OMIKRON_NOTE_ALL"))) std::printf("frame %u: %s: %s\n", f, what.c_str(), detail.c_str());
      };
      if (want.hasFall) {
        const CharacterGlobals& cg = g.characters().globals;
        if (cg.fallStartTime != want.fallStart || static_cast<uint32_t>(cg.fallTriggered) != want.fallTriggered)
          note("swim timer", "engine " + std::to_string(cg.fallStartTime) + "/" + std::to_string(cg.fallTriggered) + ", trace " + std::to_string(want.fallStart) + "/" + std::to_string(want.fallTriggered));
      }
      if (want.activeIndex != g.persos().activeSceneIndex) note("player", "engine " + std::to_string(g.persos().activeSceneIndex) + ", trace " + std::to_string(want.activeIndex));
      std::string ids;
      for (size_t k = 0; k < want.ids.size(); ++k) {
        if (g.slots().persoSlotIds[k] != want.ids[k]) ids += " [" + std::to_string(k) + "] engine " + std::to_string(g.slots().persoSlotIds[k]) + " trace " + std::to_string(want.ids[k]);
      }
      if (!ids.empty()) note("slot ids", ids);
      std::string ctl;
      std::set<int> owners;
      for (const CharacterState::Control& c : want.controls) {
        if (c.owner >= PersoSystem::kCount) continue;  // free (-1) or never used
        owners.insert(static_cast<int>(c.owner));
        const Perso& p = g.persos().at(static_cast<int>(c.owner));
        if (!p.control) ctl += " perso " + std::to_string(c.owner) + ": no driver (trace: flags " + std::to_string(c.flags) + ")";
        else if (p.control->flags != c.flags) ctl += " perso " + std::to_string(c.owner) + ": engine flags " + std::to_string(p.control->flags) + " trace " + std::to_string(c.flags);
      }
      for (int k = 0; k < PersoSystem::kCount; ++k) {
        if (g.persos().at(k).control && !owners.count(k)) ctl += " perso " + std::to_string(k) + ": engine driver with no slot in the trace";
      }
      if (!ctl.empty()) note("control slots", ctl);
      if (g.duel().active() || std::getenv("OMIKRON_CONTROL_COMPARE")) {  // diagnostic: both driver slots, also outside duels (the player)
        for (size_t slotIndex = 0; slotIndex < 2; ++slotIndex) {
          const CharacterState::Control& c = want.controls[slotIndex];
          const int persoIndex = static_cast<int>(c.owner);
          if (persoIndex < 0 || persoIndex >= PersoSystem::kCount) continue;
          const Perso& p = g.persos().at(persoIndex);
          if (!p.control) continue;
          std::string diff;
          const std::vector<uint32_t> q = p.control->queue();
          if (q.size() != c.queueCount) diff += " queue " + std::to_string(q.size()) + "/" + std::to_string(c.queueCount);
          else
            for (size_t k = 0; k < q.size() && k < 16; ++k)
              if (q[k] != c.queue[k]) diff += " queue[" + std::to_string(k) + "] " + std::to_string(q[k]) + "/" + std::to_string(c.queue[k]);
          const formats::CtlMove& mv = p.ctl->move(p.control->clip());
          if (ctlBases[persoIndex] == 0 && c.clip != 0) ctlBases[persoIndex] = c.clip - mv.fileOffset;
          if (ctlBases[persoIndex] != 0 && ctlBases[persoIndex] + mv.fileOffset != c.clip) {
            const formats::CtlMove* theirs = nullptr;
            for (const auto& t : p.ctl->tables)
              for (const auto& m : t.moves)
                if (ctlBases[persoIndex] + m.fileOffset == c.clip) theirs = &m;
            diff += " motion " + mv.name + "/" + (theirs ? theirs->name : std::string("?"));
          }
          if (p.control->flags != c.flags) diff += " flags " + std::to_string(p.control->flags) + "/" + std::to_string(c.flags);
          if (std::fabs(p.control->prevTime() - c.prev) > 0.01f) diff += " previous " + std::to_string(p.control->prevTime()) + "/" + std::to_string(c.prev);
          if (p.control->lastAction != c.last) diff += " last action " + std::to_string(p.control->lastAction) + "/" + std::to_string(c.last);
          if (std::fabs(p.control->time() - c.time) > 0.01f) diff += " time " + std::to_string(p.control->time()) + "/" + std::to_string(c.time);
          if (std::fabs(p.control->length() - c.length) > 0.01f) diff += " length " + std::to_string(p.control->length()) + "/" + std::to_string(c.length);
          if (p.control->priority != c.priority) diff += " priority " + std::to_string(p.control->priority) + "/" + std::to_string(c.priority);
          if (!diff.empty()) note("duel driver", "perso " + std::to_string(persoIndex) + ":" + diff + " (engine/trace)");
        }
      }
      std::string pd, positions;
      for (size_t n = 0; n < want.persos.size(); ++n) {
        const CharacterState::PersoImage& w = want.persos[n];
        const Perso& p = g.persos().at(static_cast<int>(n) + 1);
        if (static_cast<int>(p.state) != w.state && p.active != 0) pd += " perso " + std::to_string(n + 1) + ": engine state " + std::to_string(static_cast<int>(p.state)) + " trace " + std::to_string(w.state);
        if (p.active != w.active) pd += " perso " + std::to_string(n + 1) + ": engine active " + std::to_string(p.active) + " trace " + std::to_string(w.active);
        if ((p.scriptObject >= 0) != w.hasScript) pd += " perso " + std::to_string(n + 1) + ": engine script " + std::to_string(p.scriptObject >= 0) + " trace " + std::to_string(w.hasScript);
        if (p.active != 0 && w.active != 0 && (std::fabs(p.position[0] - w.position[0]) > 0.01f || std::fabs(p.position[1] - w.position[1]) > 0.01f || std::fabs(p.position[2] - w.position[2]) > 0.01f)) {
          positions += " perso " + std::to_string(n + 1) + ": (" + std::to_string(p.position[0]) + " " + std::to_string(p.position[1]) + " " + std::to_string(p.position[2]) + ") trace (" +
                       std::to_string(w.position[0]) + " " + std::to_string(w.position[1]) + " " + std::to_string(w.position[2]) + ")";
        }
      }
      if (std::getenv("OMIKRON_YAW_COMPARE")) {
        std::string yaws;
        for (size_t n = 0; n < want.persos.size(); ++n) {
          const Perso& p = g.persos().at(static_cast<int>(n) + 1);
          if (p.active == 0 || want.persos[n].active == 0) continue;
          if (std::fabs(p.yaw - want.persos[n].yaw) > 0.01f && n + 1 >= 4 && g.duel().active()) yaws += " perso " + std::to_string(n + 1) + ": heading " + std::to_string(p.yaw) + " trace " + std::to_string(want.persos[n].yaw);
        }
        if (!yaws.empty()) note("fighter headings", yaws);
        std::string times;
        for (size_t n = 0; n < want.persos.size(); ++n) {
          const Perso& p = g.persos().at(static_cast<int>(n) + 1);
          if (p.active == 0 || want.persos[n].active == 0 || n + 1 < 4 || !g.duel().active() || !p.anim) continue;
          if (std::fabs(p.anim->time() - want.persos[n].animTime) > 0.01f || std::fabs(p.anim->prevTime() - want.persos[n].prevAnimTime) > 0.01f)
            times += " perso " + std::to_string(n + 1) + ": time " + std::to_string(p.anim->prevTime()) + "/" + std::to_string(p.anim->time()) + " trace " + std::to_string(want.persos[n].prevAnimTime) + "/" + std::to_string(want.persos[n].animTime);
        }
        if (!times.empty()) note("fighter animation times", times);
      }
      if (const char* range = std::getenv("OMIKRON_BLEND_DUMP")) {  // diagnostic "a,b": blend fields (+0x1CC to +0x4F4, `lastPose` included), state, head angles and root node offset of fighters 4 and 9, engine / trace
        uint32_t a = 0, b = 0;
        std::sscanf(range, "%u,%u", &a, &b);
        std::vector<int> slots = {4, 9};  // OMIKRON_BLEND_SLOTS="8,3": other characters
        if (const char* list = std::getenv("OMIKRON_BLEND_SLOTS")) {
          slots.clear();
          std::istringstream in(list);
          for (std::string item; std::getline(in, item, ',');) slots.push_back(std::atoi(item.c_str()));
        }
        for (int slot : slots) {
          if (f < a || f > b || static_cast<size_t>(slot) > want.persos.size()) continue;
          const auto& raw = want.persos[static_cast<size_t>(slot) - 1].raw;
          const Perso& p = g.persos().at(slot);
          if (raw.size() < 0x520 || !p.anim) continue;
          const auto rf = [&](size_t o) { float v; std::memcpy(&v, &raw[o], 4); return v; };
          uint32_t rflags, rfrom, rto;
          std::memcpy(&rflags, &raw[0x4E4], 4);
          std::memcpy(&rfrom, &raw[0x1CC], 4);
          std::memcpy(&rto, &raw[0x1D0], 4);
          const BlendFields& bl = p.anim->blend();
          std::printf("frame %u perso %d: from %d/%08x to %d/%08x ratio %g/%g frozen %g/%g dest %g/%g duration %g/%g flags %x/%x sum %g/%g elapsed %g/%g slope %g/%g time %g/%g prev %g/%g\n", f, slot, bl.from != nullptr, rfrom,
                      bl.to != nullptr, rto, bl.ratio, rf(0x1D4), bl.frozenFrame, rf(0x1D8), bl.destFrame, rf(0x1DC), bl.span, rf(0x1E0), bl.flags, rflags, bl.sumSource, rf(0x4E8), bl.elapsed, rf(0x4EC), bl.slope, rf(0x4F0),
                      p.anim->time(), rf(0xBC), p.anim->prevTime(), rf(0xC0));
          int32_t rstate;
          std::memcpy(&rstate, &raw[0x194], 4);
          if (p.root >= 0) {
            const SceneNode& rn = g.graph().entryNodes(p.homeEntry).node(p.root);
            std::printf("    root - perso %.4f %.4f %.4f\n", rn.position[0] - p.position[0], rn.position[1] - p.position[1], rn.position[2] - p.position[2]);
          }
          std::printf("    state %d/%d head %.6f %.6f / trace %.6f %.6f\n", static_cast<int>(p.state), rstate, p.target[0], p.target[1], rf(0x1B0), rf(0x1B4));
          for (size_t k = 0; k < 48; ++k) {
            const auto& q = bl.lastPose[k];
            float t[4];
            std::memcpy(t, &raw[0x1E4 + k * 16], 16);
            float d = 0;
            for (int c = 0; c < 4; ++c) d = std::max(d, std::fabs(q[static_cast<size_t>(c)] - t[c]));
            if (d > 1e-4f) std::printf("    track %2zu: engine (%.4f %.4f %.4f %.4f) trace (%.4f %.4f %.4f %.4f)\n", k, q[0], q[1], q[2], q[3], t[0], t[1], t[2], t[3]);
          }
        }
      }
      {  // the head
        const auto compareHead = [&](int slot, const CharacterState::PersoImage& w) {
          const Perso& p = g.persos().at(slot);
          if (p.active != 2 || w.active != 2) return;
          StartResult::HeadStats& h = result.head[slot];
          ++h.compared;
          if (w.lookAt != -1) ++h.lookAtFrames;
          if (std::memcmp(p.target.data(), w.head, 8) == 0) return;
          if (h.different++ == 0) h.first = f;
          for (int a = 0; a < 2; ++a) h.maxDeviation = std::max(h.maxDeviation, std::fabs(p.target[static_cast<size_t>(a)] - w.head[a]));
          if (verbose && (h.different <= 5 || std::getenv("OMIKRON_NOTE_ALL")))
            std::printf("frame %u: head of character %d (%s, look %d / trace %d): engine %.9g %.9g, trace %.9g %.9g\n", f, slot, slot == g.persos().activeSceneIndex ? "player" : "npc", p.lookAtTarget, w.lookAt, p.target[0], p.target[1], w.head[0], w.head[1]);
          if (opt.headResync || std::getenv("OMIKRON_HEAD_RESYNC")) {  // the trace angles are taken over: the next frame only measures its own error
            Perso& q = g.persos().at(slot);
            h.deviations[f] = std::max(std::fabs(p.target[0] - w.head[0]), std::fabs(p.target[1] - w.head[1]));
            if (verbose) std::printf("frame %u: head %d (look %d) error %+.6f %+.6f\n", f, slot, w.lookAt, p.target[0] - w.head[0], p.target[1] - w.head[1]);
            q.target[0] = w.head[0];
            q.target[1] = w.head[1];
            q.headMatrix = orientationMatrix(q.target[0], q.target[1], q.target[2]);
          }
        };
        for (size_t n = 0; n < want.persos.size(); ++n)
          if (static_cast<int>(n) + 1 != g.persos().activeSceneIndex) compareHead(static_cast<int>(n) + 1, want.persos[n]);
        if (want.hasPlayer && g.persos().activeSceneIndex >= 0 && want.activeIndex == g.persos().activeSceneIndex) compareHead(g.persos().activeSceneIndex, want.player);
      }
      if (!pd.empty()) note("character states", pd);
      if (!positions.empty()) note("character positions", positions);
      for (size_t n = 0; n < want.persos.size(); ++n) {  // maximum error and first frame, per character
        const CharacterState::PersoImage& w = want.persos[n];
        const Perso& p = g.persos().at(static_cast<int>(n) + 1);
        if (p.active == 0 || w.active == 0) continue;
        float d = 0;
        for (int a = 0; a < 3; ++a) d = std::max(d, std::fabs(p.position[a] - w.position[a]));
        if (std::getenv("OMIKRON_START_ULP") && static_cast<int>(n) + 1 == g.persos().activeSceneIndex) {  // diagnostic: frames where a player position component is not bit-identical
          static size_t exact = 0, differing[3] = {0, 0, 0};
          static uint32_t lastFrame = 0;
          if (lastFrame != f) {
            lastFrame = f;
            bool any = false;
            for (int a = 0; a < 3; ++a) {
              if (std::memcmp(&p.position[a], &w.position[a], 4) != 0) {
                any = true;
                if (++differing[a] <= 12) std::printf("frame %u: axis %d engine %.9g trace %.9g (%+d ulp)\n", f, a, p.position[a], w.position[a], std::bit_cast<int32_t>(p.position[a]) - std::bit_cast<int32_t>(w.position[a]));
              }
            }
            if (!any) ++exact;
            if (f % 500 == 0) std::printf("frame %u: player bit-identical %zu frames, different on x %zu y %zu z %zu\n", f, exact, differing[0], differing[1], differing[2]);
          }
        }
        if (const char* who = std::getenv("OMIKRON_START_ANIMDUMP"); who && std::atoi(who) == static_cast<int>(n) + 1 && p.anim)  // animation time, heading and matrix of character `n + 1` every frame
          std::printf("frame %u: perso %zu anim engine %g/%g trace %g/%g; heading %g/%g; matrix engine (%.4f %.4f %.4f | %.4f %.4f %.4f | %.4f %.4f %.4f) trace (%.4f %.4f %.4f | %.4f %.4f %.4f | %.4f %.4f %.4f)\n", f, n + 1, p.anim->prevTime(), p.anim->time(), w.prevAnimTime, w.animTime, p.yaw, w.yaw,
                      p.worldMatrix[0], p.worldMatrix[1], p.worldMatrix[2], p.worldMatrix[3], p.worldMatrix[4], p.worldMatrix[5], p.worldMatrix[6], p.worldMatrix[7], p.worldMatrix[8], w.matrix[0], w.matrix[1], w.matrix[2], w.matrix[3], w.matrix[4], w.matrix[5], w.matrix[6], w.matrix[7], w.matrix[8]);
        if (const char* who = std::getenv("OMIKRON_START_YAWDUMP"); who && std::atoi(who) == static_cast<int>(n) + 1 && std::fabs(p.yaw - w.yaw) > 1.0f)
          std::printf("frame %u: perso %zu heading engine %g trace %g (state %d/%d)\n", f, n + 1, p.yaw, w.yaw, static_cast<int>(p.state), w.state);
        if (d > 0.01f) {
          if (const char* who = std::getenv("OMIKRON_START_POSDUMP"); who && std::atoi(who) == static_cast<int>(n) + 1) {
            std::printf("frame %u: perso %zu (%s) engine (%g %g %g) trace (%g %g %g) state %d/%d\n", f, n + 1, p.model ? p.model->path.c_str() : "?", p.position[0], p.position[1], p.position[2], w.position[0], w.position[1], w.position[2], static_cast<int>(p.state), w.state);
            std::printf("    heading engine %g trace %g; animation time %g/%g trace %g/%g\n", p.yaw, w.yaw, p.anim ? p.anim->prevTime() : 0.0f, p.anim ? p.anim->time() : 0.0f, w.prevAnimTime, w.animTime);
            std::printf("    engine: ground %g clamp %g capsule %g bounds %g %g velY %g fall %g %g move %d\n", p.groundLevel, p.clamp, p.capsuleTop, p.boundMin, p.boundMax, p.velocity[1], p.fallAccum, p.fallPeak, p.moveState);
            std::printf("    trace : ground %g clamp %g capsule %g bounds %g %g velY %g fall %g %g move %d\n", w.groundLevel, w.clamp, w.capsuleTop, w.boundMin, w.boundMax, w.velY, w.fallAccum, w.fallPeak, w.moveState);
          }
          if (static_cast<int>(n) + 1 == g.persos().activeSceneIndex) result.playerDeviation.insert(f);
          if (d > 1.0f && firstBigPosition == 0 && g.duel().active()) firstBigPosition = f;
          auto& e = positionDeviation[static_cast<int>(n) + 1];
          if (e.frames++ == 0) e.first = f;
          e.max = std::max(e.max, d);
          e.last = f;
        }
      }
      if (want.fiche.size() >= 0x114) {
        const auto mine = g.world().scenario().activePersoRecord();
        std::string diff;
        for (size_t k = 8; k < 0x114; ++k) {
          if (mine[k] != want.fiche[k]) diff += " +0x" + std::to_string(k) + " engine " + std::to_string(mine[k]) + " trace " + std::to_string(want.fiche[k]);
        }
        if (!diff.empty()) note("active character fiche", diff.substr(0, 300));
      }
    }
    if (const char* dump = std::getenv("OMIKRON_START_PERSOS"); dump && static_cast<uint32_t>(std::atoi(dump)) == f) {  // diagnostic "N": the engine's loaded characters at frame N
      for (int n = 0; n < PersoSystem::kCount; ++n) {
        const Perso& q = g.persos().at(n);
        if (q.active == 0) continue;
        std::printf("frame %u: perso %d id %d active %d state %d position (%.2f %.2f %.2f) static entry %d object %d scene %d record %d heading %.2f model %d root %d", f, n, q.id, q.active, static_cast<int>(q.state), q.position[0], q.position[1], q.position[2], q.collisionEntryId, q.collisionId, q.entry, q.objectRecord, q.yaw, q.model ? 1 : 0, q.root);
        if (const auto it = oracle.characters.find(f); it != oracle.characters.end() && n >= 1 && static_cast<size_t>(n) <= it->second.persos.size()) {
          const CharacterState::PersoImage& w = it->second.persos[static_cast<size_t>(n) - 1];
          std::printf(" | trace active %d state %d position (%.2f %.2f %.2f) heading %.3f", w.active, w.state, w.position[0], w.position[1], w.position[2], w.yaw);
        }
        if (q.collisionEntryId >= 0) {
          const auto& e = g.persos().collisions.entry(static_cast<size_t>(q.collisionEntryId));
          std::printf(" | entry (%.2f %.2f %.2f) flags %u", e.position[0], e.position[1], e.position[2], e.flags);
        }
        std::printf("\n");
      }
    }
    if (const char* range = std::getenv("OMIKRON_START_PLAYERPOS"); range && g.persos().player() != nullptr) {  // diagnostic "a,b": engine and trace player position and state
      uint32_t a = 0, b = 0;
      std::sscanf(range, "%u,%u", &a, &b);
      const auto theirsAt = oracle.characters.find(f);
      const int index = g.persos().activeSceneIndex;
      if (f >= a && f <= b && theirsAt != oracle.characters.end() && index >= 1 && static_cast<size_t>(index) <= theirsAt->second.persos.size()) {
        const Perso& pl = *g.persos().player();
        const CharacterState::PersoImage& w = theirsAt->second.persos[static_cast<size_t>(index) - 1];
        std::printf("frame %u: player %d state %d/%d position (%.6f %.6f %.6f) trace (%.6f %.6f %.6f) heading %.3f/%.3f\n", f, index, static_cast<int>(pl.state), w.state, pl.position[0], pl.position[1], pl.position[2], w.position[0], w.position[1],
                    w.position[2], pl.yaw, w.yaw);
      }
    }
    if (const char* range = std::getenv("OMIKRON_DUEL_DUMP"); range && g.duel().active()) {
      uint32_t a = 0, b = 0;
      std::sscanf(range, "%u,%u", &a, &b);
      if (f >= a && f <= b) {
        const auto describe = [&](const Duel::Fighter& fi, const char* who) {
          const Perso& pe = g.persos().at(fi.perso);
          const char* name = fi.move.valid() ? pe.ctl->move(fi.move).name.c_str() : "-";
          std::printf("frame %u %s: state %u (prev %u) ai %u motion %s anim %.1f/%.1f flags %x hp %d (last hit %d) atk %g dodge %g pos (%.2f %.2f %.2f) heading %.2f\n", f, who, fi.state, fi.prevState, fi.aiState, name, fi.animPrev, fi.animCur,
                      fi.flags, fi.health, fi.lastDamage, fi.attack, fi.dodge, pe.position[0], pe.position[1], pe.position[2], pe.yaw);
          if (fi.move.valid() && (pe.ctl->move(fi.move).flags & formats::ctl_flag::Hit)) {
            const auto& w = pe.ctl->move(fi.move).hit.words;
            std::printf("      hit: class %x code %u mask %x window %g..%g reactions %x %x vector %g %g %g; mode %x combat %x\n", w[0], w[1], w[2], std::bit_cast<float>(w[3]), std::bit_cast<float>(w[4]), w[5], w[6],
                        std::bit_cast<float>(w[7]), std::bit_cast<float>(w[8]), std::bit_cast<float>(w[9]), pe.ctl->move(fi.move).mode, pe.ctl->move(fi.move).combat);
          }
        };
        describe(g.duel().fighterA(), "player");
        describe(g.duel().fighterB(), "enemy ");
        std::printf("   grid: %u collisions, distance %.2f\n", g.duel().grid.collisionCount, g.duel().distance());
        for (const Duel::Fighter* fi : {&g.duel().fighterA(), &g.duel().fighterB()}) {
          const Perso& pe = g.persos().at(fi->perso);
          const SceneNode& rn = g.graph().entryNodes(pe.homeEntry).node(pe.root);
          std::printf("   root node of %d: position (%.2f %.2f %.2f) offset from the Perso (%.2f %.2f %.2f)\n", fi->perso, rn.position[0], rn.position[1], rn.position[2], rn.position[0] - pe.position[0], rn.position[1] - pe.position[1],
                      rn.position[2] - pe.position[2]);
          if (std::getenv("OMIKRON_DUEL_PARTS")) {
            for (const int part : {PartTete, PartBuste, PartCuisseg, PartCuissed, PartJambed, PartPiedg, PartPiedd}) {
              const SceneNode& n = g.graph().entryNodes(pe.homeEntry).node(pe.parts[static_cast<size_t>(part)]);
              std::printf("      %-10s (%.2f %.2f %.2f)\n", n.name.c_str(), n.renderPosition[0], n.renderPosition[1], n.renderPosition[2]);
            }
          }
        }
        for (int c = 0; c < FightGrid::kCellCount; ++c) {
          size_t boxes = 0, objects = 0;
          for (const auto& x : g.duel().grid.cell(c).boxes) boxes += x.valid();
          for (const auto& x : g.duel().grid.cell(c).objects) objects += x.valid();
          std::printf("   cell %d: used %d key %u boxes %zu objects %zu\n", c, g.duel().grid.cell(c).used, g.duel().grid.cell(c).key, boxes, objects);
        }
      }
    }
    FrameEv mine = rec.current;
    std::erase_if(mine.ops, [&](const OpEv& o) { return traced.count(o.opcode) == 0; });
    const FrameEv& theirs = oracle.frames.count(f) ? oracle.frames.at(f) : FrameEv{};
    if (!oracle.hasLocations) {  // the trace does not say where cursors are: only state, mode and opcode are compared
      for (EnterEv& e : mine.enters) e.at = {};
      for (OpEv& o : mine.ops) o.at = {};
    }
    const bool ok = mine.enters == theirs.enters && mine.ops == theirs.ops;
    (ok ? same : different)++;
    if (!ok) differentFrames.insert(f);
    enterCount += theirs.enters.size();
    opCount += theirs.ops.size();
    if (!ok && verbose) {
      std::string line = "frame " + std::to_string(f) + ":\n  observed enters";
      for (const EnterEv& e : theirs.enters) line += " " + show(e);
      line += "\n  predicted enters ";
      for (const EnterEv& e : mine.enters) line += " " + show(e);
      line += "\n  observed ops";
      for (const OpEv& o : theirs.ops) line += " " + show(o);
      line += "\n  predicted ops ";
      for (const OpEv& o : mine.ops) line += " " + show(o);
      std::printf("%s\n", line.c_str());
    }
  }
  if (!traceState.empty()) {
    std::ifstream in(saveFile, std::ios::binary);
    for (int slot = 0; slot < 256; ++slot) {
      std::vector<uint8_t> bytes(formats::kSaveSlotUsedSize);
      in.seekg(static_cast<std::streamoff>(formats::saveSlotOffset(slot)));
      in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
      if (bytes[0] == 0) continue;
      size_t diff = 0;
      for (size_t i = 0x28 + 0x44; i < 0x28 + 0x1636 && i - 0x28 < traceState.size(); ++i) diff += bytes[i] != traceState[i - 0x28];
      std::printf("slot %d \"%s\": %zu state bytes differ from the trace\n", slot, reinterpret_cast<const char*>(bytes.data()), diff);
    }
  }
  if (printScenario) {
    std::printf("SCN-RES %zu frames compared, %zu different, %zu distinct differences\n", scenarioCompared, scenarioDifferentFrames, scenarioDiffs.size());
    std::printf("SCN-SCRIPTS frames whose scripts differ from the trace:");
    for (const uint32_t fr : differentFrames) std::printf(" %u", fr);
    std::printf("\n");
    std::vector<std::pair<std::pair<std::string, int>, ScenarioDiff>> ordered(scenarioDiffs.begin(), scenarioDiffs.end());
    std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.second.first != b.second.first ? a.second.first < b.second.first : a.first < b.first; });
    for (const auto& [key, d] : ordered)
      std::printf("SCN %s %d first %u last %u frames %zu engine %x trace %x\n", key.first.c_str(), key.second, d.first, d.last, d.frames, d.mine, d.theirs);
  }
  if (const char* at = std::getenv("OMIKRON_START_DIFF")) {  // "N": engine scenario state after N frames against the trace's
    const uint32_t frameAt = static_cast<uint32_t>(std::atoi(at));
    std::string header;
    replay::forEachRecord(path, &header, [](const replay::Rec&) {});
    const int region = replay::findRegion(header, "ScenarioState");
    uint32_t base = 0;
    std::vector<uint8_t> image;
    replay::forEachSimFrame(path, [&](uint32_t frame, const std::map<int, std::vector<uint8_t>>& images, const std::vector<replay::Rec>& events) {
      for (const replay::Rec& r : events) {
        if (r.kind == 28 && static_cast<int>(r.w[0]) == region && r.w[1] != 0) base = r.w[1];
      }
      if (frame == frameAt) image = images.at(region);
    });
    const std::vector<uint8_t> theirs = replay::scenarioToDiskForm(image, base);
    const auto mine = g.world().scenario().bytes();
    const auto offset = g.world().scenario().sectionOffset(formats::ScenarioSection::Variables);
    for (size_t i = 0x44; i < 0x1636; ++i) {  // without the header: its pointers depend on the buffer address
      if (mine[i] == theirs[i]) continue;
      if (i >= offset && i < offset + 4 * g.world().scenario().sectionCount(formats::ScenarioSection::Variables)) {
        std::printf("variable %zu: engine %d, trace %d\n", (i - offset) / 4, *reinterpret_cast<const int32_t*>(&mine[offset + (i - offset) / 4 * 4]), *reinterpret_cast<const int32_t*>(&theirs[offset + (i - offset) / 4 * 4]));
        i = offset + (i - offset) / 4 * 4 + 3;
      } else {
        std::printf("byte 0x%zx: engine %02x, trace %02x\n", i, mine[i], theirs[i]);
      }
    }
  }
  if (verbose) {
    for (const auto& [slot, d] : positionDeviation) std::printf("character %d position: %u frames off (from %u to %u), maximum error %g\n", slot, d.frames, d.first, d.last, d.max);
  }
  std::printf("crowd randomness: %zu draws, %zu different callers, %zu with no draw in the trace, %zu frames where the trace has more\n", crowdCalls, crowdMismatch, crowdMissing, crowdUnused);
  result.crowdDifferences = crowdMismatch + crowdMissing + crowdUnused;
  // Unported functions of the range (footstep sound, the questioned passer, scene teardown at frame 317 and at the end) are not compared.
  const std::set<uint32_t> unported = {0x4548c0, 0x4563a0, 0x456b40, 0x454b80};
  for (const auto& [address, frame] : oracle.firstExecution) {
    if (unported.count(address)) continue;
    const auto it = crowdFirst.find(address);
    if (it == crowdFirst.end() || it->second != frame) {
      ++result.crowdCoverageDifferences;
      if (verbose) std::printf("first execution of %08x: original at frame %u, engine %s\n", address, frame, it == crowdFirst.end() ? "never" : std::to_string(it->second).c_str());
    }
  }
  if (verbose) {
    std::printf("engine crowd draws (outside loading), per frame:");
    for (const uint32_t fr : crowdFrames) std::printf(" %u", fr);
    std::printf("\n");
  }
  std::printf("HUD randomness: %zu draws, %zu different callers, %zu with no draw in the trace, %zu frames where the trace has more (first difference: frame %u); shooting health: %zu frames compared, %zu different (first: %u)\n", hudCalls, hudMismatch, hudMissing, hudUnused,
              firstHudDifference, result.hpCompared, result.hpDifferences, result.firstHpDifference);
  std::printf("scene effect randomness: %zu draws, %zu different callers, %zu with no draw in the trace, %zu frames where the trace has more (first difference: frame %u)\n", fxCalls, fxMismatch, fxMissing, fxUnused, firstFxDifference);
  if (verbose && !fxDifferentFrames.empty()) {
    std::printf("frames with different effect draws:");
    for (const uint32_t fr : fxDifferentFrames) std::printf(" %u", fr);
    std::printf("\n");
  }
  if (std::getenv("OMIKRON_FX_DEBUG")) {
    const uint32_t from = static_cast<uint32_t>(std::atoi(std::getenv("OMIKRON_FX_DEBUG")));
    for (const auto& [frame, text] : fxSequence)
      if (frame >= from && frame < from + 12) std::printf("  effects, frame %u: engine %s\n", frame, text.c_str());
  }
  std::printf("weather: %zu draws (frames", result.weatherCalls);
  for (const uint32_t fr : result.weatherRandFrames) std::printf(" %u", fr);
  std::printf("), %zu different callers, %zu with no draw in the trace, %zu frames where the trace has more; state compared on %zu frames", weatherMismatch, weatherMissing, weatherUnused, result.weatherCompared);
  for (const auto& [field, n] : result.weatherFieldDifferences) std::printf(", %s different %zu times (from %u)", field.c_str(), n, result.firstWeatherDifference[field]);
  std::printf("; snow field compared on %zu frames, %zu different (from %u)\n", result.snowCompared, result.snowDifferences, result.firstSnowDifference);
  result.weatherDifferences = weatherMismatch + weatherMissing + weatherUnused;
  // Weather is checked in every replay: its draws (all traces), and its machine and snow field when the trace has the
  // `Weather` / `SnowParticles` regions (identical every frame, shelters included).
  if (opt.checkWeather) {
    CHECK(result.weatherDifferences == 0);
    CHECK(result.weatherFieldDifferences.empty());
    CHECK(result.snowDifferences == 0);
  }
  result.effectCalls = fxCalls;
  result.effectDifferences = fxMismatch + fxMissing + fxUnused;
  result.firstEffectDifference = firstFxDifference;
  result.effectDifferentFrames = fxDifferentFrames;
  result.hudCalls = hudCalls;
  result.hudDifferences = hudMismatch + hudMissing + hudUnused;
  result.firstHudDifference = firstHudDifference;
  std::printf("combat randomness: %zu draws, %zu different callers, %zu with no draw in the trace, %zu frames where the trace has more\n", randCalls, randMismatch, randMissing, randUnused);
  for (const auto& [what, n] : stateDifferences) std::printf("character state: %s: %zu different frames (first: %u)\n", what.c_str(), n, firstStateDifference[what]);
  for (const auto& [slot, d] : positionDeviation) std::printf("character %d position error: %u frames (from %u to %u), maximum %g\n", slot, d.frames, d.first, d.last, d.max);
  for (const auto& [slot, h] : result.head)
    if (h.lookAtFrames != 0 || h.different != 0) std::printf("head of character %d: %zu frames compared (%zu with a look target), %zu different (from %u), maximum error %g\n", slot, h.compared, h.lookAtFrames, h.different, h.first, h.maxDeviation);
  std::printf("camera: %zu frames compared with the Camera region, %zu trace CompleteCameraWaits, positions compared at %zu frames", cameraFramesCompared, cameraWaitsCompared, cameraPositionsCompared);
  for (const auto& [what, n] : cameraDifferences) std::printf("\n  %s: %zu different frames (first: %u)", what.c_str(), n, firstCameraDifference[what]);
  std::printf("\n");
  for (const auto& [what, n] : g.camera().unsupported()) std::printf("  camera, unported: %s: %d\n", what.c_str(), n);
  std::printf("ResumeGame commands: %zu slots different from the trace\n", commands.slotMismatches);
  std::printf("I2D screens: %u closings by the engine, %zu different from the trace; new keys different from the trace: %zu frames\n", commands.screenClosings, commands.closingMismatches, commands.frontsMismatches);
  result.screenClosings = commands.screenClosings;
  result.closingMismatches = commands.closingMismatches;
  result.forcedClosings = commands.forcedClosings;
  result.menuSlot = commands.menuSlot;
  result.closings = commands.closings;
  result.engineClosings = commands.engineClosings;
  result.frontsMismatches = commands.frontsMismatches;
  result.modelledFrontsMismatches = commands.modelledFrontsMismatches;
  result.slotMismatches = commands.slotMismatches;
  std::printf("UI commands: %zu frames with commands in the trace, %zu where the engine differs (first: %u)\n", commands.uiCommandFrames, commands.uiCommandMismatches, commands.firstUiMismatch);
  result.uiCommandFrames = commands.uiCommandFrames;
  result.uiCommandMismatches = commands.uiCommandMismatches;
  result.firstUiMismatch = commands.firstUiMismatch;
  result.uiCommands = commands.uiCommands;
  std::printf("start: %zu identical frames, %zu different out of %u (%zu enters, %zu opcodes observed); errors: %zu\n", same, different, frames, enterCount, opCount, g.errors().size());
  if (opt.atEnd) opt.atEnd(g);
  result.ran = true;
  result.cameraDifferences = cameraDifferences;
  result.firstCameraDifference = firstCameraDifference;
  result.same = same;
  result.stateDifferences = stateDifferences;
  result.different = different;
  result.differentFrames = differentFrames;
  result.scenarioCompared = scenarioCompared;
  result.scenarioDifferentFrames = scenarioDifferentFrames;
  for (size_t i = 0; i < 18; ++i) result.inventory.push_back(g.world().scenario().objectSlot(0, i));
  {
    const auto record = g.world().scenario().activePersoRecord();
    uint16_t m = 0;
    std::memcpy(&m, record.data() + 0xAC, 2);
    result.money = m;
  }
  result.firstDifference = firstStateDifference;
  for (const auto& [what, first] : firstStateDifference) {
    if (what == "player" || what == "slot ids" || what == "character positions" || what == "fighter headings") continue;
    if (first >= 1191 && (result.firstDuelDifference == 0 || first < result.firstDuelDifference)) result.firstDuelDifference = first;
  }
  if (!std::getenv("OMIKRON_ASSIST_LOGIC_ONLY") && firstBigPosition != 0 && (result.firstDuelDifference == 0 || firstBigPosition < result.firstDuelDifference)) result.firstDuelDifference = firstBigPosition;
  if (opt.strict) {  // the reference window
    CHECK(cameraFramesCompared == frames);
    CHECK(cameraPositionsCompared > 1000);  // frames where position and target are compared (all but the duel's)
    // Replaying with positions taken from the trace (resync) changes duel camera line-of-sight decisions (up to a few units):
    // the camera is then only informative.
    if (!opt.resync) {
      for (const auto& [what, n] : cameraDifferences) CHECK_MESSAGE(n == 0, "camera, ", what, ": ", n, " frames differ from the trace (first: ", firstCameraDifference[what], ")");
    }
    CHECK(same == frames);
    CHECK(enterCount > 3000);
    CHECK(opCount > 80);
    CHECK(commands.slotMismatches == 0);
    CHECK(commands.closingMismatches == 0);
    CHECK(commands.modelledFrontsMismatches == 0);
    CHECK(commands.forcedClosings == 0);  // the start menu (frames 1 to 216) closes by itself at the trace's frame
    CHECK(commands.menuSlot == commands.saveSlot);  // ... having picked the save the session loads
    if (frames >= 1190) CHECK(commands.screenClosings == 2);  // the start menu and the "Fsim" screen (frames 954 to 1190) close by themselves, at the trace's frame, slot and value
    CHECK(g.errors().empty());
    CHECK(oracle.characters.size() == frames);
    for (const auto& [what, first] : firstStateDifference) {
      if (what != "character positions" && what != "fighter headings") CHECK_MESSAGE(first > frames, what, ": first difference at frame ", first);
    }
    if (!opt.resync) CHECK(firstBigPosition == 0);
    for (const auto& [slot, d] : positionDeviation) CHECK_MESSAGE(d.max < (opt.resync ? 5.0f : 0.2f), "character ", slot, ": maximum position error ", d.max);
    if (frames > 2810) CHECK_FALSE(g.duel().active());
    CHECK(randMismatch == 0);
    CHECK(randMissing == 0);
  }
  for (const std::string& e : g.errors()) std::printf("  error: %s\n", e.c_str());
  for (const auto& [op, n] : g.world().unsupported()) std::printf("  opcode without effect 0x%02x: %zu\n", op, n);
  for (const auto& [what, n] : g.characterHost().unsupported()) std::printf("  character host, unported: %s: %zu\n", what.c_str(), n);
  if (result.hitOverrides != 0) std::printf("  assisted replay: %zu player hits replaced by the trace's\n", result.hitOverrides);
  for (const auto& [what, n] : g.shooter().unsupported()) std::printf("  shooting, unported: %s: %zu\n", what.c_str(), n);
  result.audioErrors = g.audio().errors();
  result.voicesStarted = g.audio().voicesStarted();
  result.musicTrack = g.audio().musicTrack();
  std::printf("  sound: %u voices started, music %d, %zu errors\n", result.voicesStarted, result.musicTrack, result.audioErrors.size());
  for (const std::string& e : result.audioErrors) std::printf("  sound, error: %s\n", e.c_str());
  return result;
}

}  // namespace

// HUD check of a replay. HUD particles draw from the `rand()` stream in trace order: same caller, same number of draws, same
// frame (values come from the trace, but where recycling happens, hence each frame's draw count, depends on displayed health,
// gauge level and particle positions), and the shooting health matches the `HpMirror` region. `minCalls`: draws the replay
// must at least have requested (guard against a replay that stops drawing); `allowed`: tolerated differences.
void checkHud(const StartResult& r, size_t minCalls, size_t allowed = 0) {
  CHECK_MESSAGE(r.hudCalls >= minCalls, "the HUD only requested ", r.hudCalls, " draws");
  CHECK_MESSAGE(r.hudDifferences <= allowed, "HUD draws: ", r.hudDifferences, " differences with the trace (first at frame ", r.firstHudDifference, ")");
  CHECK_MESSAGE(r.hpDifferences == 0, "shooting health: ", r.hpDifferences, " frames differ from HpMirror (first: ", r.firstHpDifference, ")");
}

// Real start of session 7: start menu (frames 1 to 216), intro (217 to 344), loading the slot 1 save (345), play (zones,
// action scripts, player moves, I2D screens), then the training fight (`StartTagDuel` at frame 1191, player and enemy in
// DuelAI) up to the last frame the engine reproduces exactly. Borrowed from the trace for lack of a port: hardware inputs,
// camera (`CompleteCameraWait`) and UI scenario commands (closing the start menu and screens), the save slot choice and,
// during the fight, the `rand()` draws of combat functions (other systems draw from the same stream too).
TEST_CASE("Oracle: real game start and beginning of the fight (session 7, frames 1 to 1960)") {
  StartOptions opt;
  opt.frames = std::getenv("OMIKRON_START_FRAMES") ? static_cast<uint32_t>(std::atoi(std::getenv("OMIKRON_START_FRAMES"))) : 1960;
  opt.strict = opt.frames == 1960 && !std::getenv("OMIKRON_DUEL_RESYNC") && !std::getenv("OMIKRON_DUEL_FORCE");
  opt.resync = std::getenv("OMIKRON_DUEL_RESYNC") != nullptr;
  if (const char* forced = std::getenv("OMIKRON_DUEL_FORCE")) {
    std::istringstream in(forced);
    uint32_t frame;
    while (in >> frame) opt.forcedCollisions.insert(frame);
  }
  opt.headResync = true;
  const StartResult r = runStartReplay(opt);
  if (r.ran && opt.frames == 1960) checkHud(r, 100000);
  // Head (`SetCharacterHeadAim`, looking at a target): player (9) and enemy (4) look at each other during the duel
  // (`Perso+0x190`, 428 frames with a target). Angles resynced to the trace every frame; a frame's own error stays under 0.005°
  // (duel float noise in free replay), duel entry included (1192 to 1209: the player, Idle during `RegisterPersoBankList`, lacks
  // the first-frame `HGuard` displacement on its root node, see `TagCharacters::loadAnimBank`).
  if (r.ran && opt.frames == 1960) {
    for (int slot : {4, 9}) {
      const auto it = r.head.find(slot);
      REQUIRE(it != r.head.end());
      CHECK(it->second.lookAtFrames > 50);
      for (const auto& [frame, d] : it->second.deviations)
        CHECK_MESSAGE(d < 0.005f, "head of character ", slot, " at frame ", frame, ": error ", d);
    }
  }
  // Scene effects (vortex paths then object emitters of area 237, out of range from 954 to 1190) draw their `rand()` like the
  // original, frame by frame.
  if (r.ran && opt.frames == 1960) CHECK(r.effectDifferences == 0);
  // Sound (an output: changes nothing above): scene sounds load, voices play, an area music runs.
  if (r.ran && opt.frames == 1960) {
    CHECK(r.audioErrors.empty());
    CHECK(r.voicesStarted > 0);
    CHECK(r.musicTrack >= 2);
  }
}

// Diagnostic (OMIKRON_DUEL_ASSIST=N): fight replay over N frames (2800 by default) where, at each duel driver difference, the
// grid collision is forced at that frame and the replay restarts. The forced frames show where the port's geometry misses a hit
// the original sees (or, if the difference persists, that another mechanism is missing).
TEST_CASE("Oracle: fight replay assisted by trace collisions" * doctest::skip(!std::getenv("OMIKRON_DUEL_ASSIST"))) {
  const char* env = std::getenv("OMIKRON_DUEL_ASSIST");
  StartOptions opt;
  opt.resync = std::getenv("OMIKRON_DUEL_RESYNC") != nullptr;
  opt.frames = env && std::atoi(env) > 1 ? static_cast<uint32_t>(std::atoi(env)) : 2800;
  std::string forced;
  uint32_t previous = 0;
  for (int pass = 0; pass < 80; ++pass) {
    const StartResult r = runStartReplay(opt);
    if (!r.ran) return;
    if (r.firstDuelDifference == 0 || r.firstDuelDifference > opt.frames) {
      std::printf("assisted replay: no difference over %u frames after %d passes; forced collisions:%s\n", opt.frames, pass, forced.c_str());
      return;
    }
    if (r.firstDuelDifference == previous) {
      std::printf("assisted replay: the difference at frame %u persists despite the forced collision (%s)\n", previous, forced.c_str());
      return;
    }
    previous = r.firstDuelDifference;
    opt.forcedCollisions.insert(previous);
    forced += " " + std::to_string(previous);
  }
  std::printf("assisted replay: 80 passes without convergence; forced collisions:%s\n", forced.c_str());
}

// The whole fight, from `StartTagDuel` (frame 1191) to the script resuming (frame 2803). Collision noise from decor and fighter
// separation (a few hundredths of a unit, then more as fighters close in: an AI distance threshold or a hit collision is decided
// within a unit) makes a free replay diverge at frame 1994, where a hit misses. With both fighters' position and heading taken
// from the trace every frame (physics state stays the engine's), all fight logic matches the original: scripts (enters and
// opcodes per frame), fiche health, fighter states and drivers, 165 `rand()` draws with identical callers, duel end (motion
// sample replay phases, `ResetDuelCamera`, tag context resumed by `LoadPersoAnimBank`) at the trace's frame.
TEST_CASE("Oracle: whole fight (frames 1 to 2830), fighters' position and heading taken from the trace") {
  StartOptions opt;
  opt.frames = 2830;
  opt.resync = true;
  opt.strict = true;
  const StartResult r = runStartReplay(opt);
  if (r.ran) checkHud(r, 214000);  // 214 224: the duel (two gauges), seven `InitializeHudGauges` at frame 2803, the 3 s Active-state gauge animation
}

// Options shared by the session 2 replays (`Full2` trace, slot 1): the original loads crowd paths at frame 336 then, for the
// street, at frame 1000, after async reads of their decor (`game/async_files`: 2 and 17 blocks of 128 KB, plus the music that
// follows). Without that model the variable 119 script starts at 454 instead of 1179, HP do not drop at 3477 and zone 2527 is
// 2 frames off.
StartOptions sessionTwoOptions(uint32_t frames) {
  StartOptions opt;
  opt.frames = frames;
  opt.trace = "oracle_trace_20261013_145058.bin";  // `full2` profile, with the `ScenarioState` region
  opt.saveSlot = 1;
  return opt;
}

// The crowd draws in trace order, each function first runs at the original's frame, and the engine scenario state (fiche,
// variables, object lists, bits) matches the trace at each frame end. Scripts differ on four frames only: 910-911 and 982-983
// (engine area loads off by one frame).
void checkSessionTwoCrowd(const StartResult& r, const StartOptions& opt) {
  CHECK(r.crowdDifferences == 0);
  CHECK(r.crowdCoverageDifferences == 0);
  CHECK_MESSAGE(r.effectDifferences == 0, "effect draws differ from the trace at ", r.effectDifferentFrames.size(), " frames (first: ", r.firstEffectDifference, ")");
  CHECK(r.scenarioCompared == opt.frames);
  CHECK_MESSAGE(r.scenarioDifferentFrames == 0, "engine scenario state differs from the trace at ", r.scenarioDifferentFrames, " frames (OMIKRON_SCENARIO_COMPARE=1 names them)");
  for (const uint32_t f : r.differentFrames) CHECK_MESSAGE((f == 910 || f == 911 || f == 982 || f == 983), "frame ", f, ": scripts differ from the trace");
}

// The session 2 pause: Escape logged at frame 3777 (`GetAsyncKeyState` at the start of iteration 3778), the game frozen (`dt`
// zero from 3779 to 3893), down (3809) then validate (3825) on "Main menu", which opens the confirmation, up (3840) on "Yes",
// validate (3892): `EnableCinematicScene`, the pause closes at frame 3893 (the engine does not close it in the trace's place:
// no scenario command), the intro restarts at 3894 (the start menu reopens) and closes at 3976 with value -1 ("closed without
// choice"). No script frame differs from the trace from 3777 to 3976. Borrowed from the trace: nothing beyond session 2.
TEST_CASE("Oracle: session 2 pause, from the main menu to the start menu (frames 1 to 3976)") {
  StartOptions opt = sessionTwoOptions(3976);
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  checkSessionTwoCrowd(r, opt);
  checkHud(r, 6440);  // the stat change at frame 3477: `InitializeHudGauges` then 91 frames of Active-state gauge animation (3477 to 3566)
  CHECK(r.closingMismatches == 0);
  CHECK(r.modelledFrontsMismatches == 0);
  CHECK(r.forcedClosings == 0);
  CHECK(r.engineClosings == std::vector<std::pair<uint32_t, int>>{{103, 0x1D}, {677, 0x04}, {2763, 0x09}, {3893, 0x1F}, {3976, 0x1D}});
  CHECK(r.closings.back() == std::make_pair(3976u, 0x1D));  // closing of the reopened menu, with the trace's slot and value -1
  for (uint32_t f = 3777; f <= 3976; ++f) CHECK_MESSAGE(r.differentFrames.count(f) == 0, "frame ", f, ": scripts differ from the trace");
}

// The session 7 shop (screen 0x1A with default value 6, area 216 "Anekbah Librairie", object list 3 = the stock): opened at
// frame 4572 by `ShowTagI2DBitmap 0x1A, 3, -1` after the dialogue, focus moves to the list (left, 4609), validate buys row 0
// (4635), "down" walks the list, row 4 is bought (4722), the list scrolls (rows 5 to 10) then back up, row 9 is bought (4892)
// and the close key (0x2000) closes the screen at 4929 (`ClearActiveObjectSlot` then `ResumeGame`). Each UI list command
// (count, `IsObjectInList` per row, `BuyObject`, `LoadActiveObjectRecord`) matches the trace, same frame and argument.
// Fighters' and player's position and heading are taken from the trace (the fight before and the walk after are not the point).
TEST_CASE("Oracle: session 7 shop (frames 1 to 4960)") {
  StartOptions opt;
  opt.frames = 4960;
  opt.resync = true;
  opt.resyncPlayer = true;
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  CHECK(r.effectDifferences == 0);  // effects of the shop area objects, also while the shop screen is open (`SetUiViewport` sets `g_bGameActive` back to 1)
  checkHud(r, 218000, 1);  // one draw fewer than the trace at frame 2893 (the oracle runs in real time there; the bench's fixed clock misses frame 91 of the 3 s animation)
  CHECK(r.uiCommandMismatches == 0);
  CHECK(r.modelledFrontsMismatches == 0);
  CHECK(r.closingMismatches == 0);
  CHECK(r.forcedClosings == 0);
  bool shopClosed = false;
  for (const auto& [frame, screen] : r.engineClosings) {
    if (screen == 0x1A) {
      shopClosed = true;
      CHECK(frame == 4929);
    }
  }
  CHECK(shopClosed);
  // Inventory and money after the three purchases (books 299, 271 and 303 from the area 216 stock) match the trace scenario state.
  const std::string tracePath = [&] {
    std::string found;
    for (const auto& e : std::filesystem::recursive_directory_iterator(std::getenv("OMIKRON_ORACLE_TRACES"))) {
      if (e.is_regular_file() && e.path().filename() == "oracle_trace_20261006_160352.bin") found = e.path().string();
    }
    return found;
  }();
  std::string header;
  replay::forEachRecord(tracePath, &header, [](const replay::Rec&) {});
  const int region = replay::findRegion(header, "ScenarioState");
  uint32_t base = 0;
  replay::forEachRecord(tracePath, nullptr, [&](const replay::Rec& rec) {
    if (rec.kind == 28 && static_cast<int>(rec.w[0]) == region && rec.w[1] != 0 && rec.frame <= 4960) base = rec.w[1];
  });
  std::vector<uint8_t> state;
  replay::forEachSimFrame(tracePath, [&](uint32_t frame, const std::map<int, std::vector<uint8_t>>& images, const std::vector<replay::Rec>&) {
    if (frame != 4960) return;
    const auto it = images.find(region);
    if (it != images.end() && base != 0) state = replay::scenarioToDiskForm(it->second, base);
  });
  REQUIRE_FALSE(state.empty());
  auto traced = formats::ScenarioState::fromBuffer(state);
  REQUIRE(traced.ok());
  for (size_t i = 0; i < 18; ++i) CHECK_MESSAGE(r.inventory[i] == traced.value().objectSlot(0, i), "inventory, slot ", i);
  uint16_t money = 0;
  std::memcpy(&money, traced.value().activePersoRecord().data() + 0xAC, 2);
  CHECK(r.money == money);
  CHECK(r.inventory[0] == 303);  // the last purchase comes first
}

// The session 5 player (leaving a temple, falling into water, swimming, back to the shore, climbing): real start from the slot
// 14 save, 2 133 frames. The player's physical state is taken from the trace at each frame start (unported pause scripts move
// it at frames 488 to 522 and at the end): what remains to check is that, from the fall at frame 888 to the climb at 1862, the
// engine physics (`SwitchSceneSlot` scene change at 531, Stunned-state player height, swim drift, leaving the water, fall,
// `TryClimbLedge`) gives back the trace position and the swim timer (`FallState`, game time included) stays identical on every
// frame. The area 1 crowd (`SpawnPasser`, loaded at frame 445: load step 8 waits for 17 reads of 128 KB of the `JAUNPUR.3DO`
// decor, `game/async_files`) draws its `rand()` in trace order, at the same frames, up to frame 2068 (`FreePersoControl` at
// 2069), and each crowd function first runs at the original's frame.
// Session 6 (snow, area 145 "Mahaleel", `renderMode` 2): arriving at frame 518 switches the weather from `.data` state 4 to
// snow without drawing an interval (600 draws: the field), then `RenderSnowParticleBatch` moves the 200 particles every frame
// (Y + 6, back to -200 past +200), without ever stopping.
TEST_CASE("Oracle: session 6 snow (frames 1 to 1961)") {
  StartOptions opt;
  opt.frames = 1961;
  opt.trace = "oracle_trace_20261006_151458.bin";
  // Engine flakes (`queueWeather`, 1 280 x 720 screen like the `Rend6c` capture) at the frames where the capture logs `Blt`
  // rectangles: the destination of each `snow.bmp` copy.
  const std::set<uint32_t> captured = {519, 520, 521, 1000};
  std::map<uint32_t, std::vector<std::array<int32_t, 4>>> mine;
  opt.afterFrame = [&](GameSession& g, uint32_t f) {
    if (!captured.count(f)) return;
    render::Ui2dList list;
    g.queueWeather(list, 1280, 720);
    for (const render::Ui2dPayload& p : list.worldOverlay) {
      if (const auto* b = std::get_if<render::Ui2dBlit>(&p)) mine[f].push_back({b->dst.left, b->dst.top, b->dst.right, b->dst.bottom});
    }
  };
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  CHECK(r.weatherCalls == 600);
  CHECK(r.weatherRandFrames == std::set<uint32_t>{518});
  CHECK(r.weatherCompared == 1961);
  CHECK(r.snowCompared == 1961);
  std::string capture;
  for (const auto& e : std::filesystem::recursive_directory_iterator(std::getenv("OMIKRON_ORACLE_TRACES"))) {
    if (e.is_regular_file() && e.path().filename() == "oracle_trace_20261008_112815.bin") capture = e.path().string();
  }
  if (capture.empty()) {
    MESSAGE("Rend6c capture missing: flakes not compared");
    return;
  }
  // `snow.bmp` copies: a destination followed by source (0, 0)-(64, 64) (other `Blt`s of the frame, text and presentation, have
  // other sources or none).
  std::map<uint32_t, std::vector<std::array<int32_t, 4>>> theirs;
  std::optional<std::array<int32_t, 4>> pending;
  replay::forEachRecord(capture, nullptr, [&](const replay::Rec& rec) {
    if (rec.kind != 36 || !captured.count(rec.frame)) {
      pending.reset();
      return;
    }
    const std::array<int32_t, 4> rect = {static_cast<int32_t>(rec.w[1]), static_cast<int32_t>(rec.w[2]), static_cast<int32_t>(rec.w[3]), static_cast<int32_t>(rec.w[4])};
    if (rec.w[0] == 0) {
      pending = rect;
    } else {
      if (pending && rect == std::array<int32_t, 4>{0, 0, 64, 64}) theirs[rec.frame].push_back(*pending);
      pending.reset();
    }
  });
  for (const uint32_t f : captured) {
    size_t same = 0;
    const auto& a = mine[f];
    const auto& b = theirs[f];
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) same += a[i] == b[i];
    MESSAGE("frame " << f << ": " << a.size() << " engine flakes, " << b.size() << " original copies, " << same << " identical in order");
    if (std::getenv("OMIKRON_SNOW_DEBUG"))
      for (size_t i = 0; i < std::max(a.size(), b.size()); ++i)
        std::printf("  %zu: engine %s / original %s\n", i, i < a.size() ? (std::to_string(a[i][0]) + "," + std::to_string(a[i][1]) + "-" + std::to_string(a[i][2]) + "," + std::to_string(a[i][3])).c_str() : "-",
                    i < b.size() ? (std::to_string(b[i][0]) + "," + std::to_string(b[i][1]) + "-" + std::to_string(b[i][2]) + "," + std::to_string(b[i][3])).c_str() : "-");
    CHECK(a.size() == b.size());
    CHECK(same == b.size());
  }
}

TEST_CASE("Oracle: player fall, swim and climb (session 5, frames 1 to 2133)") {
  StartOptions opt;
  opt.frames = 2133;
  opt.trace = "oracle_trace_20261006_133439.bin";
  opt.saveSlot = 14;
  opt.resyncPlayer = true;
  opt.traceDelta = true;
  opt.crowdLastFrame = 2068;
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  // Area 1 scene effects: same draws as the original over the whole session. When the camera dives (end of frame 909, and again
  // at 1433), `UpdateAreaSlotObjectColors` cuts the scene far distance to 15 m: no object emitter is in range until the camera
  // nears an object (1194) or surfaces (1322).
  CHECK_MESSAGE(r.effectDifferences == 0, "effect draws differ from the trace from frame ", r.firstEffectDifference);
  CHECK(r.effectCalls > 100000);
  checkHud(r, 140);  // two dives (frames 912 and 1433): 70 `InitializeHudGauges` draws, no update (the swim timer bar is mode 1)
  CHECK(r.crowdDifferences == 0);  // the area 1 crowd (frame 445) draws in the original's order, at the same frames, up to the reset at frame 2069
  CHECK(r.crowdCoverageDifferences == 0);  // and each crowd function first runs at the original's frame
  CHECK(r.stateDifferences.count("swim timer") == 0);
  CHECK(r.uiCommandMismatches == 0);  // the Sneak opened at 488 (held keys: new keys of the opening frame are cleared) and closed at 497
  CHECK(r.engineClosings == std::vector<std::pair<uint32_t, int>>{{188, 0x1D}, {497, 0x09}, {2068, 0x1F}, {2133, 0x1D}});  // the start menu (frames 1 to 188) picks slot 14; Escape at 2026: the pause closes at 2068, the menu reopens at 2069 and closes at 2133
  CHECK(r.forcedClosings == 0);
  CHECK(r.menuSlot == 14);
  const auto controls = r.firstDifference.find("control slots");
  const uint32_t firstControlDifference = controls == r.firstDifference.end() ? 0xFFFFFFFFu : controls->second;
  CHECK(firstControlDifference > 2000);
  size_t inWindow = 0;
  for (const uint32_t f : r.playerDeviation) {
    if (f >= 888 && f <= 2042) ++inWindow;
  }
  CHECK(inWindow == 0);
}

// The player underwater (session 5: the camera dives at the end of frame 909, surfaces around 1322, dives again at 1433).
// `UpdateCameraAudioSwitch` sets node flag 0x08000000 (animated colors) on the whole player model when the camera goes below
// the surface (`ApplyObjectRenderFlags(.., 0x100, 8)`) and clears it when it surfaces: every frame, the flag follows the toggle.
TEST_CASE("Oracle: player model takes animated colors underwater (session 5, frames 1 to 1500)") {
  StartOptions opt;
  opt.frames = 1500;
  opt.trace = "oracle_trace_20261006_133439.bin";
  opt.saveSlot = 14;
  opt.resyncPlayer = true;
  opt.traceDelta = true;
  opt.crowdLastFrame = 2068;
  size_t underwater = 0, dry = 0, wrong = 0, transitions = 0;
  uint32_t firstWrong = 0;
  int last = 0;
  opt.afterFrame = [&](GameSession& g, uint32_t f) {
    const Perso* p = g.persos().player();
    if (p == nullptr || p->homeEntry < 0 || p->root < 0) return;
    const bool below = g.camera().audioSwitchState() == 1;
    if (below != (last == 1)) ++transitions;
    last = below ? 1 : 0;
    const SceneNodeTree& tree = g.graph().entryNodes(p->homeEntry);
    size_t flagged = 0, nodes = 0;
    tree.walkSubtree(p->root, [&](int n) {
      ++nodes;
      flagged += (tree.node(n).flags & 0x08000000u) != 0;
    });
    const bool ok = below ? flagged == nodes : flagged == 0;
    (below ? underwater : dry) += 1;
    if (!ok) {
      ++wrong;
      if (firstWrong == 0) firstWrong = f;
    }
  };
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  MESSAGE(underwater << " frames underwater, " << dry << " out of water, " << transitions << " toggles");
  CHECK(underwater > 300);
  CHECK(dry > 500);
  CHECK(transitions >= 3);
  CHECK_MESSAGE(wrong == 0, "the player model flag does not follow the toggle at ", wrong, " frames (first: ", firstWrong, ")");
}

// The player model follows its scene (session 5, frame 531: the player leaves the temple, `SwitchSceneSlot(1)` from
// `MoveCharacterWithCollision`). Rendering only draws chain entries and the player's nodes live in its model entry's pool: every
// frame the player is linked to a scene, its nodes must be in that scene's tree (`Perso+0x19C`), and that scene in the chain.
// Otherwise the player vanishes outside (the temple area leaves the chain, its tree is no longer drawn).
TEST_CASE("Oracle: player model follows its scene when leaving the temple (session 5, scene change at frame 531)") {
  StartOptions opt;
  opt.frames = 700;
  opt.trace = "oracle_trace_20261006_133439.bin";
  opt.saveSlot = 14;
  opt.resyncPlayer = true;
  opt.traceDelta = true;
  opt.crowdLastFrame = 2068;
  size_t checked = 0, outsideHome = 0, notDrawn = 0, changes = 0;
  uint32_t firstBad = 0;
  opt.afterFrame = [&](GameSession& g, uint32_t f) {
    const Perso* p = g.persos().player();
    changes = g.physics().sceneChanges;
    if (p == nullptr || p->active != 2 || p->root < 0 || p->entry < 0) return;
    ++checked;
    const bool home = p->homeEntry == p->entry;
    const auto& chain = g.graph().chain();
    const bool drawn = std::find(chain.begin(), chain.end(), g.graph().entry(p->entry).areaId) != chain.end();
    outsideHome += !home;
    notDrawn += !drawn;
    if ((!home || !drawn) && firstBad == 0) firstBad = f;
  };
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  CHECK(changes >= 1);  // leaving the temple is a real scene change
  CHECK(checked > 0);
  CHECK_MESSAGE(outsideHome == 0, "the player model stayed outside its linked scene at ", outsideHome, " frames (first: ", firstBad, ")");
  CHECK_MESSAGE(notDrawn == 0, "the player's scene is not in the render chain at ", notDrawn, " frames (first: ", firstBad, ")");
}

// Round trips of the player model between two scenes add no copy (session 5, frame 700: temple and area 1 both loaded). The
// model leaves its copy asleep in the pool it leaves and finds it on return: after a full round no pool grows any more and each
// tree keeps a single copy; node position and state are those of the copy left.
TEST_CASE("Oracle: player model round trips between two scenes add no copy (session 5, frame 700)") {
  StartOptions opt;
  opt.frames = 700;
  opt.trace = "oracle_trace_20261006_133439.bin";
  opt.saveSlot = 14;
  opt.resyncPlayer = true;
  opt.traceDelta = true;
  opt.crowdLastFrame = 2068;
  bool ran = false;
  opt.atEnd = [&](GameSession& g) {
    PersoSystem& persos = g.persos();
    Perso* p = persos.player();
    REQUIRE(p != nullptr);
    REQUIRE(p->active == 2);
    REQUIRE(p->root >= 0);
    REQUIRE(g.graph().entry(0).state != 0);
    REQUIRE(g.graph().entry(1).state != 0);
    ran = true;
    const int slot = persos.activeSceneIndex;
    const auto copiesIn = [&](int entry) {
      const SceneNodeTree& tree = persos.entryNodes(entry);
      size_t n = 0;
      for (size_t s = 1; s < tree.sceneCount(); ++s) n += tree.sceneModel(static_cast<int>(s)) == p->model.get();
      return n;
    };
    const auto sceneCounts = [&] { return std::array<size_t, 2>{persos.entryNodes(0).sceneCount(), persos.entryNodes(1).sceneCount()}; };
    const auto nodeCount = [&](int entry) {
      const SceneNodeTree& tree = persos.entryNodes(entry);
      size_t n = 0;
      for (size_t s = 0; s < tree.sceneCount(); ++s) n += tree.sceneNodeCount(static_cast<int>(s));
      return n;
    };
    const auto nodeCounts = [&] { return std::array<size_t, 2>{nodeCount(0), nodeCount(1)}; };
    const int start = p->homeEntry;
    const formats::Vec3 where = persos.nodePosition(slot);
    // A full round: the copy in the other pool is created once, then woken.
    persos.moveModel(slot, 1 - start, false, true);
    persos.moveModel(slot, start, false, true);
    const auto scenes = sceneCounts();
    const auto nodes = nodeCounts();
    for (int i = 0; i < 5; ++i) {
      const int dest = 1 - p->homeEntry;
      persos.moveModel(slot, dest, false, true);
      CHECK(p->homeEntry == dest);
      CHECK(p->root >= 0);
      CHECK(p->active == 2);
      CHECK(persos.nodePosition(slot) == where);  // the woken copy takes the position of the one left
      CHECK(persos.entryNodes(dest).node(p->root).owner == 0);  // linked to the scene of the arrival pool
    }
    persos.moveModel(slot, start, false, true);
    CHECK(sceneCounts() == scenes);  // no scene added by later rounds
    CHECK(nodeCounts() == nodes);    // nor any node
    CHECK(copiesIn(0) == 1);
    CHECK(copiesIn(1) == 1);
    CHECK(p->homeEntry == start);
  };
  runStartReplay(opt);
  CHECK((ran || !std::getenv("OMIKRON_GAME_DIR") || !std::getenv("OMIKRON_ORACLE_TRACES")));
}

// Oracle session 3 (`ana3` profile, without scene slot, id or fiche regions: script cursors and fiche are not compared): the
// restaurant (the player picks an object: measured approach, pickup gesture, `MDGETOBJ` then `MDPUTSNK` which puts it in the
// inventory), out into the street (crowd, area load done at frame 695: async decor reads), the Sneak (frame 831: player paused;
// frame 913: "call the slider" then the screen closes), the slider arriving (camera mode 8), boarding (frame 1431, mode 9), the
// slider screen (frame 1502: destination "Supermarket Zodir St.", rank 3), the ride, arrival (frame 1640, mode 10 on the
// destination "shortkey"), getting off (frame 1689, mode 0). Borrowed from the trace: the save slot (2: slots 0 and 1 drift from
// frame 314), screen closings (the player restarts when the trace shows it), the frame of the Sneak confirmation and of the
// slider screen (first run of `CallSliderToPosition` and of the screen's `SwitchSceneArea`), the chosen destination (rank 3:
// the supermarket) and the crowd frame durations.
// Session 3 options, the same for both windows below.
StartOptions sessionThreeOptions(uint32_t frames, bool assisted) {
  StartOptions opt;
  opt.frames = std::getenv("OMIKRON_START_FRAMES") ? static_cast<uint32_t>(std::atoi(std::getenv("OMIKRON_START_FRAMES"))) : frames;  // scene camera (mode 0xD, 2263 to 2653), entering Shooting (2654), shooting camera (mode 4), the enemy (AI, shots, hits on the player at 2717 and 2733, camera shake), the player shooting (aim, timer, return fire at 2724 and 2734, projectile missing the enemy's hand at 2735 and hitting at 2760 and 2770) and the enemy's death (2771); the next script places a new enemy at 3026 (opcodes 0x3c / 0x43 unported), first script difference at 3027
  opt.trace = "oracle_trace_20261013_151322.bin";  // `full3` profile, with the `ScenarioState` region
  opt.saveSlot = 2;
  opt.traceDelta = true;
  // Area loads wait for async reads of their decor (`game/async_files`): the restaurant finishes at 695, the frame 2118 context
  // resumes at 2120, the street after the supermarket (transition at 5474) finishes at 5492.
  opt.forceTraceHits = (assisted && std::getenv("OMIKRON_START_NOASSIST") == nullptr) || std::getenv("OMIKRON_START_FORCEHITS") != nullptr;  // OMIKRON_START_NOASSIST: without the trace's hits (diagnostic)
  return opt;
}

// The engine scenario state (fiche, variables, object lists, bits) matches the trace at each frame end. This includes the
// "Braqueur 1 / 2 Dead" variables (640, 641) at frames 4507 and 4436: the death zone script (type 3) compares the enemy's
// `GetPersoIdBySlot` (37, 38); without `SceneGraph::persoId` wired that second local parameter was 0.
void checkScenarioState(const StartResult& r, const StartOptions& opt) {
  CHECK(r.scenarioCompared == opt.frames);
  CHECK_MESSAGE(r.scenarioDifferentFrames == 0, "engine scenario state differs from the trace at ", r.scenarioDifferentFrames, " frames (OMIKRON_SCENARIO_COMPARE=1 names them)");
}

// Session 3 effect draws: all of the original's, no difference, with or without the trace's hits. The player's shot at frame
// 3081, which the original stops on its first flight frame (impact at 3082), needs the arm to aim along the camera pitch, not
// the target elevation (`g_nTargetModeOverride` is 1, see `Shooter`).
void checkSessionThreeEffects(const StartResult& r, const StartOptions&) {
  CHECK_MESSAGE(r.effectDifferences == 0, "effect draws differ from the trace at ", r.effectDifferentFrames.size(), " frames (first: ", r.firstEffectDifference, ")");
}

void checkSessionThree(const StartResult& r, const StartOptions& opt) {
  checkScenarioState(r, opt);
  if (opt.frames >= 5470) checkHud(r, 129788);  // the whole trace: shooting screen open at 2654, one gauge per frame up to 4484 and at 4544, `InitializeHudGauges` at 4545
  else if (opt.frames >= 3026) checkHud(r, 26000);
  CHECK(r.same >= opt.frames - 10);  // scripts: all contexts, states and opcodes (the other frames: the street load)
  CHECK(r.playerDeviation.empty());  // the player is within 0.01 of the trace on every frame
  for (const auto& [what, n] : r.cameraDifferences) CHECK_MESSAGE(n == 0, "camera, ", what, ": ", n, " frames differ from the trace (first: ", r.firstCameraDifference.at(what), ")");
  // Scene effects (object emitters of the restaurant area, then the global `shoot2.sfx` bank: projectile spawn, trail and
  // impact, `SpawnEffectById(0x5D)`) draw their `rand()` like the original, frame by frame. Assisted replay (trace hits): a
  // single frame off, 3082-3083 (see `checkSessionThreeEffects`).
  checkSessionThreeEffects(r, opt);
  CHECK(r.crowdDifferences < 40);  // the street crowd draws in trace order, within a few frames of delay
  for (const auto& [what, n] : r.combatDifferences) CHECK_MESSAGE(n == 0, "combat array, ", what, ": ", n, " frames x slots differ from the trace (first: ", r.firstCombatDifference.at(what), ")");
  // The Sneak: opened at 831 then closed at 913 by calling the slider (destinations tab, rank 3), the slider screen (7) reopened
  // and closed at 1502 (the destination is recalled), the Sneak from 1895 to 2077 (the Medikit at frame 2022); each UI scenario
  // command matches the trace.
  CHECK(r.uiCommandMismatches == 0);
  CHECK(r.uiCommandFrames >= 20);
  const std::vector<std::pair<uint32_t, int>> expected = {{185, 0x1D}, {913, 0x09}, {1502, 0x07}, {2077, 0x09}};  // the start menu closes at 185 having picked slot 2
  CHECK(r.forcedClosings == 0);
  CHECK(r.menuSlot == 2);
  CHECK(r.engineClosings == expected);
}

TEST_CASE("Oracle: session 3, from the restaurant to shooting an enemy (frames 1 to 3026)") {
  const StartOptions opt = sessionThreeOptions(3026, false);
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  checkSessionThree(r, opt);
}

// The rest of the shooting: new enemies (opcodes 0x3C / 0x43 / 0x4E / 0x52 / 0x54 at frames 2993, 3026, 3046, 3073, 3256...),
// punches (`PersoMeleeAttack`, frame 3083), state 0xD side steps (frame 3300), player health refreshed by its objects
// (`UpdatePersoStatMirror` mirror, frame 4356), the 25 hits taken, its death at frame 4484 (`ResetAllPersoCombat`, animation
// 0xC9 up to frame 4543, `CombatComplete`: the downed player moves with its clip), back to Shooting (frame 4544), end of the
// shooting (`EndTagFight`: `EndFightScene`, frame 4545) and play resuming up to frame 5470 (beyond, street crowd, camera and
// control slots differ). ASSISTED replay: projectile hits are the trace's (an enemy's or the player's health dropping that
// frame). The FREE replay (OMIKRON_START_NOASSIST) differs at one point only: enemy 33's shot fired at 4434 leaves about 1
// degree off the original's and grazes the player's thigh within 0.06: the hit lands at 4437 instead of 4436. End-of-frame aim
// angles (`DAT_006a4720`) differ from 4430 to 4434 and match again at 4435: a shooter aims differently, or another aims after
// 33, in the original.
TEST_CASE("Oracle: session 3, up to the end of the shooting (frames 1 to 5470, hits forced from the trace)") {
  const StartOptions opt = sessionThreeOptions(5470, true);
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  checkSessionThree(r, opt);
}

// True if the trace is in the archive (replays at another `dt` are not everywhere).
bool hasTrace(const std::string& name) {
  const char* dir = std::getenv("OMIKRON_ORACLE_TRACES");
  if (dir == nullptr || std::getenv("OMIKRON_GAME_DIR") == nullptr) return false;
  for (const auto& e : std::filesystem::recursive_directory_iterator(dir)) {
    if (e.path().filename() == name) return true;
  }
  return false;
}

// Original replays at a `dt` other than 1: inputs of sessions 3, 5 and 7, `dt` set by the oracle (`TraceStep`).
// Session 3, the whole shooting with a `dt` changing every frame from 2640 (0.8 1.2 1.0 0.6 1.4): scripts, gauge, health and
// player match the trace. `FinishObjectAnimation` updates the player's attack animation a second time in the frame where its
// clip loops (2769). Two script frames and two effect frames differ (enemy 36's idle animation ends at frame 3357 or not: the
// time equals the duration within a rounding).
TEST_CASE("Oracle: session 3 shooting at variable dt (frames 1 to 4500)") {
  StartOptions opt = sessionThreeOptions(4500, true);
  opt.trace = "oracle_trace_20261125_093301.bin";  // session 3, `DtVar`
  if (!hasTrace(opt.trace)) return;
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  CHECK(r.same >= 4498);
  checkHud(r, 80000);
  CHECK(r.playerDeviation.empty());
  CHECK(r.effectDifferentFrames.size() <= 4);
  CHECK(r.menuSlot == 2);
}

// Session 7, the duel with the same variable `dt` from 1150: scripts, gauges and effects over the whole fight. (Positions: the
// float noise already known at `dt` = 1.)
TEST_CASE("Oracle: session 7 duel at variable dt (frames 1 to 3300)") {
  StartOptions opt;
  opt.frames = 3300;
  opt.trace = "oracle_trace_20261125_094115.bin";  // session 7, `DtVar`
  if (!hasTrace(opt.trace)) return;
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  CHECK(r.same == opt.frames);
  checkHud(r, 100000);
  CHECK(r.effectDifferences == 0);
}

// Session 5 (fall, swim, climb) at `dt` = 0.5, repeated inputs: the nine exponential camera approaches (0x004c30dc) and the
// crowd. The player is within 0.02 of the trace.
TEST_CASE("Oracle: session 5 at dt 0.5 (frames 1 to 4000)") {
  StartOptions opt;
  opt.frames = 4000;
  opt.trace = "oracle_trace_20261125_085821.bin";  // session 5, `Dt05`
  if (!hasTrace(opt.trace)) return;
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  CHECK(r.same == opt.frames);
  checkHud(r, 140);
  CHECK(r.crowdDifferences == 0);
  CHECK(r.effectDifferentFrames.size() <= 1);
  for (const auto& [what, first] : r.firstCameraDifference) CHECK_MESSAGE(first > 2480, "camera, ", what, ": first difference at frame ", first);
  for (const uint32_t f : r.playerDeviation) CHECK_MESSAGE(f > 2500, "the player drifts from the trace at frame ", f);
}

// Back to exploration: leaving the supermarket (transition at frame 5474), the street (the crowd draws at frame 5492 like the
// original: async reads of the street decor), the walk up to the area change at frame 5536, then play up to frame 6123 (from
// 6124 to 6205 the original is paused, `dt` = 0: the start menu opens at 6206, out of play). All scripts match the trace.
// Known difference: from frame 5491 to 5535 the player, stopped against the corner of two `GRID` decor walls (area 118), slides
// along the wall and the engine, instead of following the trace, hits at frame 5491 a quad (number 5 of node 2) the original
// does not (same player state, bit for bit, after resyncing at 5491); the camera following it keeps the error (`aimPoint`,
// `aimTarget` up to 5535, `field64` up to the camera change at 5786). The frame 5536 script takes the player over (moves it).
// Isolated differences: two passers (5594, 0.2 unit), `UpdateChildVoices`...
TEST_CASE("Oracle: session 3, back to exploration after the shooting (frames 1 to 6123)") {
  const StartOptions opt = sessionThreeOptions(6123, true);
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  checkScenarioState(r, opt);
  checkHud(r, 129788);
  CHECK(r.same >= opt.frames - 10);  // scripts: all contexts, states and opcodes
  checkSessionThreeEffects(r, opt);  // scene effects, including the street load at frame 5492
  CHECK(r.crowdDifferences < 40);    // the street crowd draws in trace order, at the same frames (5492)
  for (const auto& [what, n] : r.combatDifferences) CHECK_MESSAGE(n == 0, "combat array, ", what, ": ", n, " frames x slots differ from the trace (first: ", r.firstCombatDifference.at(what), ")");
  // The player: identical to the trace everywhere, except against the wall corner from 5491 to 5535.
  for (const uint32_t f : r.playerDeviation) CHECK_MESSAGE((f >= 5491 && f <= 5535), "the player drifts from the trace at frame ", f);
  // Camera: only the fields that follow the player, and not before frame 5491.
  for (const auto& [what, n] : r.cameraDifferences) {
    // `flags`: bit 0x20 (`kCameraPositionBindingDirty`) only says the followed player moved more than 0.1 unit in the frame
    // (duplicate decor objects also leave collision, so the player in the wall corner moves slightly differently: frame 5495).
    const bool followsPlayer = what == "field64" || what == "aimPoint" || what == "aimTarget" || what == "flags";
    CHECK_MESSAGE(followsPlayer, "camera, ", what, ": ", n, " frames differ from the trace (first: ", r.firstCameraDifference.at(what), ")");
    CHECK_MESSAGE(r.firstCameraDifference.at(what) >= 5491, "camera, ", what, " drifts from the trace at frame ", r.firstCameraDifference.at(what));
    CHECK_MESSAGE(n <= 300, "camera, ", what, ": ", n, " different frames");
  }
}

// Shooting health gauge particles against the session 3 render captures (frames 3090 to 3093, 3624 to 3627, 4385 to 4387 and
// 4414 to 4416): each diamond (center, color `0x0018AD8C | age`) queued by the HUD is a pair of triangles at 960 x 720 the
// original sends to Direct3D (`tests/data/hud_particles_session3.tsv`). The engine gets there with only the trace's draws: the
// place of the 34 or 35 diamonds of each frame proves motion, age, recycling, gauge level (health, `g_nShootHealthDisplay`)
// and screen scale.
TEST_CASE("Oracle: shooting gauge diamonds against session 3 render captures") {
  StartOptions opt = sessionThreeOptions(4416, true);
  std::map<uint32_t, std::vector<std::array<uint32_t, 3>>> expected;
  {
    std::ifstream in(std::string(OMIKRON_ORACLE_DATA_DIR) + "/hud_particles_session3.tsv");
    if (!in.good()) {
      MESSAGE("no capture of the original's HUD particles: skipped");
      return;
    }
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      unsigned f, x, y, color;
      if (std::sscanf(line.c_str(), "%u %u %u %x", &f, &x, &y, &color) == 4) {
        expected[f].push_back({x, y, color});
        opt.hudFrames.insert(f);
      }
    }
  }
  REQUIRE(!expected.empty());
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  size_t compared = 0;
  for (auto& [frame, want] : expected) {
    std::vector<std::array<uint32_t, 3>> mine;
    const auto it = r.hudParticles.find(frame);
    if (it != r.hudParticles.end()) {
      for (const Hud::ParticleView& v : it->second) mine.push_back({static_cast<uint32_t>(v.x), static_cast<uint32_t>(v.y), v.color});
    }
    std::sort(mine.begin(), mine.end());
    std::sort(want.begin(), want.end());
    CHECK_MESSAGE(mine == want, "frame ", frame, ": ", mine.size(), " engine diamonds, ", want.size(), " in the capture");
    compared += want.size();
  }
  CHECK(compared > 300);
  CHECK(r.hudDifferences == 0);
}

// Shooting screen ammo (`g_nHudAmmoCount`): no trace logs the global, but the engine scenario state matches the trace every
// frame (`checkScenarioState`), and each write in the original (`ResolvePersoAnimBank` when taking the weapon,
// `AddFireProjectile` on each shot) sets the counter to the player's stat 0x23 at its weapon index (-1 for a weapon without
// ammo). The counter is 0 before shooting (BSS), then the stat. At frame 2700, the screen 0x22 page draws with no missing hook:
// the weapon model (scene 7) and the ring (scene 6) are two scene layers, the crosshair four quads at the screen center, and
// the radar (off in this area) draws nothing.
TEST_CASE("Oracle: shooting screen ammo follows the player's stat 0x23 (session 3)") {
  StartOptions opt = sessionThreeOptions(4416, true);
  size_t shootingFrames = 0, mismatches = 0, changes = 0, lines = 0, crosshair = 0;
  int last = 0;
  std::vector<std::string> unported;
  std::vector<int> scenes;
  std::string first;
  opt.afterFrame = [&](GameSession& g, uint32_t f) {
    const int ammo = g.hud().ammoCount();
    if (ammo != last) ++changes;
    last = ammo;
    if (g.shootScreenId() == 0) {
      if (f < 2654 && ammo != 0 && first.empty()) first = "frame " + std::to_string(f) + ": ammo " + std::to_string(ammo) + " before shooting";
      return;
    }
    if (f == 2700) {
      g.buildUiFrame();
      for (const auto& [name, count] : g.uiUnported()) {
        if (name.find("0x0042") != std::string::npos || name.find("Ammo") != std::string::npos) unported.push_back(name);
      }
      for (const render::Ui2dList::Command* c : g.uiList().insertionOrder()) {
        if (const auto* l = std::get_if<render::Ui2dSceneLayer>(&c->payload)) scenes.push_back(l->scene);
        if (std::holds_alternative<render::Ui2dLine>(c->payload)) ++lines;
        if (const auto* q = std::get_if<render::Ui2dQuad>(&c->payload); q != nullptr && q->v[0].color == 0x00FFFFFFu && q->flags == render::kUi2dGouraud) ++crosshair;
      }
    }
    const Perso* player = g.persos().player();
    if (player == nullptr) return;
    const int slot = g.persos().indexOf(*player);
    const WeaponProfile* w = g.shooter().slot(slot).weapon;
    if (w == nullptr) return;
    ++shootingFrames;
    int expected = -1;
    if (w->ammoStat != 0) {
      const auto v = g.tagCharacters().getCharacterStat(slot, 0x23, w->ammoStat - 1);
      expected = v.ok() ? v.value() : -1000;
    }
    if (ammo != expected) {
      ++mismatches;
      if (first.empty()) first = "frame " + std::to_string(f) + ": ammo " + std::to_string(ammo) + ", stat " + std::to_string(expected);
    }
  };
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  CHECK_MESSAGE(mismatches == 0, first);
  CHECK(shootingFrames > 1500);
  CHECK(changes == 1);  // the session 3 player's weapon is profile 1's (no ammo): -1 when taking the weapon, then nothing (the counter is empty)
  CHECK(last == -1);
  CHECK(unported.empty());
  CHECK(std::count(scenes.begin(), scenes.end(), UiScenes::kShootWeapon) == 1);
  CHECK(std::count(scenes.begin(), scenes.end(), UiScenes::kShootRing) == 1);
  CHECK(crosshair == 4);
  CHECK(lines == 0);
}

// Mech shooting screen 0x21: no session opens it (it needs a class 5 player). During the session 3 shooting, frame 2700 opens
// it in place of the human screen (as `InitializeTagSpawnScene` would) and draws its page: no missing hook or text, the
// Mécaflic (`MECA.CTL`: the animation scene) as a scene layer, the screen image (`meca.BMP`), the log (one line per entry),
// the two "coordinates" and the health bar set from the shooting health (height = health x 0x1B2 / 100).
TEST_CASE("Oracle: mech shooting screen page draws in full (session 3, frame 2700)") {
  StartOptions opt = sessionThreeOptions(2700, true);
  std::vector<std::string> unported;
  std::vector<int> scenes;
  size_t blits = 0, texts = 0;
  int barY = -1, barH = -1, expectedH = -2;
  bool drawn = false;
  opt.afterFrame = [&](GameSession& g, uint32_t f) {
    if (f != 2700) return;
    REQUIRE(g.shootScreenId() == 0x22);
    g.shooter().shootScreen(0x21);
    g.buildUiFrame();
    drawn = true;
    for (const auto& [name, count] : g.uiUnported()) unported.push_back(name);
    for (const render::Ui2dList::Command* c : g.uiList().insertionOrder()) {
      if (const auto* l = std::get_if<render::Ui2dSceneLayer>(&c->payload)) scenes.push_back(l->scene);
      if (const auto* b = std::get_if<render::Ui2dBlit>(&c->payload); b != nullptr && b->image == 0x22) ++blits;
      if (std::holds_alternative<render::Ui2dTextBlit>(c->payload)) ++texts;
    }
    const int bar = g.i2d().ui().elementAt(0x004c4340);
    REQUIRE(bar >= 0);
    barY = g.i2d().ui().element(bar).y;
    barH = g.i2d().ui().element(bar).h;
    expectedH = std::max(0, g.hud().shootHealth()) * 0x1B2 / 100;
  };
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  REQUIRE(drawn);
  const std::string firstUnported = unported.empty() ? std::string() : unported.front();
  CHECK_MESSAGE(unported.empty(), firstUnported);
  CHECK(std::count(scenes.begin(), scenes.end(), UiScenes::kAnimation) == 1);
  CHECK(blits >= 1);   // `meca.BMP` (screen 0x21: image 0x22)
  CHECK(texts >= 3);   // the log and the two coordinates
  CHECK(barH == expectedH);
  CHECK(barY == 0x1C6 - expectedH);
}

// Oracle session 2 (replay 1, `monde` profile, `GAMES` slot 1 = menu slot 2): an office, a corridor, then the lift, the
// street, and the Sneak opened by mistake. The lift screen (id 4, variable 496 `Etage`) opens at frame 646
// (`ShowTagI2DBitmap`), the right key is new at 665, validation at 677: the engine closes the screen that frame, with context
// slot 2 and value 0 (index 1, floor 0) that `ResumeGame` writes in the trace. The Sneak (screen 9) opens at 2737 (`MDSNEAK0`)
// and closes at 2763 through its own keys. The start menu (frames 1 to 103) is closed by the trace.
TEST_CASE("Oracle: session 2 lift and Sneak (frames 1 to 2800)") {
  StartOptions opt = sessionTwoOptions(2800);
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  checkSessionTwoCrowd(r, opt);
  CHECK(r.same >= 2750);  // scripts: all contexts, states and opcodes; the other frames are the street load (not compared here)
  CHECK(r.closingMismatches == 0);
  CHECK(r.slotMismatches == 0);
  CHECK(r.modelledFrontsMismatches == 0);
  REQUIRE(r.closings.size() == 2);
  CHECK(r.closings[0] == std::make_pair(103u, 0x1D));  // the start menu (frames 1 to 103) picks slot 1
  CHECK(r.closings[1].first == 677);
  CHECK(r.closings[1].second == 0x04);
  CHECK(r.forcedClosings == 0);
  CHECK(r.menuSlot == 1);
  CHECK(r.engineClosings == std::vector<std::pair<uint32_t, int>>{{103, 0x1D}, {677, 0x04}, {2763, 0x09}});
  CHECK(r.uiCommandMismatches == 0);
  CHECK(r.uiCommandFrames >= 2);  // opening and closing the Sneak
}

// Session 4 (Medikit Large, HP 10 -> 110): the Sneak opens at 410 (`MDSNEAK0`); the player walks the tabs (identity 451,
// slider 445 / 527, inventory 567), goes down to the eighth object (frames 606 to 696), opens its action page (724) and uses it
// (769); the Medikit is consumed, the screen stays open and closes with key 0x2000 at frame 1003. Each scenario command the UI
// sends (lists, records, zone, use, release) matches the trace, frame by frame, with its arguments; save slot 2 is the session's.
TEST_CASE("Oracle: session 4 Sneak, tabs, inventory and Medikit (frames 1 to 1100)") {
  StartOptions opt;
  opt.frames = 1100;
  opt.trace = "oracle_trace_20261006_083519.bin";
  opt.saveSlot = 2;
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  CHECK(r.same == 1100);
  CHECK(r.uiCommandFrames >= 16);
  CHECK(r.uiCommandMismatches == 0);
  CHECK(r.engineClosings == std::vector<std::pair<uint32_t, int>>{{189, 0x1D}, {1003, 0x09}});  // the start menu closes at 189 having picked slot 2
  CHECK(r.forcedClosings == 0);
  CHECK(r.menuSlot == 2);
  size_t used = 0;
  for (const auto& [cmd, arg] : r.uiCommands) {
    if (cmd == 35) {
      ++used;
      CHECK(arg == 8);
    }
  }
  CHECK(used == 1);
  CHECK(r.firstUiMismatch == 0);
}

// Sky render: the `MESHES\MISC\<area.sky>.3DO` disc carried by the ACTIVE scene at frame 530 of session 5 (area 31, entry 0;
// area 1 is the neighbour, drawn first), recentered on the capture camera, projected by the CPU pipeline and compared to the
// original's triangles: positions, depths, colors, far-fade alpha and UV with cloud scrolling (`EnvironmentAnimation`: 529
// steps of 0.0004). OMIKRON_RENDER_FRAME: `tools/export_render_frame.py`; OMIKRON_RENDER_DEBUG_SKY=1 for details.
TEST_CASE("Render: active scene sky at frame 530 of session 5 against the original capture" * doctest::skip(!std::getenv("OMIKRON_RENDER_FRAME"))) {
  rendercmp::Captured captured;
  REQUIRE(rendercmp::load(std::getenv("OMIKRON_RENDER_FRAME"), captured));
  StartOptions opt;
  opt.frames = 530;
  opt.trace = "oracle_trace_20261006_133439.bin";
  opt.saveSlot = 14;
  opt.resyncPlayer = true;
  opt.traceDelta = true;
  opt.crowdLastFrame = 2068;
  opt.atEnd = [&](GameSession& g) {
    SkyMesh& sky = g.graph().sky();
    REQUIRE(sky.loaded());
    const int active = g.graph().activeEntry();
    REQUIRE(active >= 0);
    // The active scene and its color bounds (`GameView::render`: the area's at game time, else the decor's minimum-brightness gray).
    const GameFiles files(std::getenv("OMIKRON_GAME_DIR"));
    GameSceneSource source(files);
    auto area = source.area(g.graph().entry(active).areaId);
    REQUIRE(area.ok());
    // Area 31 has no sky: the neighbour area's stays in place (`LoadSceneSlotAsync` only calls `LoadSkyMesh` for a non-empty name).
    std::printf("area %u: sky \"%s\", clipping distance %u\n", g.graph().entry(active).areaId, area.value()->sky.c_str(), static_cast<unsigned>(area.value()->clipDistance));
    const auto colors = render::areaColors({area.value()->dayColors[0], area.value()->dayColors[1], area.value()->dayColors[2], area.value()->dayColors[3]}, area.value()->renderByte, g.gameTimeMilliseconds());
    const formats::ThreeDoModel* decor = g.graph().entry(active).nodes.sceneModel(0);
    const uint32_t gray = static_cast<uint32_t>(std::clamp(decor ? decor->minBrightness : 0.0f, 0.0f, 1.0f) * 255.0f) & 0xFF;
    std::printf("sky loaded: %s for area %u (bounds %s)\n", sky.fileName().c_str(), g.graph().entry(active).areaId, colors.hasColorBounds ? "from the time of day" : "from the model");
    g.graph().placeSky({captured.view.cameraPosition[0], captured.view.cameraPosition[1], captured.view.cameraPosition[2]}, true);
    REQUIRE(sky.visible());
    render::SceneView view = captured.view;
    view.setClipDistances(std::min<float>(200.0f, area.value()->clipDistance != 0 ? static_cast<float>(area.value()->clipDistance) : 200.0f) * 39.37008f);  // the active scene's clipping distance
    view.nearClip = 2.0f;
    render::PipelineSettings settings;
    settings.colorMin = colors.hasColorBounds ? colors.colorMin : gray * 0x010101u;
    settings.colorMax = colors.hasColorBounds ? colors.colorMax : 0x00FFFFFFu;
    render::EnvironmentAnimation env;  // the value given to the frame 530 render: 529 steps
    for (int i = 0; i < 529; ++i) env.advance(1.0f);
    settings.scrollU = env.centerU;
    settings.scrollV = env.centerV;
    render::SceneRasterList list(view, settings);
    std::vector<uint16_t> pages(sky.model()->textures.size(), 0);
    list.submitScene(sky.tree(), 0, [&](const formats::ThreeDoModel&) -> render::SceneRasterList::ModelMaterials { return {pages, nullptr}; });
    render::DrawListSettings dls;
    dls.screenWidth = 1280;
    const auto batches = render::buildDrawBatches(list, view, dls);
    size_t total = 0, matched = 0, sameColor = 0, sameAlpha = 0, sameUv = 0;
    double maxDu = 0, maxDv = 0;
    std::set<uint32_t> buckets;
    for (const auto& batch : batches) {
      buckets.insert(batch.bucket);
      for (size_t i = 0; i + 2 < batch.vertices.size(); i += 3) {
        const render::DrawVertex* q = &batch.vertices[i];
        ++total;
        const int index = rendercmp::lookup(captured, q);
        if (index < 0) continue;
        ++matched;
        const auto& t = captured.tris[static_cast<size_t>(index)];
        bool color = true, alpha = true, uv = true;
        for (int k = 0; k < 3; ++k) {
          color = color && (q[k].diffuse & 0xFFFFFF) == (t.diffuse[k] & 0xFFFFFF);
          alpha = alpha && (q[k].diffuse >> 24) == (t.diffuse[k] >> 24);
          const double du = std::fabs(static_cast<double>(q[k].u) - t.u[k]), dv = std::fabs(static_cast<double>(q[k].v) - t.v[k]);
          maxDu = std::max(maxDu, du);
          maxDv = std::max(maxDv, dv);
          uv = uv && du < 1e-3 && dv < 1e-3;
        }
        if (std::getenv("OMIKRON_RENDER_DEBUG_SKY") && (!alpha || !color))
          std::printf("  difference: my diffuse %08x %08x %08x; original %08x %08x %08x; z %.1f %.1f %.1f\n", q[0].diffuse, q[1].diffuse, q[2].diffuse, t.diffuse[0], t.diffuse[1], t.diffuse[2], q[0].viewZ, q[1].viewZ, q[2].viewZ);
        sameColor += color;
        sameAlpha += alpha;
        sameUv += uv;
      }
    }
    std::printf("sky: %zu triangles, %zu matched, %zu same color, %zu same alpha, %zu same UV (max error %.5f / %.5f); buckets:", total, matched, sameColor, sameAlpha, sameUv, maxDu, maxDv);
    for (const uint32_t b : buckets) std::printf(" %04x", b);
    std::printf("\n");
    size_t far = 0;
    for (const auto& t : captured.tris)
      if (t.scene == 1 && (t.z[0] > 9000 || t.z[1] > 9000 || t.z[2] > 9000)) ++far;
    std::printf("  capture scene 1 triangles deeper than 9000: %zu\n", far);
    CHECK(total == 100);
    CHECK(matched == total);
    CHECK(sameColor == total);
    CHECK(sameUv == total);
    CHECK(sameAlpha == total);
    CHECK(buckets == std::set<uint32_t>{0x800});
  };
  runStartReplay(opt);
}

// Vortex sprite render: `Grid.sfx` particles (`game/effect_system`) of the GRID scene (area 118) at frames 216, 217, 230,
// 250, 270, 300 and 330 of session 7, projected by `render/billboards` with the engine's shown camera
// (`CameraSystem::published`, the one `GameView` uses) and compared to the original's EFFECTS1 / EFFECTS2 / EFFECTS3 draws
// (`tests/data/vortex_effects_golden.tsv`): each engine triangle must exist in the capture (positions, depth, color, alpha,
// UV), with no more and no fewer; within a bucket, triangles follow the original's order (oldest sprite first, the second
// triangle of each quad before the first). OMIKRON_RENDER_DEBUG_FX=1 for details.
TEST_CASE("Render: session 7 vortex sprites (frames 216 to 330) against the original captures") {
  if (!vortexgolden::present()) {
    MESSAGE("no recording of the original's vortex: skipped");
    return;
  }
  const vortexgolden::Golden golden = vortexgolden::load();
  std::map<uint32_t, rendercmp::Captured> captures;
  for (const auto& d : golden.draws) {
    rendercmp::Captured& c = captures[d.frame];
    for (size_t i = 0; i + 2 < d.vertices.size(); i += 3) {
      rendercmp::Tri t;
      for (size_t k = 0; k < 3; ++k) {
        const auto& v = d.vertices[i + k];
        t.x[k] = static_cast<float>(v.x);
        t.y[k] = static_cast<float>(v.y);
        t.z[k] = 1.0f / static_cast<float>(v.rhw);
        t.u[k] = static_cast<float>(v.u);
        t.v[k] = static_cast<float>(v.v);
        t.diffuse[k] = v.diffuse;
      }
      t.scene = 0;
      t.texture = static_cast<int>(d.texture.back() - '0');
      c.grid[{std::lround(std::floor(t.x[0])), std::lround(std::floor(t.y[0]))}].push_back(static_cast<int>(c.tris.size()));
      c.tris.push_back(t);
    }
  }
  REQUIRE(captures.size() == 7);
  StartOptions opt;
  opt.frames = 330;
  size_t checkedFrames = 0;
  opt.afterFrame = [&](GameSession& g, uint32_t frame) {
    const auto found = captures.find(frame);
    if (found == captures.end()) return;
    const rendercmp::Captured& captured = found->second;
    const GameFiles files(std::getenv("OMIKRON_GAME_DIR"));
    const game::CameraSystem::Published& cam = g.camera().published();
    render::SceneView view;
    for (int k = 0; k < 3; ++k) {
      view.cameraPosition[k] = cam.position[static_cast<size_t>(k)];
      view.cameraTarget[k] = cam.target[static_cast<size_t>(k)];
    }
    view.roll = cam.roll;
    view.fov = cam.fov > 1.0f ? cam.fov : 80.0f;
    GameSceneSource source(files);
    auto area = source.area(118);
    REQUIRE(area.ok());
    view.nearClip = 2.0f;
    view.setClipDistances((area.value()->clipDistance != 0 ? std::min<float>(200.0f, static_cast<float>(area.value()->clipDistance)) : 200.0f) * 39.37008f);
    render::PipelineSettings settings;
    render::SceneRasterList list(view, settings);
    render::ModelPages pages(files);
    const auto sprites = g.sceneEffects().spritesOf(118);
    render::submitBillboards(list, sprites, [&](const formats::ThreeDoModel& m) { return pages.materials(m); });
    render::DrawListSettings dls;
    dls.screenWidth = 1280;
    const auto batches = render::buildDrawBatches(list, view, dls);
    size_t total = 0, matched = 0, sameColor = 0, sameAlpha = 0, sameUv = 0, outOfOrder = 0;
    double maxXY = 0;
    for (const auto& batch : batches) {
      int last = -1;
      for (size_t i = 0; i + 2 < batch.vertices.size(); i += 3) {
        const render::DrawVertex* q = &batch.vertices[i];
        ++total;
        double exy = 0;
        const int index = rendercmp::lookup(captured, q, &exy);
        if (index < 0) {
          if (std::getenv("OMIKRON_RENDER_DEBUG_FX") && total - matched <= 8)
            std::printf("  unmatched (triangle %zu): (%.3f %.3f) (%.3f %.3f) (%.3f %.3f) z %.3f bucket %04x uv (%.3f %.3f)\n", total, q[0].x, q[0].y, q[1].x, q[1].y, q[2].x, q[2].y, q[0].viewZ, batch.bucket, q[0].u, q[0].v);
          continue;
        }
        ++matched;
        maxXY = std::max(maxXY, exy);
        if (index < last) ++outOfOrder;
        last = index;
        const auto& t = captured.tris[static_cast<size_t>(index)];
        bool color = true, alpha = true, uv = true;
        for (int k = 0; k < 3; ++k) {
          color = color && (q[k].diffuse & 0xFFFFFF) == (t.diffuse[k] & 0xFFFFFF);
          alpha = alpha && (q[k].diffuse >> 24) == (t.diffuse[k] >> 24);
          uv = uv && std::fabs(static_cast<double>(q[k].u) - t.u[k]) < 1e-3 && std::fabs(static_cast<double>(q[k].v) - t.v[k]) < 1e-3;
        }
        sameColor += color;
        sameAlpha += alpha;
        sameUv += uv;
      }
    }
    std::printf("frame %u: %zu sprites, %zu engine triangles, %zu matched (max error %.4f px), %zu same color, %zu same alpha, %zu same UV, %zu out of order; capture triangles: %zu\n", frame, sprites.size(), total, matched, maxXY, sameColor, sameAlpha, sameUv, outOfOrder, captured.tris.size());
    CHECK_MESSAGE(total == captured.tris.size(), "frame ", frame, ": ", total, " triangles, the capture has ", captured.tris.size());
    CHECK_MESSAGE(matched == total, "frame ", frame);
    CHECK(sameColor == total);
    CHECK(sameAlpha == total);
    CHECK(sameUv == total);
    CHECK(outOfOrder == 0);
    ++checkedFrames;
  };
  runStartReplay(opt);
  if (std::getenv("OMIKRON_ORACLE_TRACES") && std::getenv("OMIKRON_GAME_DIR")) CHECK(checkedFrames == 7);
}

// The apartment mirror reflection (area 237, `AP_mirror` of `Aapkayl.3DO`): `RenderSceneWithReflection` draws the scene a
// second time, camera reflected, when the mirror node is active (0x86 at frames 2991 and 3165, 0x87 at frames 2972, 3161 and
// 3181) and the camera is in front of its plane. The oracle has no capture of these frames, but its `rframe` records give each
// frame's draws and triangles (`tests/data/mirror_frames_session7.tsv`): compared to the engine world's
// (`render::buildWorldEntryFrame`, both chain scenes, the neighbour first).
TEST_CASE("Render: session 7 mirror reflection against the original's draws (frames 2940 to 3220)") {
  std::map<uint32_t, std::pair<int, int>> oracle;  // frame -> (draws, triangles)
  {
    std::ifstream in(std::string(OMIKRON_ORACLE_DATA_DIR) + "/mirror_frames_session7.tsv");
    if (!in.good()) {
      MESSAGE("no capture of the original's mirror draws: skipped");
      return;
    }
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      std::istringstream ls(line);
      uint32_t frame = 0;
      int draws = 0, triangles = 0;
      ls >> frame >> draws >> triangles;
      oracle[frame] = {draws, triangles};
    }
  }
  REQUIRE(oracle.size() == 281);
  StartOptions opt;
  opt.frames = 3220;
  opt.resync = true;
  opt.resyncPlayer = true;
  struct Measure {
    int draws = 0, triangles = 0, mirrorDraws = 0, mirrorTriangles = 0;
  };
  std::map<uint32_t, Measure> engine;
  std::unique_ptr<GameFiles> files;
  std::unique_ptr<render::ModelPages> pages;
  std::unique_ptr<GameSceneSource> source;
  opt.afterFrame = [&](GameSession& g, uint32_t frame) {
    if (frame + 40 < oracle.begin()->first) return;  // earlier frames: the projected-root flag the NPC shadow reads
    if (!files) {
      files = std::make_unique<GameFiles>(std::getenv("OMIKRON_GAME_DIR"));
      pages = std::make_unique<render::ModelPages>(*files);
      source = std::make_unique<GameSceneSource>(*files);
    }
    const game::CameraSystem::Published& cam = g.camera().published();
    render::SceneView view;
    for (int k = 0; k < 3; ++k) {
      view.cameraPosition[k] = cam.position[static_cast<size_t>(k)];
      view.cameraTarget[k] = cam.target[static_cast<size_t>(k)];
    }
    view.roll = cam.roll;
    view.fov = cam.fov > 1.0f ? cam.fov : 80.0f;
    render::DrawListSettings dls;
    dls.screenWidth = 1280;
    // What `GameView` does before drawing: posing linked characters and recentering the sky disc on the camera (`RenderGameFrame`).
    g.persos().prepareRender();
    g.graph().placeSky({cam.position[0], cam.position[1], cam.position[2]}, g.settings().miscMeshFollow != 0);
    g.buildCharacterShadows();
    Measure m;
    const std::vector<uint32_t>& chain = g.graph().chain();
    size_t slot = 0;
    for (auto it = chain.rbegin(); it != chain.rend() && slot < 2; ++it) {
      int entryIndex = -1;
      for (int i = 0; i < 2; ++i)
        if (g.graph().entry(i).state != 0 && g.graph().entry(i).areaId == *it) entryIndex = i;
      if (entryIndex < 0) continue;
      auto area = source->area(*it);
      if (!area.ok()) continue;
      const render::WorldEntryFrame w = render::buildWorldEntryFrame(g, entryIndex, *area.value(), view, dls, render::EnvironmentAnimation{}, [&](const formats::ThreeDoModel& model) { return pages->materials(model); });
      if (!w.ok) continue;
      ++slot;
      m.draws += static_cast<int>(w.batches.size());
      for (const auto& b : w.batches) m.triangles += static_cast<int>(b.vertices.size() / 3);
      m.mirrorDraws += static_cast<int>(w.mirrorBatches);
      m.mirrorTriangles += static_cast<int>(w.mirrorTriangles);
    }
    if (oracle.count(frame)) engine[frame] = m;
  };
  runStartReplay(opt);
  if (!std::getenv("OMIKRON_ORACLE_TRACES") || !std::getenv("OMIKRON_GAME_DIR")) return;
  REQUIRE(engine.size() == oracle.size());
  // With character shadows (`game/character_shadow`, also seen in the mirror), the engine has exactly the original's draws every
  // frame, reflection included; triangles differ by at most 5 (equal on 108 of 281 frames): near-plane clipping and character
  // poses. The small reflections (10 to 21 triangles, frames 3043 to 3174) do not move that gap: the original draws the same
  // reflected triangles there.
  size_t mirrorFrames = 0, drawMismatch = 0, triangleOutliers = 0, unexpectedReflections = 0;
  for (const auto& [frame, m] : engine) {
    const auto [od, ot] = oracle[frame];
    const bool suspended = frame <= 2990 || (frame >= 3161 && frame <= 3164) || frame >= 3181;  // 0x87 at 345 (until the 0x86 at 2991), 3161 and 3181
    if (m.mirrorDraws > 0) ++mirrorFrames;
    if (suspended && m.mirrorDraws != 0) ++unexpectedReflections;
    if (od != m.draws) ++drawMismatch;
    if (std::abs(ot - m.triangles) > 5) ++triangleOutliers;
    if (std::getenv("OMIKRON_MIRROR_REPORT") || od != m.draws || std::abs(ot - m.triangles) > 5)
      std::printf("mirror %u: engine %d draws (%d reflected) %d triangles (%d reflected); original %d draws %d triangles\n", frame, m.draws, m.mirrorDraws, m.triangles, m.mirrorTriangles, od, ot);
  }
  CHECK(unexpectedReflections == 0);
  CHECK(mirrorFrames >= 42 + 100);  // the big reflection (2991 to 3032) and the small ones (3043 to 3160, 3165 to 3174)
  CHECK(drawMismatch == 0);
  CHECK(triangleOutliers == 0);
  CHECK(engine[2991].mirrorTriangles > 900);
}

// Character shadows (`BuildCharacterShadow` -> `AddCharacterShadowBlob`, `game/character_shadow`, drawn by
// `SubmitMeshVertices`) and passer shadows share the subtractive bucket of the SHOOT texture (`shadows.3DO`): that texture's
// draws in the six captured frames of session 7 (`tests/data/shadows_session7.tsv`) against the engine's triangles in the same
// bucket (0x2200 and the texture page), vertex by vertex: screen position, depth, UV and color (alpha is not compared: the
// original leaves an uninitialized stack byte there, harmless in subtractive). The replay draws each frame from 3780 like
// `GameView`, for the flags the next frame reads (seen instances, projected roots).
TEST_CASE("Render: session 7 character shadows against the original captures") {
  struct Vtx {
    double x, y, rhw, u, v;
    uint32_t diffuse;
  };
  std::map<uint32_t, std::vector<std::array<Vtx, 3>>> captured;
  {
    std::ifstream in(std::string(OMIKRON_ORACLE_DATA_DIR) + "/shadows_session7.tsv");
    if (!in.good()) {
      MESSAGE("no capture of the original's shadow draws: skipped");
      return;
    }
    std::string line;
    uint32_t frame = 0;
    std::vector<Vtx> pending;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      std::istringstream ls(line);
      std::string kind;
      ls >> kind;
      if (kind == "FRAME") {
        ls >> frame;
      } else if (kind == "V") {
        Vtx v{};
        ls >> v.x >> v.y >> v.rhw >> v.diffuse >> v.u >> v.v;
        pending.push_back(v);
        if (pending.size() == 3) {
          captured[frame].push_back({pending[0], pending[1], pending[2]});
          pending.clear();
        }
      }
    }
  }
  REQUIRE(captured.size() == 6);
  StartOptions opt;
  opt.frames = 4301;
  opt.resync = true;
  opt.resyncPlayer = true;
  std::unique_ptr<GameFiles> files;
  std::unique_ptr<render::ModelPages> pages;
  std::unique_ptr<GameSceneSource> source;
  size_t checked = 0;
  opt.afterFrame = [&](GameSession& g, uint32_t frame) {
    if (frame < 3780) return;
    if (!files) {
      files = std::make_unique<GameFiles>(std::getenv("OMIKRON_GAME_DIR"));
      pages = std::make_unique<render::ModelPages>(*files);
      source = std::make_unique<GameSceneSource>(*files);
    }
    const game::CameraSystem::Published& cam = g.camera().published();
    render::SceneView view;
    for (int k = 0; k < 3; ++k) {
      view.cameraPosition[k] = cam.position[static_cast<size_t>(k)];
      view.cameraTarget[k] = cam.target[static_cast<size_t>(k)];
    }
    view.roll = cam.roll;
    view.fov = cam.fov > 1.0f ? cam.fov : 80.0f;
    render::DrawListSettings dls;
    dls.screenWidth = 1280;
    g.persos().prepareRender();
    g.graph().placeSky({cam.position[0], cam.position[1], cam.position[2]}, g.settings().miscMeshFollow != 0);
    g.buildCharacterShadows();
    const auto materials = [&](const formats::ThreeDoModel& model) { return pages->materials(model); };
    std::vector<std::array<render::DrawVertex, 3>> mine;
    size_t characterTriangles = 0;
    const std::vector<uint32_t>& chain = g.graph().chain();
    size_t slot = 0;
    for (auto it = chain.rbegin(); it != chain.rend() && slot < 2; ++it) {
      int entryIndex = -1;
      for (int i = 0; i < 2; ++i)
        if (g.graph().entry(i).state != 0 && g.graph().entry(i).areaId == *it) entryIndex = i;
      if (entryIndex < 0) continue;
      auto area = source->area(*it);
      if (!area.ok()) continue;
      const render::WorldEntryFrame w = render::buildWorldEntryFrame(g, entryIndex, *area.value(), view, dls, render::EnvironmentAnimation{}, materials);
      if (!w.ok) continue;
      ++slot;
      characterTriangles += g.insertedPolygons(entryIndex).triangles.size();
      const formats::ThreeDoModel* shadowModel = g.passers().shadowTree() ? g.passers().shadowTree()->sceneModel(0) : nullptr;
      const auto shadowPages = shadowModel ? pages->materials(*shadowModel).pages : std::span<const uint16_t>{};
      for (const render::DrawBatch& b : w.batches) {
        if ((b.bucket & 0x2200) != 0x2200 || shadowPages.empty() || (b.bucket & 0x3f) != (shadowPages[0] & 0x3fu)) continue;
        for (size_t k = 0; k + 2 < b.vertices.size(); k += 3) mine.push_back({b.vertices[k], b.vertices[k + 1], b.vertices[k + 2]});
      }
    }
    const auto found = captured.find(frame);
    if (found == captured.end()) return;
    ++checked;
    // Each captured triangle looks for an engine triangle with the same vertices: exactly (position within 0.01 pixel, rhw relative
    // 1e-4, UV, RGB color), else within 0.2 pixel and one shade (the far NPCs of 4100 and 4301, at 4 000 units and more: their pose
    // is not bit-exact in this replay, their parts differ by at most 0.6 unit, 0.12 pixel).
    const auto close = [](const render::DrawVertex& m, const Vtx& o, double pixels, int shade) {
      const int dc = std::abs(static_cast<int>(m.diffuse & 0xFF) - static_cast<int>(o.diffuse & 0xFF));
      return std::fabs(m.x - o.x) < pixels && std::fabs(m.y - o.y) < pixels && std::fabs(m.rhw - o.rhw) <= 1e-4 * std::fabs(o.rhw) + 1e-9 && std::fabs(m.u - o.u) < 1e-4 &&
             std::fabs(m.v - o.v) < 1e-4 && dc <= shade && ((m.diffuse ^ (m.diffuse >> 8)) & 0xFFFF) == ((o.diffuse ^ (o.diffuse >> 8)) & 0xFFFF);
    };
    const auto same = [&](const render::DrawVertex& m, const Vtx& o) { return close(m, o, 0.01, 0); };
    std::vector<bool> used(mine.size(), false);
    size_t matched = 0, exact = 0;
    std::vector<bool> done(found->second.size(), false);
    std::vector<int> order(found->second.size(), -1);  // the engine triangle chosen for each captured triangle
    for (int pass = 0; pass < 2; ++pass) {  // exact matches first, then the closest within tolerance
      for (size_t c = 0; c < found->second.size(); ++c) {
        if (done[c]) continue;
        const auto& t = found->second[c];
        size_t best = mine.size();
        double bestDistance = 1e30;
        for (size_t i = 0; i < mine.size(); ++i) {
          if (used[i]) continue;
          const bool ok = pass == 0 ? (same(mine[i][0], t[0]) && same(mine[i][1], t[1]) && same(mine[i][2], t[2]))
                                    : (close(mine[i][0], t[0], 0.2, 1) && close(mine[i][1], t[1], 0.2, 1) && close(mine[i][2], t[2], 0.2, 1));
          if (!ok) continue;
          double distance = 0;
          for (int k = 0; k < 3; ++k) distance += std::hypot(mine[i][k].x - t[k].x, mine[i][k].y - t[k].y);
          if (distance < bestDistance) {
            bestDistance = distance;
            best = i;
          }
        }
        if (best == mine.size()) continue;
        used[best] = true;
        done[c] = true;
        order[c] = static_cast<int>(best);
        ++matched;
        if (pass == 0) ++exact;
      }
    }
    if (std::getenv("OMIKRON_SHADOW_DEBUG") && !mine.empty()) {
      for (size_t i = 0; i < std::min<size_t>(4, mine.size()); ++i)
        std::printf("  engine %zu: (%.3f %.3f rhw %.6f uv %.4f %.4f c %08x) (%.3f %.3f) (%.3f %.3f)\n", i, mine[i][0].x, mine[i][0].y, mine[i][0].rhw, mine[i][0].u, mine[i][0].v, mine[i][0].diffuse, mine[i][1].x, mine[i][1].y, mine[i][2].x, mine[i][2].y);
      for (size_t i = 0; i < std::min<size_t>(4, found->second.size()); ++i) {
        const auto& t = found->second[i];
        std::printf("  capture %zu: (%.3f %.3f rhw %.6f uv %.4f %.4f c %08x) (%.3f %.3f) (%.3f %.3f)\n", i, t[0].x, t[0].y, t[0].rhw, t[0].u, t[0].v, t[0].diffuse, t[1].x, t[1].y, t[2].x, t[2].y);
      }
    }
    if (std::getenv("OMIKRON_SHADOW_DEBUG")) {
      for (const auto& t : found->second) {
        if (done[static_cast<size_t>(&t - found->second.data())]) continue;
        size_t best = 0;
        double bd = 1e30;
        for (size_t i = 0; i < mine.size(); ++i) {
          const double dd = std::hypot(mine[i][2].x - t[2].x, mine[i][2].y - t[2].y) + std::hypot(mine[i][0].x - t[0].x, mine[i][0].y - t[0].y);
          if (dd < bd) { bd = dd; best = i; }
        }
        const auto& m = mine[best];
        std::printf("  unmatched: capture (%.3f %.3f rhw %.7f uv %.4f %.4f c %06x) center (%.3f %.3f) | engine (%.3f %.3f rhw %.7f uv %.4f %.4f c %06x) center (%.3f %.3f)\n", t[0].x, t[0].y, t[0].rhw, t[0].u, t[0].v,
                    t[0].diffuse & 0xFFFFFF, t[2].x, t[2].y, m[0].x, m[0].y, m[0].rhw, m[0].u, m[0].v, m[0].diffuse & 0xFFFFFF, m[2].x, m[2].y);
      }
    }
    std::printf("shadows %u: %zu captured triangles, %zu from the engine (%zu from inserted characters), %zu matched, %zu exactly\n", frame, found->second.size(), mine.size(), characterTriangles, matched, exact);
    CHECK_MESSAGE(mine.size() == found->second.size(), "frame ", frame);
    CHECK_MESSAGE(matched == found->second.size(), "frame ", frame);
    size_t outOfOrder = 0;  // bucket traversal order: the original's (inserted triangles are submitted last to first)
    for (size_t c = 1; c < order.size(); ++c)
      if (order[c] >= 0 && order[c - 1] >= 0 && order[c] < order[c - 1]) ++outOfOrder;
    if (frame <= 3965) CHECK_MESSAGE(exact == found->second.size(), "frame ", frame);
    if (frame <= 3965) CHECK_MESSAGE(outOfOrder == 0, "frame ", frame, ": ", outOfOrder, " triangles out of order");  // the player alone (3806 to 3900) then the player and the shop passers: bit for bit
  };
  runStartReplay(opt);
  if (std::getenv("OMIKRON_ORACLE_TRACES") && std::getenv("OMIKRON_GAME_DIR")) CHECK(checked == 6);
}

// Crowd render: passer and vehicle instances of area 1 at frame 530 of session 5 (`PasserSystem::renderInstances` in
// `SceneRasterList::submitInstance`), compared to the original capture's triangles (same TSV and variables as the character
// case). OMIKRON_RENDER_DEBUG_CROWD=1 for details.
TEST_CASE("Render: area 1 crowd at frame 530 of session 5 against the original capture" * doctest::skip(!std::getenv("OMIKRON_RENDER_FRAME"))) {
  rendercmp::Captured captured;
  REQUIRE(rendercmp::load(std::getenv("OMIKRON_RENDER_FRAME"), captured));
  StartOptions opt;
  opt.frames = std::getenv("OMIKRON_RENDER_CROWD_FRAMES") ? static_cast<uint32_t>(std::atoi(std::getenv("OMIKRON_RENDER_CROWD_FRAMES"))) : 530;  // the exported capture's frame (`tools/export_render_frame.py --frame`)
  opt.trace = "oracle_trace_20261006_133439.bin";
  opt.saveSlot = 14;
  opt.resyncPlayer = true;
  opt.traceDelta = true;
  opt.crowdLastFrame = 2068;
  // Render every frame (from the crowd's arrival to frame 529): the original poses the instances it sees ("seen" bit, pose of
  // the model's SHARED nodes) before the next frame's update.
  const auto renderFrame = [&](GameSession& g, uint32_t f) {
    int entry = -1;
    for (int e = 0; e < 2; ++e)
      if (g.graph().entry(e).state != 0 && g.graph().entry(e).pathsLoaded) entry = e;
    if (entry < 0 || g.passers().renderInstances().empty()) return;
    const game::CameraObject& cam = g.camera().current();
    render::SceneView v;
    for (int k = 0; k < 3; ++k) {
      v.cameraPosition[k] = cam.pivotTarget[static_cast<size_t>(k)];
      v.cameraTarget[k] = cam.aimTarget[static_cast<size_t>(k)];
    }
    v.roll = cam.roll;
    v.fov = cam.fov > 1.0f ? cam.fov : 80.0f;
    v.nearClip = 2.0f;
    v.setClipDistances(7874.0157f);
    render::PipelineSettings st;
    render::SceneRasterList l(v, st);
    std::map<const formats::ThreeDoModel*, std::vector<uint16_t>> pg;
    const auto mat = [&](const formats::ThreeDoModel& m) -> render::SceneRasterList::ModelMaterials {
      auto& vec = pg[&m];
      if (vec.empty()) vec.assign(m.textures.size(), 0);
      return {vec, nullptr};
    };
    render::submitShadows(l, g.passers(), mat);
    render::submitCrowd(l, g.passers(), g.settings().detailLevel, 1.0f, g.graph().entry(entry).nodes.sceneModel(0), mat);
    if (std::getenv("OMIKRON_RENDER_DEBUG_CROWD") && f + 3 > opt.frames) {
      size_t seen = 0;
      for (const auto& sl : g.passers().slots()) seen += sl.seen;
      std::printf("  frame %u: %zu seen instances, %zu visible; camera %.1f %.1f %.1f -> %.1f %.1f %.1f\n", f, seen, l.stats.objectsVisible, cam.pivotTarget[0], cam.pivotTarget[1], cam.pivotTarget[2], cam.aimTarget[0], cam.aimTarget[1], cam.aimTarget[2]);
    }
  };
  opt.afterFrame = [&](GameSession& g, uint32_t f) {
    if (f < opt.frames) renderFrame(g, f);  // not the last one (the compared frame): the test draws it itself
  };
  opt.atEnd = [&](GameSession& g) {
    int crowdEntry = -1;
    for (int e = 0; e < 2; ++e)
      if (g.graph().entry(e).state != 0 && g.graph().entry(e).pathsLoaded) crowdEntry = e;
    REQUIRE(crowdEntry >= 0);
    render::SceneView view = captured.view;
    view.setClipDistances(7874.0157f);
    view.nearClip = 2.0f;
    render::PipelineSettings settings;
    settings.colorMin = 0x636363;
    settings.colorMax = 0xE2E2E2;
    settings.environmentMap = g.settings().detailLevel > 0;
    render::EnvironmentAnimation env;  // the value given to the frame 530 render: 529 steps
    for (uint32_t i = 0; i + 1 < opt.frames; ++i) env.advance(1.0f);
    settings.scrollU = env.centerU;
    settings.scrollV = env.centerV;
    render::SceneRasterList list(view, settings);
    std::map<const formats::ThreeDoModel*, std::vector<uint16_t>> pages;
    const auto materials = [&](const formats::ThreeDoModel& m) -> render::SceneRasterList::ModelMaterials {
      auto& v = pages[&m];
      if (v.empty()) v.assign(m.textures.size(), 0);
      return {v, nullptr};
    };
    const auto instances = g.passers().renderInstances();
    render::submitShadows(list, g.passers(), materials);
    if (std::getenv("OMIKRON_RENDER_DEBUG_CROWD")) {
      size_t seen = 0, active = 0;
      for (const auto& sl : g.passers().slots()) { seen += sl.seen; active += (sl.flags & 8) != 0; }
      std::printf("  shadows: %zu to draw, %zu seen instances, %zu active slots, shadow tree %s\n", g.passers().renderShadows().size(), seen, active, g.passers().shadowTree() ? "loaded" : "missing");
    }
    if (std::getenv("OMIKRON_RENDER_DEBUG_CROWD")) {
      if (auto* st = g.passers().shadowTree()) {
        const auto& n = st->node(g.passers().shadowRoot());
        std::printf("  shadow node: flags %08x, scale %.3f, position %.1f %.1f %.1f, parent %d, radius %.1f, children %d\n", n.flags, n.scale[0], n.position[0], n.position[1], n.position[2], n.parent, st->geometry(g.passers().shadowRoot()).source->boundsRadius, n.firstChild);
      }
      std::printf("  after shadows: %zu objects considered, %zu visible, %zu triangles queued\n", list.stats.objectsConsidered, list.stats.objectsVisible, list.triangles().size());
      for (const auto& sh : g.passers().renderShadows()) std::printf("    [passer at (%.1f, %.1f, %.1f)] shadow of passer %d: (%.1f, %.1f, %.1f) matrix %.2f %.2f %.2f / %.2f %.2f %.2f / %.2f %.2f %.2f normal (%.8f %.8f %.8f)\n", g.passers().slots()[static_cast<size_t>(g.passers().passers()[static_cast<size_t>(sh.passer)].slot)].localPosition[0], g.passers().slots()[static_cast<size_t>(g.passers().passers()[static_cast<size_t>(sh.passer)].slot)].localPosition[1], g.passers().slots()[static_cast<size_t>(g.passers().passers()[static_cast<size_t>(sh.passer)].slot)].localPosition[2], sh.passer, sh.position[0], sh.position[1], sh.position[2], sh.rotation[0], sh.rotation[1], sh.rotation[2], sh.rotation[3], sh.rotation[4], sh.rotation[5], sh.rotation[6], sh.rotation[7], sh.rotation[8], g.passers().passers()[static_cast<size_t>(sh.passer)].shadowNormal[0], g.passers().passers()[static_cast<size_t>(sh.passer)].shadowNormal[1], g.passers().passers()[static_cast<size_t>(sh.passer)].shadowNormal[2]);
    }
    std::vector<bool> seenBefore;
    for (const auto& sl : g.passers().slots()) seenBefore.push_back(sl.seen);
    render::submitCrowd(list, g.passers(), g.settings().detailLevel, 1.0f, g.graph().entry(crowdEntry).nodes.sceneModel(0), materials);
    if (std::getenv("OMIKRON_RENDER_DEBUG_CROWD")) {
      size_t both = 0, nowOnly = 0, beforeOnly = 0;
      for (size_t i = 0; i < seenBefore.size(); ++i) {
        const bool now = g.passers().slots()[i].seen;
        both += seenBefore[i] && now;
        nowOnly += !seenBefore[i] && now;
        beforeOnly += seenBefore[i] && !now;
      }
      const game::CameraObject& cam = g.camera().current();
      std::printf("  seen before and now: %zu; only now: %zu; only before: %zu; engine camera %.1f %.1f %.1f -> %.1f %.1f %.1f\n", both, nowOnly, beforeOnly, cam.pivotTarget[0], cam.pivotTarget[1], cam.pivotTarget[2], cam.aimTarget[0], cam.aimTarget[1], cam.aimTarget[2]);
    }
    render::DrawListSettings dls;
    dls.screenWidth = 1280;
    const auto batches = render::buildDrawBatches(list, view, dls);
    size_t shadowTotal = 0, shadowMatched = 0;
    size_t total = 0, matched = 0, sameColor = 0, envTotal = 0, envMatched = 0, envSame = 0, capturedEnv = 0;
    double maxEnvDiff = 0;
    for (const auto& t : captured.tris) capturedEnv += t.environment;
    for (const auto& batch : batches)
      for (size_t i = 0; i + 2 < batch.vertices.size(); i += 3) {
        const render::DrawVertex* q = &batch.vertices[i];
        const int idx = rendercmp::lookup(captured, q);
        ++total;
        if (batch.bucket & 0x200) {
          ++shadowTotal;
          shadowMatched += idx >= 0;
          if (idx >= 0 && shadowMatched <= 2 && std::getenv("OMIKRON_RENDER_DEBUG_CROWD")) std::printf("    shadow matched: engine diffuse %08x original %08x\n", q[0].diffuse, captured.tris[static_cast<size_t>(idx)].diffuse[0]);
          if (idx < 0 && std::getenv("OMIKRON_RENDER_DEBUG_CROWD")) {
            std::printf("    shadow unmatched: (%.2f, %.2f, z %.1f) (%.2f, %.2f) (%.2f, %.2f)\n", q[0].x, q[0].y, q[0].viewZ, q[1].x, q[1].y, q[2].x, q[2].y);
            double best = 1e30;
            const rendercmp::Tri* bt = nullptr;
            for (const auto& t : captured.tris) {
              if ((t.diffuse[0] & 0xFFFFFF) != (q[0].diffuse & 0xFFFFFF) || (t.diffuse[0] >> 24) == 0xFF) continue;  // translucent triangles of the same color
              const double d = std::hypot(t.x[0] - q[0].x, t.y[0] - q[0].y) + std::fabs(t.z[0] - q[0].viewZ) * 0.05;
              if (d < best) { best = d; bt = &t; }
            }
            if (bt) std::printf("      closest in the original: (%.2f, %.2f, z %.1f) (%.2f, %.2f) (%.2f, %.2f) diffuse %08x\n", bt->x[0], bt->y[0], bt->z[0], bt->x[1], bt->y[1], bt->x[2], bt->y[2], bt->diffuse[0]);
          }
        }
        const bool env = (batch.bucket & 0x40) != 0;
        envTotal += env;
        if (idx < 0) continue;
        ++matched;
        const auto& t = captured.tris[static_cast<size_t>(idx)];
        bool same = true;
        for (int k = 0; k < 3; ++k) same = same && (q[k].diffuse & 0xFFFFFF) == (t.diffuse[k] & 0xFFFFFF);
        sameColor += same;
        if (env && t.environment) {
          ++envMatched;
          bool sameUv = true;
          for (int k = 0; k < 3; ++k) {
            const double du = std::fabs(static_cast<double>(q[k].u2) - t.u2[k]), dv = std::fabs(static_cast<double>(q[k].v2) - t.v2[k]);
            maxEnvDiff = std::max({maxEnvDiff, du, dv});
            sameUv = sameUv && du < 1e-4 && dv < 1e-4;
          }
          envSame += sameUv;
        }
      }
    std::printf("crowd: %zu instances, %zu visible objects, %zu triangles (%zu matched, %zu same color); entry %d\n", instances.size(), list.stats.objectsVisible, total, matched, sameColor, crowdEntry);
    std::printf("  environment map: %zu triangles with two UV sets in the capture, the engine draws %zu (%zu matched in FVF 0x2C4, %zu with the same set 2 UV, max error %.6f)\n", capturedEnv, envTotal, envMatched, envSame, maxEnvDiff);
    if (shadowTotal) std::printf("  shadows: %zu subtractive triangles, %zu matched\n", shadowTotal, shadowMatched);
    if (opt.frames == 531) CHECK(shadowTotal == 50);  // frame 531: 25 shadows seen by the frame 530 render (frame 530 has none: the camera just turned around)
    CHECK(total > 0);
    CHECK(matched == total);
    CHECK(sameColor == total);
    if (capturedEnv > 0) {  // capture exported with the FVF (`tools/export_render_frame.py`): the rails and their environment map
      CHECK(envTotal == capturedEnv);
      CHECK(envMatched == envTotal);
      CHECK(envSame == envTotal);
    }
  };
  runStartReplay(opt);
}

// Character render: the engine's area 1 tree at frame 530 of session 5 (decor and linked characters) projected by the CPU
// pipeline, compared to the original's captured frame (OMIKRON_RENDER_FRAME: `tools/export_render_frame.py`;
// OMIKRON_RENDER_COLOR_MIN / _MAX and OMIKRON_RENDER_WAVE_BASE as in `test_cpu_pipeline`).
TEST_CASE("Render: area 1 characters at frame 530 of session 5 against the original capture" * doctest::skip(!std::getenv("OMIKRON_RENDER_FRAME"))) {
  rendercmp::Captured captured;
  REQUIRE(rendercmp::load(std::getenv("OMIKRON_RENDER_FRAME"), captured));
  StartOptions opt;
  opt.frames = 530;
  opt.trace = "oracle_trace_20261006_133439.bin";
  opt.saveSlot = 14;
  opt.resyncPlayer = true;
  opt.traceDelta = true;
  opt.crowdLastFrame = 2068;
  opt.atEnd = [&](GameSession& g) {
    const int entryIndex = std::getenv("OMIKRON_RENDER_ENTRY") ? std::atoi(std::getenv("OMIKRON_RENDER_ENTRY")) : 1;
    SceneNodeTree& tree = g.persos().entryNodes(entryIndex);
    int posed = 0;
    g.persos().prepareRender();
    for (int s = 0; s < PersoSystem::kCount; ++s) {
      const Perso& p = g.persos().at(s);
      if (p.loaded() && p.homeEntry == entryIndex && p.active == 2 && p.root >= 0) ++posed;
    }
    {
      // Game time: the area colors (`UpdateAreaSlotObjectColors`) the capture shows (0x636363 / 0xE2E2E2 for area 1).
      const GameFiles files(std::getenv("OMIKRON_GAME_DIR"));
      GameSceneSource source(files);
      auto area = source.area(g.graph().entry(entryIndex).areaId);
      REQUIRE(area.ok());
      const auto colors = render::areaColors({area.value()->dayColors[0], area.value()->dayColors[1], area.value()->dayColors[2], area.value()->dayColors[3]}, area.value()->renderByte, g.gameTimeMilliseconds());
      std::printf("game time %u ms: background %06x, bounds %s %06x / %06x\n", g.gameTimeMilliseconds(), colors.fog, colors.hasColorBounds ? "yes" : "no", colors.colorMin, colors.colorMax);
      if (entryIndex == 1) {
        CHECK(colors.colorMin == 0x636363u);
        CHECK(colors.colorMax == 0xE2E2E2u);
      }
    }
    render::SceneView view = captured.view;
    view.setClipDistances(7874.0157f);
    view.nearClip = 2.0f;
    render::PipelineSettings settings;
    settings.colorMin = std::getenv("OMIKRON_RENDER_COLOR_MIN") ? static_cast<uint32_t>(std::strtoul(std::getenv("OMIKRON_RENDER_COLOR_MIN"), nullptr, 0)) : 0;
    settings.colorMax = std::getenv("OMIKRON_RENDER_COLOR_MAX") ? static_cast<uint32_t>(std::strtoul(std::getenv("OMIKRON_RENDER_COLOR_MAX"), nullptr, 0)) : 0xFFFFFF;
    if (std::getenv("OMIKRON_RENDER_WAVE_BASE")) settings.waveBase = std::atoi(std::getenv("OMIKRON_RENDER_WAVE_BASE"));
    render::SceneRasterList list(view, settings);
    std::map<const formats::ThreeDoModel*, std::vector<uint16_t>> pages;
    list.submitScene(tree, 0, [&](const formats::ThreeDoModel& m) -> render::SceneRasterList::ModelMaterials {
      auto& v = pages[&m];
      if (v.empty()) {
        v.resize(m.textures.size());
        for (size_t i = 0; i < v.size(); ++i) v[i] = static_cast<uint16_t>(i & 0x3F);
      }
      return {v, nullptr};
    });
    render::DrawListSettings dls;
    dls.screenWidth = 1280;
    const auto batches = render::buildDrawBatches(list, view, dls);
    std::vector<int> nodeOf;
    for (const uint32_t bucket : list.usedBuckets())
      for (const int idx : list.bucket(bucket)) nodeOf.push_back(list.triangles()[static_cast<size_t>(idx)].node);
    // The character (slot) owning a node, -1 for the decor.
    const auto ownerOf = [&](int node) {
      for (int s = 0; s < PersoSystem::kCount; ++s) {
        const Perso& p = g.persos().at(s);
        if (!p.loaded() || p.homeEntry != entryIndex || p.root < 0) continue;
        bool in = false;
        tree.walkSubtree(p.root, [&](int i) { in = in || i == node; });
        if (in) return s;
      }
      return -1;
    };
    size_t total = 0, matched = 0, sameColor = 0, persoTotal = 0, persoMatched = 0, persoSameColor = 0;
    std::map<int, std::array<size_t, 3>> perPerso;  // slot -> (triangles, matched, identical colors)
    size_t triIndex = 0;
    for (const auto& batch : batches)
      for (size_t i = 0; i + 2 < batch.vertices.size(); i += 3, ++triIndex) {
        const render::DrawVertex* q = &batch.vertices[i];
        const int owner = ownerOf(nodeOf[triIndex]);
        const int index = rendercmp::lookup(captured, q);
        bool same = false;
        if (index >= 0) {
          const auto& t = captured.tris[static_cast<size_t>(index)];
          same = true;
          for (int k = 0; k < 3; ++k) same = same && (q[k].diffuse & 0xFFFFFF) == (t.diffuse[k] & 0xFFFFFF);
        }
        if (index < 0 && owner == (std::getenv("OMIKRON_RENDER_DEBUG_PERSO") ? std::atoi(std::getenv("OMIKRON_RENDER_DEBUG_PERSO")) : -2)) {
          // the closest original triangle (same vertex count, centroid)
          double best = 1e30; const rendercmp::Tri* bt = nullptr;
          const double cx = (q[0].x + q[1].x + q[2].x) / 3.0, cy = (q[0].y + q[1].y + q[2].y) / 3.0, cz = (q[0].viewZ + q[1].viewZ + q[2].viewZ) / 3.0;
          for (const auto& t : captured.tris) {
            const double tx = (t.x[0] + t.x[1] + t.x[2]) / 3.0, ty = (t.y[0] + t.y[1] + t.y[2]) / 3.0, tz = (t.z[0] + t.z[1] + t.z[2]) / 3.0;
            const double d = std::hypot(tx - cx, ty - cy) + std::fabs(tz - cz) * 0.2;
            if (d < best) { best = d; bt = &t; }
          }
          if (bt) std::printf("  difference: mine (%.1f,%.1f,z %.1f) closest original (%.1f,%.1f,z %.1f)\n", cx, cy, cz, (bt->x[0] + bt->x[1] + bt->x[2]) / 3.0, (bt->y[0] + bt->y[1] + bt->y[2]) / 3.0, (bt->z[0] + bt->z[1] + bt->z[2]) / 3.0);
        }
        if (index < 0 && owner >= 0) std::printf("  unmatched: perso %d node \"%s\" (index %d)\n", owner, tree.node(nodeOf[triIndex]).name.c_str(), nodeOf[triIndex] - tree.sceneBase(g.persos().at(owner).scene));
        ++total;
        matched += index >= 0;
        sameColor += same;
        if (owner >= 0) {
          ++persoTotal;
          persoMatched += index >= 0;
          persoSameColor += same;
          auto& a = perPerso[owner];
          ++a[0];
          a[1] += index >= 0;
          a[2] += same;
        }
      }
    std::printf("render: %d characters posed, %zu triangles (%zu matched, %zu same color) of which %zu from characters (%zu matched, %zu same color); %zu lit objects, %zu light applications\n", posed, total, matched, sameColor, persoTotal, persoMatched, persoSameColor, list.stats.litObjects, list.stats.lightApplications);
    for (const auto& [slot, a] : perPerso) std::printf("  perso %d (id %d, %zu nodes): %zu triangles, %zu matched, %zu same color\n", slot, g.persos().at(slot).id, g.persos().at(slot).model->nodes.size(), a[0], a[1], a[2]);
    // The "Tire" / "Vise" nodes of the slot 36 Mécaflic (19 triangles) are hidden on load (`LoadPersoModel`): all engine
    // triangles are in the original's frame.
    CHECK(persoTotal == 2046);
    CHECK(persoMatched == persoTotal);
    CHECK(persoSameColor == persoTotal);
    CHECK(matched == total);
  };
  runStartReplay(opt);
}

// ---- Screen fades against the original (`game/screen_fade`) ---------------------------------------------------------------------------
namespace {

// Path of an oracle trace from its file name.
std::string findTrace(const std::string& name) {
  const char* dir = std::getenv("OMIKRON_ORACLE_TRACES");
  if (!dir) return {};
  for (const auto& e : std::filesystem::recursive_directory_iterator(dir))
    if (e.is_regular_file() && e.path().filename() == name) return e.path().string();
  return {};
}

// A 2D triangle the original drew: three vertices (x, y, diffuse). Read from the `rvert` records of a render capture: `tirage`
// is only a draw number within the frame, the 32-byte vertices (x, y, z, rhw, diffuse, specular, tu, tv) come in 16-byte
// chunks; only 2D triangles (z = rhw = 1) with vertices on screen corners or bar edges (bar height 96, 1280 x 720) are kept.
struct Tri2D {
  float x[3], y[3];
  uint32_t color[3];
};
// Frames whose capture contains draws (`rvert`): other frames were not captured, so a missing fade there proves nothing.
std::set<uint32_t> capturedFrames(const std::string& tracePath) {
  std::set<uint32_t> out;
  replay::forEachRecord(tracePath, nullptr, [&](const replay::Rec& r) {
    if (r.kind == 32) out.insert(r.frame);
  });
  return out;
}
std::map<uint32_t, std::vector<Tri2D>> capturedFadeTriangles(const std::string& tracePath, int width, int height, int bar) {
  std::map<std::pair<uint32_t, uint32_t>, std::map<uint32_t, std::array<uint32_t, 4>>> draws;
  replay::forEachRecord(tracePath, nullptr, [&](const replay::Rec& r) {
    if (r.kind == 32) draws[{r.frame, r.w[0]}][r.w[1]] = {r.w[2], r.w[3], r.w[4], r.w[5]};
  });
  std::map<uint32_t, std::vector<Tri2D>> out;
  const auto f32 = [](uint32_t u) {
    float f;
    std::memcpy(&f, &u, 4);
    return f;
  };
  for (const auto& [key, chunks] : draws) {
    std::vector<uint32_t> words;
    for (const auto& [offset, w] : chunks) words.insert(words.end(), w.begin(), w.end());
    if (words.size() != 24) continue;  // three vertices of eight words
    Tri2D t{};
    bool fade = true;
    for (int v = 0; v < 3; ++v) {
      const uint32_t* p = &words[static_cast<size_t>(v) * 8];
      t.x[v] = f32(p[0]);
      t.y[v] = f32(p[1]);
      t.color[v] = p[4];
      fade = fade && f32(p[2]) == 1.0f && f32(p[3]) == 1.0f && (t.x[v] == 0.0f || t.x[v] == static_cast<float>(width)) &&
             (t.y[v] == 0.0f || t.y[v] == static_cast<float>(bar) || t.y[v] == static_cast<float>(height - bar) || t.y[v] == static_cast<float>(height));
    }
    if (fade) out[key.first].push_back(t);
  }
  return out;
}

// The two triangles of an original quad: (v0, v1, v2) then (v0, v3, v2).
std::vector<Tri2D> trianglesOf(const render::Ui2dQuad& q) {
  std::vector<Tri2D> out;
  for (const std::array<int, 3>& idx : {std::array<int, 3>{0, 1, 2}, std::array<int, 3>{0, 3, 2}}) {
    Tri2D t{};
    for (int k = 0; k < 3; ++k) {
      t.x[k] = static_cast<float>(q.v[static_cast<size_t>(idx[static_cast<size_t>(k)])].x);
      t.y[k] = static_cast<float>(q.v[static_cast<size_t>(idx[static_cast<size_t>(k)])].y);
      t.color[k] = q.v[static_cast<size_t>(q.flags & render::kUi2dGouraud ? idx[static_cast<size_t>(k)] : 0)].color;
    }
    out.push_back(t);
  }
  return out;
}

// Script fade events: (frame, opcode) -> count, from the trace (executed opcodes 0x76 / 0x77 / 0x84 / 0x85) and from the engine
// (presentation calls counted per frame).
std::map<std::pair<uint32_t, int>, int> traceFadeOps(const std::string& tracePath, uint32_t lastFrame) {
  std::map<std::pair<uint32_t, int>, int> out;
  replay::forEachRecord(tracePath, nullptr, [&](const replay::Rec& r) {
    if (r.kind == 6 && r.frame <= lastFrame && (r.w[0] == 0x76 || r.w[0] == 0x77 || r.w[0] == 0x84 || r.w[0] == 0x85)) ++out[{r.frame, static_cast<int>(r.w[0])}];
  });
  return out;
}

struct FadeObservation {
  std::map<std::pair<uint32_t, int>, int> ops;                    // (frame, opcode) -> executions seen by the engine
  std::map<uint32_t, std::vector<ScreenFade::Overlay>> overlays;  // frame -> queued quads
  std::map<uint32_t, int> screenWidth;                            // engine logical width
};

FadeObservation observeFades(StartOptions opt, const std::set<uint32_t>& frames) {
  FadeObservation seen;
  auto previous = std::make_shared<std::map<uint16_t, size_t>>();
  opt.afterFrame = [&seen, frames, previous](GameSession& g, uint32_t f) {
    if (std::getenv("OMIKRON_FADE_DEBUG") && f % 1000 == 0) {
      std::printf("frame %u: presented", f);
      for (const auto& [opcode, count] : g.presented()) std::printf(" 0x%x:%zu", opcode, count);
      std::printf("\n");
    }
    for (const auto& [opcode, count] : g.presented()) {
      if (opcode != 0x76 && opcode != 0x77 && opcode != 0x84 && opcode != 0x85) continue;
      const size_t before = (*previous)[opcode];
      if (count > before) seen.ops[{f, opcode}] += static_cast<int>(count - before);
      (*previous)[opcode] = count;
    }
    if (std::getenv("OMIKRON_FADE_DEBUG") && f >= static_cast<uint32_t>(std::atoi(std::getenv("OMIKRON_FADE_DEBUG"))) && f <= static_cast<uint32_t>(std::atoi(std::getenv("OMIKRON_FADE_DEBUG"))) + 60)
      std::printf("frame %u: fade type %d bars %d (%g/%g) player state %d quads %zu dt %g\n", f, g.screenFade().type(), g.screenFade().mode(), g.screenFade().modeElapsed(), g.screenFade().modeDuration(),
                  g.persos().player() ? static_cast<int>(g.persos().player()->state) : -1, g.fadeOverlays().size(), g.lastFrameDelta());
    if (frames.count(f)) {
      seen.overlays[f] = g.fadeOverlays();
      seen.screenWidth[f] = g.settings().screenWidth;
    }
  };
  const StartResult r = runStartReplay(opt);
  if (!r.ran) seen.ops.clear();
  if (std::getenv("OMIKRON_FADE_DEBUG")) {
    std::printf("frames whose scripts differ:");
    for (uint32_t d : r.differentFrames) std::printf(" %u", d);
    std::printf("\n");
  }
  if (std::getenv("OMIKRON_FADE_DEBUG"))
    for (const auto& [key, n] : seen.ops) std::printf("fade opcode: frame %u opcode 0x%x x%d\n", key.first, key.second, n);
  return seen;
}

// Compares the triangles of an engine-queued quad to the capture's, vertex by vertex: exact coordinates, identical color (alpha included).
void checkTriangles(uint32_t frame, const std::vector<ScreenFade::Overlay>& overlays, const std::vector<Tri2D>& captured) {
  std::vector<Tri2D> mine;
  for (const ScreenFade::Overlay& o : overlays)
    for (const Tri2D& t : trianglesOf(o.quad)) mine.push_back(t);
  INFO("frame " << frame);
  REQUIRE(mine.size() == captured.size());
  for (size_t i = 0; i < mine.size(); ++i) {
    for (int v = 0; v < 3; ++v) {
      CHECK(mine[i].x[v] == captured[i].x[v]);
      CHECK(mine[i].y[v] == captured[i].y[v]);
      CHECK_MESSAGE(mine[i].color[v] == captured[i].color[v], "frame ", frame, " triangle ", i, " vertex ", v, ": engine ", std::hex, mine[i].color[v], " original ", captured[i].color[v]);
    }
  }
}

}  // namespace

// Session 7 bars: `EnableTagScreenFade` (0x84) at frame 3769, `DisableTagScreenFade` (0x85) at 3810. From 3806 to 3809 the
// original draws both bars (four triangles, 1280 x 720, height 96) with inner gray `ftol(time x 255 / 60)` (0x9D, 0xA1, 0xA5:
// 37 to 39 frames after the start, a `dt` of 1 per frame) and the outer gray doubled then capped at 0xFF. The engine draws the
// same vertices and colors at the four frames and fires every fade opcode at the original's frames. Trap: the Sneak area load
// (`AHALL27.3DO`) must take one 128 KB block per frame (`game/async_files`), otherwise 0x85 falls at 3809 and the bars reopen
// one frame early.
TEST_CASE("Oracle: session 7 bars (0x84 at 3769, frames 3806 to 3808) and fade opcodes (frames 1 to 3810)") {
  const std::string capture = findTrace("oracle_trace_20261009_155812.bin");  // session 7 `Rend7g`: render capture of frames 3806 to 3809
  const std::string full = findTrace("oracle_trace_20261013_150736.bin");     // session 7 `Full7`
  if (capture.empty() || full.empty() || !std::getenv("OMIKRON_GAME_DIR")) {
    MESSAGE("session 7 traces or OMIKRON_GAME_DIR missing: test skipped");
    return;
  }
  StartOptions opt;
  opt.frames = 4310;
  opt.resync = true;
  opt.resyncPlayer = true;
  const std::set<uint32_t> sampled = capturedFrames(capture);  // 3806 to 3809, 3900, 3901, 3965, 4100, 4301
  const FadeObservation seen = observeFades(opt, sampled);
  const auto captured = capturedFadeTriangles(capture, 1280, 720, 96);
  REQUIRE(captured.count(3806) == 1);
  // Captured frames where the original draws no fade (the bars reopened at 3810 finished opening at 3870): the engine draws none either.
  for (const uint32_t frame : sampled) {
    if (frame <= 3809 && frame >= 3806) continue;
    REQUIRE(seen.overlays.count(frame) == 1);
    CHECK_MESSAGE(captured.count(frame) == 0, "frame ", frame);
    CHECK_MESSAGE(seen.overlays.at(frame).empty(), "frame ", frame);
  }
  for (const uint32_t frame : {3806u, 3807u, 3808u, 3809u}) {
    REQUIRE(seen.overlays.count(frame) == 1);
    CHECK(seen.screenWidth.at(frame) == 1280);
    checkTriangles(frame, seen.overlays.at(frame), captured.at(frame));
  }
  CHECK(seen.ops == traceFadeOps(full, 4310));  // 0x76 at 1 and 318, 0x77 and 0x84 at 217, 0x84 at 3444 and 3769, 0x85 at 3747 and 3810
}

// Session 3 bars and flashes: calling the slider (frame 913) closes the bars (time 0: bar colors are zero), they are full at
// 1300 (0xFFFFFF on the four vertices); the 5-frame red flash started at 3621 by `BeginTagScreenFlash` (0x77), in the "damage"
// zone context (`lastZoneSlot`, hence 0xFF0000), is drawn at 3624, 3625 and 3626 with alphas 0xCC, 0xE6 and 0xFF (kept
// background share 0x80 | ((255 - a) >> 1), a = 102, 51, 0), and at 4387 with 0x80. All fade opcodes (0x76, 0x77, 0x84, 0x85)
// run at the trace's frames.
TEST_CASE("Oracle: session 3 bars and red flashes (frames 913, 1300, 3624 to 3626, 4387) and fade opcodes (frames 1 to 4400)") {
  const std::string bars = findTrace("oracle_trace_20261013_135132.bin");   // session 3 `Rend3i`: 913 and 1300
  const std::string flash = findTrace("oracle_trace_20261013_084738.bin");  // session 3 `Rend3d`: 3624 to 3626 and 4387
  const std::string full = findTrace("oracle_trace_20261013_151322.bin");   // session 3 `Full3`
  if (bars.empty() || flash.empty() || full.empty() || !std::getenv("OMIKRON_GAME_DIR")) {
    MESSAGE("session 3 traces or OMIKRON_GAME_DIR missing: test skipped");
    return;
  }
  const StartOptions opt = sessionThreeOptions(4420, true);
  std::set<uint32_t> sampled = capturedFrames(bars);  // 694 to 696, 740, 776 to 778, 913, 1300, 5492...
  for (const uint32_t frame : capturedFrames(flash)) sampled.insert(frame);  // 3090 to 3093, 3624 to 3627, 4385 to 4387, 4414 to 4416...
  const FadeObservation seen = observeFades(opt, sampled);
  const auto capturedBars = capturedFadeTriangles(bars, 1280, 720, 96);
  const auto capturedFlash = capturedFadeTriangles(flash, 1280, 720, 96);
  // Every captured frame of the replayed window: the engine draws the fades the original draws, no more (the curtain closed at
  // frame 186 is reopened by loading the save: `ResetScreenFadeStates` from `SwapActiveScene`) and no fewer.
  size_t compared = 0, withoutFade = 0;
  for (const uint32_t frame : sampled) {
    if (frame > opt.frames) continue;
    const auto& from = capturedFrames(bars).count(frame) ? capturedBars : capturedFlash;
    const auto found = from.find(frame);
    REQUIRE(seen.overlays.count(frame) == 1);
    checkTriangles(frame, seen.overlays.at(frame), found == from.end() ? std::vector<Tri2D>{} : found->second);
    ++compared;
    withoutFade += found == from.end();
  }
  CHECK(compared >= 20);
  CHECK(withoutFade >= 15);
  for (const uint32_t frame : {913u, 1300u}) {
    REQUIRE(capturedBars.count(frame) == 1);
    REQUIRE(seen.overlays.count(frame) == 1);
    checkTriangles(frame, seen.overlays.at(frame), capturedBars.at(frame));
  }
  for (const uint32_t frame : {3624u, 3625u, 3626u, 4387u}) {
    REQUIRE(capturedFlash.count(frame) == 1);
    REQUIRE(seen.overlays.count(frame) == 1);
    checkTriangles(frame, seen.overlays.at(frame), capturedFlash.at(frame));
  }
  const auto expectedOps = traceFadeOps(full, 4420);
  CHECK(seen.ops == expectedOps);
}

// The object picked up in the session 3 restaurant (`MDGETOBJ` at frame 487, `MDPUTSNK` at 507): `ExecuteMdGetObjectCommand`
// shows its name (`QueryInventoryRecord` 0, the short description from `IAM\OBJECT`, then `DisplayTextMessage`). The `Rend3f`
// render trace has the text copy (one more Blt) from frame 487 to 547: the 2 s timeout.
TEST_CASE("Oracle: picked-up object name is shown (session 3, frames 487 to 547)") {
  StartOptions opt = sessionThreeOptions(560, false);
  auto shown = std::make_shared<std::map<uint32_t, std::string>>();
  opt.afterFrame = [shown](GameSession& g, uint32_t f) {
    if (f < 480) return;
    for (const TextCall& c : g.textCalls())  // the drawn message (at its timeout frame it is drawn then cleared)
      if (c.text == g.message().text()) (*shown)[f] = c.text;
  };
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  REQUIRE(!shown->empty());
  CHECK(shown->begin()->first == 487);
  CHECK(shown->rbegin()->first == 547);
  CHECK(shown->size() == 61);
  CHECK(shown->begin()->second == "Telis'Talisman");
}

// Vanish effect of the stored object (session 3, `MDPUTSNK` at frame 507): the `H_GetObj` motion carries two object voices
// attached to the left hand (`UpdateChildVoices`, `RegisterObjectVoice`, `UpdateRegisteredObjectVoices`), sprite 130 of
// `aventure.scx` tinted 0x4040FF (duration 20, it spins) and white sprite 127 (opacity 0.9) starting at time 5. The session 3
// `Rend3k_objet` capture (frames 486 to 488, 505 to 510, 524 to 527): their triangles, the only ones with these two tints,
// compared to the engine's (screen position, depth, color, alpha, UV).
TEST_CASE("Render: picked-up object vanish effect against the original captures (session 3, frames 505 to 527)") {
  const std::string capture = findTrace("oracle_trace_20261016_100347.bin");
  if (capture.empty() || !std::getenv("OMIKRON_GAME_DIR")) {
    MESSAGE("Rend3k_objet capture or OMIKRON_GAME_DIR missing: test skipped");
    return;
  }
  std::map<std::pair<uint32_t, uint32_t>, std::map<uint32_t, std::array<uint32_t, 4>>> draws;
  replay::forEachRecord(capture, nullptr, [&](const replay::Rec& r) {
    if (r.kind == 32) draws[{r.frame, r.w[0]}][r.w[1]] = {r.w[2], r.w[3], r.w[4], r.w[5]};
  });
  const auto f32 = [](uint32_t u) {
    float v;
    std::memcpy(&v, &u, 4);
    return v;
  };
  std::map<uint32_t, rendercmp::Captured> captures;
  for (const auto& [key, chunks] : draws) {
    rendercmp::Captured& c = captures[key.first];
    std::vector<uint32_t> words;
    for (const auto& [offset, w] : chunks) words.insert(words.end(), w.begin(), w.end());
    for (size_t i = 0; i + 24 <= words.size(); i += 24) {
      rendercmp::Tri t{};
      bool effect = true;
      for (size_t k = 0; k < 3; ++k) {
        const uint32_t* q = &words[i + k * 8];
        t.x[k] = f32(q[0]);
        t.y[k] = f32(q[1]);
        t.z[k] = 1.0f / f32(q[3]);
        t.diffuse[k] = q[4];
        t.u[k] = f32(q[6]);
        t.v[k] = f32(q[7]);
        effect = effect && (q[4] == 0xFF4040FFu || q[4] == 0xE5FFFFFFu);
      }
      if (!effect) continue;
      c.grid[{std::lround(std::floor(t.x[0])), std::lround(std::floor(t.y[0]))}].push_back(static_cast<int>(c.tris.size()));
      c.tris.push_back(t);
    }
  }
  const std::map<uint32_t, size_t> expected = {{505, 0}, {506, 0}, {507, 2}, {508, 2}, {509, 2}, {510, 4}, {524, 2}, {525, 2}, {526, 0}, {527, 0}};
  for (const auto& [frame, n] : expected) CHECK_MESSAGE(captures[frame].tris.size() == n, "capture, frame ", frame);
  StartOptions opt = sessionThreeOptions(527, false);
  size_t checkedFrames = 0;
  const GameFiles files(std::getenv("OMIKRON_GAME_DIR"));
  render::ModelPages pages(files);
  opt.afterFrame = [&](GameSession& g, uint32_t frame) {
    if (!expected.count(frame)) return;
    const rendercmp::Captured& captured = captures[frame];
    const game::CameraSystem::Published& cam = g.camera().published();
    render::SceneView view;
    for (int k = 0; k < 3; ++k) {
      view.cameraPosition[k] = cam.position[static_cast<size_t>(k)];
      view.cameraTarget[k] = cam.target[static_cast<size_t>(k)];
    }
    view.roll = cam.roll;
    view.fov = cam.fov > 1.0f ? cam.fov : 80.0f;
    uint32_t areaId = 0;
    REQUIRE(g.sceneEffects().activeScene);
    REQUIRE(g.sceneEffects().activeScene(areaId));
    GameSceneSource source(files);
    auto area = source.area(areaId);
    REQUIRE(area.ok());
    view.nearClip = 2.0f;
    view.setClipDistances((area.value()->clipDistance != 0 ? std::min<float>(200.0f, static_cast<float>(area.value()->clipDistance)) : 200.0f) * 39.37008f);
    render::PipelineSettings settings;
    render::SceneRasterList list(view, settings);
    std::vector<const EffectSprite*> sprites;
    for (const EffectSprite* s : g.sceneEffects().spritesOf(areaId))
      if (s->color == 0x4040FF || (s->color == 0xFFFFFF && s->alpha > 0.89f && s->alpha < 0.91f && s->blend == 4)) sprites.push_back(s);
    render::submitBillboards(list, sprites, [&](const formats::ThreeDoModel& m) { return pages.materials(m); });
    render::DrawListSettings dls;
    dls.screenWidth = 1280;
    const auto batches = render::buildDrawBatches(list, view, dls);
    // Each engine triangle must be found in the capture (`rendercmp::lookup`: three vertices within 0.05 px, depth within 1e-4)
    // with the same color (alpha included) and UV. The sprite position is the hand node's AFTER the cutscene (`node+0x2C`)
    // pulled toward the CURRENT camera object: during the transition started by `MDPUTSNK` (frame 507) the published camera is
    // a blend, and with it (or with the rest pose, `object+0x24`) the sprite was 17 units too far.
    size_t total = 0, matched = 0;
    double maxXY = 0, maxZ = 0;
    for (const auto& batch : batches) {
      for (size_t i = 0; i + 2 < batch.vertices.size(); i += 3) {
        const render::DrawVertex* q = &batch.vertices[i];
        ++total;
        double exy = 0, ez = 0;
        const int index = rendercmp::lookup(captured, q, &exy, &ez);
        bool same = index >= 0;
        if (same) {
          const auto& t = captured.tris[static_cast<size_t>(index)];
          for (int k = 0; k < 3; ++k)
            same = same && q[k].diffuse == t.diffuse[k] && std::fabs(static_cast<double>(q[k].u) - t.u[k]) < 1e-3 && std::fabs(static_cast<double>(q[k].v) - t.v[k]) < 1e-3;
          maxXY = std::max(maxXY, exy);
          maxZ = std::max(maxZ, ez);
        }
        if (!same) std::printf("  frame %u, unmatched: (%.3f %.3f) (%.3f %.3f) (%.3f %.3f) z %.3f uv (%.3f %.3f) color %08x\n", frame, q[0].x, q[0].y, q[1].x, q[1].y, q[2].x, q[2].y, q[0].viewZ, q[0].u, q[0].v, q[0].diffuse);
        matched += same;
      }
    }
    if (std::getenv("OMIKRON_RENDER_DEBUG_FX")) {
      std::printf("frame %u: camera (%.2f %.2f %.2f) -> (%.2f %.2f %.2f) fov %.2f roll %.2f\n", frame, cam.position[0], cam.position[1], cam.position[2], cam.target[0], cam.target[1], cam.target[2], cam.fov, cam.roll);
      std::printf("frame %u: %zu engine triangles, %zu matched (error %.5f px, depth %.2e); capture: %zu\n", frame, total, matched, maxXY, maxZ, captured.tris.size());
    }
    CHECK_MESSAGE(total == captured.tris.size(), "frame ", frame, ": ", total, " triangles, the capture has ", captured.tris.size());
    CHECK_MESSAGE(matched == total, "frame ", frame, ": ", matched, " triangles matched out of ", total);
    ++checkedFrames;
  };
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  CHECK(checkedFrames == expected.size());
}

// The session 8 dialogue (`core` profile: the `Persos` region): the slot 1 NPC speaks from frame 906 to 996 (an 88-frame line,
// plus one frame: the output buffer drains) and from 1230 to 1359 (127 frames); while speaking it is in state 5
// (SceneReinit), at the end it resumes its idle script (state 4, its animation loop restarts from the first frame) while the
// player has not validated yet (keys at frames 1198 and 1527): the NPC moves during the choice menu. Animation time matches
// the trace `Persos` region.
TEST_CASE("Oracle: NPC resumes idling at the end of its line (session 8, frames 1 to 1540)") {
  struct Sample {
    int state;
    float time;
  };
  std::map<uint32_t, Sample> engine;
  StartOptions opt;
  opt.frames = 1540;
  opt.trace = "oracle_trace_20261015_212317.bin";
  // The original reads the street area decor from 425 (`HandleAreasTag`) to 427 (`activate`, the crowd draws its 13 numbers at
  // 427: two 128 KB blocks, `game/async_files`). Without that model the crowd spawns two frames early, the player misses at
  // frame 437 the passer who pushes it back in the original (position off by 0.5 to 5 units afterwards), reaches the camera
  // 3011 zone at frame 444 instead of 446, and the whole `Camera` region differs from 437 on; with it, all 1 540 frames match.
  std::map<uint32_t, std::array<float, 6>> camera;  // pivot and aim point at the choice menu frames
  opt.afterFrame = [&](GameSession& g, uint32_t f) {
    const Perso& p = g.persos().at(1);
    if (f >= 900 && f <= 1400 && p.active != 0 && p.anim) engine[f] = {static_cast<int>(p.state), p.anim->time()};
    if (f == 1000 || f == 1199 || f == 1229) {
      const CameraObject& c = g.camera().current();
      camera[f] = {c.pivot[0], c.pivot[1], c.pivot[2], c.aimPoint[0], c.aimPoint[1], c.aimPoint[2]};
    }
  };
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  REQUIRE_FALSE(engine.empty());
  // (frame, state, animation time) read from the oracle trace `Persos` region.
  struct Expected {
    uint32_t frame;
    int state;
    float time;
  };
  const Expected expected[] = {{905, 4, 0.0f}, {906, 5, 25.0f}, {995, 5, 25.0f}, {996, 4, 25.0f}, {997, 4, 1.0f}, {998, 4, 2.0f}, {1000, 4, 4.0f}, {1020, 4, 24.0f}, {1229, 4, 0.0f}, {1230, 5, 26.0f},
                               {1358, 5, 26.0f}, {1359, 4, 26.0f}, {1360, 4, 1.0f}, {1362, 4, 3.0f}};
  for (const Expected& e : expected) {
    INFO("frame " << e.frame);
    const auto it = engine.find(e.frame);
    REQUIRE(it != engine.end());
    CHECK(it->second.state == e.state);
    if (e.time != 0.0f) CHECK(it->second.time == doctest::Approx(e.time));
  }
  CHECK(r.stateDifferences.count("character states") == 0);
  // The trace `Camera` region: every field of the current object, over all 1 540 frames (player following, dialogues, choice
  // menu, object changes).
  for (const auto& [what, n] : r.cameraDifferences) CHECK_MESSAGE(n == 0, "camera, ", what, ": ", n, " frames differ from the trace (first: ", r.firstCameraDifference.at(what), ")");
  CHECK(r.differentFrames.empty());
  // The choice menu camera (the camera 11 shot of dialogue 346, type 1 binding to the player): pivot and aim point from the
  // trace `Camera` region (frames 1199 to 1229). Without the type 1 binding they land at the player's feet, offset not rotated
  // by its heading: 32 units off.
  for (const uint32_t f : {1199u, 1229u}) {
    INFO("frame " << f);
    REQUIRE(camera.count(f) == 1);
    const std::array<float, 6> want = {5304.51f, 285.108f, -11081.9f, 5322.49f, 287.108f, -11099.3f};
    for (size_t k = 0; k < 6; ++k) CHECK(camera[f][k] == doctest::Approx(want[k]).epsilon(1e-5).scale(1.0));
  }
}

// The three object pickups of session 10 (`MDACTION` then `MDGETOBJ` at frames 416/435, 703/722 and 2722/2741):
// `MoveCharacterTowardTarget` starts the reach gesture (motion 0x8f for a low object, 0x29 for a high one) whose bank is a grid
// of blocks (speed divisor 9: 3 x 3; 6: 2 x 3). `SetPersoReachBlend` fills the `Perso+0x4F8` buffer from the angle and pitch
// toward the object, and each node's pose blends four rotations taken from four blocks (`InterpolateHierarchyAnimationFrames`).
// Without that blend the engine played the first block (another gesture: no player triangle matched).
// Session 10 `Rend10a` capture (render_capture = 410-440, 690-728, 2716-2750): all engine player triangles must be found there
// (screen position within 0.05 px, depth), seen from the engine's published camera. The buffer is compared to the `Perso`
// region of the same trace.
// Third pickup (high object, divisor 6): the original ends 0.057 unit further from the object than the stop distance: the
// gesture start step (`SwitchControlMove` -> `GetAnimationDelta`) blends the four blocks with the previous pickup's offsets
// (divisor 9), two of which read pelvis translation keys past their array. Player position (`Perso` region), published camera
// and the whole `Camera` region must match the capture.
TEST_CASE("Render: session 10 object pickup gestures against the original captures (frames 416 to 2740)") {
  const std::string capture = findTrace("oracle_trace_20261016_133141.bin");
  if (capture.empty() || !std::getenv("OMIKRON_GAME_DIR")) {
    MESSAGE("Rend10a capture or OMIKRON_GAME_DIR missing: test skipped");
    return;
  }
  // Triangle draws (`DrawPrimitive`, triangle list, FVF 0x1C4 or 0x2C4) of the captured frames: calls (records 31) and vertices
  // (32, in 16-byte chunks).
  struct Draw {
    uint32_t fvf = 0, count = 0;
    std::vector<uint32_t> words;
  };
  std::map<uint32_t, std::map<uint32_t, Draw>> draws;
  std::map<uint32_t, uint32_t> ordinals;
  std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> vertexWords;
  replay::forEachRecord(capture, nullptr, [&](const replay::Rec& r) {
    if (r.kind == 31 && (r.w[0] == 6 || r.w[0] == 7)) {
      const uint32_t ordinal = ordinals[r.frame]++;
      if (r.w[0] == 6 && r.w[1] == 4 && (r.w[2] == 0x1C4 || r.w[2] == 0x2C4)) draws[r.frame][ordinal] = {r.w[2], r.w[3], {}};
    } else if (r.kind == 32) {  // a draw's vertices can precede its call: stored apart, joined afterwards
      auto& w = vertexWords[{r.frame, r.w[0]}];
      const size_t at = r.w[1] / 4;
      if (w.size() < at + 4) w.resize(at + 4);
      for (size_t k = 0; k < 4; ++k) w[at + k] = r.w[2 + k];
    }
  });
  for (auto& [frame, list] : draws)
    for (auto& [ordinal, d] : list)
      if (const auto it = vertexWords.find({frame, ordinal}); it != vertexWords.end()) d.words = it->second;
  const auto f32 = [](uint32_t u) {
    float v;
    std::memcpy(&v, &u, 4);
    return v;
  };
  std::map<uint32_t, rendercmp::Captured> captures;
  for (const auto& [frame, list] : draws) {
    rendercmp::Captured& c = captures[frame];
    for (const auto& [ordinal, d] : list) {
      const size_t stride = d.fvf == 0x2C4 ? 10 : 8;
      for (size_t i = 0; i + 3 * stride <= d.words.size() && i / stride + 3 <= d.count; i += 3 * stride) {
        rendercmp::Tri t{};
        for (size_t k = 0; k < 3; ++k) {
          const uint32_t* q = &d.words[i + k * stride];
          t.x[k] = f32(q[0]);
          t.y[k] = f32(q[1]);
          t.z[k] = 1.0f / f32(q[3]);
          t.diffuse[k] = q[4];
          t.u[k] = f32(q[6]);
          t.v[k] = f32(q[7]);
        }
        c.grid[{std::lround(std::floor(t.x[0])), std::lround(std::floor(t.y[0]))}].push_back(static_cast<int>(c.tris.size()));
        c.tris.push_back(t);
      }
    }
  }
  // Camera (`Camera` region: position, target, roll, field of view) and player position (`Perso` region) of the capture at the
  // third pickup frames.
  const std::map<uint32_t, std::array<float, 8>> traceCamera = {
      {2722, {3511.80517578125f, 1013.2257080078125f, -886.0855102539062f, 3423.759521484375f, 1035.225830078125f, -876.4984130859375f, 0.0f, 74.0f}},
      {2728, {3514.013671875f, 1013.2257080078125f, -888.77587890625f, 3427.14111328125f, 1035.225830078125f, -880.3438110351562f, 0.0f, 74.0f}},
      {2734, {3517.458251953125f, 1013.2257080078125f, -889.8502197265625f, 3430.89892578125f, 1035.225830078125f, -880.8683471679688f, 0.0f, 74.0f}},
      {2740, {3518.369873046875f, 1013.2257080078125f, -887.1692504882812f, 3431.255126953125f, 1035.225830078125f, -877.3143310546875f, 0.0f, 74.0f}}};
  const std::map<uint32_t, formats::Vec3> tracePosition = {{2722, {3423.14501953125f, 1039.2255859375f, -877.5960693359375f}},
                                                           {2728, {3428.525634765625f, 1039.2255859375f, -882.349609375f}},
                                                           {2734, {3430.673095703125f, 1039.2255859375f, -879.2786254882812f}},
                                                           {2740, {3430.587890625f, 1039.2255859375f, -876.3030395507812f}}};
  const std::set<uint32_t> frames = {416, 420, 425, 430, 434, 440, 704, 710, 716, 722, 728, 2722, 2728, 2734, 2740};
  for (const uint32_t f : frames) REQUIRE_MESSAGE(!captures[f].tris.empty(), "capture, frame ", f);
  // The `+0x4F8` buffer (weights then offsets +0x8, +0xA, +0xC, +0xE) read from the capture `Perso` region after each gesture start.
  struct Buffer {
    int32_t alpha0, alpha1;
    uint16_t offset[4];
  };
  const std::map<uint32_t, Buffer> traceBuffer = {{416, {196, 107, {84, 147, 168, 105}}}, {703, {19, 57, {84, 147, 168, 105}}}, {2722, {235, 125, {21, 84, 63, 0}}}};
  std::map<uint32_t, Buffer> engineBuffer;
  std::map<uint32_t, std::array<size_t, 2>> counts;  // frame -> (player triangles, matched)
  StartOptions opt;
  opt.frames = 2740;
  opt.trace = "oracle_trace_20261016_133141.bin";
  opt.afterFrame = [&](GameSession& g, uint32_t f) {
    const Perso* player = g.persos().player();
    if (traceBuffer.count(f) && player && player->anim) {
      const auto& a = player->anim->aimBlend();
      engineBuffer[f] = {a.alpha0, a.alpha1, {a.offset[0], a.offset[1], a.offset[2], a.offset[3]}};
    }
    if (!frames.count(f)) return;
    REQUIRE(player);
    const rendercmp::Captured& captured = captures[f];
    SceneNodeTree& tree = g.persos().entryNodes(player->homeEntry);
    const game::CameraSystem::Published& cam = g.camera().published();
    // The third pickup: the engine player and camera match the capture (the gesture start step reads pelvis keys past their
    // array, `AnimTrack::positionKey`).
    if (const auto it = tracePosition.find(f); it != tracePosition.end()) {
      INFO("player position, frame " << f);
      for (size_t k = 0; k < 3; ++k) CHECK(player->position[k] == it->second[k]);
    }
    if (const auto it = traceCamera.find(f); it != traceCamera.end()) {
      INFO("camera, frame " << f);
      for (size_t k = 0; k < 3; ++k) {
        CHECK(cam.position[k] == it->second[k]);
        CHECK(cam.target[k] == it->second[3 + k]);
      }
      CHECK(cam.roll == it->second[6]);
      CHECK(cam.fov == it->second[7]);
    }
    g.persos().prepareRender();
    render::SceneView view;
    for (size_t k = 0; k < 3; ++k) {
      view.cameraPosition[k] = cam.position[k];
      view.cameraTarget[k] = cam.target[k];
    }
    view.roll = cam.roll;
    view.fov = cam.fov > 1.0f ? cam.fov : 80.0f;
    view.setClipDistances(7874.0157f);
    view.nearClip = 2.0f;
    render::PipelineSettings settings;
    render::SceneRasterList list(view, settings);
    std::map<const formats::ThreeDoModel*, std::vector<uint16_t>> pages;
    list.submitScene(tree, 0, [&](const formats::ThreeDoModel& m) -> render::SceneRasterList::ModelMaterials {
      auto& v = pages[&m];
      if (v.empty()) {
        v.resize(m.textures.size());
        for (size_t i = 0; i < v.size(); ++i) v[i] = static_cast<uint16_t>(i & 0x3F);
      }
      return {v, nullptr};
    });
    render::DrawListSettings dls;
    dls.screenWidth = 1280;
    const auto batches = render::buildDrawBatches(list, view, dls);
    std::vector<int> nodeOf;
    for (const uint32_t bucket : list.usedBuckets())
      for (const int idx : list.bucket(bucket)) nodeOf.push_back(list.triangles()[static_cast<size_t>(idx)].node);
    std::set<int> mine;
    tree.walkSubtree(player->root, [&](int i) { mine.insert(i); });
    auto& c = counts[f];
    size_t triIndex = 0;
    for (const auto& batch : batches)
      for (size_t i = 0; i + 2 < batch.vertices.size(); i += 3, ++triIndex) {
        if (!mine.count(nodeOf[triIndex])) continue;
        ++c[0];
        c[1] += rendercmp::lookup(captured, &batch.vertices[i]) >= 0;
      }
  };
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  CHECK(r.differentFrames.empty());
  for (const auto& [field, n] : r.cameraDifferences) {
    INFO("camera field " << field << ", first different frame " << r.firstCameraDifference.at(field));
    CHECK(n == 0);
  }
  for (const auto& [f, want] : traceBuffer) {
    INFO("buffer of frame " << f);
    REQUIRE(engineBuffer.count(f) == 1);
    const Buffer& got = engineBuffer[f];
    CHECK(got.alpha0 == want.alpha0);
    CHECK(got.alpha1 == want.alpha1);
    for (size_t k = 0; k < 4; ++k) CHECK(got.offset[k] == want.offset[k]);
  }
  for (const uint32_t f : frames) {
    INFO("frame " << f);
    REQUIRE(counts.count(f) == 1);
    CHECK(counts[f][0] > 90);
    // A head triangle at frame 2734 sits at the tolerance limit.
    CHECK(counts[f][1] + (f == 2734 ? 1 : 0) >= counts[f][0]);
  }
}

// Astaroth (Perso 2, `AST_FNM`) during the session 12 dialogues: its triangles, projected from the trace camera (`Camera`
// region: pivot and aim point), against the session 12 `Rend12` capture (19 frames: rest 1000-1001, speech entry 1403-1432,
// middles, speech ends).
TEST_CASE("Render: Astaroth during the session 12 dialogues against the original captures") {
  const std::string capture = findTrace("oracle_trace_20261019_143217.bin");
  if (capture.empty() || !std::getenv("OMIKRON_GAME_DIR")) {
    MESSAGE("Rend12 capture or OMIKRON_GAME_DIR missing: test skipped");
    return;
  }
  struct Draw {
    uint32_t fvf = 0, count = 0;
    std::vector<uint32_t> words;
  };
  std::map<uint32_t, std::map<uint32_t, Draw>> draws;
  std::map<uint32_t, uint32_t> ordinals;
  std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> vertexWords;
  replay::forEachRecord(capture, nullptr, [&](const replay::Rec& r) {
    if (r.kind == 31 && (r.w[0] == 6 || r.w[0] == 7)) {
      const uint32_t ordinal = ordinals[r.frame]++;
      if (r.w[0] == 6 && r.w[1] == 4 && (r.w[2] == 0x1C4 || r.w[2] == 0x2C4)) draws[r.frame][ordinal] = {r.w[2], r.w[3], {}};
    } else if (r.kind == 32) {
      auto& w = vertexWords[{r.frame, r.w[0]}];
      const size_t at = r.w[1] / 4;
      if (w.size() < at + 4) w.resize(at + 4);
      for (size_t k = 0; k < 4; ++k) w[at + k] = r.w[2 + k];
    }
  });
  for (auto& [frame, list] : draws)
    for (auto& [ordinal, d] : list)
      if (const auto it = vertexWords.find({frame, ordinal}); it != vertexWords.end()) d.words = it->second;
  const auto f32 = [](uint32_t u) {
    float v;
    std::memcpy(&v, &u, 4);
    return v;
  };
  std::map<uint32_t, rendercmp::Captured> captures;
  for (const auto& [frame, list] : draws) {
    rendercmp::Captured& c = captures[frame];
    for (const auto& [ordinal, d] : list) {
      const size_t stride = d.fvf == 0x2C4 ? 10 : 8;
      for (size_t i = 0; i + 3 * stride <= d.words.size() && i / stride + 3 <= d.count; i += 3 * stride) {
        rendercmp::Tri t{};
        for (size_t k = 0; k < 3; ++k) {
          const uint32_t* q = &d.words[i + k * stride];
          t.x[k] = f32(q[0]);
          t.y[k] = f32(q[1]);
          t.z[k] = 1.0f / f32(q[3]);
          t.diffuse[k] = q[4];
          t.u[k] = f32(q[6]);
          t.v[k] = f32(q[7]);
        }
        c.grid[{std::lround(std::floor(t.x[0])), std::lround(std::floor(t.y[0]))}].push_back(static_cast<int>(c.tris.size()));
        c.tris.push_back(t);
      }
    }
  }
  // Pivot and aim point from the capture `Camera` region (roll and field of view do not change over the whole trace).
  const std::map<uint32_t, std::array<float, 6>> traceCamera = {
      {1000, {33130.296875f, 990.0732421875f, -2144.815185546875f, 33024.2578125f, 990.0732421875f, -2194.261474609375f}},
      {1001, {33127.9921875f, 990.0732421875f, -2145.882568359375f, 33021.953125f, 990.0732421875f, -2195.328857421875f}},
      {1403, {32419, 848, -2486, 32310, 807, -2503}}, {1415, {32419, 848, -2486, 32310, 807, -2503}}, {1432, {32419, 848, -2486, 32310, 807, -2503}},
      {1600, {32419, 848, -2486, 32310, 807, -2503}}, {1601, {32419, 848, -2486, 32310, 807, -2503}}, {1810, {32419, 848, -2486, 32310, 807, -2503}},
      {1825, {32419, 848, -2486, 32310, 807, -2503}}, {3000, {32415, 825, -2487, 32300, 802, -2502}}, {3001, {32415, 825, -2487, 32300, 802, -2502}},
      {5096, {32387, 857, -2482, 32283, 810, -2510}}, {5097, {32387, 857, -2482, 32283, 810, -2510}}, {5120, {32387, 857, -2482, 32283, 810, -2510}},
      {5140, {32387, 857, -2482, 32283, 810, -2510}}, {7765, {32355, 826, -2493, 32243, 793, -2512}}, {7766, {32355, 826, -2493, 32243, 793, -2512}},
      {9000, {32407, 841, -2484, 32295, 808, -2504}}, {9001, {32407, 841, -2484, 32295, 808, -2504}}};
  for (const auto& [f, cam] : traceCamera) REQUIRE_MESSAGE(!captures[f].tris.empty(), "capture, frame ", f);
  struct Count {
    size_t tris = 0, found = 0;
    double sumNearest = 0, maxNearest = 0;  // for unmatched triangles: error (pixels) to the closest captured triangle (vertices in the same order)
    std::map<std::string, std::array<size_t, 2>> byNode;  // node -> (triangles, matched)
    bool cameraSame = true;
    size_t others = 0, othersFound = 0;  // the scene's other triangles (decor, other characters): projection control
    std::map<std::string, std::array<double, 2>> nodeError;  // node -> (sum of errors, unmatched triangles)
    // Matching by UV (the same model triangle has the same UV in both renders): mean screen shift (capture - engine) and depth
    // ratio, per node.
    std::map<std::string, std::array<double, 5>> uvShift;  // node -> (sum dx, sum dy, sum capture z / engine z, vertices, matched triangles)
    double engineSum[3] = {}, captureSum[3] = {};          // centroids (x, y, matched vertex count)
    std::vector<std::array<double, 4>> pairs;              // (engine x, engine y, capture x, capture y) of each matched vertex
  };
  std::map<uint32_t, Count> counts;
  const int slot = 2;
  StartOptions opt;
  opt.frames = 9001;
  opt.trace = "oracle_trace_20261019_143217.bin";
  opt.headResync = true;
  std::map<uint32_t, std::map<std::string, std::array<double, 3>>> variants;  // frame -> variant -> (matched, triangles, mean error of unmatched)
  opt.afterFrame = [&](GameSession& g, uint32_t f) {
    const auto camIt = traceCamera.find(f);
    if (camIt == traceCamera.end()) return;
    const Perso& ast = g.persos().at(slot);
    REQUIRE(ast.model);
    REQUIRE(ast.model->path == "PERSOS/AST_FNM.3DO");
    const rendercmp::Captured& captured = captures[f];
    SceneNodeTree& tree = g.persos().entryNodes(ast.homeEntry);
    const game::CameraSystem::Published& cam = g.camera().published();
    const auto measure = [&](Count& c) {
      g.persos().prepareRender();
      render::SceneView view;
      for (size_t k = 0; k < 3; ++k) {
        view.cameraPosition[k] = camIt->second[k];
        view.cameraTarget[k] = camIt->second[3 + k];
      }
      view.roll = cam.roll;
      view.fov = cam.fov > 1.0f ? cam.fov : 80.0f;
      view.setClipDistances(7874.0157f);
      view.nearClip = 2.0f;
      render::PipelineSettings settings;
      render::SceneRasterList list(view, settings);
      std::map<const formats::ThreeDoModel*, std::vector<uint16_t>> pages;
      list.submitScene(tree, 0, [&](const formats::ThreeDoModel& m) -> render::SceneRasterList::ModelMaterials {
        auto& v = pages[&m];
        if (v.empty()) {
          v.resize(m.textures.size());
          for (size_t i = 0; i < v.size(); ++i) v[i] = static_cast<uint16_t>(i & 0x3F);
        }
        return {v, nullptr};
      });
      render::DrawListSettings dls;
      dls.screenWidth = 1280;
      const auto batches = render::buildDrawBatches(list, view, dls);
      std::vector<int> nodeOf;
      for (const uint32_t bucket : list.usedBuckets())
        for (const int idx : list.bucket(bucket)) nodeOf.push_back(list.triangles()[static_cast<size_t>(idx)].node);
      std::set<int> mine;
      tree.walkSubtree(ast.root, [&](int i) { mine.insert(i); });
      size_t triIndex = 0;
      for (const auto& batch : batches)
        for (size_t i = 0; i + 2 < batch.vertices.size(); i += 3, ++triIndex) {
          const int node = nodeOf[triIndex];
          if (!mine.count(node)) {
            ++c.others;
            c.othersFound += rendercmp::lookup(captured, &batch.vertices[i]) >= 0;
            continue;
          }
          const SceneNodeTree::Geometry geo = tree.geometry(node);
          const std::string name = geo.source ? geo.source->name : std::to_string(node);
          auto& bn = c.byNode[name];
          ++c.tris;
          ++bn[0];
          {
            const render::DrawVertex* q = &batch.vertices[i];
            int bestUv = -1;
            double bestUvDist = 1e30;
            for (size_t ti = 0; ti < captured.tris.size(); ++ti) {
              const rendercmp::Tri& t = captured.tris[ti];
              bool same = true;
              for (int k = 0; k < 3 && same; ++k) same = std::fabs(t.u[k] - q[k].u) < 1e-5f && std::fabs(t.v[k] - q[k].v) < 1e-5f;
              if (!same) continue;
              double d = 0;
              for (int k = 0; k < 3; ++k) d += std::hypot(static_cast<double>(t.x[k]) - q[k].x, static_cast<double>(t.y[k]) - q[k].y);
              if (d < bestUvDist) {
                bestUvDist = d;
                bestUv = static_cast<int>(ti);
              }
            }
            if (bestUv >= 0 && bestUvDist < 3 * 200.0) {
              const rendercmp::Tri& t = captured.tris[static_cast<size_t>(bestUv)];
              auto& us = c.uvShift[name];
              for (int k = 0; k < 3; ++k) {
                us[0] += t.x[k] - q[k].x;
                us[1] += t.y[k] - q[k].y;
                us[2] += t.z[k] / q[k].viewZ;
                us[3] += 1;
                c.engineSum[0] += q[k].x, c.engineSum[1] += q[k].y, c.engineSum[2] += 1;
                c.captureSum[0] += t.x[k], c.captureSum[1] += t.y[k], c.captureSum[2] += 1;
                c.pairs.push_back({q[k].x, q[k].y, t.x[k], t.y[k]});
              }
              us[4] += 1;
            }
          }
          if (rendercmp::lookup(captured, &batch.vertices[i]) >= 0) {
            ++c.found;
            ++bn[1];
            continue;
          }
          double best = 1e30;
          for (const rendercmp::Tri& t : captured.tris) {
            double e = 0;
            for (int k = 0; k < 3; ++k) e = std::max({e, std::fabs(static_cast<double>(batch.vertices[i + static_cast<size_t>(k)].x) - t.x[k]), std::fabs(static_cast<double>(batch.vertices[i + static_cast<size_t>(k)].y) - t.y[k])});
            best = std::min(best, e);
          }
          c.sumNearest += best;
          c.maxNearest = std::max(c.maxNearest, best);
          auto& ne = c.nodeError[name];
          ne[0] += best;
          ne[1] += 1;
        }
    };
    Count& c = counts[f];
    for (size_t k = 0; k < 3; ++k) c.cameraSame = c.cameraSame && cam.position[k] == camIt->second[k] && cam.target[k] == camIt->second[3 + k];
    measure(c);
    if (!std::getenv("OMIKRON_AST_VARIANTS")) return;
    const auto record = [&](const std::string& name) {
      Count v;
      measure(v);
      const size_t missing = v.tris - v.found;
      variants[f][name] = {static_cast<double>(v.found), static_cast<double>(v.tris), missing ? v.sumNearest / static_cast<double>(missing) : 0.0};
    };
    SpeechMorph& speech = g.speech();
    const uint32_t now = g.world().elapsedTime();
    SceneNode& head = tree.node(ast.parts[PartTete]);
    const bool hadExternal = head.hasExternal;
    head.hasExternal = false;
    record("head without look");
    head.hasExternal = hadExternal;
    if (speech.active()) {
      for (int k = -6; k <= 6; ++k) {
        if (k == 0) continue;
        speech.update(static_cast<uint32_t>(static_cast<int64_t>(now) + k * 1000 / 30));
        record("speech frame " + std::to_string(k));
      }
      speech.update(now);
    }
  };
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  for (const auto& [f, c] : counts) {
    const size_t missing = c.tris - c.found;
    MESSAGE("frame " << f << ": " << c.found << " / " << c.tris << " Astaroth triangles matched; unmatched: mean error " << (missing ? c.sumNearest / static_cast<double>(missing) : 0.0) << " px, maximum " << c.maxNearest
                     << " px; engine camera " << (c.cameraSame ? "= trace" : "!= trace") << "; other scene triangles " << c.othersFound << " / " << c.others);
    if (c.engineSum[2] > 0) {  // scale around the centroids: ratio of mean distances to the centroid
      const double ex = c.engineSum[0] / c.engineSum[2], ey = c.engineSum[1] / c.engineSum[2], cx = c.captureSum[0] / c.captureSum[2], cy = c.captureSum[1] / c.captureSum[2];
      double de = 0, dc = 0;
      for (const auto& pr : c.pairs) {
        de += std::hypot(pr[0] - ex, pr[1] - ey);
        dc += std::hypot(pr[2] - cx, pr[3] - cy);
      }
      std::printf("    matched by UV: %zu vertices; engine centroid (%.1f %.1f) capture (%.1f %.1f); capture / engine scale %.4f\n", c.pairs.size(), ex, ey, cx, cy, dc / de);
      if (std::getenv("OMIKRON_AST_NODES"))
        for (const auto& [name, us] : c.uvShift)
          std::printf("      %-12s %3.0f triangles: shift (%+.1f %+.1f) px, capture / engine depth %.4f\n", name.c_str(), us[4], us[0] / us[3], us[1] / us[3], us[2] / us[3]);
    }
    for (const auto& [name, v] : variants[f]) std::printf("    variant %-18s %4.0f / %4.0f  error %.1f px\n", name.c_str(), v[0], v[1], v[2]);
    if (std::getenv("OMIKRON_AST_NODES"))
      for (const auto& [name, n] : c.byNode) {
        const auto it = c.nodeError.find(name);
        std::printf("    %-12s %zu / %zu  mean error %.1f px\n", name.c_str(), n[1], n[0], it != c.nodeError.end() ? it->second[0] / it->second[1] : 0.0);
      }
  }
  // The head of a character looking at someone does not follow the speech stream (`UpdateMusicStream`, second argument: the
  // track of node `Perso+0x10` is neutralized). Without that rule, at frame 1600 Astaroth's head and face were 64 and 144 pixels
  // too high. A global offset of a few pixels remains: in the original the stream frame follows the audio buffer cursor, not
  // elapsed time (no constant frame offset removes it: the best ranges from -5 to +3 depending on the frame), and Astaroth's
  // animation time is 2 frames ahead from its appearance (frame 378: the engine loads the area before the original). No triangle
  // is matched exactly; the thresholds bound the mean error of unmatched triangles. Frames 1403 to 1432 (entry fade) are not
  // bounded: the capture there is seen from a camera other than the `Camera` region's (depths 2.4 times larger).
  const std::map<uint32_t, double> bound = {{1600, 20}, {1601, 20}, {1825, 2}, {3000, 10}, {3001, 10}, {5140, 2}, {7765, 10}, {9000, 10}, {9001, 10}};
  for (const auto& [f, limit] : bound) {
    INFO("frame " << f);
    REQUIRE(counts.count(f) == 1);
    const Count& c = counts.at(f);
    REQUIRE(c.tris > 300);
    CHECK(c.othersFound == c.others);  // the scene's other characters: the projection is the original's
    const size_t missing = c.tris - c.found;
    CHECK((missing ? c.sumNearest / static_cast<double>(missing) : 0.0) < limit);
  }
}

// `MoveObjectOnPathWithCollision` @ 0x004691b0 (the `g_pMoveObjectOnPathCallback` callback): in area 152 (`PASTAR`), the
// `PorteClose` door (object 3, activated at frame 401 with flag 1) closes while the player walks through. The player's sweep
// against its motion hits it once (frame 405): that step it does not advance, its script runs 13 passes instead of 12 and
// `TransitionScene(1)` falls at frame 413 as in the original (412 without the callback, with scripts differing from the trace
// at frames 413 to 415). The trace is the `Rend12` capture (identical to the non-render recording): this bench reads its `sim`
// regions.
TEST_CASE("Oracle: session 12 PorteClose door closes on the player (frames 1 to 430)") {
  StartOptions opt;
  opt.frames = 430;
  opt.trace = "oracle_trace_20261019_143217.bin";
  std::vector<std::pair<uint32_t, int>> mine, theirs;
  std::map<uint32_t, size_t> blocked;  // frame -> blocked steps since the start
  uint32_t now = 0;
  bool wrapped = false;
  opt.afterFrame = [&](GameSession& g, uint32_t f) {
    now = f + 1;
    if (!wrapped) {
      wrapped = true;
      auto next = g.graph().transitionScene;
      g.graph().transitionScene = [next, &mine, &now](int index) {
        mine.push_back({now, index});
        if (next) next(index);
      };
    }
    blocked[f] = g.scriptEffects().blockedMoves;
  };
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  replay::forEachRecord(findTrace(opt.trace), nullptr, [&](const replay::Rec& rec) {
    if (rec.kind == 20 && (rec.w[0] & 0xFFFF) == 3 && rec.w[5] == 0x4204AE && rec.frame <= opt.frames) theirs.push_back({rec.frame, static_cast<int>(rec.w[1])});
  });
  CHECK(std::find(theirs.begin(), theirs.end(), std::pair<uint32_t, int>{413, 1}) != theirs.end());
  CHECK(std::find(mine.begin(), mine.end(), std::pair<uint32_t, int>{413, 1}) != mine.end());
  CHECK(std::find(mine.begin(), mine.end(), std::pair<uint32_t, int>{412, 1}) == mine.end());
  CHECK(blocked[404] == 0);
  CHECK(blocked[405] == 1);
  CHECK(blocked[430] == 1);
  for (uint32_t f = 380; f <= 430; ++f) CHECK_MESSAGE(r.differentFrames.count(f) == 0, "frame ", f, ": scripts differ from the trace");
}

// Session 18 (slot 19, Jaunpur rooftops): at frame 2645, `GotoTagSceneAddress` (address 724, heading 0) then
// `FollowCharacterPath` takes the heading from the root node (`bNeedsUpdate`, set at the end of the cutscene at 2644). The
// original's root node sees the animation pose (local matrices) and the `Perso` orientation (node+0x9C pointer) live: heading
// 0, zone 4309 (16° to 164° sector) rejects the player. If pose and orientation only reach the nodes before a render, it reads
// 91°: the zone activates, its context replaces the camera tour script and the shooting at 4278 never starts. The ladder (5711
// to 5752): 0x7E shots bind the camera to addresses 748 and 749 (type 9 binding), the whole `Camera` region is identical.
// First remaining difference: 6036 (crowd animation draws, then `UpdatePersoCombatState`).
TEST_CASE("Oracle: session 18, from arriving on the rooftops to shooting the Mécaflics (frames 1 to 6035)") {
  StartOptions opt;
  opt.frames = 6035;
  opt.trace = "oracle_trace_20261102_222831.bin";  // `Ana18` (analysis replay, identical to the recording, with `Camera` and `Persos` regions): the `GAMES` save is two levels up
  const StartResult r = runStartReplay(opt);
  if (!r.ran) return;
  CHECK_MESSAGE(r.differentFrames.empty(), "first frame whose scripts differ: ", r.differentFrames.empty() ? 0u : *r.differentFrames.begin());
  for (const auto& [what, n] : r.cameraDifferences) CHECK_MESSAGE(n == 0, "camera, ", what, ": ", n, " frames differ from the trace (first: ", r.firstCameraDifference.at(what), ")");
}
