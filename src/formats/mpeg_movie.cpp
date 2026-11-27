#include "formats/mpeg_movie.h"

#include <cstddef>
#include <cstdio>  // before pl_mpeg.h, which uses `size_t` and `FILE` without including them
#include <utility>

#include <pl_mpeg.h>

namespace omikron::formats {

Result<std::unique_ptr<MpegMovie>> MpegMovie::open(std::vector<uint8_t> bytes) {
  if (bytes.size() < 16) return fail("MPEG: file too short");
  std::unique_ptr<MpegMovie> movie(new MpegMovie());
  movie->bytes_ = std::move(bytes);
  plm_t* plm = plm_create_with_memory(movie->bytes_.data(), movie->bytes_.size(), 0);
  if (plm == nullptr) return fail("MPEG: unreadable stream");
  movie->plm_ = plm;
  if (!plm_has_headers(plm) || plm_get_width(plm) <= 0 || plm_get_height(plm) <= 0) return fail("MPEG: no video sequence header");
  movie->width_ = plm_get_width(plm);
  movie->height_ = plm_get_height(plm);
  movie->frameRate_ = plm_get_framerate(plm);
  movie->rgba_.assign(static_cast<size_t>(movie->width_) * static_cast<size_t>(movie->height_) * 4, 0);
  for (size_t i = 3; i < movie->rgba_.size(); i += 4) movie->rgba_[i] = 255;
  // The game's system headers announce no audio stream (`audio_bound` 0) though 0xC0 packets follow: probe for real streams.
  if (plm_get_num_audio_streams(plm) == 0) plm_probe(plm, 1024 * 1024);
  if (plm_get_num_audio_streams(plm) > 0) {
    plm_set_audio_enabled(plm, 1);
    plm_set_audio_stream(plm, 0);
    movie->sampleRate_ = plm_get_samplerate(plm);
  } else {
    plm_set_audio_enabled(plm, 0);
  }
  plm_set_video_decode_callback(plm, [](plm_t* p, plm_frame_t* f, void* u) { onVideo(p, f, u); }, movie.get());
  plm_set_audio_decode_callback(plm, [](plm_t* p, plm_samples_t* s, void* u) { onAudio(p, s, u); }, movie.get());
  return movie;
}

MpegMovie::~MpegMovie() {
  if (plm_ != nullptr) plm_destroy(static_cast<plm_t*>(plm_));
}

void MpegMovie::onVideo(void*, void* frame, void* user) {
  auto* self = static_cast<MpegMovie*>(user);
  auto* f = static_cast<plm_frame_t*>(frame);
  if (static_cast<int>(f->width) != self->width_ || static_cast<int>(f->height) != self->height_) return;
  plm_frame_to_rgba(f, self->rgba_.data(), self->width_ * 4);
  ++self->frames_;
  self->fresh_ = true;
}

void MpegMovie::onAudio(void*, void* samples, void* user) {
  auto* self = static_cast<MpegMovie*>(user);
  auto* s = static_cast<plm_samples_t*>(samples);
  self->audio_.insert(self->audio_.end(), s->interleaved, s->interleaved + static_cast<size_t>(s->count) * 2);
}

bool MpegMovie::advance(double seconds) {
  fresh_ = false;
  if (seconds > 0.0) plm_decode(static_cast<plm_t*>(plm_), seconds);
  return fresh_;
}

bool MpegMovie::ended() const { return plm_has_ended(static_cast<plm_t*>(plm_)) != 0; }

}  // namespace omikron::formats
