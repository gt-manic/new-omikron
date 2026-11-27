#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/frame_clock.h"
#include "core/trace_writer.h"
#include "trace_replay.h"

using namespace omikron;

namespace {
const FrameClock::Speech kSilence{};
}

TEST_CASE("FrameClock: initial values match the binary") {
  FrameClock c;
  CHECK(c.deltaTime == 1.0f);
  CHECK(c.deltaOverride == -1.0f);
  CHECK(c.mode == 0);
}

TEST_CASE("FrameClock: fixed modes") {
  FrameClock c;
  const struct { int16_t mode; float dt; } cases[] = {{1, 1.0f}, {2, 0.5f}, {3, 0.1f}, {4, 2.0f}};
  uint32_t now = 1000;
  for (const auto& k : cases) {
    c.mode = k.mode;
    now += 33;
    c.endFrame(now, kSilence);
    CHECK(c.deltaTime == k.dt);
    CHECK(c.deltaTimeUnsuspended == k.dt);
  }
  c.mode = 9;  // no case: dt unchanged
  c.endFrame(now + 33, kSilence);
  CHECK(c.deltaTime == 4.0f * 0.5f);  // the last fixed mode, 2.0
}

TEST_CASE("FrameClock: measured mode smooths by half-sum and caps at 3.0") {
  FrameClock c;
  c.mode = 0;
  c.startIteration(1000);
  c.endFrame(1033, kSilence);  // 33 ms frame: smoothed (0 + 33) >> 1 = 16
  CHECK(c.frameMs == 33);
  CHECK(c.smoothedFrameMs == 16);
  CHECK(c.deltaTime == static_cast<float>(30.0 / static_cast<double>(static_cast<float>(1000.0 / 16.0))));  // 30 / smoothed fps = 0.48
  c.endFrame(1066, kSilence);  // (16 + 33) >> 1 = 24
  CHECK(c.smoothedFrameMs == 24);
  c.endFrame(1066, kSilence);  // 0 ms frame: raised to 1, smoothed (24 + 0) >> 1 = 12
  CHECK(c.frameMs == 1);
  CHECK(c.smoothedFrameMs == 12);

  c.endFrame(1066 + 2000, kSilence);  // very long frame: capped
  c.endFrame(1066 + 4000, kSilence);
  CHECK(c.deltaTime == 3.0f);
}

TEST_CASE("FrameClock: forced dt and gameplay suspension") {
  FrameClock c;
  c.mode = 1;
  c.deltaOverride = 0.25f;
  c.endFrame(1033, kSilence);
  CHECK(c.deltaTime == 0.25f);  // takes precedence over the mode

  c.gameplaySuspended = true;
  c.endFrame(1066, kSilence);
  CHECK(c.deltaTime == 0.0f);                // gameplay is frozen...
  CHECK(c.deltaTimeUnsuspended == 0.25f);    // ...but the UI keeps its dt
  c.gameplaySuspended = false;
  c.endFrame(1099, kSilence);
  CHECK(c.deltaTime == 0.25f);
}

TEST_CASE("FrameClock: dt follows the speech stream position") {
  FrameClock c;
  c.mode = 1;
  FrameClock::Speech playing{true, 100.0};

  c.endFrame(1033, playing);       // speech starts: position = stream position, no adjustment
  CHECK(c.deltaTime == 1.0f);
  // Speech has played since the previous frame: position += old dt (1.0) = 101; dt = (stream - position) + dt = (100.6 - 101) + 1
  playing.position = 100.6;
  c.endFrame(1066, playing);
  CHECK(c.deltaTime == doctest::Approx(0.6f).epsilon(1e-6));
  // Stream ahead of the position: negative dt clamped to 0
  playing.position = 50.0;
  c.endFrame(1099, playing);
  CHECK(c.deltaTime == 0.0f);
  // Speech stops: back to the fixed mode
  c.endFrame(1132, kSilence);
  CHECK(c.deltaTime == 1.0f);
}

