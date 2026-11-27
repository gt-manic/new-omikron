#include "debug/trace_inputs.h"

#include <algorithm>

#include "core/trace_reader.h"
#include "core/trace_writer.h"

namespace omikron::debug {

bool TraceInputs::load(const std::string& path, std::string* error) {
  frames_.clear();
  last_ = 0;
  seed_.reset();
  const bool ok = trace::forEachRecord(path, nullptr, [&](const trace::Rec& r) {
    last_ = std::max(last_, r.frame);
    switch (static_cast<TraceKind>(r.kind)) {
      case TraceKind::Srand:  // a=original argument b=seed used
        if (!seed_) seed_ = r.w[1];
        break;
      case TraceKind::Rand:  // a=value b=caller; earlier calls come from `InitializeRenderEngine` and do not matter
        if (seed_) frames_[r.frame].rands.emplace_back(r.w[1], static_cast<int>(r.w[0]));  // after the startup `srand`
        break;
      case TraceKind::Input:  // a=state b=new keys c=previous state
        frames_[r.frame].hasPolledInput = true;
        frames_[r.frame].polledInput = r.w[0];
        break;
      case TraceKind::Key:  // a=virtual key b=GetAsyncKeyState; recorded before the frame number, so it applies to the next frame
        if (r.w[0] == 0x1B && (r.w[1] & 0x8000) != 0) frames_[r.frame + 1].escape = true;
        break;
      case TraceKind::DevPoll:  // a=mask c=rank
        frames_[r.frame].polls.emplace_back(r.w[2], r.w[0]);
        break;
      case TraceKind::Mouse:  // a=dx b=dy d=rank
        frames_[r.frame].mouse.emplace_back(r.w[3], static_cast<int32_t>(r.w[0]), static_cast<int32_t>(r.w[1]));
        break;
      default:
        break;
    }
  });
  if (!ok) {
    if (error) *error = "Trace inputs: not a v2 oracle trace: " + path;
    return false;
  }
  for (auto& [frame, f] : frames_) {
    std::sort(f.polls.begin(), f.polls.end());
    std::sort(f.mouse.begin(), f.mouse.end());
  }
  if (frames_.empty()) {
    if (error) *error = "Trace inputs: no inputs in trace: " + path;
    return false;
  }
  return true;
}

const TraceInputFrame* TraceInputs::frame(uint32_t frame) const {
  const auto it = frames_.find(frame);
  return it == frames_.end() ? nullptr : &it->second;
}

}  // namespace omikron::debug
