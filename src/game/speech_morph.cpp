#include "game/speech_morph.h"

#include <algorithm>
#include <cmath>

#include "core/orig_addr.h"

namespace omikron::game {

bool SpeechMorph::start(int slot, const std::string& file, uint32_t nowMs) {
  ORIG_ADDR(0x0041afc0);  // StartPersoSpeechMorph (stream part)
  ORIG_ADDR(0x0042c870);  // StartSecondaryAudioStream
  stop();
  if (slot < 0 || slot >= PersoSystem::kCount) return false;
  Perso& p = persos_.at(slot);
  if (p.root < 0 || p.homeEntry < 0 || !p.model) return false;
  SceneNodeTree& tree = persos_.entryNodes(p.homeEntry);
  const SceneNodeTree::Geometry rootGeometry = tree.geometry(p.root);
  const uint32_t rootTrack = rootGeometry.source ? rootGeometry.source->trackId : 0xFFFFFFFFu;
  const std::string path = file.find('\\') != std::string::npos ? file : "MORPH\\" + file;
  slot_ = slot;
  startMs_ = nowMs;
  frame_ = 0;
  disabled_ = false;
  auto bytes = files_.read(path);
  if (bytes.ok()) {
    auto parsed = formats::parseMorph3dm(std::move(bytes.value()), rootTrack, linkedTrack_);
    if (parsed.ok()) {
      linkedTrack_ = parsed.value().linkedTrack;
      morph_ = std::move(parsed.value());
    } else {
      errors_.push_back("Speech: " + path + ": " + parsed.error());
    }
  }
  if (!morph_) {
    disabled_ = true;  // `SetSecondaryAudioStreamDisabled(1)`
    return true;
  }
  // Face: the model's "Visage" node takes the stream vertices when the counts match (`CopyObjectVertexFrame`).
  // `SetSecondaryStreamAngle`: model heading (`(0, 0, -1)` through the root world matrix) in degrees, +90, minus the character
  // yaw, so the linked track keeps the character's heading. `SetSecondaryStreamTargetPosition`: root position, extended by the
  // cumulative displacement.
  persos_.syncPose(p);
  const Mat3 world = persos_.rootWorldRotation(slot);
  const double heading = std::atan2(static_cast<double>(-world[8]), static_cast<double>(-world[6]));
  angleDegrees_ = static_cast<float>(heading * 57.29577951308232 - (-90.0) - static_cast<double>(p.yaw));
  const float radians = static_cast<float>(static_cast<double>(angleDegrees_) * 0.017453292519943295);
  yawMatrix_ = buildRotationMatrix(0, radians, 0);
  yawQuaternion_ = eulerToQuaternion(0, radians, 0);
  startPosition_ = tree.position(p.root);
  cumulative_.clear();
  if (morph_->linkedTrack >= 0) {
    formats::Vec3 sum = {0, 0, 0};
    for (size_t f = 0; f < morph_->frameCount; ++f) {
      const auto t = morph_->translation(f);
      sum = {sum[0] + t[0], sum[1] + t[1], sum[2] + t[2]};
      cumulative_.push_back(sum);
    }
  }
  // `ConfigureSecondaryVoiceStream(Perso + 0xA8, Perso + 0xBC)` and `SetSecondaryAudioStreamOutro(bank, voice not "02E19A")`:
  // fades last at most 30 frames and at most a quarter of the speech.
  charBank_ = p.anim ? p.anim->bank() : nullptr;
  charTime_ = p.anim ? p.anim->time() : 0.0f;
  const float fade = std::min(30.0f, static_cast<float>(morph_->frameCount) * 0.25f);
  intro_ = charBank_ != nullptr ? fade : 0.0f;
  outro_ = charBank_ != nullptr && file.find("02E19A") == std::string::npos ? fade : 0.0f;
  homeEntry_ = p.homeEntry;
  faceNode_ = p.parts[PartVisage];
  if (faceNode_ >= 0) {
    const std::span<const formats::Vertex> vertices = tree.vertices(faceNode_);
    if (vertices.size() == morph_->vertexCount && !vertices.empty()) {
      rest_.assign(vertices.begin(), vertices.end());
      face_ = std::make_shared<std::vector<formats::Vertex>>(rest_);
      tree.node(faceNode_).vertexOverride = face_;
    }
  }
  update(nowMs);
  return true;
}

void SpeechMorph::stop() {
  ORIG_ADDR(0x0042ca50);  // StopSecondaryAudioStream
  if (slot_ >= 0) {
    persos_.setSpeechPose(slot_, nullptr);
    if (faceNode_ >= 0 && homeEntry_ >= 0) persos_.entryNodes(homeEntry_).node(faceNode_).vertexOverride.reset();
  }
  slot_ = -1;
  faceNode_ = homeEntry_ = -1;
  morph_.reset();
  face_.reset();
  rest_.clear();
}

bool SpeechMorph::finished(uint32_t nowMs) const {
  if (slot_ < 0) return true;                                // `g_nSecondaryAudioStopped`, set by `StopSecondaryAudioStream`
  if (disabled_ || !morph_) return nowMs - startMs_ > 5000;  // `CheckStreamTimeout` of a disabled stream
  return nowMs - startMs_ >= static_cast<uint32_t>((morph_->frameCount + 1) * 1000 / 30);  // one frame after the last one
}

// Frame from elapsed time (30 per second). The skeleton pose is a bank of two keys per track (neutral, then the frame
// quaternion: `ApplyAnimationFrameTransform` takes key `max(trunc(time), 1)`, i.e. 1). Face vertices fade back to the model
// over the last 10 frames (factor `remaining x 0.1`).
void SpeechMorph::update(uint32_t nowMs) {
  ORIG_ADDR(0x0042d120);  // UpdateMusicStream
  if (slot_ < 0 || !morph_) return;
  const formats::Morph3dm& m = *morph_;
  if (m.frameCount == 0) return;
  const double position = static_cast<double>(nowMs - startMs_) * 30.0 / 1000.0;
  frame_ = std::min(static_cast<size_t>(std::max(0.0, position)), m.frameCount - 1);
  // Position in frames, clamped to the last one (`local_14 = total - 1`).
  const float total = static_cast<float>(m.frameCount);
  const float pos = static_cast<float>(std::min(std::max(0.0, position), static_cast<double>(total) - 1.0));
  const formats::Quat neutral = {1, 0, 0, 0};
  // Linked track also takes the yaw (`MultiplyQuaternion(frame, yaw)`: key 1 of the active record).
  const auto streamQuat = [&](size_t t) { return static_cast<int>(t) == m.linkedTrack ? multiplyQuaternion(m.quaternion(frame_, t), yawQuaternion_) : m.quaternion(frame_, t); };
  const auto keyAt = [](const formats::AnimTrack& track, long index) {
    if (track.rotationKeys.empty()) return formats::Quat{1, 0, 0, 0};
    return track.rotationKeys[static_cast<size_t>(std::clamp<long>(index, 0, static_cast<long>(track.rotationKeys.size()) - 1))];
  };
  // Three phases: intro (before `intro_`), outro (after `total - outro_`) and middle (raw stream pose). No bank: no fades.
  const bool introPhase = charBank_ != nullptr && pos < intro_;
  const float outroStart = total - outro_;
  const bool outroPhase = !introPhase && charBank_ != nullptr && pos > outroStart && pos >= intro_;
  float weight = 0;
  auto bank = std::make_shared<formats::AnimBank>();
  bank->frameCount = 1;
  // Excluded track: `UpdateMusicStream` gives id -1 to the record of the node passed as second argument, so no node binds to it.
  const auto streamTrack = [&](uint32_t trackId) -> int {
    if (trackId == excludedTrack_) return -1;
    for (size_t t = 0; t < m.trackCount; ++t)
      if (m.trackIds[t] == trackId) return static_cast<int>(t);
    return -1;
  };
  if (outroPhase) {
    // Stream (key 1) to animation key 1, over the ANIMATION tracks (`InitializeAnimationTracks(object, animation bank)` at
    // 0x42d70d). `ApplyAnimationFrameToHierarchy` then looks the node's track up in the stream: if absent, it unbinds the node
    // and `ApplyTrackRotationSlerp` gives identity, unfaded (0x42d6f9..0x42d787). A node without a track in the bank also gets
    // identity (`applyFrame`).
    weight = (pos - outroStart) / outro_;
    const uint32_t alpha = static_cast<uint32_t>(weight * 255.0f);
    for (const formats::AnimTrack& character : charBank_->tracks) {
      const int t = streamTrack(character.trackId);
      if (t < 0) continue;
      const formats::Quat from = streamQuat(static_cast<size_t>(t));
      formats::AnimTrack track;
      track.trackId = character.trackId;
      track.rotationKeys = {neutral, slerpQuaternion(from, keyAt(character, 1), alpha)};
      bank->tracks.push_back(std::move(track));
    }
  } else {
    if (introPhase) weight = pos / intro_;
    const uint32_t alpha = static_cast<uint32_t>(weight * 255.0f);
    const long frozen = static_cast<long>(charTime_);
    for (size_t t = 0; t < m.trackCount; ++t) {
      formats::AnimTrack track;
      track.trackId = m.trackIds[t];
      if (track.trackId == excludedTrack_) {
        // Excluded track: in the middle the node has no record, so it gets identity. During the intro nodes are bound to the
        // STREAM tracks (`InitializeAnimationTracks(object, 0x4ea894)` at 0x42d60a) and the node keeps its local matrix, which
        // `UpdateAllCharacters` has just reset (`ResetXForm(head, 4)` 0x437190, `g_flDefaultTransformMatrix` at +0x38) since
        // the head is only excluded while looking at someone. So identity too; the frozen animation key would snap the head.
        continue;
      }
      formats::Quat q = streamQuat(t);
      if (introPhase) {  // frozen animation to stream; a node without an animation track takes the stream's
        if (const formats::AnimTrack* character = charBank_->findTrack(track.trackId)) q = slerpQuaternion(keyAt(*character, frozen), q, alpha);
      }
      track.rotationKeys = {neutral, q};
      bank->tracks.push_back(std::move(track));
    }
  }
  persos_.setSpeechPose(slot_, bank);
  if (!cumulative_.empty()) {  // `SetObjectWorldPosition(root, rotated displacement - first frame's + start)`, fading home in the outro
    const formats::Vec3 now = transform(cumulative_[frame_], yawMatrix_), first = transform(cumulative_[0], yawMatrix_);
    formats::Vec3 target = {now[0] - first[0] + startPosition_[0], now[1] - first[1] + startPosition_[1], now[2] - first[2] + startPosition_[2]};
    if (outroPhase)
      for (size_t a = 0; a < 3; ++a) target[a] = target[a] * (1.0f - weight) + weight * startPosition_[a];
    persos_.setNodePosition(slot_, target);
  }
  if (face_) {
    const double remaining = static_cast<double>(m.frameCount) - position;  // in frames: fades over the last 10
    const bool blend = remaining <= 10.0;
    const float factor = blend ? static_cast<float>(std::max(0.0, remaining) * 0.1) : 1.0f;
    for (size_t v = 0; v < m.vertexCount && v < face_->size(); ++v) {
      const std::array<float, 6> s = m.vertex(frame_, v);
      formats::Vertex& out = (*face_)[v];
      const formats::Vertex& rest = rest_[v];
      if (!blend) {
        out.x = s[0], out.y = s[1], out.z = s[2];
        out.nx = s[3], out.ny = s[4], out.nz = s[5];
        continue;
      }
      out.x = rest.x + (s[0] - rest.x) * factor;
      out.y = rest.y + (s[1] - rest.y) * factor;
      out.z = rest.z + (s[2] - rest.z) * factor;
      float nx = rest.nx + (s[3] - rest.nx) * factor, ny = rest.ny + (s[4] - rest.ny) * factor, nz = rest.nz + (s[5] - rest.nz) * factor;
      const float length = std::sqrt(nx * nx + ny * ny + nz * nz);
      if (length > 0.0001f) {
        nx /= length, ny /= length, nz /= length;
      } else {
        nx = ny = nz = 0;
      }
      out.nx = nx, out.ny = ny, out.nz = nz;
    }
  }
}

}  // namespace omikron::game
