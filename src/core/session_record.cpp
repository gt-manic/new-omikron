#include "core/session_record.h"

#include <bit>
#include <charconv>
#include <map>
#include <sstream>

#include "core/game_locator.h"
#include "core/trace_reader.h"

namespace omikron {

namespace {

constexpr const char* kFormat = "1";
constexpr uint32_t kEscapeFlag = 1, kStartFlag = 2;

std::filesystem::path tracePath(const std::filesystem::path& directory) { return directory / SessionRecorder::kTraceName; }

}  // namespace

Result<SessionRecorder> SessionRecorder::create(const std::filesystem::path& directory, const RecordHeader& header) {
  std::error_code ec;
  if (std::filesystem::exists(tracePath(directory), ec)) return fail("Recording: " + pathToUtf8(directory) + " already holds one");
  std::filesystem::create_directories(directory, ec);
  if (ec) return fail("Recording: " + pathToUtf8(directory) + ": " + ec.message());
  auto trace = TraceWriter::create(tracePath(directory), {{"session_record", kFormat},
                                                         {"engine", header.engineVersion},
                                                         {"measured", header.measured ? "1" : "0"},
                                                         {"finish_on_exact_end", header.finishOnExactEnd ? "1" : "0"},
                                                         {"start_ms", std::to_string(header.startTimeMs)},
                                                         {"seed", std::to_string(header.seed)},
                                                         {"slot", std::to_string(header.slot)}});
  if (!trace.ok()) return fail(trace.error());
  return SessionRecorder(std::move(trace.value()));
}

void SessionRecorder::beginFrame(uint32_t number, const RecordedFrame& f) {
  trace_.setFrame(number);
  trace_.emit(TraceKind::EngineFrame, std::bit_cast<uint32_t>(f.delta), f.timeMs, f.polledInput, f.polledDevices, (f.escape ? kEscapeFlag : 0) | (f.startButton ? kStartFlag : 0));
  if (f.mouseX != 0 || f.mouseY != 0) trace_.emit(TraceKind::EngineMouse, static_cast<uint32_t>(f.mouseX), static_cast<uint32_t>(f.mouseY));
  for (const char c : f.characters) trace_.emit(TraceKind::EngineChar, static_cast<uint8_t>(c));
  for (const auto& [device, code] : f.buttons) button(device, code);
  trace_.flush();
}

void SessionRecorder::button(uint32_t device, uint32_t code) { trace_.emit(TraceKind::EngineButton, device, code); }

void SessionRecorder::endFrame(const FrameDigest& d) { trace_.emit(TraceKind::EngineDigest, d.random, d.area, d.player[0], d.player[1], d.player[2], d.player[3]); }

bool SessionRecording::isRecording(const std::filesystem::path& path) {
  std::error_code ec;
  return std::filesystem::exists(tracePath(path), ec);
}

Result<SessionRecording> SessionRecording::load(const std::filesystem::path& directory) {
  SessionRecording out;
  std::string header, problem;
  const bool ok = trace::forEachRecord(tracePath(directory), &header, [&](const trace::Rec& r) {
    if (!problem.empty()) return;
    const auto kind = static_cast<TraceKind>(r.kind);
    if (kind == TraceKind::EngineFrame) {
      if (r.frame != out.frames_.size() + 1) {
        problem = "frame " + std::to_string(r.frame) + " out of order";
        return;
      }
      RecordedFrame f;
      f.delta = std::bit_cast<float>(r.w[0]);
      f.timeMs = r.w[1];
      f.polledInput = r.w[2];
      f.polledDevices = r.w[3];
      f.escape = (r.w[4] & kEscapeFlag) != 0;
      f.startButton = (r.w[4] & kStartFlag) != 0;
      out.frames_.push_back(std::move(f));
      out.digests_.emplace_back();
      return;
    }
    if (out.frames_.empty() || r.frame != out.frames_.size()) {
      problem = "record for frame " + std::to_string(r.frame) + " without the frame";
      return;
    }
    RecordedFrame& f = out.frames_.back();
    switch (kind) {
      case TraceKind::EngineMouse:
        f.mouseX = static_cast<int32_t>(r.w[0]);
        f.mouseY = static_cast<int32_t>(r.w[1]);
        break;
      case TraceKind::EngineChar: f.characters.push_back(static_cast<char>(r.w[0])); break;
      case TraceKind::EngineButton: f.buttons.emplace_back(r.w[0], r.w[1]); break;
      case TraceKind::EngineDigest: out.digests_.back() = FrameDigest{r.w[0], r.w[1], {r.w[2], r.w[3], r.w[4], r.w[5]}}; break;
      default: break;
    }
  });
  const std::string name = pathToUtf8(directory);
  if (!ok) return fail("Recording: " + name + " unreadable");
  if (!problem.empty()) return fail("Recording: " + name + ": " + problem);

  std::map<std::string, std::string> values;
  std::istringstream lines(header);
  for (std::string line; std::getline(lines, line);) {
    if (const size_t eq = line.find('='); eq != std::string::npos) values[line.substr(0, eq)] = line.substr(eq + 1);
  }
  if (values["session_record"] != kFormat) return fail("Recording: " + name + ": unknown format");
  const auto number = [&](const char* key, auto& value) {
    const std::string& text = values[key];
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc() && end == text.data() + text.size();
  };
  uint32_t measured = 0, exactEnd = 0;
  if (!number("measured", measured) || !number("finish_on_exact_end", exactEnd) || !number("start_ms", out.header_.startTimeMs) || !number("seed", out.header_.seed) || !number("slot", out.header_.slot))
    return fail("Recording: " + name + ": incomplete header");
  out.header_.engineVersion = values["engine"];
  out.header_.measured = measured != 0;
  out.header_.finishOnExactEnd = exactEnd != 0;
  return out;
}

RecordedFrame SessionRecording::frame(uint32_t number) const {
  if (number >= 1 && number <= frames_.size()) return frames_[number - 1];
  RecordedFrame after;
  const uint32_t last = frames_.empty() ? header_.startTimeMs : frames_.back().timeMs;
  const uint64_t beyond = number > frames_.size() ? number - frames_.size() : 0;
  after.timeMs = last + static_cast<uint32_t>(beyond * 1000u / 30u);
  return after;
}

std::optional<FrameDigest> SessionRecording::digest(uint32_t number) const {
  if (number < 1 || number > digests_.size()) return std::nullopt;
  return digests_[number - 1];
}

}  // namespace omikron