TEST_CASE("emitFrameRecord: writes the oracle frame record") {
  const std::string path = (std::filesystem::temp_directory_path() / "omikron_test_frame.bin").string();
  {
    auto w = TraceWriter::create(path);
    REQUIRE(w.ok());
    FrameClock c;
    c.mode = 2;
    c.endFrame(1033, kSilence);
    w.value().setFrame(5);
    emitFrameRecord(w.value(), c, 0xD5C0000, 0x10, 1, 0);
  }
  std::ifstream in(path, std::ios::binary);
  std::vector<char> all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  in.close();  // Windows refuses to delete a file that is still open
  REQUIRE(all.size() == kTraceHeaderSize + kTraceRecordSize);
  uint32_t frame, w[6];
  uint16_t kind;
  std::memcpy(&frame, &all[kTraceHeaderSize + 4], 4);
  std::memcpy(&kind, &all[kTraceHeaderSize + 8], 2);
  std::memcpy(w, &all[kTraceHeaderSize + 12], 24);
  CHECK(frame == 5);
  CHECK(kind == 1);
  CHECK(w[0] == 0x3F000000u);  // 0.5f
  CHECK(w[1] == 2);
  CHECK(w[2] == 0xD5C0000);
  CHECK(w[3] == 0x10);
  CHECK(w[4] == 1);
  std::filesystem::remove(path);
}

// Oracle traces run in mode 1 with a forced dt: each `frame` record carries dt = 1.0 (mode 1), or 0.0 while gameplay is
// suspended. The measured mode and music are not replayable (they depend on the real clock and the audio position).
TEST_CASE("FrameClock: oracle frame records follow the clock in fixed mode") {
  const char* dir = std::getenv("OMIKRON_ORACLE_TRACES");
  if (!dir) {
    MESSAGE("OMIKRON_ORACLE_TRACES not set: oracle check skipped");
    return;
  }
  size_t files = 0, frames = 0, zero = 0, wrong = 0;
  for (const auto& e : std::filesystem::recursive_directory_iterator(dir)) {
    const std::string name = e.path().filename().string();
    if (!e.is_regular_file() || name.rfind("oracle_trace_", 0) != 0 || e.path().extension() != ".bin") continue;
    ++files;
    const replay::TraceStep step = replay::traceStep(e.path().string());  // mid-trace `dt` changes: `g_flFrameDeltaOverride`
    std::ifstream in(e.path(), std::ios::binary);
    char head[16];
    in.read(head, 16);
    uint32_t headerSize = 12;
    if (std::memcmp(head, "OMIKTRC2", 8) == 0) std::memcpy(&headerSize, head + 12, 4);
    in.seekg(headerSize);
    uint32_t prevSeq = 0;
    std::vector<char> chunk(kTraceRecordSize * 8192);
    bool stop = false;
    while (in && !stop) {
      in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
      const size_t n = static_cast<size_t>(in.gcount()) / kTraceRecordSize;
      for (size_t i = 0; i < n; ++i) {
        const char* r = &chunk[i * kTraceRecordSize];
        uint32_t seq, frame, w[6];
        uint16_t kind;
        std::memcpy(&seq, r, 4);
        std::memcpy(&frame, r + 4, 4);
        std::memcpy(&kind, r + 8, 2);
        std::memcpy(w, r + 12, 24);
        if (seq != prevSeq + 1) {
          stop = true;
          break;
        }
        prevSeq = seq;
        if (kind != 1) continue;
        ++frames;
        FrameClock clock;
        clock.mode = static_cast<int16_t>(w[1]);
        clock.deltaOverride = step.from != 0 ? step.imposed(frame + 1) : -1.0f;
        clock.endFrame(0, FrameClock::Speech{});
        float observed;
        std::memcpy(&observed, &w[0], 4);
        if (observed == 0.0f) ++zero;
        else if (clock.mode < 1 || clock.mode > 4 || observed != clock.deltaTime) ++wrong;
      }
      if (n == 0) break;
    }
  }
  MESSAGE(files << " traces, " << frames << " frames, " << zero << " at dt = 0 (gameplay suspended)");
  CHECK(wrong == 0);
  CHECK(frames > 0);
}
