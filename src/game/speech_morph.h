#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/animation.h"
#include "formats/morph_3dm.h"
#include "formats/three_do.h"
#include "game/animation_math.h"
#include "game/perso.h"
#include "game/skeleton_pose.h"

namespace omikron::game {

// Speech stream (the original's "secondary stream": `StartSecondaryAudioStream` 0x42c870, `UpdateMusicStream` 0x42d120,
// `StopSecondaryAudioStream` 0x42ca50). A `MORPH\*.3DM` file animates the speaker's skeleton (one quaternion per track and
// frame) and face (130 vertices: positions and normals). One at a time, as in the original. The playback position is the time
// elapsed since start, not the sound buffer position (30 frames per second, 736 samples at 22080 Hz).
//
// The linked (root) track gets the frame quaternion times the `SetSecondaryStreamAngle` yaw, and the root moves by the
// cumulative displacement rotated by that yaw. At the start (at most 30 frames) the pose fades from the character's animation,
// frozen at its starting frame, to the stream; at the end it fades to key 1 of the animation bank and the root returns home.
// Not handled here: the 3D voice position and the sound.
class SpeechMorph {
 public:
  SpeechMorph(const GameFiles& files, PersoSystem& persos) : files_(files), persos_(persos) {}

  // `StartPersoSpeechMorph` (stream part): loads `file` (`MORPH\<name>`, or as is if it contains `\`). A missing file disables
  // the stream (`SetSecondaryAudioStreamDisabled`): it animates nothing and `finished` turns true after 5 s (`CheckStreamTimeout`).
  // Returns false if the character has no model.
  bool start(int slot, const std::string& file, uint32_t nowMs);
  // `StopSecondaryAudioStream`: skeleton and face go back to the animation and the model.
  void stop();
  // `UpdateMusicStream`: poses the frame of `nowMs` on the character's skeleton and face.
  void update(uint32_t nowMs);
  // Second argument of `UpdateMusicStream` (from `RenderGameFrame`: head node `Perso+0x10` of the dialogue character when it
  // looks at someone, `Perso+0x190 != -1`, else null). The stream track with that node's track id is disabled (id -1), so the
  // head only follows its gaze. `kNoTrack`: none.
  static constexpr uint32_t kNoTrack = 0xFFFFFFFFu;
  void setExcludedTrack(uint32_t trackId) { excludedTrack_ = trackId; }

  bool active() const { return slot_ >= 0; }
  int slot() const { return slot_; }
  // `CheckStreamTimeout` (0x42cbd0): true once the stream is stopped. A playing stream stops by itself one frame after its last
  // frame (the output buffer drains); a disabled stream expires 5 s after start.
  bool finished(uint32_t nowMs) const;
  // Past the last frame (the stream no longer moves).
  bool ended(uint32_t nowMs) const { return morph_ && nowMs - startMs_ >= static_cast<uint32_t>(morph_->frameCount * 1000 / 30); }
  // `IsMusicPlaying` and `CalculateStreamDuration(0)` (see `FrameClock::Speech`): whether speech plays (not for a disabled
  // stream without frames), and its position in 1/30 s.
  bool playing(uint32_t nowMs) const { return active() && morph_ && morph_->frameCount != 0 && !disabled_ && !finished(nowMs); }
  double position(uint32_t nowMs) const { return static_cast<double>(nowMs - startMs_) * 0.03; }
  const formats::Morph3dm* morph() const { return morph_ ? &*morph_ : nullptr; }
  size_t currentFrame() const { return frame_; }
  uint32_t startMs() const { return startMs_; }
  // `_DAT_004ea8e0`: extra yaw of the linked track, in degrees.
  float angleDegrees() const { return angleDegrees_; }
  const std::vector<std::string>& errors() const { return errors_; }

 private:
  const GameFiles& files_;
  PersoSystem& persos_;
  int slot_ = -1;
  int linkedTrack_ = 0;  // linked track index of the previous stream (`piVar11[599]` is never reset)
  uint32_t startMs_ = 0;
  size_t frame_ = 0;
  bool disabled_ = false;  // file not found
  std::optional<formats::Morph3dm> morph_;
  int faceNode_ = -1;
  int homeEntry_ = -1;
  std::shared_ptr<std::vector<formats::Vertex>> face_;  // face vertices shown by the node
  std::vector<formats::Vertex> rest_;                   // model vertices (`g_pSecondaryAudioBuffer`)
  // Root (linked track) orientation and displacement: `SetSecondaryStreamAngle`, `SetSecondaryStreamTargetPosition`, `DecodeMusicFrame`.
  float angleDegrees_ = 0;                          // `_DAT_004ea8e0`
  Mat3 yawMatrix_ = kIdentity3;                     // `BuildRotationMatrix(0, angle, 0)`
  formats::Quat yawQuaternion_ = {1, 0, 0, 0};      // `EulerToQuaternion(0, angle, 0)`
  formats::Vec3 startPosition_ = {0, 0, 0};         // `_DAT_004ea8e4`: root node position at start
  // Fade with the character animation (`ConfigureSecondaryVoiceStream`, `SetSecondaryAudioStreamOutro`): bank and frame at start
  // (`Perso + 0xA8`, `+ 0xBC`), intro and outro lengths (at most 30 frames, a quarter of the speech; no outro for voice "02E19A").
  // No bank: no fades.
  const formats::AnimBank* charBank_ = nullptr;
  float charTime_ = 0;
  float intro_ = 0;
  float outro_ = 0;
  uint32_t excludedTrack_ = kNoTrack;               // see `setExcludedTrack`
  std::vector<formats::Vec3> cumulative_;           // `piVar11[0x35..0x37]` per frame: summed displacement
  std::vector<std::string> errors_;
};

}  // namespace omikron::game
