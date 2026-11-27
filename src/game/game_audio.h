#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "audio/sound_device.h"
#include "core/game_files.h"
#include "formats/animation.h"
#include "formats/scx.h"

namespace omikron::game {

// Game sound, between the simulation and the sound device (`audio::SoundDevice`, the DirectSound layer):
//   - scripted scene sounds: `LoadSCXScene` (0x449750) creates one buffer per WAV table entry (buffer index at +0x16 of the
//     0x1A-byte entry, 0xFFFF on failure) and `DestroyScene` frees them with their 3D voices (`FreeSoundRecord`, 0x48cda0).
//     The `SCPTDATA` scene (`LoadScptDataScene`, `g_pObjectVoiceRecordList`) is the GLOBAL scene where object voices and
//     scene-less effects look up their sounds (`kGlobalScene`);
//   - music (`PlayMusicTrack`, 0x41e110: `TRACKS\<n>.ADP`, looping, 2 s ramp when the mode is non-zero) and its volumes
//     (`UpdateAudioVolumes`, 0x41ea40);
//   - dialogue voice (`StartPersoSpeechMorph` / `LoadADPAnimation`: the secondary stream, 22080 Hz mono);
//   - the listener (`Set3DListenerPosition` from the camera, end of `RenderGameFrame`) and 3D voice updates (`Update3DSoundVoices`);
//   - pause (`PauseAllVoices` + `StopStreamSound` + `StopMusicSound`, and back).
//
// Audio is an OUTPUT: nothing in the simulation depends on it. The original reads the speech stream play position to animate
// the face and end the line; the engine uses game time for that (`SpeechMorph`), so the voice here follows that clock.
class GameAudio {
 public:
  // Key of the `SCPTDATA` scene (other scenes are keyed by their area).
  static constexpr uint32_t kGlobalScene = 0xFFFFFFFEu;
  static constexpr uint16_t kNone = audio::SoundDevice::kNone;

  explicit GameAudio(const GameFiles& files) : files_(files) {}

  audio::SoundDevice& device() { return device_; }

  // --- scripted scene sounds -------------------------------------------------------------------
  // `LoadSCXScene`, WAV table: one buffer per entry, read from the WAV block of `SCPTDATA\<file>`; sounds already loaded
  // under this key are freed first.
  void loadSceneSounds(uint32_t scene, const std::string& file, const formats::Scx& scx);
  // `DestroyScene`: the scene's buffers and their voices.
  void releaseSceneSounds(uint32_t scene);
  // `GetSoundIdAtIndex`: buffer of entry `wav` (kNone: absent or not loaded).
  uint16_t soundAt(uint32_t scene, size_t wav) const;
  // `FindRecordByShortId`: buffer of the first entry whose short id (+0x18) is `id`.
  uint16_t soundById(uint32_t scene, int16_t id) const;
  size_t sceneSoundCount(uint32_t scene) const;

  // `PlaySound3D`: returns the voice index (-1: none). Null `position`: unpositioned voice.
  int play(uint16_t sound, bool looping, const std::array<float, 3>* position, float minDistance, float maxDistance, uint32_t owner);

  // --- traffic ---------------------------------------------------------------------------------
  // `LoadPersoControlBanks` (0x453730) loads `SOUNDS\sliderm01.wav` on each load of an area with traffic. Original bug kept:
  // the old buffer is never freed (one of the 0xA0 slots lost per load).
  void loadTrafficSound();
  // `UpdateCharacterSound` (0x456b40, renamed `UpdateTrafficMotorSound`: only `UpdateTrafficObject` calls it, for cars and the
  // slider). `voice`: traffic object word +0x14. `position` (+0x24), `direction` (+0x18), `width` (+0x34), `blocked` (bit 0 of
  // +0xB4, obstacle in range: zero velocity), `dt` (`_DAT_0053831c`).
  void updateTrafficSound(int& voice, const std::array<float, 3>& position, const std::array<float, 3>& direction, float width, bool blocked, float dt, uint32_t owner);

