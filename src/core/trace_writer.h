#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "core/result.h"

namespace omikron {

// Event trace in the same format as the instrumented original, so the two can be diffed. File: 4096-byte v2 header
// (`OMIKTRC2`, record size, header size, `key=value` text), then 36-byte records: sequence (from 1), frame, kind, thread,
// six words. Within frame N: events tagged N, then the `frame` record of N, then the `sim` records of N. The caller keeps
// that order; the writer only numbers records in call order.

// Record kinds (same values as the trace tools).
enum class TraceKind : uint16_t {
  Frame = 1,      // a=dt (float bits) b=mode c=Perso* d=Perso state e=param1 f=param2
  Srand = 2,      // a=original argument b=seed used
  Rand = 3,       // a=value b=caller (return address in the original)
  TagEnter = 4,   // a=ctx b=pCursor c=state d=mode (+0x20) e=byte at cursor (0xFFFFFFFF: unreadable)
  TagExit = 5,    // a=ctx b=pCursor c=state d=mode
  Op = 6,         // a=opcode b=ctx c=pCursor (after the opcode byte) d=state e,f=8 bytes at cursor (operands)
  OpEnd = 7,      // a=opcode b=ctx c=pCursor d=state e=stack depth (signed) f=top (0xFFFFFFFF if empty)
  SeqEnter = 8,
  SeqExit = 9,
  Perso = 10,
  Exception = 11,
  Input = 12,
  Poll = 13,
  Key = 14,
  DevPoll = 15,
  Mouse = 16,
  Timer = 17,
  Audio = 18,
  Md = 19,
  Scenar = 20,
  ScenarEnd = 21,
  Zone = 22,
  ZoneEnd = 23,
  Activate = 24,
  Door = 25,
  Cover = 26,
  Sim = 27,
  SimBase = 28,
  // Engine only (`core/session_record`), never written by the original.
  EngineFrame = 64,   // a=dt (float bits) b=timeGetTime c=PollInputState d=PollInputDevices e=flags (1: Esc, 2: Start)
  EngineMouse = 65,   // a=dx b=dy
  EngineChar = 66,    // a=character
  EngineButton = 67,  // a=device b=code
  EngineDigest = 68,  // a=rand state b=area c, d, e=player position f=yaw (bits)
};

constexpr size_t kTraceRecordSize = 36;
constexpr size_t kTraceHeaderSize = 4096;

struct TraceRecord {
  uint32_t seq = 0, frame = 0;
  uint16_t kind = 0, thread = 0;
  std::array<uint32_t, 6> w{};
};

class TraceWriter {
 public:
  // Creates the file and writes the header; `metadata` is appended to the header text (profile, engine version, start state...).
  static Result<TraceWriter> create(const std::filesystem::path& path, const std::vector<std::pair<std::string, std::string>>& metadata = {});

  TraceWriter(TraceWriter&&) = default;
  TraceWriter& operator=(TraceWriter&&) = default;
  ~TraceWriter();

  // Frame number of the following records (`UpdateFrameClock` increments `g_frame`; 0 before the first).
  void setFrame(uint32_t frame) { frame_ = frame; }
  uint32_t frame() const { return frame_; }

  void emit(TraceKind kind, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0, uint32_t e = 0, uint32_t f = 0);

  uint32_t recordCount() const { return seq_; }
  // False if any write failed.
  bool flush();
  bool ok() const { return ok_; }

 private:
  TraceWriter() = default;

  std::ofstream out_;
  uint32_t seq_ = 0, frame_ = 0;
  bool ok_ = true;
};

}  // namespace omikron
