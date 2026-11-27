#include "game/object_voices.h"

#include <cmath>
#include <limits>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

float f(double v) { return static_cast<float>(v); }

// `__ftol` (0x4115a0): truncation toward zero, x87 "integer indefinite" when out of range.
int32_t ftol(double v) {
  if (std::isnan(v) || v >= 2147483648.0 || v < -2147483648.0) return std::numeric_limits<int32_t>::min();
  return static_cast<int32_t>(v);
}

constexpr float kListenerPull = -5.90551233f;  // 0x004BC740
constexpr float kNoEnd = 10000.0f;             // 0x461C4000

}  // namespace

void EffectSystem::setVoiceSprites(std::vector<EffectSpriteModel> sprites) { voiceSprites_ = std::move(sprites); }

// The animated node position (node+0x2C..+0x34, not object+0x24) pulled 5.9 units toward the listener (current camera object).
// The original uses the Y gap for the X axis (x = nx - c*dy/|d|, z = nz - c*dz/|d|, y unchanged): kept. Computed in x87 extended precision.
std::array<float, 3> EffectSystem::offsetFromListener(const std::array<float, 3>& node) const {
  ORIG_ADDR(0x0045b070);  // ComputeEmitterOffsetFromListener
  const double dx = static_cast<double>(voiceListener_[0]) - node[0];
  const double dy = static_cast<double>(voiceListener_[1]) - node[1];
  const double dz = static_cast<double>(voiceListener_[2]) - node[2];
  const double inv = 1.0 / std::sqrt(dy * dy + dx * dx + dz * dz);
  return {f(node[0] - inv * dy * kListenerPull), node[1], f(node[2] - inv * dz * kListenerPull)};
}

// `RegisterObjectVoice`, with `GetObjectVoiceAttachment` (0x45b120). The first free record is reset and taken BEFORE the sprite
// lookup: a missing sprite (0xFFFFFF01) leaves it taken, without flags. The sprite (blend 4, frame 0, scale +0x1C, tint +0x10
// at opacity 1) is linked to the scene by the update.
// Deviation: without a node the original leaves stack garbage as position; zero here.
uint32_t EffectSystem::registerVoice(int slot, formats::CtlRef clip, const formats::CtlVoice& v, float animTime, bool started, bool noSprite) {
  ORIG_ADDR(0x0045b3b0);  // RegisterObjectVoice
  Voice* rec = nullptr;
  for (size_t i = 0; i < voices_.size(); ++i) {
    if (voices_[i].id != 0) continue;
    rec = &voices_[i];
    *rec = Voice{};
    rec->id = static_cast<uint16_t>(i + 1);
    break;
  }
  if (rec == nullptr) return 0xFFFFFF00u;
  rec->voice = v;
  rec->slot = slot;
  rec->clip = clip;
  std::array<float, 3> node = {};
  rec->hasNode = voiceNode && voiceNode(slot, v.node, node);
  const std::array<float, 3> position = rec->hasNode ? offsetFromListener(node) : std::array<float, 3>{};
  rec->elapsed = animTime;
  if (v.sprite != 0 && !noSprite) {
    const EffectSpriteModel* model = nullptr;
    for (const EffectSpriteModel& m : voiceSprites_) {
      if (static_cast<int16_t>(m.type) == v.sprite) {  // `FindSoundIdInSoundList` then `GetSoundBufferFromSoundList`
        model = &m;
        break;
      }
    }
    if (model == nullptr) return 0xFFFFFF01u;
    if (!model->model) return 1;
    const int s = allocateSprite(model);
    if (s < 0) return 1;  // the original does not check for a full pool
    EffectSprite& sprite = sprites_[static_cast<size_t>(s)];
    rec->sprite = s;
    sprite.blend = 4;
    sprite.frame = 0;
    rec->frames = static_cast<float>(model->model->quads.size());  // `*(sprite + 0x48)`: frame count
    if (v.color != 0) {
      sprite.color = v.color;
      sprite.alpha = 1.0f;
    }
    sprite.position = position;
    sprite.scaleX = sprite.scaleY = v.scale;
    sprite.roll = (v.flags & 4) ? static_cast<float>(random.rand(kRandVoiceRoll) % 360) : 0.0f;
  }
  if (v.sound == 0 || started) rec->flags |= 1;
  if (noSprite) rec->flags |= 2;
  return 1;
}

