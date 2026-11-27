#include "core/trace_writer.h"

#include <cstring>

#include "core/game_locator.h"

namespace omikron {

Result<TraceWriter> TraceWriter::create(const std::filesystem::path& path,
                                        const std::vector<std::pair<std::string, std::string>>& metadata) {
  TraceWriter w;
  w.out_.open(path, std::ios::binary | std::ios::trunc);
  if (!w.out_.good()) return fail("Trace: cannot create " + pathToUtf8(path));

  // v2 header: signature, record size, header size, then zero-padded `key=value` text.
  std::vector<char> header(kTraceHeaderSize, 0);
  std::memcpy(header.data(), "OMIKTRC2", 8);
  const uint32_t recordSize = static_cast<uint32_t>(kTraceRecordSize), headerSize = static_cast<uint32_t>(kTraceHeaderSize);
  std::memcpy(header.data() + 8, &recordSize, 4);
  std::memcpy(header.data() + 12, &headerSize, 4);
  std::string text = "source=engine\n";
  for (const auto& [key, value] : metadata) text += key + "=" + value + "\n";
  if (text.size() > kTraceHeaderSize - 17) return fail("Trace: header too long");
  std::memcpy(header.data() + 16, text.data(), text.size());
  w.out_.write(header.data(), static_cast<std::streamsize>(header.size()));
  if (!w.out_.good()) return fail("Trace: cannot write header");
  return w;
}

TraceWriter::~TraceWriter() {
  if (out_.is_open()) out_.flush();
}

void TraceWriter::emit(TraceKind kind, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f) {
  if (!ok_) return;
  char buf[kTraceRecordSize];
  const uint32_t seq = ++seq_;
  const uint16_t k = static_cast<uint16_t>(kind), tid = 0;
  const uint32_t words[6] = {a, b, c, d, e, f};
  std::memcpy(buf, &seq, 4);
  std::memcpy(buf + 4, &frame_, 4);
  std::memcpy(buf + 8, &k, 2);
  std::memcpy(buf + 10, &tid, 2);
  std::memcpy(buf + 12, words, 24);
  out_.write(buf, kTraceRecordSize);
  if (!out_.good()) ok_ = false;
}

bool TraceWriter::flush() {
  out_.flush();
  if (!out_.good()) ok_ = false;
  return ok_;
}

}  // namespace omikron
