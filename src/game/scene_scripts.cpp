#include "game/scene_scripts.h"

#include <bit>
#include <cfloat>
#include <string>

#include "core/orig_addr.h"
#include "game/animation_math.h"
#include "game/character_physics.h"
#include "game/effect_system.h"
#include "game/perso.h"

namespace omikron::game {

namespace {

constexpr uint32_t kUnlimited = 0xFFFFFFFFu;

}  // namespace

// One call. Parameters are words of the shared pool; state parameters (floats) are updated in place, as in the original.
// Deviation: a read outside the pool is an error; the original reads neighbouring memory.
struct SceneScripts::Ctx {
  formats::Scx& scene;
  formats::ScxObject& object;
  formats::ScxCommand& cmd;
  float dt;
  std::vector<std::string>& errors;
  ScriptEffects* fx = nullptr;
  bool failed = false;

  bool ok(size_t i) {
    if (cmd.firstParam + i >= scene.params.size()) {
      error("parameter " + std::to_string(i) + " outside the pool");
      return false;
    }
    return true;
  }
  uint32_t u(size_t i) { return ok(i) ? scene.params[cmd.firstParam + i] : 0; }
  float f(size_t i) { return std::bit_cast<float>(u(i)); }
  void setU(size_t i, uint32_t v) {
    if (ok(i)) scene.params[cmd.firstParam + i] = v;
  }
  void setF(size_t i, float v) { setU(i, std::bit_cast<uint32_t>(v)); }
  void error(const std::string& what) {
    failed = true;
    errors.push_back("Script: object \"" + object.name + "\", command 0x" + [&] {
      char b[16];
      std::snprintf(b, sizeof b, "%X", cmd.code);
      return std::string(b);
    }() + ": " + what);
  }
  // Name of the node at parameter `i` (index into the object's table 1); error if absent.
  bool nodeName(size_t i, std::string& out) {
    const uint32_t index = u(i);
    if (index >= object.nodeNames.size()) {
      error("node index " + std::to_string(index) + " not in the object table");
      return false;
    }
    out = object.nodeNames[index];
    return true;
  }
  // 3D node handle at parameter `i`: the one already resolved (`GetScriptObjectHandleAt`), else found by name in the current scene and
  // cached (`SetScriptObjectHandleAt`). -1 and an error if absent; `name` receives its name.
  int handle(size_t i, std::string& name) {
    const uint32_t index = u(i);
    if (index >= object.nodeNames.size()) {
      error("node index " + std::to_string(index) + " not in the object table");
      return -1;
    }
    name = object.nodeNames[index];
    if (object.nodeHandles.size() < object.nodeNames.size()) object.nodeHandles.resize(object.nodeNames.size(), -1);
    int h = object.nodeHandles[index];
    if (h < 0 || static_cast<size_t>(h) >= fx->sceneTree().size()) {
      h = fx->findNode(name);
      if (h < 0) {
        error("node \"" + name + "\" not found");
        return -1;
      }
      object.nodeHandles[index] = h;
    }
    return h;
  }
  // `GetSpriteByIndex(scene, param i)` (0x4a5650): the scene's sprite (pool slot allocated at load); false and an error otherwise.
  bool sprite(size_t i, const char* who) {
    const uint32_t index = u(i);
    if (index < scene.sprites.size()) return true;
    error(std::string(who) + ": sprite index " + std::to_string(index) + " not in the scene table");
    return false;
  }
  // Optional emitter node (0xFFFFFFFF: none).
  bool optionalNode(size_t i, std::string& out) {
    out.clear();
    return u(i) == kUnlimited || nodeName(i, out);
  }
  // Has the object used up this command's passes?
  bool exhausted() const { return object.loopCount != -1 && cmd.limit != kUnlimited && cmd.limit <= cmd.counter; }
  // End of a pass: true when the counter reaches the limit.
  bool lastPass() {
    ++cmd.counter;
    return cmd.limit <= cmd.counter && cmd.limit != kUnlimited;
  }
};

// Last link of the chain starting at the step before the current one (`FindLastAnimationNode`, 0x44c840, called on
// `steps + current * 0x18 - 0x18` when the current step is not the first).
static formats::ScxCommand& previousStepLastNode(formats::ScxObject& o) {
  formats::ScxCommand* c = &o.steps[o.currentStep - 1];
  while (c->next >= 0) c = &o.commands[static_cast<size_t>(c->next)];
  return *c;
}

// Parameters: 0 duration (frames), 1 elapsed time.
uint8_t SceneScripts::wait(Ctx& c) {
  ORIG_ADDR(0x004a0ee0);  // Script_WaitForElapsedTime
  if (c.exhausted()) return 0;
  const float duration = c.f(0);
  if (duration == 0.0f) return 0;
  const float elapsed = c.f(1);
  if (duration <= elapsed) return 0;
  const float now = c.dt + elapsed;
  c.setF(1, now);
  if (duration <= now) {
    if (c.lastPass()) return 0;
    c.setF(1, 0.0f);
  }
  return 1;
}

namespace {

constexpr float kDegToRad = 0.017453292f;  // the original's float constant (0x4bc8c4)

// `TransformVectorByMatrix` (0x442d70): `v . M`.
formats::Vec3 transformVector(const formats::Vec3& v, const Mat3& m) {
  return {m[3] * v[1] + m[6] * v[2] + m[0] * v[0], m[1] * v[0] + m[4] * v[1] + m[7] * v[2], m[2] * v[0] + m[5] * v[1] + m[8] * v[2]};
}

formats::Vec3 sub(const formats::Vec3& a, const formats::Vec3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
formats::Vec3 add(const formats::Vec3& a, const formats::Vec3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }

}  // namespace

// Parameters: 0 node, 1 3DP file (low 16 bits), 2 path, 3 interpolation, 4 direction (0 forward, 1 backward), 5 relative,
// 6 duration (frames), 7 position, 8 previous position, 9-11 origin (relative), 12-14 rotation (degrees).
// Position advances by `path duration * dt / duration` per step, from 0 to the time of the last key (`GetPathDuration`). At the end
// of a pass the node sits on the last key (first when backward) and position restarts at 1.0 (forward) or the duration (backward).
// The path point, rotated about the path start by angles 12-14, becomes the node position (relative: offset by the origin stored on
// the first step minus the start); the key matrix, conjugated by the same rotation, its orientation. The same-named node of the
// other loaded scene gets the same values. The original computes in 64-bit x87, single precision here.
// Deviation: when no path segment covers the position the original reads uninitialized stack for the matrix; identity here.
uint8_t SceneScripts::move(Ctx& c) {
  ORIG_ADDR(0x0046f400);  // Script_MoveObjectOnPath
  if (c.exhausted()) return 0;
  const size_t file = c.u(1) & 0xFFFF;
  if (file >= c.scene.pathFiles->size()) {
    c.error("path file " + std::to_string(file) + " missing");
    return 0xFF;
  }
  const formats::ScxPathFile& paths = (*c.scene.pathFiles)[file];
  const uint32_t pathIndex = c.u(2);
  if (pathIndex >= paths.size()) {
    c.error("path " + std::to_string(pathIndex) + " missing (the file has " + std::to_string(paths.size()) + ")");
    return 0xFF;
  }
  const formats::ScxPath& path = paths[pathIndex];
  const float keyCount = static_cast<float>(path.duration);
  const uint32_t reverse = c.u(4);
  const bool relative = c.u(5) != 0;
  const float duration = c.f(6);
  float position = c.f(7);
  float previous = c.f(8);
  const float angleX = c.f(12), angleY = c.f(13), angleZ = c.f(14);
  const bool rotated = angleX != 0.0f || angleY != 0.0f || angleZ != 0.0f;
  const int mode = static_cast<int>(c.u(3));
  if (mode == 2) {
    c.error("spline interpolation not ported");
    return 0xFF;
  }
  std::string name;
  const int handle = c.handle(0, name);
  if (handle < 0) return 0xFF;
  SceneNodeTree& tree = c.fx->sceneTree();
  SceneNodeTree* other = c.fx->otherSceneTree();
  const int clone = other ? other->find(name) : -1;

  Mat3 matrix = kIdentity3;
  const formats::Vec3 current = tree.position(handle);
  formats::Vec3 p = current;  // without a segment covering the position, the node stays put
  interpolateKeyframeTrack(path, position, &p, &matrix, mode);
  // Path rotation about its start point (forward: time 0; backward: final time).
  formats::Vec3 pivot{};
  Mat3 rotation = kIdentity3;
  if (rotated) {
    float at = keyCount;
    if (reverse == 0) {
      pivot = current;
      at = 0.0f;
    }
    interpolateKeyframeTrack(path, at, &pivot, nullptr, mode);
    rotation = buildRotationMatrix(angleX * kDegToRad, angleY * kDegToRad, angleZ * kDegToRad);
    p = add(pivot, transformVector(sub(p, pivot), rotation));
  }
  // Path start and stored origin, for relative moves.
  formats::Vec3 start{}, origin{};
  if (relative) {
    float at = keyCount;
    if (reverse == 0) {
      start = current;
      at = 0.0f;
    }
    interpolateKeyframeTrack(path, at, &start, nullptr, mode);
    if (rotated) start = add(pivot, transformVector(sub(start, pivot), rotation));
    if ((reverse == 0 && previous == 0.0f) || (reverse == 1 && previous == keyCount)) {
      origin = current;
      c.setF(9, origin[0]);
      c.setF(10, origin[1]);
      c.setF(11, origin[2]);
    } else {
      origin = {c.f(9), c.f(10), c.f(11)};
    }
  }
  const auto target = [&](const formats::Vec3& point) { return relative ? add(sub(point, start), origin) : point; };
  // Orientation: key matrix conjugated by the rotation (`R . M . R^-1`).
  const auto orientation = [&]() {
    if (!rotated) return matrix;
    const Mat3 inverse = buildRotationMatrix(-angleX * kDegToRad, -angleY * kDegToRad, -angleZ * kDegToRad);
    return multiply(multiply(rotation, matrix), inverse);
  };
  const auto place = [&](const formats::Vec3& to) {
    tree.setWorldPosition(handle, to);
    if (other && clone >= 0) other->setWorldPosition(clone, to);
  };
  const auto orient = [&](const Mat3& m) {
    tree.setRotation(handle, m);
    if (other && clone >= 0) other->setRotation(clone, m);
  };

  const formats::Vec3 to = target(p);
  bool blocked = false;
  if ((previous != 0.0f || position != 0.0f) && (c.object.active & 4) != 0) blocked = c.fx->moveBlocked(name, sub(to, current));
  if (!blocked) place(to);
  orient(orientation());

  if (!blocked) {
    float step = keyCount * c.dt;
    if (duration != 0.0f) step = step / duration;
    previous = position;
    c.setF(8, previous);
    position = reverse == 0 ? position + step : position - step;
    c.setF(7, position);
  }
  if (reverse == 0 && position < keyCount) return 1;
  if (reverse == 1 && 0.0f < position) return 1;

  // End of pass: place on the last key (first when backward) without asking the collision callback.
  float at = keyCount;
  if (reverse != 0) {
    p = tree.position(handle);
    at = 0.0f;
  }
  interpolateKeyframeTrack(path, at, &p, &matrix, mode);
  if (rotated) p = add(pivot, transformVector(sub(p, pivot), rotation));
  place(target(p));
  orient(orientation());

  if (c.lastPass()) return 0;
  if (reverse == 0) {
    previous = 0.0f;
    position = 1.0f;
  } else if (reverse == 1) {
    previous = keyCount;
    position = keyCount;
  }
  c.setF(8, previous);
  c.setF(7, position);
  return 1;
}

// Parameters: 0 node, 1 bank, 2 previous frame, 3 current frame, 4-6 orientation (degrees), then either 7-9 start offset (body) or
// 7 path file, 8 path, 9-11 start offset (relative); offsets in cm (x 0.39370078).
// The node is a character's model root (`FindPersoByHandle`). On the first step (previous frame 0) the bank tracks are bound
// (`InitializeAnimationTracks`) and the character is placed on the bank's first translation key (body) or the path point at 1.0
// (relative), plus the offset; the start frame continues the last command of the previous step when it has the same code.
// Each step applies the bank displacement over (previous, current), orientation and translation. Past the bank length the pass
// counts, the last frame's pose is applied (its displacement is lost, as in the original) and the frame restarts at rest + 1.
// Without a character only the node moves (the original's `SetCharacter*` do nothing).
uint8_t SceneScripts::bodyAnimation(Ctx& c, bool relative) {
  ORIG_ADDR(0x004a35d0);  // Script_SelectBodyAnimation
  ORIG_ADDR(0x004a3ad0);  // Script_SelectRelativeBodyAnimation
  if (c.exhausted()) return 0;
  const size_t anim = c.u(1);
  if (anim >= c.scene.animInfo.size()) {
    c.error("animation bank " + std::to_string(anim) + " missing");
    return 0xFF;
  }
  const formats::AnimBank* bank = anim < c.scene.animBanks.size() ? c.scene.animBanks[anim].get() : nullptr;
  float frame = c.f(3);
  const float previous = c.f(2);
  std::string node;
  const int handle = c.handle(0, node);
  if (handle < 0) return 0xFF;
  const float rotX = c.f(4), rotY = c.f(5), rotZ = c.f(6);
  SceneNodeTree& tree = c.fx->sceneTree();
  Perso* perso = c.fx->persoOfNode(handle);
  constexpr float kCmToUnits = 0.39370078f;
  if (previous == 0.0f) {
    if (perso && bank) perso->anim->pose().bindTracks(*bank);
    formats::Vec3 start = tree.position(handle);
    if (relative) {
      const size_t file = c.u(7);
      if (file >= c.scene.pathFiles->size() || c.u(8) >= (*c.scene.pathFiles)[file].size()) {
        c.error("relative animation path missing");
        return 0xFF;
      }
      interpolateKeyframeTrack((*c.scene.pathFiles)[file][c.u(8)], 1.0f, &start, nullptr, 1);
      start = {start[0] + c.f(9) * kCmToUnits, start[1] + c.f(10) * kCmToUnits, start[2] + c.f(11) * kCmToUnits};
    } else {
      // `ApplyObjectAnimationPosition`: first translation key of the root track, for a parentless node; otherwise the position stays.
      if (perso && bank && tree.node(handle).parent < 0) {
        const int top = perso->model->topNode;
        const formats::AnimTrack* root = top >= 0 ? perso->anim->pose().boundTrack(static_cast<size_t>(top)) : nullptr;
        if (root && !root->positionKeys.empty()) start = root->positionKeys[0];
      }
      start = {start[0] + c.f(7) * kCmToUnits, start[1] + c.f(8) * kCmToUnits, start[2] + c.f(9) * kCmToUnits};
    }
    tree.setWorldPosition(handle, start);
    if (perso) {
      perso->saved = perso->position = start;  // `SetCharacterPosition`
      perso->clamp = FLT_MAX;
      c.fx->persoMoved(*perso);
    }
    if (c.object.currentStep != 0 && c.object.currentStep <= c.object.steps.size()) {
      formats::ScxCommand& last = previousStepLastNode(c.object);
      if (last.code == c.cmd.code) {
        Ctx other{c.scene, c.object, last, c.dt, c.errors, c.fx};
        const size_t lastAnim = other.u(1);
        if (lastAnim >= c.scene.animInfo.size()) {
          c.error("animation bank " + std::to_string(lastAnim) + " missing (last command)");
          return 0xFF;
        }
        float lastFrames = static_cast<float>(c.scene.animInfo[lastAnim].frameCount);
        float rest = other.f(3) - lastFrames;
        if (rest < 0.0f) rest = 0.0f;
        while (lastFrames <= rest && lastFrames > 0.0f) rest = rest - lastFrames;
        float chained = rest - -1.0f;
        const float frames = static_cast<float>(c.scene.animInfo[anim].frameCount);
        if (frames <= chained) chained = frames;
        c.setF(3, chained);
        frame = chained;
      }
    }
  }
  formats::Vec3 delta{0, 0, 0};
  if (perso && bank) {
    perso->anim->setOrientation(perso->worldMatrix);
    perso->anim->bodyFrame(*bank, previous, frame, delta);
  }
  if (!c.fx->updateSfx(anim, handle, delta, static_cast<float>(c.scene.animInfo[anim].frameCount), c.dt)) return 0;
  if (perso) {
    perso->rotX = rotX;  // `SetCharacterOrientation`
    perso->yaw = rotY;
    perso->rotZ = rotZ;
    perso->position[0] += delta[0];  // `TranslateCharacter`: X and Z of the character, all three of the node
    perso->position[2] += delta[2];
    perso->saved[0] += delta[0];
    perso->saved[2] += delta[2];
    c.fx->persoMoved(*perso);
    if (bank) {
      perso->anim->setBankField(bank);  // `SetCharacterAnimationBank` / `SetCharacterAnimationFrame`
      perso->anim->setTime(frame);
    }
    c.fx->persoPosed(*perso);
  }
  tree.offsetPosition(handle, delta);
  float next = c.dt + frame;
  float shown = frame;
  const float frames = static_cast<float>(c.scene.animInfo[anim].frameCount);
  if (frames < next) {
    if (perso && bank) {
      formats::Vec3 dropped;
      perso->anim->bodyFrame(*bank, frame, frames, dropped);
    }
    if (c.lastPass()) return 0;
    shown = 0.0f;
    do {
      next = next - frames;
    } while (frames <= next && frames > 0.0f);
    next = next - -1.0f;
  }
  c.setF(2, shown);
  c.setF(3, next);
  return 1;
}

// Y (0x4709e0) and Z (0x470c20) are identical. Parameters: 0 node, 1 mode, 2 start scale, 3 end scale, 4 current, 5 duration
// (frames), 6 elapsed time.
uint8_t SceneScripts::scale(Ctx& c, char axis) {
  ORIG_ADDR(0x004707a0);  // Script_ScaleObjectX
  if (c.exhausted()) return 0;
  std::string node;
  const int handle = c.handle(0, node);
  if (handle < 0) return 0;
  const int mode = static_cast<int>(c.u(1));
  const float start = c.f(2), end = c.f(3), current = c.f(4), duration = c.f(5), elapsed = c.f(6);
  SceneNodeTree& tree = effects_->sceneTree();
  if (elapsed < duration) {
    if (!tree.setScale(handle, axis, current, mode)) {
      c.error("scale failed");
      return 0;
    }
    c.setF(4, ((end - start) / duration) * c.dt + current);
    c.setF(6, c.dt + elapsed);
    return 1;
  }
  if (!tree.setScale(handle, axis, end, mode)) {
    c.error("scale failed");
    return 0;
  }
  if (c.lastPass()) return 0;
  c.setF(6, 0.0f);
  c.setF(4, start);
  return 1;
}

// Parameters: 0 sound (WAV table index), 1 flags (bit 0: loop), 2 already played, 3 emitter node (0xFFFFFFFF: none). Plays once per
// sequence pass (`Script_Reinit_PlaySound` reopens the latch) and never holds the sequence.
void SceneScripts::playSound(Ctx& c) {
  ORIG_ADDR(0x004a12d0);  // Script_PlaySound
  if (c.u(2) != 0) return;
  const size_t wav = c.u(0);
  if (!effects_->soundLoaded(wav, c.scene.wavs.size()) || wav >= c.scene.wavs.size()) return;
  std::string node;
  if (!c.optionalNode(3, node)) return;
  effects_->playSound(wav, (c.u(1) & 1) != 0, node);
  c.setU(2, 1);
}

// Parameters: 0 sound, 1 time (object frames), 2 flags, 3 voice + 1 (0: not played yet), 4 emitter node. Holds the sequence until
// that time, then plays once.
uint8_t SceneScripts::playSyncSound(Ctx& c) {
  ORIG_ADDR(0x004a14d0);  // Script_PlaySyncSound
  if (c.u(3) != 0) return 0;
  if (c.object.time < c.f(1)) return 1;
  const size_t wav = c.u(0);
  if (!effects_->soundLoaded(wav, c.scene.wavs.size()) || wav >= c.scene.wavs.size()) return 0;
  std::string node;
  if (!c.optionalNode(4, node)) return 1;
  const int voice = effects_->playSyncSound(wav, (c.u(2) & 1) != 0, node);
  c.setU(3, static_cast<uint32_t>(voice + 1));
  return 0;
}

// Parameters: 0 sound, 1 emitter node.
void SceneScripts::stopSound(Ctx& c) {
  ORIG_ADDR(0x004a16d0);  // Script_StopSound
  const size_t wav = c.u(0);
  if (!effects_->soundLoaded(wav, c.scene.wavs.size()) || wav >= c.scene.wavs.size()) return;
  std::string node;
  if (!c.optionalNode(1, node)) return;
  const int voice = effects_->findActiveSoundVoice(wav, node);
  if (voice >= 0) effects_->freeSoundVoice(voice, node);
}

uint8_t SceneScripts::play(formats::Scx& scene, formats::ScxObject& object, formats::ScxCommand& command, float dt) {
  Ctx c{scene, object, command, dt, errors_, effects_};
  uint8_t r = 0;
  switch (command.code) {
    case 0x6000017: r = wait(c); break;
    case 0x3000008: r = move(c); break;
    case 0x2000004: r = bodyAnimation(c, false); break;
    case 0x200002A: r = bodyAnimation(c, true); break;
    case 0x3000023: r = scale(c, 'X'); break;
    case 0x3000024: r = scale(c, 'Y'); break;
    case 0x3000025: r = scale(c, 'Z'); break;
    case 0x5000014: playSound(c); break;
    case 0x5000015: r = playSyncSound(c); break;
    case 0x5000016: stopSound(c); break;
    // The sprite family is NOT dispatched by `Script_PlayScript` (0x44c860): `Display3DSprite` and the other sprite handlers have no
    // caller or data reference. Only `Script_MorphPaletteSprite` (0x4000020) is, and no file uses it (scene palettes, zone 0xDEAD0006,
    // are empty). So these do nothing and do not hold the step, and `Scx::sprites` never reach a draw list.
    case 0x400000C: case 0x400000D: case 0x400001B: case 0x400001C: case 0x400001D: case 0x400001E: case 0x400001F: case 0x4000020: case 0x4000028: case 0x4000029:
      break;
    default: break;  // codes absent from the data
  }
  // A script error stops `Script_PlayScript` (`GetScriptErrorMessage`) whether the handler returned 0 or 0xFF.
  return c.failed ? 0xFF : r;
}

// `Script_Reinit_Wait` (0x4a0e50), `Script_Reinit_MoveObjectOnPath` (0x46eeb0), `Script_Reinit_SelectBodyAnimation` (0x4a3290),
// `Script_Reinit_SelectRelativeBodyAnimation` (0x4a3430), `Script_Reinit_ScaleObjectX` (0x46eb50; Y, Z identical),
// `Script_Reinit_PlaySound` (0x4a0fb0), `Script_Reinit_PlaySyncSound` (0x4a1100), `Script_Reinit_SyncSoundForObject` (0x4a11f0) and
// the sprite ones: reset the command's run state in the pool and check its references. Errors are recorded but, as in the original,
// stop nothing.
void SceneScripts::reinit(formats::Scx& scene, formats::ScxObject& object, formats::ScxCommand& command) {
  Ctx c{scene, object, command, 0.0f, errors_, effects_};
  std::string node;
  switch (command.code) {
    case 0x6000017:
      c.setF(1, 0.0f);
      break;
    case 0x3000008: {
      const size_t file = c.u(1) & 0xFFFF;
      if (file >= scene.pathFiles->size()) {
        c.error("path file " + std::to_string(file) + " missing");
        return;
      }
      float start = 0.0f;
      if (c.u(4) != 0) {
        const formats::ScxPathFile& paths = (*scene.pathFiles)[file];
        if (c.u(2) >= paths.size()) {
          c.error("path " + std::to_string(c.u(2)) + " missing");
          return;
        }
        start = static_cast<float>(paths[c.u(2)].duration);
      }
      c.setF(7, start);
      c.setF(8, start);
      c.handle(0, node);
      break;
    }
    case 0x2000004:
    case 0x200002A: {
      if (c.u(1) >= scene.animInfo.size()) {
        c.error("animation bank " + std::to_string(c.u(1)) + " missing");
        return;
      }
      c.setF(3, 1.0f);
      c.setF(2, 0.0f);
      c.handle(0, node);
      break;
    }
    case 0x3000023:
    case 0x3000024:
    case 0x3000025:
      if (c.f(5) == 0.0f) {
        c.error("zero scale duration");
        return;
      }
      if (c.handle(0, node) < 0) return;
      c.setF(6, 0.0f);
      c.setF(4, c.f(2));
      break;
    case 0x5000014:
      if (!c.optionalNode(3, node)) return;
      if (c.u(0) < scene.wavs.size() && c.u(2) != 0) {
        const int voice = effects_->findActiveSoundVoice(c.u(0), node);
        if (voice >= 0 && !effects_->freeSoundVoice(voice, node)) return;
        c.setU(2, 0);
      }
      break;
    case 0x5000015:
      c.setU(3, 0);
      c.optionalNode(4, node);
      break;
    case 0x5000016:
      c.optionalNode(1, node);
      break;
    // Sprite family: only the `Script_Reinit_*` are reached (see `play`).
    case 0x4000028:  // Script_Reinit_Display3DSprite @ 0x004a1de0
      c.setF(3, 0.0f);
      if (!c.sprite(0, "Script_Reinit_Display3DSprite")) return;
      if (c.f(2) == 0.0f) c.error("Script_Reinit_Display3DSprite: zero display duration");
      break;
    case 0x400000D: {  // Script_Reinit_Display3DSpriteOnPath @ 0x004a1b20
      if (!c.sprite(0, "Script_Reinit_Display3DSpriteOnPath")) return;
      if (c.u(1) >= scene.pathFiles->size()) {  // `GetMaterialEntry`: full index, not masked
        c.error("Script_Reinit_Display3DSpriteOnPath: path file " + std::to_string(c.u(1)) + " missing");
        return;
      }
      c.setF(6, 0.0f);
      if (c.u(4) != kUnlimited) c.handle(4, node);
      break;
    }
    case 0x400001B:  // Script_Reinit_ScaleSpriteOnX @ 0x004a1810, Y @ 0x004a18a0
    case 0x400001C:
    case 0x400001D:  // Script_Reinit_SetSpriteRolling @ 0x004a1930
      if (!c.sprite(0, "Script_Reinit_Sprite")) return;
      c.setU(3, c.u(1));
      c.setF(5, 0.0f);
      break;
    case 0x4000020:  // Script_Reinit_MorphPaletteSprite @ 0x004a1c90 (palette count: zone 0xDEAD0006, zero in every file)
      c.setF(4, 0.0f);
      if (c.f(3) == 0.0f) {
        c.error("Script_Reinit_MorphPaletteSprite: zero duration");
        return;
      }
      if (!c.sprite(0, "Script_Reinit_MorphPaletteSprite")) return;
      if (c.u(1) >= scene.nodeCount) {
        c.error("Script_Reinit_MorphPaletteSprite: source palette " + std::to_string(c.u(1)) + " missing");
        return;
      }
      if (c.u(2) >= scene.nodeCount) c.error("Script_Reinit_MorphPaletteSprite: target palette " + std::to_string(c.u(2)) + " missing");
      break;
    default:
      break;
  }
}

// Host side. `LocateSubtreeObjectByHandle` (0x438190): the last node of `node`'s subtree (depth first, root first) whose track
// (`object+0x0C`) matches; parentless, its position is the object's (`object+0x24`), otherwise `ApplyToObjectChildren` updates the
// subtree and the position is the node's (`node+0x2C`).
bool SceneGraphEffects::updateSfx(size_t animation, int node, const formats::Vec3& delta, float frameCount, float dt) {
  ORIG_ADDR(0x004a4130);  // UpdateObjectSfxEffects
  if (!effects_ || !graph_) return true;
  SceneNodeTree* t = tree(graph_->currentScene);
  if (!t) return true;
  EffectSystem::ObjectSfxContext context;
  context.frameCount = frameCount;
  context.dt = dt;
  context.offset = delta;
  context.locate = [&](int handle, std::array<float, 3>& position) {
    int located = -1;
    t->walkSubtree(node, [&](int n) {
      const SceneNodeTree::Geometry g = t->geometry(n);
      if (g.source != nullptr && static_cast<int>(g.source->trackId) == handle) located = n;
    });
    if (located < 0) return 0;
    if (t->node(located).parent < 0) {
      position = t->node(located).position;
      return 1;
    }
    t->applyTransforms(node);
    position = t->node(located).renderPosition;
    return 2;
  };
  return effects_->updateObjectSfx(graph_->currentScene, animation, context);
}

// The player is swept by -`delta` against the moved object alone (`ResolveCharacterCollision` mode 6, capsule), as if the object
// came at him. A hidden object (bit 0x40) is shown for the sweep with its subtree, then the whole subtree is hidden (even nodes that
// were not). The player and its node positions are then restored. No hit, or last hit object (`INT_006a5210`) not this one: free.
// Object flag 8 (+4): `PersoMeleeAttack(player, -1, delta)`, free; flag 0x100: the player is pushed by what the sweep did not cover,
// its safe position follows, free. Otherwise blocked.
bool SceneGraphEffects::moveBlocked(const std::string& name, const formats::Vec3& delta) {
  ORIG_ADDR(0x004691b0);  // MoveObjectOnPathWithCollision
  ORIG_ADDR(0x0046e9b4);  // SetMoveObjectOnPathCallback
  if (!graph_ || !persos_ || !physics_) return false;
  Perso* player = persos_->player();
  if (player == nullptr) return false;
  SceneNodeTree* t = tree(graph_->currentScene);
  if (t == nullptr) return false;
  const int node = t->find(name);
  if (node < 0) return false;
  const int slot = persos_->activeSceneIndex;
  const formats::Vec3 saved = player->position;
  const formats::Vec3 savedNode = persos_->nodePosition(slot);
  const bool hidden = (t->node(node).flags & 0x40u) != 0;
  if (hidden) t->walkSubtree(node, [&](int n) { t->node(n).flags &= ~0x40u; });  // `RestoreObjectRendering(object, 8)`
  const ObjectRef object{t, node, physics_->world().sceneRank(t)};
  formats::Vec3 push{};
  const bool hit = physics_->resolveCharacterCollision(*player, {-delta[0], -delta[1], -delta[2]}, push, 6, 1, &object);
  if (hidden) t->walkSubtree(node, [&](int n) { t->node(n).flags |= 0x40u; });  // `SuppressObjectRendering(object, 8)`
  const formats::Vec3 moved = player->position;
  player->position = saved;
  persos_->setNodePosition(slot, savedNode);
  if (!hit || !(physics_->queries().lastHitNode == object)) return false;
  const uint32_t flags = physics_->world().view(object).flags2();
  if ((flags & 8u) != 0) {
    if (meleeAttack) meleeAttack(slot, -1, delta.data());
    return false;
  }
  if ((flags & 0x100u) != 0) {
    const formats::Vec3 d = {delta[0] - (saved[0] - moved[0]), delta[1] - (saved[1] - moved[1]), delta[2] - (saved[2] - moved[2])};
    player->position = {d[0] + player->position[0], d[1] + player->position[1], d[2] + player->position[2]};
    player->saved = player->position;
    persos_->offsetNode(slot, d);
    return false;
  }
  ++blockedMoves;
  return true;
}

}  // namespace omikron::game
