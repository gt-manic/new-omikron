#include "game/effect_system.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "core/orig_addr.h"
#include "render/projection.h"

namespace omikron::game {

namespace {

float f(double v) { return static_cast<float>(v); }

// `__ftol` (0x4115A0): truncation toward zero, with the x87 "integer indefinite" out of range.
int32_t ftol(double v) {
  if (std::isnan(v) || v >= 2147483648.0 || v < -2147483648.0) return std::numeric_limits<int32_t>::min();
  return static_cast<int32_t>(v);
}

constexpr double kDegToRad = 0.017453292519943295;  // double constant at 0x4BC9A8
constexpr float kRandScale = 3.0518509e-05f;        // 0x4BC99C: 1 / 32767 (approximately)
constexpr float kTenth = 0.1f;                      // 0x4BC9A0
constexpr float kFullTurn = 360.0f;                 // 0x4BC9A4
constexpr float kAlphaMax = 0.99f;                  // 0x4BC9B4 / 0x3F7D70A4

// `rand() * 3.0518509e-05`: a 15-bit integer times a float fits a double, as on the original's x87 (the product is not rounded to `float`).
double randUnit(int r) { return static_cast<double>(r) * static_cast<double>(kRandScale); }

// `TransformVectorByMatrix` (0x442D70): by the transpose (columns).
std::array<float, 3> transformByTranspose(float x, float y, float z, const Mat3& m) {
  const double dx = x, dy = y, dz = z;
  return {f(m[3] * dy + m[6] * dz + m[0] * dx), f(m[1] * dx + m[4] * dy + m[7] * dz), f(m[2] * dx + m[5] * dy + m[8] * dz)};
}

}  // namespace

// The bank takes the first free number (1 then 2). A file with paths becomes the active bank (`g_dwActiveSceneBankIndex`); a file
// without paths clears those of the PREVIOUS active bank (the binary writes `DAT_00536b54[g_dwActiveSceneBankIndex] = 0` before
// changing the index). `BuildSceneSoundEmitters` then activates the active bank's paths that depend on no scene object (set 1,
// object -1), unless the display mode is non-zero: the original returns before (it only builds the sound emitters).
bool EffectSystem::load(uint32_t areaId, std::shared_ptr<const formats::SceneEffects> effects, std::vector<EffectSpriteModel> sprites, uint32_t displayMode, const std::vector<SceneObjectKey>& objects,
                        const std::vector<int16_t>& animationIds) {
  ORIG_ADDR(0x0044f630);  // LoadEffectFile
  ORIG_ADDR(0x0044f840);  // BuildSceneSoundEmitters
  if (!effects) return false;
  int index = 0;
  for (int b = 1; b <= kBankCount; ++b) {
    if (!banks_[static_cast<size_t>(b)].used) {
      index = b;
      break;
    }
  }
  if (index == 0) return false;
  Bank& bank = banks_[static_cast<size_t>(index)];
  bank = Bank{};
  bank.used = true;
  bank.areaId = areaId;
  bank.data = std::move(effects);
  bank.sprites = std::move(sprites);
  bank.hasPaths = !bank.data->paths.empty() || !bank.data->groups.empty();
  if (bank.hasPaths) {
    activeBank_ = index;
    for (const formats::SfxPath& p : bank.data->paths) {
      PathRuntime path;
      path.def = p;
      bank.paths.push_back(std::move(path));
    }
    for (const formats::SfxNodeGroup& g : bank.data->groups) {
      GroupRuntime group;
      group.def = g;
      group.nodes.resize(g.nodes.size());
      bank.groups.push_back(std::move(group));
    }
  } else if (activeBank_ >= 1 && activeBank_ <= kBankCount && banks_[static_cast<size_t>(activeBank_)].used && activeBank_ != index) {
    Bank& previous = banks_[static_cast<size_t>(activeBank_)];
    previous.paths.clear();
    previous.groups.clear();
    previous.hasPaths = false;
  }
  // End of `LoadEffectFile`: active animation effect records (flag 0x80) bind to the scene's animations. The binary keeps the POINTER
  // of the first active record and their COUNT, and rereads them as a contiguous run (an inactive record between two active ones
  // would be read as active).
  if (!bank.data->animRecords.empty()) {
    const std::vector<formats::SfxAnimRecord>& records = bank.data->animRecords;
    size_t first = records.size(), count = 0;
    for (size_t i = 0; i < records.size(); ++i) {
      if ((records[i].flags & 0x80) == 0) continue;
      if (first == records.size()) first = i;
      ++count;
    }
    if (count != 0) activeRecords_.assign(records.begin() + static_cast<std::ptrdiff_t>(first), records.begin() + static_cast<std::ptrdiff_t>(std::min(records.size(), first + count)));
    for (size_t k = 0; k < count && first + k < records.size(); ++k) {
      const formats::SfxAnimRecord& record = records[first + k];
      for (size_t a = 0; a < animationIds.size(); ++a) {
        if (animationIds[a] != record.animationId) continue;
        AnimSfxBlock block;
        block.recordId = record.id;
        animBlocks_[{areaId, a}] = block;
        break;
      }
    }
    activeSoundBank_ = static_cast<int>(areaId);
  }
  // `BuildSceneSoundEmitters`: emitters of scenes without a bank go away, then (display mode 0) each scene object gets its own.
  for (ObjectEmitter& oe : objectEmitters_) {
    if (oe.hasScene && bankOf(oe.areaId) < 0) oe = ObjectEmitter{};
  }
  if (displayMode != 0) return true;
  if (!buildObjectEmitters(bank, objects)) return true;  // table full: the original returns without activating paths
  if (activeBank_ >= 1 && activeBank_ <= kBankCount) {
    Bank& active = banks_[static_cast<size_t>(activeBank_)];
    if (active.used && active.hasPaths) {
      for (size_t i = 0; i < active.paths.size(); ++i) {
        if (active.paths[i].def.objectSet == 1 && active.paths[i].def.objectId == -1) activatePath(active, static_cast<int>(i));
      }
    }
  }
  return true;
}

// Object part. Each object of the area's 3D scene with flag 0x40000000 looks, in order, for the first 0x10-byte `.sfx` entry with
// the first four letters of its name AND an existing effect slot (non-zero id, present in the slot table); it takes the first free
// slot (zero timer) FROM the last slot taken (the index never goes back). The timer is the entry's delay (emitter lifetime, around
// ten million frames at Grid), the period its repeat; when positive, the initial elapsed time is `rand() % ftol(repeat)` (caller
// 0x44FA80). False when the 256-slot table is full (the original then leaves without activating paths).
bool EffectSystem::buildObjectEmitters(Bank& bank, const std::vector<SceneObjectKey>& objects) {
  ORIG_ADDR(0x0044f840);  // BuildSceneSoundEmitters
  const formats::SceneEffects& data = *bank.data;
  if (data.soundEmitters.empty()) return true;
  size_t next = 0;
  for (size_t object = 0; object < objects.size(); ++object) {
    if (!objects[object].emitter) continue;
    for (const formats::SceneEffects::SoundEmitterEntry& entry : data.soundEmitters) {
      if (objects[object].nameKey != static_cast<uint32_t>(entry.nameKey)) continue;
      while (next < kObjectEmitterCount && objectEmitters_[next].timer != 0.0f) ++next;
      if (next == kObjectEmitterCount) return false;
      ObjectEmitter& oe = objectEmitters_[next];
      oe.timer = 0.0f;
      oe.object = static_cast<int>(object);
      if (entry.slotId == 0) continue;
      const formats::SfxSlot* slot = nullptr;
      for (const formats::SfxSlot& candidate : data.slots) {
        if (candidate.id == entry.slotId) {
          slot = &candidate;
          break;
        }
      }
      if (!slot) continue;
      oe.slot = slot;
      oe.areaId = bank.areaId;
      oe.hasScene = true;
      oe.timer = entry.delay;
      oe.voice = -1;
      if (0.0f < entry.repeat) {
        const int r = random.rand(kRandOffset);
        const int period = ftol(entry.repeat);
        oe.elapsed = period != 0 ? static_cast<float>(r % period) : 0.0f;
        oe.repeat = entry.repeat;
      }
      ++next;
      break;
    }
  }
  return true;
}

// Each object emitter with a positive timer counts down one frame; when the elapsed time reaches the period (or every frame without
// period) it fires: out of reach (squared object-camera distance at least the squared far distance) it frees its voice, otherwise it
// spawns its effect at the object's position (slot flag 0x4000: a 3D voice plays the sound, the effect then has none). The far
// distance and camera position come from the host. An emitter whose timer went below 0 frees its voice and forgets its slot.
void EffectSystem::updateObjectEmitters(float dt) {
  ORIG_ADDR(0x0044fc30);  // UpdateObjectProximitySounds
  std::array<float, 3> camera = {};
  float farClip = 0;
  if (!listener || !listener(camera, farClip)) return;
  const float reach = f(static_cast<double>(farClip) * farClip);
  for (ObjectEmitter& oe : objectEmitters_) {
    if (0.0f < oe.timer) {
      oe.timer = f(static_cast<double>(oe.timer) - dt);
      if (oe.repeat <= oe.elapsed) {
        oe.elapsed = 0.0f;
        std::array<float, 3> position = {};
        if (!oe.slot || !objectPosition || !objectPosition(oe.areaId, oe.object, position)) continue;
        const float dx = f(static_cast<double>(position[0]) - camera[0]);
        const float dy = f(static_cast<double>(position[1]) - camera[1]);
        const float dz = f(static_cast<double>(position[2]) - camera[2]);
        if (static_cast<double>(reach) <= static_cast<double>(dz) * dz + static_cast<double>(dy) * dy + static_cast<double>(dx) * dx) {
          if (oe.voice != -1) {  // `FreeSoundVoice(voice, emitter)`
            if (freeVoice) freeVoice(oe.voice);
            oe.voice = -1;
          }
        } else {
          uint32_t soundFlag = 1;
          if ((oe.slot->flags & 0x4000) == 0) {
            soundFlag = 0;
          } else if (oe.voice == -1) {
            // `PlaySound3D(FindRecordByShortId(scene, sound), 1, {object position, 0, 0, 0, 117, 390}, emitter)`: loops while in reach.
            const uint32_t owner = 0x10000u | static_cast<uint32_t>(&oe - objectEmitters_.data());
            const int v = playSound ? playSound(oe.areaId, static_cast<int16_t>(oe.slot->soundId), true, &position, 117.0f, 390.0f, owner) : -1;
            oe.voice = static_cast<int16_t>(v);
          }
          const int b = bankOf(oe.areaId);
          if (b >= 0) spawnEmitter(b, *oe.slot, position, soundFlag);
        }
      } else {
        oe.elapsed = f(static_cast<double>(dt) + oe.elapsed);
      }
    } else if (oe.voice != -1 && oe.slot) {
      if (freeVoice) freeVoice(oe.voice);
      oe.voice = -1;
      oe.slot = nullptr;
    }
  }
}

// Finds the block's record among the active records of the last loaded file and copies its two effects (effect id, frame range,
// node). Record flag 8 spawns the first effect every frame of its range, flag 0x10 the second.
bool EffectSystem::findSfxDescriptor(AnimSfxBlock& block) const {
  ORIG_ADDR(0x0044f370);  // FindObjectSfxDescriptor
  for (const formats::SfxAnimRecord& r : activeRecords_) {
    if (r.id != block.recordId) continue;
    block.effect1 = r.effect1;
    block.start1 = r.start1;
    block.end1 = r.end1;
    block.handle1 = r.handle1;
    block.flagFire1 = (r.flags & 8) != 0;
    block.effect2 = r.effect2;
    block.start2 = r.start2;
    block.end2 = r.end2;
    block.handle2 = r.handle2;
    block.flagFire2 = (r.flags & 0x10) != 0;
    return true;
  }
  return false;
}

// Without an active scene (`g_pActiveEffectSoundBank` null) searches bank 0 (`shoot2.sfx`) with a correct comparison (the id must
// exist); otherwise the scene's bank.
bool EffectSystem::instantiate(int effectId, const std::array<float, 3>& position, uint32_t flags) {
  ORIG_ADDR(0x0044f560);  // InstantiateEffectInSlot
  if (activeSoundBank_ < 0) {
    if (!banks_[0].used) return false;
    const formats::SfxSlot* slot = findGlobalSlot(effectId, false);
    if (!slot) return false;
    spawnEmitter(0, *slot, position, flags & 0xFF);
    return true;
  }
  return spawn(static_cast<uint32_t>(activeSoundBank_), effectId, position, flags & 0xFF);
}

// Binding animation records to the player (`FindNestedRecordById`) has nothing to do for `shoot2.sfx` (no records). Replaces the
// previous global file, which `InitializeTagSpawnScene` freed just before with `ReleaseEffectFile`.
void EffectSystem::loadGlobal(std::shared_ptr<const formats::SceneEffects> effects, std::vector<EffectSpriteModel> sprites) {
  ORIG_ADDR(0x0044edf0);  // ParseEffectFile
  Bank& bank = banks_[0];
  bank = Bank{};
  bank.used = true;
  bank.global = true;
  bank.data = std::move(effects);
  bank.sprites = std::move(sprites);
  if (bank.data) {
    bank.overflow = bank.data->overflowSlot;
    if (globalOverflowHeap && bank.data->overflowFileBytes < 0x50) {
      std::array<uint8_t, 0x50> bytes = bank.data->overflowBytes;
      std::copy_n(globalOverflowHeap->begin(), 0x50 - bank.data->overflowFileBytes, bytes.begin() + static_cast<std::ptrdiff_t>(bank.data->overflowFileBytes));
      bank.overflow = formats::parseSfxSlot(bytes.data());
    }
  }
}

// `ReleaseAllEffectSprites(0)` frees the emitters owned by the global bank (null pointer), then all sprites of the particle list
// whatever their owner; then the file buffer is freed.
void EffectSystem::unloadGlobal() {
  ORIG_ADDR(0x0044f1c0);  // ReleaseEffectFile
  ORIG_ADDR(0x0046e580);  // ReleaseAllEffectSprites
  for (Emitter& e : emitters_)
    if (e.slot && e.bank == 0) e = Emitter{};
  releaseParticles();
  banks_[0] = Bank{};
}

void EffectSystem::releaseParticles() {
  for (int i = particleHead_; i >= 0;) {
    Particle& p = particles_[static_cast<size_t>(i)];
    const int next = p.next;
    if (p.sprite >= 0) {
      unlinkSprite(p.sprite);
      releaseSprite(p.sprite);
      p.sprite = -1;
      p.used = false;
      --particleCount_;
    }
    i = next;
  }
  particleHead_ = particleTail_ = -1;
}

// Lookup loop of the five entry points: first global bank slot with id `id`. `overflow`: the original's comparison
// (`CMP EAX,0x536b90`, the counter's address) does not stop when the id is missing, so the slot after the table is used.
const formats::SfxSlot* EffectSystem::findGlobalSlot(int id, bool overflow) const {
  const Bank& bank = banks_[0];
  if (!bank.used || !bank.data) return nullptr;
  for (const formats::SfxSlot& slot : bank.data->slots)
    if (slot.id == id) return &slot;
  return overflow ? &bank.overflow : nullptr;
}

// The five global entry points look up the slot in table 0 then fill the `SpawnObjectEffect` descriptor (slot, position, bank 0,
// matrix, sound flag). The first three compare with `CMP EAX,0x536b90` (see `findGlobalSlot`); the last two check the id.
bool EffectSystem::spawnById(int id, const std::array<float, 3>& position, const Mat3* matrix, uint32_t flags) {
  ORIG_ADDR(0x0044ef00);  // SpawnEffectById
  const formats::SfxSlot* slot = findGlobalSlot(id, true);
  if (!slot) return false;
  spawnEmitter(0, *slot, position, flags, matrix);
  return true;
}

bool EffectSystem::spawnByDescriptor(const formats::EffectDescriptor* descriptor, const std::array<float, 3>& position, const Mat3* matrix, uint32_t flags) {
  ORIG_ADDR(0x0044ef80);  // SpawnEffectByDescriptorPointer
  if (descriptor == nullptr || descriptor->spawnId == 0) return false;
  const formats::SfxSlot* slot = findGlobalSlot(descriptor->spawnId, true);
  if (!slot) return false;
  spawnEmitter(0, *slot, position, flags, matrix);
  return true;
}

bool EffectSystem::emitTrail(const formats::EffectDescriptor* descriptor, const std::array<float, 3>& position, const Mat3* matrix) {
  ORIG_ADDR(0x0044f030);  // EmitProjectileTrailEffect
  if (descriptor == nullptr || descriptor->trailId == 0) return false;
  const formats::SfxSlot* slot = findGlobalSlot(descriptor->trailId, true);
  if (!slot) return false;
  spawnEmitter(0, *slot, position, 0, matrix);
  return true;
}

bool EffectSystem::triggerImpact(const formats::EffectDescriptor* descriptor, const std::array<float, 3>& position, const Mat3* matrix) {
  ORIG_ADDR(0x0044f0d0);  // TriggerProjectileImpactEffect
  if (descriptor == nullptr || descriptor->impactId == 0) return false;
  const formats::SfxSlot* slot = findGlobalSlot(descriptor->impactId, false);
  if (!slot) return false;
  spawnEmitter(0, *slot, position, 0, matrix);
  return true;
}

bool EffectSystem::spawnAtScenePosition(int id, const std::array<float, 3>& position, uint32_t flags) {
  ORIG_ADDR(0x0044f4b0);  // SpawnEffectAtScenePosition
  if (id == 0) return false;
  const formats::SfxSlot* slot = findGlobalSlot(id, false);
  if (!slot) return false;
  spawnEmitter(0, *slot, position, flags & 0xFF);
  return true;
}

// Each animation has two channels. When an (inactive) channel starts, the descriptor is looked up (script error if missing), time
// is set to 0 and the node position taken without offset. Then every frame: the channel stops when time reaches the bank's frame
// count; before its range it follows the node position (offset by the frame displacement after the first frame); within the range,
// if its flag says so, it spawns the effect at the node (low flag byte 1 on the channel's start frame: no sound); time advances by
// `dt`. Binary quirks: the first channel takes its position once more at start (before the range test); the second, in range with a
// zero flag, takes no position at start.
bool EffectSystem::updateObjectSfx(uint32_t areaId, size_t animation, const ObjectSfxContext& ctx) {
  ORIG_ADDR(0x004a4130);  // UpdateObjectSfxEffects
  ORIG_ADDR(0x004a4050);  // GetCinSfxObjectWorldPosition
  const auto found = animBlocks_.find({areaId, animation});
  if (found == animBlocks_.end()) return true;
  AnimSfxBlock& b = found->second;
  const auto position = [&](bool second, const std::array<float, 3>* offset, std::array<float, 3>& out) {
    int handle = (second ? b.handle2 : b.handle1) - 1;
    if (handle == -1) handle = 0;
    std::array<float, 3> p = {};
    const int kind = ctx.locate ? ctx.locate(handle, p) : 0;
    if (kind == 0) {
      errors_.push_back("for Cin-SFX, Object with hID " + std::to_string(handle) + " not found");
      return false;
    }
    if (kind == 1) {
      std::array<float, 3>& vec = second ? b.position2 : b.position1;
      if (offset) {
        for (size_t k = 0; k < 3; ++k) vec[k] = f(static_cast<double>(vec[k]) + (*offset)[k]);
      } else {
        vec = p;
      }
      out = vec;
    } else {
      out = p;
    }
    return true;
  };
  std::array<float, 3> where = {};
  const std::array<float, 3>* offset = &ctx.offset;

  // First channel.
  bool started = false;
  uint32_t flags = 0;
  if (!b.active1) {
    if (!findSfxDescriptor(b)) {
      errors_.push_back("Error while retrieving sfx for cinematic object");
      return false;
    }
    started = true;
    b.time1 = 0;
    b.active1 = true;
    flags = 1;
    if (!position(false, nullptr, where)) return false;
  }
  if (b.active1) {
    if (ctx.frameCount <= b.time1) {
      b.active1 = false;
      b.time1 = 0;
    } else {
      if (b.time1 < b.start1) {
        if (!position(false, started ? nullptr : offset, where)) return false;
      } else if (!b.flagFire1) {
        if (!started && !position(false, offset, where)) return false;
      } else if (b.time1 <= b.end1) {
        if (!position(false, started ? nullptr : offset, where)) return false;
        instantiate(b.effect1, where, flags);
      }
      b.time1 = f(static_cast<double>(ctx.dt) + b.time1);
    }
  }

  // Second channel.
  started = false;
  flags = 0;
  if (!b.active2) {
    if (!findSfxDescriptor(b)) {
      errors_.push_back("Error while retrieving sfx for cinematic object");
      return false;
    }
    b.active2 = true;
    started = true;
    b.time2 = 0;
    flags = 1;
  }
  if (ctx.frameCount <= b.time2) {
    b.active2 = false;
    b.time2 = 0;
    return true;
  }
  if (b.time2 < b.start2) {
    if (started) {
      if (!position(true, nullptr, where)) return false;
      b.time2 = f(static_cast<double>(ctx.dt) + b.time2);
      return true;
    }
  } else {
    if (b.flagFire2) {
      if (b.time2 <= b.end2) {
        if (!position(true, started ? nullptr : offset, where)) return false;
        instantiate(b.effect2, where, flags);
      }
      b.time2 = f(static_cast<double>(ctx.dt) + b.time2);
      return true;
    }
    if (started) {
      b.time2 = f(static_cast<double>(ctx.dt) + b.time2);
      return true;
    }
  }
  if (!position(true, offset, where)) return false;
  b.time2 = f(static_cast<double>(ctx.dt) + b.time2);
  return true;
}

// The bank goes away, its emitters are freed, ALL particles disappear with their sprites (`ReleaseAllEffectSprites(entry)` does not
// test the owner), and so do the scene's sprites (`ReleaseEffectSpritesByOwner`).
void EffectSystem::unload(uint32_t areaId) {
  ORIG_ADDR(0x0044fb30);  // ReleaseCharacterEffectResources
  ORIG_ADDR(0x0046e580);  // ReleaseAllEffectSprites
  ORIG_ADDR(0x0046e520);  // ReleaseEffectSpritesByOwner
  const int b = bankOf(areaId);
  if (b < 0) return;
  for (Emitter& e : emitters_)
    if (e.slot && e.bank == b) e = Emitter{};
  for (auto it = animBlocks_.begin(); it != animBlocks_.end();) {
    if (it->first.first == areaId) it = animBlocks_.erase(it);
    else ++it;
  }
  for (ObjectEmitter& oe : objectEmitters_) {
    if (oe.hasScene && oe.areaId == areaId) {
      oe.timer = 0.0f;
      oe.voice = -1;  // the scene's voices go away with its sounds (`DestroyScene`)
    }
  }
  releaseParticles();
  sceneHeads_.erase(areaId);
  for (size_t i = 0; i < sprites_.size(); ++i) {
    if (sprites_[i].used && sprites_[i].scene == static_cast<int>(areaId)) {
      unlinkSprite(static_cast<int>(i));
      releaseSprite(static_cast<int>(i));
      for (Voice& v : voices_)  // object voice whose sprite was linked to the area: the original would keep a dangling slot pointer
        if (v.sprite == static_cast<int>(i)) v.sprite = -1;
    }
  }
  banks_[static_cast<size_t>(b)] = Bank{};
}

void EffectSystem::update(float dt) {
  updateObjectEmitters(dt);
  updatePaths(dt);
  updateEmitters(dt);
}

bool EffectSystem::spawn(uint32_t areaId, int slotId, const std::array<float, 3>& position, uint32_t flags) {
  const int b = bankOf(areaId);
  if (b < 0) return false;
  for (const formats::SfxSlot& slot : banks_[static_cast<size_t>(b)].data->slots) {
    if (slot.id == slotId) {
      spawnEmitter(b, slot, position, flags);
      return true;
    }
  }
  return false;
}

// First free slot of the 100-emitter table (nothing if full). Timers: sound (the slot's delay, or -1 if parameter 5 is non-zero)
// and particles (the slot's delay). The emitter direction is the slot's, plus 2 x rand / 32768 per axis with slot flag 0x40; the
// matrix is `BuildFacingMatrix(direction)`, i.e. `BuildDirectionMatrix(-direction, 0)`; with a matrix (a projectile), the
// direction is first brought into it.
void EffectSystem::spawnEmitter(int bank, const formats::SfxSlot& slot, const std::array<float, 3>& position, uint32_t flags, const Mat3* matrix) {
  ORIG_ADDR(0x0046e3a0);  // SpawnObjectEffect
  ORIG_ADDR(0x00442690);  // BuildFacingMatrix
  Emitter* free = nullptr;
  for (Emitter& e : emitters_) {
    if (!e.slot) {
      free = &e;
      break;
    }
  }
  if (!free) return;
  free->bank = bank;
  free->slot = &slot;
  free->soundTimer = flags == 0 ? slot.soundDelay : -1.0f;
  free->spriteTimer = slot.spawnDelay;
  free->position = position;
  float x = slot.direction[0], y = slot.direction[1], z = slot.direction[2];
  if (slot.flags & 0x40) {
    x = f(randUnit(random.rand(kRandJitterX)) * 2.0 + slot.direction[0]);
    y = f(randUnit(random.rand(kRandJitterY)) * 2.0 + slot.direction[1]);
    z = f(randUnit(random.rand(kRandJitterZ)) * 2.0 + slot.direction[2]);
  }
  if (matrix != nullptr) {
    // Given matrix (projectile `node+0x38`): `TransposeMatrix3x3` stores it in the emitter matrix, `TransformVectorByMatrix` brings the
    // direction into it, then `BuildFacingMatrix` overwrites it.
    const Mat3& m = *matrix;
    const Mat3 transposed = {m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]};
    const std::array<float, 3> d = transformByTranspose(x, y, z, transposed);
    x = d[0];
    y = d[1];
    z = d[2];
  }
  free->matrix = render::buildDirectionMatrix(-x, -y, -z, 0.0f);
}