  // --- interface -------------------------------------------------------------------------------
  // `LoadSceneSoundBuffers` (0x482f30): each of the 12 sounds (-1: none) takes the first free entry of the 128 of
  // `g_dwSceneSoundBufferTable` and loads `I2D\sounds\<name>.wav` into it; one sound can take several entries.
  void loadUiSounds(const int32_t (&sounds)[12]);
  // `FreeSceneSoundBuffers`: for each sound, the FIRST entry with its id is freed.
  void freeUiSounds(const int32_t (&sounds)[12]);
  // `PlaySoundByIndex` (also `PlayObjectSoundSlot5/6`, `PlayObjectEventSound`): the id's first entry, if loaded, unpositioned.
  void playUiSound(int32_t id);

  // --- footsteps -------------------------------------------------------------------------------
  // `PlayFootstepSounds` (0x4348e0): the animation's two (frame, sound) pairs; a pair plays when |frame| is in [from, to)
  // (`PlayFootstepEffect3D`: a `SCPTDATA` sound, a negative frame extends the range). `position`: the character's world position.
  void playFootsteps(const formats::AniAnimation* animation, float from, float to, const std::array<float, 3>& position);

  // --- frame -----------------------------------------------------------------------------------
  // `UpdateAudioVolumes(force)`, at the start of `RenderGameFrame` (`force` 1 from `PlayMusicTrack`); `dt` in frames. The three
  // volumes are attenuation percents (`g_dwSoundVolume`: dialogue voice, `g_nCdAudioVolume`: music, `g_nAllVoiceVolume`: 3D voices).
  void updateVolumes(float dt, int32_t soundVolume, int32_t musicVolume, int32_t voiceVolume, bool force = false);
  // `Update3DSoundVoices` then `Set3DListenerPosition` (that order, as `RenderGameFrame`): the scene camera (position, target);
  // velocity from the previous frame's position (`(position - previous) x 30 / dt`).
  void endFrame(const std::array<float, 3>* cameraPosition, const std::array<float, 3>* cameraTarget, float dt);

  // --- music -----------------------------------------------------------------------------------
  // `PlayMusicTrack(track, mode)`: stops the current music; a track < 2 starts nothing. False if the file is missing. Split for
  // async reads (`game/async_files`): `beginMusicTrack` (stop, volumes; false for track < 2) then `startMusicStream` (file, stream).
  bool beginMusicTrack(int32_t track, int32_t mode);
  bool startMusicStream(int32_t track, int32_t mode);
  bool playMusicTrack(int32_t track, int32_t mode);
  // `FadeMusicVolumeTo(target, frames)` (0x41e0e0, opcode 0x83 `StartTagMusicVolumeFade`): music attenuation goes to `target`
  // percent in `frames` frames.
  void fadeMusicTo(int32_t target, int32_t frames);
  // `g_nMusicVolumeTarget`: 10 during the player's death (`StartPersoDeathState`), 0 after; the volume moves one point per frame.
  void setMusicVolumeTarget(int32_t target) { musicTarget_ = target; }
  int32_t musicTrack() const { return musicTrack_; }
  // `g_nMusicVolumeDb`: volume applied to the music buffer (hundredths of dB).
  int32_t musicVolumeDb() const { return musicDb_; }
  int32_t voiceStreamVolumeDb() const { return voiceStreamDb_; }
  bool musicPlaying() const;

  // --- dialogue voice --------------------------------------------------------------------------
  // `StartSecondaryAudioStream`: `path` relative to the install (`MORPH\<name>.3DM`, `VOICEOFF\<name>.ADP`); a missing file is not
  // an error (the stream is "disabled").
  void startVoice(const std::string& path);
  // `StopSecondaryAudioStream`.
  void stopVoice();
  bool voicePlaying() const;

