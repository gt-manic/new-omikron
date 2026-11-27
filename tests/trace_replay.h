#pragma once

// Oracle trace readers shared by the replay tests (sim module regions, raw records).

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "core/trace_reader.h"
#include "core/trace_writer.h"
#include "formats/iam_state.h"

namespace replay {

using omikron::trace::forEachRecord;
using omikron::trace::Rec;

// The `dt` imposed at recording, from the trace header: `frame_mode` (1.0, or 0.5 / 2.0 for `Dt05` / `Dt2` replays), then from
// frame `dt_from` the cycle of `dt_values` (`DtVar`, `DtMix05`). Frame 1 is always 1.0 (the binary's data value: the oracle
// imposes its own at the end of each frame).
struct TraceStep {
  float base = 1.0f;
  uint32_t from = 0;
  std::vector<float> values;
  bool constantOne() const { return base == 1.0f && from == 0; }
  float imposed(uint32_t frame) const { return from != 0 && frame >= from ? values[(frame - from) % values.size()] : base; }
  float delta(uint32_t frame) const { return frame == 1 ? 1.0f : imposed(frame); }
  // Virtual clock at frame start (the oracle's `vclock_frame_start`, without its origin).
  double clockMs(uint32_t frame) const {
    if (from == 0) return static_cast<double>(frame) * (1000.0 / 30.0 * static_cast<double>(base));
    double sum = 0;
    for (uint32_t f = 1; f <= frame; ++f) sum += 1000.0 / 30.0 * static_cast<double>(imposed(f));
    return sum;
  }
};

inline TraceStep traceStep(const std::string& path) {
  TraceStep step;
  std::ifstream in(path, std::ios::binary);
  std::string head(omikron::kTraceHeaderSize, '\0');
  in.read(head.data(), static_cast<std::streamsize>(head.size()));
  const auto value = [&](const std::string& key) {
    const size_t at = head.find("\n" + key + "=");
    if (at == std::string::npos) return std::string();
    const size_t begin = at + key.size() + 2;
    return head.substr(begin, head.find_first_of("\r\n", begin) - begin);
  };
  const std::string mode = value("frame_mode"), from = value("dt_from");
  step.base = mode == "2" ? 0.5f : mode == "3" ? 0.1f : mode == "4" ? 2.0f : 1.0f;
  if (!from.empty() && from != "0") {
    std::istringstream list(value("dt_values"));
    for (std::string part; std::getline(list, part, ',');) step.values.push_back(static_cast<float>(std::atof(part.c_str())));
    if (!step.values.empty()) step.from = static_cast<uint32_t>(std::atoi(from.c_str()));
  }
  return step;
}

// Index of a sim module region from the header: all sim_watchN then all sim_ptrN (as sim_install()). -1 if absent.
inline int findRegion(const std::string& header, const std::string& label) {
  std::map<std::string, std::string> kv;
  std::istringstream in(header);
  std::string line;
  while (std::getline(in, line)) {
    const auto eq = line.find('=');
    if (eq != std::string::npos) kv[line.substr(0, eq)] = line.substr(eq + 1);
  }
  int index = 0;
  for (const char* prefix : {"sim_watch", "sim_ptr"}) {
    for (int n = 1; n <= 32; ++n) {
      const auto it = kv.find(prefix + std::to_string(n));
      if (it == kv.end()) continue;
      std::vector<std::string> parts;
      std::istringstream ps(it->second);
      std::string p;
      while (std::getline(ps, p, ':')) parts.push_back(p);
      const size_t labelAt = std::strcmp(prefix, "sim_watch") == 0 ? 2 : 3;
      if (parts.size() > labelAt && parts[labelAt] == label) return index;
      ++index;
    }
  }
  return -1;
}

// Scenario state memory image (absolute section pointers) -> save buffer (offsets).
inline std::vector<uint8_t> scenarioToDiskForm(const std::vector<uint8_t>& image, uint32_t base) {
  std::vector<uint8_t> b(omikron::formats::kScenarioStateSize, 0);
  std::memcpy(b.data(), image.data(), std::min(image.size(), b.size()));
  for (size_t k = 0; k < 6; ++k) {
    uint32_t p;
    std::memcpy(&p, &b[0x08 + 4 * k], 4);
    p -= base;
    std::memcpy(&b[0x08 + 4 * k], &p, 4);
  }
  return b;
}


// --- Sim module state, frame by frame ----------------------------------------------------------------------------------------------------

// A sim module region described in the header: index (watch first, then ptr), label and length.
struct SimRegionInfo {
  int index = -1;
  std::string label;
  size_t length = 0;
};

inline std::vector<SimRegionInfo> simRegions(const std::string& header) {
  std::map<std::string, std::string> kv;
  std::istringstream in(header);
  std::string line;
  while (std::getline(in, line)) {
    const auto eq = line.find('=');
    if (eq != std::string::npos) kv[line.substr(0, eq)] = line.substr(eq + 1);
  }
  std::vector<SimRegionInfo> out;
  int index = 0;
  for (const char* prefix : {"sim_watch", "sim_ptr"}) {
    for (int n = 1; n <= 32; ++n) {
      const auto it = kv.find(prefix + std::to_string(n));
      if (it == kv.end()) continue;
      std::vector<std::string> parts;
      std::istringstream ps(it->second);
      std::string p;
      while (std::getline(ps, p, ':')) parts.push_back(p);
      const bool watch = std::strcmp(prefix, "sim_watch") == 0;
      const size_t lenAt = watch ? 1 : 2, labelAt = watch ? 2 : 3;
      if (parts.size() > labelAt) out.push_back({index, parts[labelAt], static_cast<size_t>(std::stoul(parts[lenAt], nullptr, 0))});
      ++index;
    }
  }
  return out;
}

// Region images (`sim` 27 and `sim_base` 28) rebuilt frame by frame: at the end of each frame `f`, `fn(f, regions, frame records)`.
// A region is valid (non-empty) while its pointer is non-null; a rebind (`sim_base`) clears the image, refilled by the next full snapshot.
template <class Fn>
bool forEachSimFrame(const std::string& path, Fn&& fn) {
  std::string header;
  std::vector<SimRegionInfo> info;
  std::map<int, std::vector<uint8_t>> images;
  std::vector<Rec> events;
  uint32_t current = 0;
  bool started = false;
  const bool ok = forEachRecord(path, &header, [&](const Rec& r) {
    if (!started) {
      info = simRegions(header);
      started = true;
    }
    if (r.frame != current) {
      if (!events.empty()) fn(current, images, events);
      events.clear();
      current = r.frame;
    }
    if (r.kind == 28) {
      auto it = std::find_if(info.begin(), info.end(), [&](const SimRegionInfo& i) { return i.index == static_cast<int>(r.w[0]); });
      if (it != info.end()) images[it->index] = r.w[1] != 0 ? std::vector<uint8_t>(it->length, 0) : std::vector<uint8_t>();
    } else if (r.kind == 27) {
      auto it = images.find(static_cast<int>(r.w[0]));
      // A record carries up to 16 bytes; smaller regions (one word: `PlayerControlFlags`, `PositionInterp`) take only the start.
      if (it != images.end() && r.w[1] < it->second.size()) std::memcpy(&it->second[r.w[1]], &r.w[2], std::min<size_t>(16, it->second.size() - r.w[1]));
    }
    events.push_back(r);
  });
  if (!events.empty()) fn(current, images, events);
  return ok;
}

}  // namespace replay