int EffectSystem::allocateSprite(const EffectSpriteModel* model) {
  ORIG_ADDR(0x0048ebf0);  // AllocateSpriteSlot
  if (!model) return -1;
  for (size_t i = 0; i < sprites_.size(); ++i) {
    if (sprites_[i].used) continue;
    sprites_[i] = EffectSprite{};
    sprites_[i].used = true;
    sprites_[i].model = model;
    ++spritePoolUsed_;
    return static_cast<int>(i);
  }
  return -1;
}

void EffectSystem::releaseSprite(int sprite) {
  ORIG_ADDR(0x0048ec90);  // ReleaseSpriteSlot
  if (sprite < 0 || sprite >= static_cast<int>(sprites_.size()) || !sprites_[static_cast<size_t>(sprite)].used) return;
  sprites_[static_cast<size_t>(sprite)] = EffectSprite{};
  --spritePoolUsed_;
}

// The sprite goes to the head of its scene's list (newest first).
void EffectSystem::linkSprite(int scene, int sprite) {
  ORIG_ADDR(0x0048ece0);  // LinkSpriteToList
  EffectSprite& s = sprites_[static_cast<size_t>(sprite)];
  if (s.scene != -1) return;
  s.scene = scene;
  s.newer = -1;
  const auto it = sceneHeads_.find(static_cast<uint32_t>(scene));
  if (it == sceneHeads_.end() || it->second < 0) {
    s.older = -1;
  } else {
    s.older = it->second;
    sprites_[static_cast<size_t>(it->second)].newer = sprite;
  }
  sceneHeads_[static_cast<uint32_t>(scene)] = sprite;
}

