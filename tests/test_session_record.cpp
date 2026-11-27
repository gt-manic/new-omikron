#include <doctest/doctest.h>

#include <bit>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

#include "core/game_files.h"
#include "core/session_record.h"
#include "game/game_session.h"

using namespace omikron;
namespace fs = std::filesystem;

namespace {

struct TempDirectory {
  fs::path path = fs::temp_directory_path() / "new-omikron-test-session-record";
  TempDirectory() { fs::remove_all(path); }
  ~TempDirectory() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

const RecordHeader kHeader{"essai", true, false, 3403639, 3403639, 12};

}  // namespace

TEST_CASE("Recording: inputs, digests and header read back") {
  TempDirectory dir;
  CHECK_FALSE(SessionRecording::isRecording(dir.path));
  RecordedFrame a, b, c;
  a.delta = 0.99f;
  a.timeMs = 3403700;
  a.polledInput = 0x21;
  a.polledDevices = 0x8021;
  b.escape = true;
  b.mouseX = -70000;  // larger than a 16-bit word
  b.mouseY = 3;
  b.characters = {'T', static_cast<char>(0xE9), '\b'};
  b.buttons = {{1, 0x39}, {4, 0x33}};
  c.startButton = true;
  c.delta = 3.0f;
  c.timeMs = 4000000;
  const FrameDigest digest{0xDEADBEEF, 118, {1, 2, 3, 4}};
  {
    auto recorder = SessionRecorder::create(dir.path, kHeader);
    REQUIRE(recorder.ok());
    recorder.value().beginFrame(1, a);
    recorder.value().endFrame(digest);
    recorder.value().beginFrame(2, b);
    recorder.value().endFrame({});
    recorder.value().beginFrame(3, c);  // the frame crashes: no digest
    CHECK(recorder.value().ok());
    CHECK(recorder.value().frames() == 3);
    // Already on disk while the recorder is still open.
    auto early = SessionRecording::load(dir.path);
    REQUIRE(early.ok());
    CHECK(early.value().lastFrame() == 3);
  }
  CHECK(SessionRecording::isRecording(dir.path));
  CHECK_FALSE(SessionRecorder::create(dir.path, kHeader).ok());  // no overwrite
  auto loaded = SessionRecording::load(dir.path);
  REQUIRE(loaded.ok());
  const SessionRecording& r = loaded.value();
  CHECK(r.header() == kHeader);
  CHECK(r.frame(1) == a);
  CHECK(r.frame(2) == b);
  CHECK(r.frame(3) == c);
  CHECK(r.digest(1) == digest);
  CHECK(r.digest(2) == FrameDigest{});
  CHECK_FALSE(r.digest(3).has_value());
  CHECK_FALSE(r.digest(4).has_value());
  // Past the end: no more input, time keeps going.
  const RecordedFrame after = r.frame(6);
  CHECK(after.delta == 1.0f);
  CHECK(after.polledInput == 0);
  CHECK(after.timeMs == 4000100);
}

TEST_CASE("Recording: truncated or foreign file") {
  TempDirectory dir;
  CHECK_FALSE(SessionRecording::load(dir.path).ok());
  {
    auto recorder = SessionRecorder::create(dir.path, kHeader);
    REQUIRE(recorder.ok());
    for (uint32_t n = 1; n <= 10; ++n) {
      recorder.value().beginFrame(n, {});
      recorder.value().endFrame({});
    }
  }
  const fs::path trace = dir.path / SessionRecorder::kTraceName;
  fs::resize_file(trace, fs::file_size(trace) - kTraceRecordSize - 7);  // frame 10's digest and part of its frame record
  auto cut = SessionRecording::load(dir.path);
  REQUIRE(cut.ok());
  CHECK(cut.value().lastFrame() == 9);
  // An engine trace that is not a recording.
  fs::remove(trace);
  REQUIRE(TraceWriter::create(trace).ok());
  CHECK_FALSE(SessionRecording::load(dir.path).ok());
}

namespace {

FrameDigest digestOf(game::GameSession& s) {
  FrameDigest d;
  d.random = s.random().state();
  if (!s.graph().chain().empty()) d.area = static_cast<uint32_t>(s.graph().chain().front());
  if (const game::Perso* p = s.persos().player()) d.player = {std::bit_cast<uint32_t>(p->position[0]), std::bit_cast<uint32_t>(p->position[1]), std::bit_cast<uint32_t>(p->position[2]), std::bit_cast<uint32_t>(p->yaw)};
  return d;
}

std::unique_ptr<game::GameSession> startSession(const GameFiles& files, const fs::path& save, const RecordHeader& header) {
  auto created = game::GameSession::create(files);
  if (!created.ok()) return nullptr;
  auto session = std::move(created.value());
  session->setSaveFile(save);
  session->random().setSeedOverride(header.seed);
  session->world().elapsedMs = header.startTimeMs;
  session->start();
  return session;
}

FrameDigest runFrame(game::GameSession& s, const RecordedFrame& f, bool& loaded) {
  if (!loaded) loaded = s.loadSlotFromStartMenu(kHeader.slot);
  s.characterHost().inputs.assign(16, f.polledDevices);
  s.characterHost().mouse.clear();
  if (f.mouseX != 0 || f.mouseY != 0) s.characterHost().mouse.emplace_back(f.mouseX, f.mouseY);
  s.characters().globals.polledInput = f.polledInput;
  s.setEscapeKey(f.escape);
  s.setStartButton(f.startButton);
  s.world().elapsedMs = f.timeMs;
  s.frame(f.delta);
  return digestOf(s);
}

}  // namespace

// A game (street walk, pause) at measured `dt`, recorded, read back from disk and replayed: every frame matches.
TEST_CASE("Recording: a variable-dt game replays identically") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  const char* traces = std::getenv("OMIKRON_ORACLE_TRACES");
  if (gameDir == nullptr || traces == nullptr || !fs::exists(fs::path(traces) / "Session 5/GAMES")) {
    MESSAGE("OMIKRON_GAME_DIR or OMIKRON_ORACLE_TRACES (Session 5/GAMES) not set: test skipped");
    return;
  }
  const GameFiles files{fs::path(gameDir)};
  const fs::path save = fs::path(traces) / "Session 5/GAMES";
  constexpr uint32_t kFrames = 900;
  TempDirectory dir;
  float travelled = 0;
  uint32_t paused = 0;
  {
    auto recorder = SessionRecorder::create(dir.path, kHeader);
    REQUIRE(recorder.ok());
    auto session = startSession(files, save, kHeader);
    REQUIRE(session);
    bool loaded = false;
    uint32_t now = kHeader.startTimeMs;
    FrameDigest previous;
    for (uint32_t n = 1; n <= kFrames; ++n) {
      RecordedFrame f;
      const uint32_t frameMs = 20 + (n * 7919u) % 41;  // 20 to 60 ms
      f.delta = static_cast<float>(frameMs) * 0.03f;
      f.timeMs = now += frameMs;
      f.polledInput = n > 350 && n < 650 ? (n % 100 < 30 ? 0x5u : 0x4u) : 0u;  // walk forward, turning at times
      f.polledDevices = f.polledInput;
      f.escape = n == 700;
      if (n == 760) f.polledInput = f.polledDevices = 0x10;  // "Resume"
      recorder.value().beginFrame(n, f);
      const FrameDigest d = runFrame(*session, f, loaded);
      recorder.value().endFrame(d);
      if (session->lastFrameDelta() == 0.0f) ++paused;
      if (n > 400 && n < 650) travelled += std::abs(std::bit_cast<float>(d.player[0]) - std::bit_cast<float>(previous.player[0])) + std::abs(std::bit_cast<float>(d.player[2]) - std::bit_cast<float>(previous.player[2]));
      previous = d;
    }
    REQUIRE(loaded);
    CHECK(previous.random != 1);
  }
  CHECK(travelled > 100.0f);  // the player walked
  CHECK(paused > 10);         // and the game was paused
  auto loadedRecording = SessionRecording::load(dir.path);
  REQUIRE(loadedRecording.ok());
  const SessionRecording& r = loadedRecording.value();
  REQUIRE(r.lastFrame() == kFrames);
  const auto firstDifference = [&](const RecordHeader& header, float deltaScale) {
    auto session = startSession(files, save, header);
    bool loaded = false;
    for (uint32_t n = 1; n <= kFrames; ++n) {
      RecordedFrame f = r.frame(n);
      f.delta *= deltaScale;
      if (runFrame(*session, f, loaded) != r.digest(n)) return n;
    }
    return 0u;
  };
  CHECK(firstDifference(r.header(), 1.0f) == 0);
  // The digest notices another seed and another `dt`.
  RecordHeader otherSeed = r.header();
  otherSeed.seed ^= 1;
  CHECK(firstDifference(otherSeed, 1.0f) != 0);
  CHECK(firstDifference(r.header(), 1.01f) != 0);
}
