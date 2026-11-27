#include "game/game_audio.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

#include "audio/adp_stream.h"
#include "core/orig_addr.h"
#include "formats/wav.h"
#include "game/ui_objects.h"

namespace omikron::game {

namespace {

// `ftol` (0x4115a0): truncation toward zero.
int32_t ftol(double v) {
  if (!(v > -2147483648.0 && v < 2147483648.0)) return INT32_MIN;
  return static_cast<int32_t>(v);
}

// `SetMusicVolume` (0x42be60) / `SetSoundVolume` (0x42bbb0) / `SetAllVoiceVolume`: attenuation percent (capped at 100) to hundredths of dB.
int32_t percentToDb(int32_t percent) {
  const uint32_t p = static_cast<uint32_t>(percent) > 100 ? 100u : static_cast<uint32_t>(percent);
  return static_cast<int32_t>(p * static_cast<uint32_t>(-10000)) / 100;
}

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

}  // namespace

// --- scripted scene sounds ---------------------------------------------------------------------

void GameAudio::loadSceneSounds(uint32_t scene, const std::string& file, const formats::Scx& scx) {
  ORIG_ADDR(0x00449750);  // LoadSCXScene, WAV table (tag 0xDEAD0003)
  releaseSceneSounds(scene);
  const std::string key = lower(file);
  auto cached = pcmCache_.find(key);
  if (cached == pcmCache_.end()) {
    std::vector<std::shared_ptr<const audio::SoundDevice::Pcm>> pcms;
    auto bytes = files_.read("SCPTDATA/" + file);
    if (!bytes.ok()) {
      errors_.push_back("Audio: SCPTDATA/" + file + ": " + bytes.error());
    } else {
      for (const formats::ScxBlock& b : scx.blocks) {
        if (b.kind != formats::ScxBlock::Kind::Wav) continue;
        if (b.dataOffset + b.size > bytes.value().size()) {
          pcms.push_back(nullptr);
          continue;
        }
        auto wav = formats::parseWav(std::span<const uint8_t>(bytes.value()).subspan(b.dataOffset, b.size));
        if (!wav.ok()) {
          errors_.push_back("Audio: " + file + ": " + wav.error());
          pcms.push_back(nullptr);
          continue;
        }
        auto pcm = std::make_shared<audio::SoundDevice::Pcm>();
        pcm->channels = wav.value().channels;
        pcm->bitsPerSample = wav.value().bitsPerSample;
        pcm->sampleRate = wav.value().samplesPerSec;
        pcm->bytes.assign(wav.value().data.begin(), wav.value().data.end());
        pcms.push_back(std::move(pcm));
      }
    }
    cached = pcmCache_.emplace(key, std::move(pcms)).first;
  }
  SceneSounds sounds;
  for (size_t i = 0; i < scx.wavs.size(); ++i) {
    const auto& pcm = i < cached->second.size() ? cached->second[i] : nullptr;
    sounds.buffers.push_back(pcm ? device_.createBuffer(pcm) : kNone);
    sounds.shortIds.push_back(static_cast<int16_t>(scx.wavs[i].shortId));
  }
  scenes_[scene] = std::move(sounds);
}

void GameAudio::releaseSceneSounds(uint32_t scene) {
  ORIG_ADDR(0x0048cda0);  // FreeSoundRecord, called by `DestroyScene` for each entry
  auto it = scenes_.find(scene);
  if (it == scenes_.end()) return;
  for (uint16_t b : it->second.buffers)
    if (b != kNone) device_.releaseBuffer(b);
  scenes_.erase(it);
}

uint16_t GameAudio::soundAt(uint32_t scene, size_t wav) const {
  ORIG_ADDR(0x0048cb30);  // GetSoundIdAtIndex
  auto it = scenes_.find(scene);
  if (it == scenes_.end() || wav >= it->second.buffers.size()) return kNone;
  return it->second.buffers[wav];
}

uint16_t GameAudio::soundById(uint32_t scene, int16_t id) const {
  ORIG_ADDR(0x0048cc80);  // FindRecordByShortId
  auto it = scenes_.find(scene);
  if (it == scenes_.end()) return kNone;
  for (size_t i = 0; i < it->second.shortIds.size(); ++i)
    if (it->second.shortIds[i] == id) return it->second.buffers[i];
  return kNone;
}

size_t GameAudio::sceneSoundCount(uint32_t scene) const {
  auto it = scenes_.find(scene);
  return it == scenes_.end() ? 0 : it->second.buffers.size();
}

int GameAudio::play(uint16_t sound, bool looping, const std::array<float, 3>* position, float minDistance, float maxDistance, uint32_t owner) {
  if (sound == kNone) return -1;
  audio::SoundDevice::Voice3dParams p;
  if (position) {
    for (int k = 0; k < 3; ++k) p.position[k] = (*position)[static_cast<size_t>(k)];
    p.minDistance = minDistance;
    p.maxDistance = maxDistance;
  }
  const int voice = device_.playSound3D(sound, looping, position ? &p : nullptr, owner);
  if (voice >= 0) ++voicesStarted_;
  return voice;
}

// --- traffic -----------------------------------------------------------------------------------

void GameAudio::loadTrafficSound() {
  ORIG_ADDR(0x00453730);  // LoadPersoControlBanks, the end
  trafficSound_ = kNone;  // `CreateSoundBuffer` first sets the handle to 0xFFFF; the old buffer stays taken
  auto bytes = files_.read("SOUNDS/sliderm01.wav");
  if (!bytes.ok()) {
    errors_.push_back("Audio: SOUNDS/sliderm01.wav: " + bytes.error());
    return;
  }
  auto wav = formats::parseWav(bytes.value());
  if (!wav.ok()) {
    errors_.push_back("Audio: SOUNDS/sliderm01.wav: " + wav.error());
    return;
  }
  trafficSound_ = device_.createBuffer(wav.value());
}

void GameAudio::updateTrafficSound(int& voice, const std::array<float, 3>& position, const std::array<float, 3>& direction, float width, bool blocked, float dt, uint32_t owner) {
  // Velocity = direction x `width x 30 / 256 / dt` (zero when blocked); distances 39 and 586. Beyond 585 from the listener the
  // voice is freed, within it is created (looping) or follows the object.
  ORIG_ADDR(0x00456b40);  // UpdateTrafficMotorSound (formerly UpdateCharacterSound)
  const std::array<float, 3> listener = device_.listenerPosition();
  audio::SoundDevice::Voice3dParams p;
  for (size_t k = 0; k < 3; ++k) p.position[k] = position[k];
  if (!blocked) {
    const float factor = static_cast<float>(static_cast<double>(width) * 30.0 * 0.00390625 / dt);
    for (size_t k = 0; k < 3; ++k) p.velocity[k] = direction[k] * factor;
  }
  p.minDistance = 39.0f;
  p.maxDistance = 586.0f;
  const float dx = listener[0] - position[0], dy = listener[1] - position[1], dz = listener[2] - position[2];
  const float distance = std::sqrt(dz * dz + dy * dy + dx * dx);
  if (voice != -1) {
    if (585.0f < distance) {
      device_.freeVoice(voice);
      voice = -1;
      return;
    }
    device_.setVoice3dParams(voice, p);
    return;
  }
  if (distance < 585.0f && trafficSound_ != kNone) {
    const int v = device_.playSound3D(trafficSound_, true, &p, owner);
    if (v >= 0) ++voicesStarted_;
    voice = static_cast<int16_t>(v);
  }
}

// --- interface ---------------------------------------------------------------------------------

void GameAudio::loadUiSounds(const int32_t (&sounds)[12]) {
  ORIG_ADDR(0x00482f30);  // LoadSceneSoundBuffers
  for (int32_t id : sounds) {
    if (id == -1) continue;
    UiSoundEntry* free = nullptr;
    for (UiSoundEntry& e : uiSounds_) {
      if (!e.loaded) {
        free = &e;
        break;
      }
    }
    if (!free) continue;
    const char* name = nullptr;
    for (int i = 0; i < ui::kUiSoundNameCount; ++i)
      if (ui::kUiSoundNames[i].id == id) name = ui::kUiSoundNames[i].name;
    if (!name) continue;  // the original reads a name at address 4 (crash); no screen table id leads here
    const std::string path = std::string("I2D/sounds/") + name + ".wav";
    auto bytes = files_.read(path);
    if (!bytes.ok()) {
      errors_.push_back("Audio: " + path + ": " + bytes.error());
      continue;
    }
    auto wav = formats::parseWav(bytes.value());
    if (!wav.ok()) {
      errors_.push_back("Audio: " + path + ": " + wav.error());
      continue;
    }
    const uint16_t buffer = device_.createBuffer(wav.value());
    if (buffer == kNone) continue;
    free->id = id;
    free->buffer = buffer;
    free->loaded = true;
  }
}

void GameAudio::freeUiSounds(const int32_t (&sounds)[12]) {
  ORIG_ADDR(0x00483190);  // FreeSceneSoundBuffers
  for (int32_t id : sounds) {
    if (id == -1) continue;
    for (UiSoundEntry& e : uiSounds_) {
      if (e.id != id) continue;
      if (e.loaded) device_.releaseBuffer(e.buffer);
      e = UiSoundEntry{};
      break;
    }
  }
}

void GameAudio::playUiSound(int32_t id) {
  // `PlayObjectSoundSlot5` (0x483110), `PlayObjectSoundSlot6` (0x483150) and `PlayObjectEventSound` (0x482fe0) search the same way.
  ORIG_ADDR(0x00482d90);  // PlaySoundByIndex
  if (id == -1) return;
  for (const UiSoundEntry& e : uiSounds_) {
    if (e.id != id) continue;
    if (e.loaded) play(e.buffer, false, nullptr, 0, 0, 0);
    return;
  }
}

// --- footsteps ---------------------------------------------------------------------------------

void GameAudio::playFootsteps(const formats::AniAnimation* animation, float from, float to, const std::array<float, 3>& position) {
  // A normal sound plays only within 390 units of the listener (distances 78 / 586), a "loud" one (negative frame) within 1521
  // (distances 390 / 1170); the owner is the address of `PlayFootstepEffect3D`.
  ORIG_ADDR(0x004348e0);  // PlayFootstepSounds
  ORIG_ADDR(0x004349a0);  // PlayFootstepEffect3D
  if (!animation) return;
  const std::array<float, 3> listener = device_.listenerPosition();
  for (int k = 0; k < 2; ++k) {
    const float frame = animation->footFrame[k];
    if (animation->footSound[k] == -1 || !(from <= std::fabs(frame)) || !(std::fabs(frame) < to)) continue;
    const bool loud = frame < 0.0f;
    const float dx = listener[0] - position[0], dy = listener[1] - position[1], dz = listener[2] - position[2];
    const float distance = std::sqrt(dz * dz + dy * dy + dx * dx);
    if (!((distance <= 390.0f || loud) && (distance <= 1521.0f || !loud))) continue;
    const uint16_t sound = soundById(kGlobalScene, animation->footSound[k]);
    if (sound == kNone) continue;
    play(sound, false, &position, loud ? 390.0f : 78.0f, loud ? 1170.0f : 586.0f, 0x004349a0u);
  }
}

// --- frame -------------------------------------------------------------------------------------

void GameAudio::updateVolumes(float dt, int32_t soundVolume, int32_t musicVolume, int32_t voiceVolume, bool force) {
  ORIG_ADDR(0x0041ea40);  // UpdateAudioVolumes
  lastDt_ = dt;
  lastSoundSettingInput_ = soundVolume;
  lastMusicSettingInput_ = musicVolume;
  lastVoiceSettingInput_ = voiceVolume;
  const int32_t step = musicFadeStep_;
  const bool idle = step == 0 && lastMusicSetting_ == musicVolume && musicVolume_ == musicTarget_ && musicFixed_ <= 0 && !force;
  if (!idle) {
    if (musicFixed_ > 0) {
      musicFixed_ += ftol(static_cast<double>(dt) * -109226.0);
      if (musicFixed_ < 0) musicFixed_ = 0;
    }
    musicAccumulator_ += ftol(static_cast<double>(step) * dt);
    if (step < 0 ? musicAccumulator_ < musicFadeTarget_ : musicFadeTarget_ < musicAccumulator_) {
      musicFadeStep_ = 0;
      musicAccumulator_ = musicFadeTarget_;
    }
    musicDb_ = percentToDb((musicFixed_ >> 16) + musicVolume + (musicAccumulator_ >> 16) + musicVolume_);
    if (musicBuffer_ != kNone) device_.setVolume(musicBuffer_, musicDb_);
    lastMusicSetting_ = musicVolume;
    // Deviation: the original steps by `__ftol(dt)` points (0x41eb18), so not at all when `dt` < 1 (above 30 fps): the music no
    // longer drops during the player's death. The truncation remainder is kept here; identical to the original for integer `dt`.
    musicStepRemainder_ += dt;
    const int32_t points = ftol(musicStepRemainder_);
    musicStepRemainder_ -= static_cast<float>(points);
    if (musicVolume_ < musicTarget_) {
      musicVolume_ += points;
      if (musicVolume_ > musicTarget_) musicVolume_ = musicTarget_;
    } else {
      musicVolume_ -= points;
      if (musicVolume_ < musicTarget_) musicVolume_ = musicTarget_;
    }
  }
  if (lastSoundSetting_ != soundVolume) {
    voiceStreamDb_ = percentToDb(soundVolume);  // `SetSoundVolume`
    if (voiceBuffer_ != kNone) device_.setVolume(voiceBuffer_, voiceStreamDb_);
    lastSoundSetting_ = soundVolume;
  }
  if (lastVoiceSetting_ != voiceVolume) {
    device_.setAllVoiceVolume(static_cast<uint32_t>(std::max(voiceVolume, 0)));
    lastVoiceSetting_ = voiceVolume;
  }
}

void GameAudio::endFrame(const std::array<float, 3>* cameraPosition, const std::array<float, 3>* cameraTarget, float dt) {
  // Front = target - position, up (0, 1, 0), velocity (position - previous) x 30 / dt.
  ORIG_ADDR(0x004200f0);  // RenderGameFrame, end-of-frame audio
  device_.update3DVoices();
  if (!cameraPosition || !cameraTarget) return;
  audio::SoundDevice::Listener l;
  for (size_t k = 0; k < 3; ++k) {
    l.position[k] = (*cameraPosition)[k];
    l.front[k] = (*cameraTarget)[k] - (*cameraPosition)[k];
    l.velocity[k] = dt != 0.0f ? ((*cameraPosition)[k] - previousCamera_[k]) * 30.0f / dt : 0.0f;  // original: divides by zero
  }
  l.top[0] = 0, l.top[1] = 1, l.top[2] = 0;
  previousCamera_ = *cameraPosition;
  device_.setListener(l);
}

// --- music -------------------------------------------------------------------------------------

bool GameAudio::playMusicTrack(int32_t track, int32_t mode) { return beginMusicTrack(track, mode) && startMusicStream(track, mode); }

bool GameAudio::beginMusicTrack(int32_t track, int32_t mode) {
  // The mode is also the stream loop flag (+0x80).
  ORIG_ADDR(0x0041e110);  // PlayMusicTrack
  ORIG_ADDR(0x0042c1b0);  // StopMusicStream
  if (musicBuffer_ != kNone) {  // `StopMusicStream`
    device_.stop(musicBuffer_);
    device_.releaseBuffer(musicBuffer_);
    musicBuffer_ = kNone;
  }
  musicTrack_ = -1;
  if (static_cast<uint32_t>(track) < 2) return false;
  musicFixed_ = mode != 0 ? 0x640000 : 0;
  updateVolumes(lastDt_, lastSoundSettingInput_, lastMusicSettingInput_, lastVoiceSettingInput_, true);
  return true;
}

// `LoadMusicStreamFile` (0x42bfd0) then `StartMusicStream` (0x42bec0): immediately when synchronous, else from the async
// `LaunchMusicStreamFromPath` callback.
bool GameAudio::startMusicStream(int32_t track, int32_t mode) {
  char name[32];
  std::snprintf(name, sizeof name, "TRACKS\\%d.ADP", track);
  auto bytes = files_.read(name);
  if (!bytes.ok()) {
    errors_.push_back("Audio: " + std::string(name) + ": " + bytes.error());
    return false;
  }
  auto stream = audio::AdpStream::open(std::make_shared<const std::vector<uint8_t>>(std::move(bytes.value())), audio::AdpStream::kMusic);
  if (!stream.ok()) {
    errors_.push_back("Audio: " + std::string(name) + ": " + stream.error());
    return false;
  }
  musicBuffer_ = device_.createStream(std::move(stream.value()), mode != 0);
  if (musicBuffer_ == kNone) return false;
  musicTrack_ = track;
  device_.setVolume(musicBuffer_, musicDb_);
  if (!suspended_) device_.play(musicBuffer_, true, true);
  return true;
}

void GameAudio::fadeMusicTo(int32_t target, int32_t frames) {
  // Deviation: a zero duration divides by zero in the original; ignored here.
  ORIG_ADDR(0x0041e0e0);  // FadeMusicVolumeTo
  musicFadeTarget_ = target * 0x10000;
  if (frames != 0) musicFadeStep_ = (target * 0x10000 - musicAccumulator_) / frames;
}

bool GameAudio::musicPlaying() const { return musicBuffer_ != kNone && !device_.streamEnded(musicBuffer_); }

// --- dialogue voice ----------------------------------------------------------------------------

void GameAudio::startVoice(const std::string& path) {
  // Both callers use `ConfigureAudioStream(0x5640, 1, 0x1e)`.
  ORIG_ADDR(0x0042c870);  // StartSecondaryAudioStream, audio part
  stopVoice();
  std::string relative = path;
  std::replace(relative.begin(), relative.end(), '\\', '/');
  auto bytes = files_.read(relative);
  if (!bytes.ok()) return;  // `SetSecondaryAudioStreamDisabled(1)`: the line lasts 5 s, silent
  auto stream = audio::AdpStream::open(std::make_shared<const std::vector<uint8_t>>(std::move(bytes.value())), audio::AdpStream::kVoice);
  if (!stream.ok()) {
    errors_.push_back("Audio: " + relative + ": " + stream.error());
    return;
  }
  voiceBuffer_ = device_.createStream(std::move(stream.value()), false);
  if (voiceBuffer_ == kNone) return;
  device_.setVolume(voiceBuffer_, voiceStreamDb_);
  if (!suspended_) device_.play(voiceBuffer_, true, true);
}

void GameAudio::stopVoice() {
  ORIG_ADDR(0x0042ca50);  // StopSecondaryAudioStream, audio part
  if (voiceBuffer_ == kNone) return;
  device_.stop(voiceBuffer_);
  device_.releaseBuffer(voiceBuffer_);
  voiceBuffer_ = kNone;
}

bool GameAudio::voicePlaying() const { return voiceBuffer_ != kNone && !device_.streamEnded(voiceBuffer_); }

// --- pause -------------------------------------------------------------------------------------

void GameAudio::suspend() {
  ORIG_ADDR(0x0046c290);  // PauseAllVoices, with StopStreamSound (0x42ba70) and StopMusicSound (0x42bb10)
  if (suspended_) return;
  suspended_ = true;
  device_.pauseAllVoices();
  if (voiceBuffer_ != kNone) device_.stop(voiceBuffer_);
  if (musicBuffer_ != kNone) device_.stop(musicBuffer_);
}

void GameAudio::resume() {
  ORIG_ADDR(0x0042bb30);  // PlayMusicSound, with PlayStreamSound (0x42ba90) and ResumeAllVoices (0x46c2c0)
  if (!suspended_) return;
  suspended_ = false;
  if (musicBuffer_ != kNone) {
    device_.setVolume(musicBuffer_, musicDb_);
    device_.play(musicBuffer_, true, false);
  }
  if (voiceBuffer_ != kNone) {
    device_.setVolume(voiceBuffer_, voiceStreamDb_);
    device_.play(voiceBuffer_, true, false);
  }
  device_.resumeAllVoices();
}

}  // namespace omikron::game