  // --- pause and settings ----------------------------------------------------------------------
  // `PauseAllVoices` / `ResumeAllVoices` alone (`PauseGame`, `ResumeGame`, `UpdateScriptStateMachine`: UI screens keep music and
  // voice playing).
  void pauseVoices(bool paused) {
    if (paused)
      device_.pauseAllVoices();
    else
      device_.resumeAllVoices();
  }
  void suspend();  // `PauseAllVoices`, `StopStreamSound`, `StopMusicSound`
  void resume();   // `PlayMusicSound`, `PlayStreamSound`, `ResumeAllVoices`
  // `ApplyAudioDeviceOption` -> `SetSound3DMode`: 1 DirectSound3D, 0 the game's own computation.
  void set3dMode(bool enabled) { device_.set3dMode(enabled); }

  // 3D voices started by `play` since creation (tools and tests).
  uint32_t voicesStarted() const { return voicesStarted_; }
  // Load errors (missing or invalid files), for the log.
  const std::vector<std::string>& errors() const { return errors_; }

 private:
  struct SceneSounds {
    std::vector<uint16_t> buffers;   // +0x16 of each entry
    std::vector<int16_t> shortIds;   // +0x18
  };

  const GameFiles& files_;
  audio::SoundDevice device_;
  std::map<uint32_t, SceneSounds> scenes_;
  std::map<std::string, std::vector<std::shared_ptr<const audio::SoundDevice::Pcm>>> pcmCache_;  // decoded sounds per SCX file (nullptr: invalid block)
  int32_t lastSoundSettingInput_ = 0, lastMusicSettingInput_ = 0, lastVoiceSettingInput_ = 0;    // settings of the last `updateVolumes` (for `PlayMusicTrack`)
  float lastDt_ = 1.0f;                                                                            // `g_flFrameDeltaTime` of the last `updateVolumes`
  std::vector<std::string> errors_;

  // `UpdateAudioVolumes` music volumes (attenuation percents; both fades in 16.16 fixed point).
  int32_t musicFixed_ = 0;          // g_nMusicVolumeFixed: ramp of a track started with non-zero mode (100 << 16 -> 0 in 60 frames)
  int32_t musicFadeStep_ = 0;       // g_dwAudioVolumeState: fade step per frame
  int32_t musicFadeTarget_ = 0;     // INT_0090ef98
  int32_t musicAccumulator_ = 0;    // g_nMusicVolumeAccumulator
  int32_t musicVolume_ = 0;         // g_nMusicVolume
  int32_t musicTarget_ = 0;         // g_nMusicVolumeTarget
  float musicStepRemainder_ = 0;    // Deviation: what `dt` truncation leaves (see `updateVolumes`)
  int32_t lastMusicSetting_ = -1;   // g_nLastAppliedCdAudioVolume
  int32_t lastSoundSetting_ = -1;   // g_dwLastAppliedSoundVolume
  int32_t lastVoiceSetting_ = -1;   // g_nCachedAllVoiceVolume
  int32_t musicDb_ = 0;             // g_nMusicVolumeDb (hundredths of dB)
  int32_t voiceStreamDb_ = 0;       // g_nSecondaryBufferVolume

  uint16_t musicBuffer_ = kNone;    // g_wMusicBufferId
  int32_t musicTrack_ = -1;
  uint16_t voiceBuffer_ = kNone;    // g_wSecondaryBufferId
  bool suspended_ = false;
  uint32_t voicesStarted_ = 0;
  uint16_t trafficSound_ = kNone;  // g_dwSlidingDoorSoundBuffer (0x4c8894)
  struct UiSoundEntry {           // 0x10 bytes
    int32_t id = -1;              // +0x00
    uint16_t buffer = kNone;      // +0x04
    bool loaded = false;          // +0x0C bit 0
  };
  std::array<UiSoundEntry, 128> uiSounds_;

  std::array<float, 3> previousCamera_ = {};  // 0x004e9710 / 0x004e9708 / 0x004e970c
};

}  // namespace omikron::game
