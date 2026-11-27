#pragma once

// Reads oracle traces (v2 format of `core/trace_writer.h`), shared by the replay tests and the viewer's `--replay`.

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/trace_writer.h"

namespace omikron::trace {

struct Rec {
  uint32_t seq = 0, frame = 0;
  uint16_t kind = 0, thread = 0;
  uint32_t w[6] = {};
};

// Reads a trace record by record, stopping at the first sequence gap (trace corrupted in transfer). `header` receives the
// v2 header text. Returns false if the file is not a v2 trace.
template <class Fn>
bool forEachRecord(const std::filesystem::path& path, std::string* header, Fn&& fn) {
  std::ifstream in(path, std::ios::binary);
  std::vector<char> head(kTraceHeaderSize);
  in.read(head.data(), static_cast<std::streamsize>(head.size()));
  if (in.gcount() != static_cast<std::streamsize>(head.size()) || std::memcmp(head.data(), "OMIKTRC2", 8) != 0) return false;
  if (header) *header = std::string(head.data() + 16);
  std::vector<char> chunk(kTraceRecordSize * 8192);
  uint32_t prevSeq = 0;
  while (in) {
    in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    const size_t n = static_cast<size_t>(in.gcount()) / kTraceRecordSize;
    for (size_t i = 0; i < n; ++i) {
      const char* r = &chunk[i * kTraceRecordSize];
      Rec rec;
      std::memcpy(&rec.seq, r, 4);
      std::memcpy(&rec.frame, r + 4, 4);
      std::memcpy(&rec.kind, r + 8, 2);
      std::memcpy(&rec.thread, r + 10, 2);
      std::memcpy(rec.w, r + 12, 24);
      if (rec.seq != prevSeq + 1) return true;
      prevSeq = rec.seq;
      fn(rec);
    }
    if (n == 0) break;
  }
  return true;
}

}  // namespace omikron::trace