void EffectSystem::unlinkSprite(int sprite) {
  ORIG_ADDR(0x0048ed30);  // UnlinkSpriteFromList
  EffectSprite& s = sprites_[static_cast<size_t>(sprite)];
  if (s.scene == -1) return;
  if (s.newer < 0) {
    sceneHeads_[static_cast<uint32_t>(s.scene)] = s.older;
  } else {
    sprites_[static_cast<size_t>(s.newer)].older = s.older;
  }
  if (s.older >= 0) sprites_[static_cast<size_t>(s.older)].newer = s.newer;
  s.older = s.newer = -1;
  s.scene = -1;
}

std::vector<const EffectSprite*> EffectSystem::spritesOf(uint32_t areaId) const {
  std::vector<const EffectSprite*> out;
  const auto it = sceneHeads_.find(areaId);
  if (it == sceneHeads_.end()) return out;
  for (int i = it->second; i >= 0; i = sprites_[static_cast<size_t>(i)].older) out.push_back(&sprites_[static_cast<size_t>(i)]);
  return out;
}

size_t EffectSystem::spriteCount(uint32_t areaId) const { return spritesOf(areaId).size(); }

size_t EffectSystem::emitterCount() const {
  size_t n = 0;
  for (const Emitter& e : emitters_)
    if (e.slot) ++n;
  return n;
}