// Flag 0x10 ends a voice when the character's move changed. Range is `rangeStart`..`rangeEnd` (flag 2: 0..10000; end 0: 10000).
// The sprite is linked to the active scene the first time the time is inside range and lifetime; its frame is
// (t - start) / lifetime * frames, truncated, at most frames - 1. Flag 1: follows its node; flag 8: rolls by 2*dt. Released past
// lifetime or range. Playing the sound marks the voice done; a done voice with no sprite left is freed, else its time advances.
void EffectSystem::updateVoices(float dt, const std::array<float, 3>& listener) {
  ORIG_ADDR(0x0045adf0);  // UpdateRegisteredObjectVoices
  voiceListener_ = listener;
  uint32_t scene = 0;
  const bool hasScene = activeScene && activeScene(scene);
  for (Voice& rec : voices_) {
    if (rec.id == 0) continue;
    const formats::CtlVoice& v = rec.voice;
    if ((v.flags & 0x10) && voiceClip && !(voiceClip(rec.slot) == rec.clip)) rec.flags |= 1;
    float start = 0.0f, end = 0.0f;
    if (!(v.flags & 2)) {
      start = v.rangeStart;
      end = v.rangeEnd;
    }
    const float t = rec.elapsed;
    if (end == 0.0f) end = kNoEnd;
    const float duration = v.lifetime;
    if (v.sprite != 0 && rec.sprite >= 0) {
      EffectSprite& sprite = sprites_[static_cast<size_t>(rec.sprite)];
      const double last = static_cast<double>(duration) + start;
      if (start <= t && !(last < t) && t <= end) {
        if (!(rec.flags & 2)) {
          if (hasScene) linkSprite(static_cast<int>(scene), rec.sprite);  // `LinkSpriteToList(g_pObjectVoiceUpdateContext = g_pActiveScene, …)`
          rec.flags |= 2;
        }
        double frame = (static_cast<double>(t) - start) / duration * rec.frames;
        const float limit = f(static_cast<double>(rec.frames) - 1.0);
        if (frame > limit) frame = limit;
        sprite.frame = static_cast<uint16_t>(ftol(frame));
        if (v.flags & 1) {  // without a node, `ComputeEmitterOffsetFromListener` returns (0, 0, 0)
          std::array<float, 3> node = {};
          sprite.position = rec.hasNode && voiceNode && voiceNode(rec.slot, v.node, node) ? offsetFromListener(node) : std::array<float, 3>{};
        }
        if (v.flags & 8) sprite.roll = f(static_cast<double>(dt) + dt + sprite.roll);
      }
      if (last < t || end < t) {
        unlinkSprite(rec.sprite);
        releaseSprite(rec.sprite);
        rec.sprite = -1;
      }
    }
    if (v.sound != 0 && !(rec.flags & 1) && !(t < v.trigger)) {
      // `PlaySound3D(sound, 0, NULL, 0)`: unpositioned, the position `GetObjectVoiceAttachment` computes is not passed.
      if (playSound) playSound(kGlobalSoundScene, static_cast<int16_t>(v.sound), false, nullptr, 0.0f, 0.0f, 0);
      rec.flags |= 1;
    }
    if (v.sprite != 0 || v.sound != 0) {
      if (rec.sprite < 0 && (rec.flags & 1)) {
        rec = Voice{};
      } else {
        rec.elapsed = f(static_cast<double>(dt) + rec.elapsed);
      }
    }
  }
}

std::vector<EffectSystem::VoiceInfo> EffectSystem::voices() const {
  std::vector<VoiceInfo> out;
  for (const Voice& rec : voices_) {
    if (rec.id == 0) continue;
    out.push_back({rec.slot, rec.voice, rec.elapsed, rec.sprite, rec.flags});
  }
  return out;
}

// `pAnimationPtr` is the previous frame's move (`CharacterControl::prevClip`); +0x0C / +0x10 the slot's previous and current times.
void updateChildVoices(EffectSystem& fx, int slot, const formats::CtlFile& ctl, const CharacterControl& control, float animTime) {
  ORIG_ADDR(0x0045b260);  // UpdateChildVoices
  const formats::CtlRef clip = control.clip();
  if (!clip.valid()) return;
  const formats::CtlMove& move = ctl.move(clip);
  if (!(move.mode & 8)) return;
  const float prev = control.prevTime(), now = control.time();
  if (!(control.prevClip() == clip) || now < prev) {
    for (const formats::CtlVoice& v : move.voices) fx.registerVoice(slot, clip, v, animTime, false, (v.flags & 2) != 0);
  } else if (prev != now) {
    for (const formats::CtlVoice& v : move.voices) {
      if ((v.flags & 2) && v.rangeStart <= now && (v.rangeEnd == 0.0f || now <= v.rangeEnd)) fx.registerVoice(slot, clip, v, animTime, true, false);
    }
  }
}

}  // namespace omikron::game