std::vector<EffectSystem::ObjectEmitterInfo> EffectSystem::objectEmitters(uint32_t areaId) const {
  std::vector<ObjectEmitterInfo> out;
  for (const ObjectEmitter& oe : objectEmitters_)
    if (oe.slot && oe.hasScene && oe.areaId == areaId && oe.timer != 0.0f) out.push_back({oe.slot->id, oe.object, oe.timer, oe.repeat, oe.elapsed});
  return out;
}

std::vector<EffectSystem::PathInfo> EffectSystem::paths(uint32_t areaId) const {
  std::vector<PathInfo> out;
  const int b = bankOf(areaId);
  if (b < 0) return out;
  for (const PathRuntime& p : banks_[static_cast<size_t>(b)].paths) out.push_back({p.def.id, (p.def.flags & 1) != 0, p.node, p.position, p.def.time, p.def.pass, p.def.flags});
  return out;
}

// Emitters in table order: the sound timer, then the particle timer; when the latter goes below 0, the slot spawns `count`
// particles (sprite looked up by type in the bank's table; a missing sprite spawns none). A particle gets a direction in a vertical-
// axis cone around the emitter direction (the slot's half-angle, randomized with flag 0x1000), with the norm of the slot direction,
// brought into the emitter frame; lifetime, growth rate, roll, opacity rate and start and end colors come from the slot. The
// emitter is freed when both timers have run out. Then each particle lives.
void EffectSystem::updateEmitters(float dt) {
  ORIG_ADDR(0x0046db80);  // Update3DSoundEmitters
  dt_ = dt;
  for (Emitter& e : emitters_) {
    if (!e.slot) continue;
    const formats::SfxSlot& slot = *e.slot;
    Bank& bank = banks_[static_cast<size_t>(e.bank)];
    if (e.soundTimer >= 0.0f) {
      e.soundTimer = f(static_cast<double>(e.soundTimer) - dt);
      if (e.soundTimer < 0.0f && slot.soundId != 0xFFFF && slot.soundId != -1 && playSound) {
        // `FindRecordByShortId(emitter scene, or SCPTDATA)` then `PlaySound3D(sound, 0, {position, 0, 0, 0, 78, 586}, 0)`
        // (0x429C0000, 0x44124000).
        playSound(bank.global ? kGlobalSoundScene : bank.areaId, static_cast<int16_t>(slot.soundId), false, &e.position, 78.0f, 586.0f, 0);
      }
    }
    if (e.spriteTimer >= 0.0f) {
      e.spriteTimer = f(static_cast<double>(e.spriteTimer) - dt);
      if (e.spriteTimer < 0.0f && slot.spriteId != 0xFFFF && slot.spriteId != -1) {
        const double speed = f(std::sqrt(static_cast<double>(slot.direction[2]) * slot.direction[2] + static_cast<double>(slot.direction[1]) * slot.direction[1] + static_cast<double>(slot.direction[0]) * slot.direction[0]));
        const uint32_t flags = slot.flags;
        const EffectSpriteModel* model = nullptr;
        for (const EffectSpriteModel& m : bank.sprites) {
          if (static_cast<int16_t>(m.type) == static_cast<int16_t>(slot.spriteId)) {
            model = &m;
            break;
          }
        }
        if (!model) {
          errors_.push_back("sprite non existant : type " + std::to_string(slot.spriteId) + " de l'effet " + std::to_string(slot.id));
        } else {
          const uint16_t frames = model->model ? static_cast<uint16_t>(model->model->quads.size()) : static_cast<uint16_t>(0);
          float acceleration = 0;  // `local_40`: undefined (stack garbage) when bits 0x600 are 0x400 or 0x600
          if ((flags & 0x600) == 0) acceleration = -slot.acceleration;
          else if ((flags & 0x600) == 0x200) acceleration = slot.acceleration;
          int count = slot.count;
          if (flags & 0x80) {
            const int r = random.rand(kRandCount);
            count += ftol(randUnit(r) * kTenth) * slot.count;
          }
          for (int n = 0; n < count; ++n) {
            int pi = -1;
            for (size_t i = 0; i < particles_.size(); ++i) {
              if (!particles_[i].used) {
                pi = static_cast<int>(i);
                break;
              }
            }
            if (pi < 0) break;
            const int si = allocateSprite(model);
            if (si < 0) break;
            std::array<float, 3> velocity = {0, 0, 0};
            if (speed != 0.0) {
              float angle = slot.cone;
              if (flags & 0x1000) {
                const int r = random.rand(kRandCone);
                angle = f(randUnit(r) * slot.cone + angle);
              }
              const int r2 = random.rand(kRandAzimuth);
              const double azimuth = randUnit(r2) * kFullTurn * kDegToRad;  // extended precision in the original
              const double coneRadians = static_cast<double>(angle) * kDegToRad;
              const float coneF = f(coneRadians);  // `FST float [EBP-8]`: cosine of the rounded value, sine of the extended one
              const float s = f(std::sin(coneRadians));
              const float vx = f(std::cos(azimuth) * s * speed);
              const float vy = f(std::cos(static_cast<double>(coneF)) * speed);
              const float vz = f(std::sin(azimuth) * s * speed);
              velocity = transformByTranspose(vx, vz, -vy, e.matrix);
            }
            Particle& p = particles_[static_cast<size_t>(pi)];
            p = Particle{};
            p.used = true;
            p.sprite = si;
            p.acceleration = acceleration;
            p.velocity = velocity;
            EffectSprite& sprite = sprites_[static_cast<size_t>(si)];
            sprite.frame = 0;
            sprite.position = e.position;
            sprite.scaleX = sprite.scaleY = slot.size;
            float life = slot.lifetime;
            if (flags & 0x100) {
              const int r = random.rand(kRandLifetime);
              life = f(randUnit(r) * slot.lifetime * kTenth + life);
            }
            p.lifetime = life;
            p.elapsed = 0;
            sprite.blend = static_cast<int16_t>(slot.blend);
            if (flags & 4) p.scaleRate = f(static_cast<double>(slot.size) / life);
            else if (flags & 0x2000) p.scaleRate = -f(static_cast<double>(slot.size) / life);
            else p.scaleRate = 0;
            if (flags & 0x10) {
              const int r = random.rand(kRandRoll);
              sprite.roll = f(randUnit(r) * kFullTurn * kDegToRad);
            } else {
              sprite.roll = 0;
            }
            p.rollRate = f(static_cast<double>(slot.rollSpeed) * kDegToRad);
            if (flags & 2) {
              if (life == 0.0f) {
                p.alphaRate = 1.0f;
                sprite.alpha = 0;
              } else {
                p.alphaRate = f(1.0 / life);
                if (p.alphaRate > kAlphaMax) p.alphaRate = kAlphaMax;
                sprite.alpha = 0;
              }
            } else {
              p.alphaRate = 0;
              sprite.alpha = 0.5f;
            }
            const int32_t c0 = static_cast<int32_t>(slot.colorStart), c1 = static_cast<int32_t>(slot.colorEnd);
            if (c0 == c1) {
              p.color = {static_cast<float>(c0 >> 16), static_cast<float>((c0 >> 8) & 0xFF), static_cast<float>(c0 & 0xFF)};
              p.colorRate = {0, 0, 0};
            } else {
              const float r0 = static_cast<float>(c0 >> 16), g0 = static_cast<float>((c0 >> 8) & 0xFF), b0 = static_cast<float>(c0 & 0xFF);
              p.colorRate = {f((static_cast<double>(c1 >> 16) - r0) / life), f((static_cast<double>((c1 >> 8) & 0xFF) - g0) / life), f((static_cast<double>(c1 & 0xFF) - b0) / life)};
              p.color = {r0, g0, b0};
            }
            if (e.bank != 0) {
              linkSprite(static_cast<int>(bank.areaId), si);
            } else if (uint32_t active = 0; activeScene && activeScene(active)) {
              linkSprite(static_cast<int>(active), si);  // global bank: `LinkSpriteToList(g_pActiveScene, ...)`
            }
            if (particleTail_ >= 0) {
              particles_[static_cast<size_t>(particleTail_)].next = pi;
              particleTail_ = pi;
            } else {
              particleTail_ = particleHead_ = pi;
            }
            p.next = -1;
            p.frames = frames;
            ++particleCount_;
          }
        }
      }
    }
    if (e.soundTimer < 0.0f && e.spriteTimer < 0.0f) e = Emitter{};
  }

  // Particles, oldest to newest: one older than its lifetime leaves the list and frees its sprite; the others advance.
  int previous = -1;
  for (int i = particleHead_; i >= 0;) {
    Particle& p = particles_[static_cast<size_t>(i)];
    const int next = p.next;
    if (!(p.elapsed <= p.lifetime)) {
      if (p.sprite >= 0) {
        if (previous < 0) {
          if (next >= 0) {
            particleHead_ = next;
          } else {
            particleTail_ = particleHead_ = -1;
          }
        } else {
          particles_[static_cast<size_t>(previous)].next = next;
          if (next < 0) particleTail_ = previous;
        }
        unlinkSprite(p.sprite);
        releaseSprite(p.sprite);
        p.sprite = -1;
        p.used = false;
        --particleCount_;
      }
      i = next;
      continue;
    }
    EffectSprite& s = sprites_[static_cast<size_t>(p.sprite)];
    s.position[0] = f(static_cast<double>(p.velocity[0]) * dt + s.position[0]);
    s.position[1] = f(static_cast<double>(p.velocity[1]) * dt + s.position[1]);
    s.position[2] = f(static_cast<double>(p.velocity[2]) * dt + s.position[2]);
    s.roll = f(static_cast<double>(p.rollRate) * dt + s.roll);
    const double grow = static_cast<double>(p.scaleRate) * dt;
    s.scaleX = f(grow + s.scaleX);
    s.scaleY = f(grow + s.scaleY);
    p.color[0] = f(static_cast<double>(p.colorRate[0]) * dt + p.color[0]);
    p.color[1] = f(static_cast<double>(p.colorRate[1]) * dt + p.color[1]);
    p.color[2] = f(static_cast<double>(p.colorRate[2]) * dt + p.color[2]);
    const uint32_t r = static_cast<uint32_t>(ftol(p.color[0])), g = static_cast<uint32_t>(ftol(p.color[1])), b = static_cast<uint32_t>(ftol(p.color[2]));
    s.color = (((r << 8) | g) << 8) | b;
    s.alpha = f(static_cast<double>(s.alpha) - static_cast<double>(p.alphaRate) * dt);
    if (s.alpha < 0.0f) s.alpha = 0;
    if (s.alpha > kAlphaMax) s.alpha = kAlphaMax;
    s.frame = static_cast<uint16_t>(ftol(f(static_cast<double>(static_cast<int>(p.frames) - 1) * p.elapsed / p.lifetime)));
    p.velocity[1] = f(static_cast<double>(p.acceleration) * dt + p.velocity[1]);
    p.elapsed = f(static_cast<double>(dt) + p.elapsed);
    previous = i;
    i = next;
  }
}

const std::map<std::string, size_t>& EffectSystem::unsupported() const { return unsupported_; }

}  // namespace omikron::game
