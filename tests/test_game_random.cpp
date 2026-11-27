#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "core/game_random.h"
#include "core/trace_writer.h"
#include "vm/tag_interpreter.h"

using namespace omikron;
using namespace omikron::vm;

TEST_CASE("Random: MsvcrtRandom reproduces the MSVCRT rand() sequence") {
  // Well-known MSVCRT values without srand (seed 1).
  MsvcrtRandom r;
  const int expected[] = {41, 18467, 6334, 26500, 19169, 15724, 11478, 29358, 26962, 24464};
  for (int v : expected) CHECK(r.next() == v);
  r.seed(1);
  CHECK(r.next() == 41);
  for (int i = 0; i < 10000; ++i) {
    const int v = r.next();
    CHECK(v >= 0);
    CHECK(v <= 32767);
  }
}

TEST_CASE("Random: GameRandom forced seed, srand and first rand") {
  GameRandom natural;
  CHECK(natural.rand(0x401000) == 41);  // seed 1 without srand

  GameRandom test(12345u);
  MsvcrtRandom ref;
  ref.seed(12345);
  CHECK(test.rand(0x401000) == ref.next());  // forced seed from the first rand()
  test.srand(100006);                        // the original argument is ignored in test mode
  ref.seed(12345);
  CHECK(test.rand(0x401000) == ref.next());

  GameRandom faithful;
  faithful.srand(777);
  ref.seed(777);
  CHECK(faithful.rand(0x401000) == ref.next());
}

TEST_CASE("Random: GameRandom traces srand and rand events") {
  const std::string path = (std::filesystem::temp_directory_path() / "omikron_test_rand.bin").string();
  {
    auto w = TraceWriter::create(path);
    REQUIRE(w.ok());
    GameRandom random(12345u);
    random.setTrace(&w.value());
    random.srand(100006);
    random.rand(0x446e5f);
  }
  std::ifstream in(path, std::ios::binary);
  std::vector<char> all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  in.close();  // Windows refuses to delete a file that is still open
  REQUIRE(all.size() == kTraceHeaderSize + 2 * kTraceRecordSize);
  auto word = [&](size_t record, size_t index) {
    uint32_t v;
    std::memcpy(&v, &all[kTraceHeaderSize + record * kTraceRecordSize + 12 + 4 * index], 4);
    return v;
  };
  auto kind = [&](size_t record) {
    uint16_t v;
    std::memcpy(&v, &all[kTraceHeaderSize + record * kTraceRecordSize + 8], 2);
    return v;
  };
  CHECK(kind(0) == 2);
  CHECK(word(0, 0) == 100006);  // original argument
  CHECK(word(0, 1) == 12345);   // seed used
  CHECK(kind(1) == 3);
  MsvcrtRandom ref;
  ref.seed(12345);
  CHECK(word(1, 0) == static_cast<uint32_t>(ref.next()));
  CHECK(word(1, 1) == 0x446e5f);
  std::filesystem::remove(path);
}

TEST_CASE("Random: PickRandomValueNotEqual differs from the previous pick, within [min, max]") {
  GameRandom random(12345u);
  int32_t last = 0, value = 0;

  SUBCASE("min == max returns the bound without drawing") {
    REQUIRE(pickRandomValueNotEqual(random, last, 7, 7, value));
    CHECK(value == 7);
    CHECK(last == 7);
  }
  SUBCASE("two values alternate") {
    int32_t previous = -1;
    for (int i = 0; i < 50; ++i) {
      REQUIRE(pickRandomValueNotEqual(random, last, 3, 4, value));
      CHECK((value == 3 || value == 4));
      if (i > 0) CHECK(value != previous);
      previous = value;
    }
  }
  SUBCASE("range of 10 values") {
    for (int i = 0; i < 200; ++i) {
      const int32_t before = last;
      REQUIRE(pickRandomValueNotEqual(random, last, -5, 4, value));
      CHECK(value >= -5);
      CHECK(value <= 4);
      CHECK(value != before);
    }
  }
  SUBCASE("same sequence as rand() % size + min") {
    GameRandom a(12345u), b(12345u);
    int32_t lastA = 1000;  // outside the range: no constraint
    int32_t v = 0;
    REQUIRE(pickRandomValueNotEqual(a, lastA, 10, 19, v));
    CHECK(v == b.rand(0) % 10 + 10);
  }
  SUBCASE("cases where the original crashes or never ends") {
    CHECK_FALSE(pickRandomValueNotEqual(random, last, 5, 4, value));  // zero divisor
    last = 5;
    CHECK_FALSE(pickRandomValueNotEqual(random, last, 5, 3, value));  // divisor -1: always min, already picked
  }
}

namespace {

struct RandHost : TagHost {
  std::map<int32_t, int32_t> vars;
  Result<int32_t> getVariable(int32_t i) override { return vars[i]; }
  bool setVariable(int32_t i, int32_t v) override {
    vars[i] = v;
    return true;
  }
};

}  // namespace

TEST_CASE("Random: opcode 0x78 writes a random pick to a variable") {
  RandHost host;
  GameRandom random(12345u);
  TagVm vm(host);
  vm.setRandom(&random);
  static const std::vector<uint8_t> code = {0x78, 10, 0, 19, 0, 0x2A, 0, 0x78, 10, 0, 19, 0, 0x2B, 0, 0x03};
  TagContext ctx;
  ctx.code = code;
  ctx.state = kTagStateRunning;
  REQUIRE(vm.run(ctx).ok());
  GameRandom ref(12345u);
  const int32_t first = ref.rand(0) % 10 + 10;
  CHECK(host.vars[0x2A] == first);
  CHECK(host.vars[0x2B] >= 10);
  CHECK(host.vars[0x2B] <= 19);
  CHECK(host.vars[0x2B] != first);  // differs from the previous pick
  CHECK(vm.lastRandomPick == host.vars[0x2B]);

  SUBCASE("resume pass draws nothing") {
    TagVm vm2(host);
    vm2.setRandom(&random);
    TagContext c2;
    c2.code = code;
    c2.state = kTagStateRunning;
    host.vars.clear();
    REQUIRE(vm2.step(c2, TagPass::Resume).ok());
    CHECK(host.vars.empty());
  }
  SUBCASE("fails without a random stream") {
    TagVm vm3(host);
    TagContext c3;
    c3.code = code;
    c3.state = kTagStateRunning;
    CHECK_FALSE(vm3.step(c3).ok());
  }
}

// All reference traces: per thread, `rand` values follow the MSVCRT generator from the forced seed, reset by each `srand`;
// 0x78 picks come from the `PickRandomValueNotEqual` caller. Optional: OMIKRON_ORACLE_TRACES.
TEST_CASE("Random: rand() values of all oracle traces follow the MSVCRT generator") {
  const char* dir = std::getenv("OMIKRON_ORACLE_TRACES");
  if (!dir) {
    MESSAGE("OMIKRON_ORACLE_TRACES not set: oracle check skipped");
    return;
  }
  size_t files = 0, rands = 0, srands = 0, mismatches = 0, pickCalls = 0, threads = 0, brokenFiles = 0, pickOps = 0, pickMismatches = 0;
  for (const auto& e : std::filesystem::recursive_directory_iterator(dir)) {
    const std::string name = e.path().filename().string();
    if (!e.is_regular_file() || name.rfind("oracle_trace_", 0) != 0 || e.path().extension() != ".bin") continue;
    ++files;
    std::ifstream in(e.path(), std::ios::binary);
    char head[16];
    in.read(head, 16);
    uint32_t headerSize = 12;
    if (std::memcmp(head, "OMIKTRC2", 8) == 0) std::memcpy(&headerSize, head + 12, 4);
    in.seekg(headerSize);

    struct Thread {
      MsvcrtRandom rng;
      bool seeded = false;
    };
    std::map<uint16_t, Thread> byThread;
    uint32_t seed = 12345, prevSeq = 0;
    bool seedKnown = false;
    // Opcode 0x78 picks: bounds from the traced operands, values derived from the PickRandomValueNotEqual rand() calls.
    int32_t lastPick = 0, pickMin = 0, pickMax = 0;
    bool inPick = false, pickUsable = false;
    std::vector<int32_t> picks;
    std::vector<char> chunk(kTraceRecordSize * 8192);
    bool stop = false;
    while (in && !stop) {
      in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
      const size_t n = static_cast<size_t>(in.gcount()) / kTraceRecordSize;
      for (size_t i = 0; i < n && !stop; ++i) {
        const char* r = &chunk[i * kTraceRecordSize];
        uint32_t seq, w[6];
        uint16_t kind, tid;
        std::memcpy(&seq, r, 4);
        std::memcpy(&kind, r + 8, 2);
        std::memcpy(&tid, r + 10, 2);
        std::memcpy(w, r + 12, 24);
        if (seq != prevSeq + 1) {  // trace corrupted by a transfer: stop, like trace_dump.py
          ++brokenFiles;
          stop = true;
          break;
        }
        prevSeq = seq;
        if (kind == 2) {
          ++srands;
          if (!seedKnown) {
            seed = w[1];
            seedKnown = true;
          }
          auto& t = byThread[tid];
          t.rng.seed(w[1]);
          t.seeded = true;
        } else if (kind == 3) {
          ++rands;
          auto& t = byThread[tid];
          if (!t.seeded) {  // first rand() of the thread: the oracle seeds it
            t.rng.seed(seed);
            t.seeded = true;
          }
          if (t.rng.next() != static_cast<int>(w[0])) ++mismatches;
          if (w[1] == 0x0041d6d1 && inPick && pickUsable) {
            ++pickCalls;
            picks.push_back(static_cast<int32_t>(w[0]) % (pickMax - pickMin + 1) + pickMin);
          }
        } else if (kind == 6 && w[0] == 0x78) {  // SetTagVariableRandom: min, max, variable (16-bit words)
          const int16_t lo = static_cast<int16_t>(w[4] & 0xFFFF), hi = static_cast<int16_t>(w[4] >> 16);
          pickUsable = (lo & 0x4000) == 0 && (hi & 0x4000) == 0 && lo != hi && w[3] != 0;  // skip indirect, no-draw, stopped-context ones
          pickMin = lo;
          pickMax = hi;
          if (lo == hi && (lo & 0x4000) == 0 && w[3] != 0) lastPick = lo;
          inPick = true;
          picks.clear();
        } else if (kind == 7 && w[0] == 0x78 && inPick) {
          inPick = false;
          if (pickUsable) {
            ++pickOps;
            if (picks.empty() || picks.back() == lastPick || picks.back() < pickMin || picks.back() > pickMax) ++pickMismatches;
            for (size_t k = 0; k + 1 < picks.size(); ++k) {
              if (picks[k] != lastPick) ++pickMismatches;  // a retry happens only when the pick equals the previous one
            }
            if (!picks.empty()) lastPick = picks.back();
          }
        }
      }
      if (n == 0) break;
    }
    threads += byThread.size();
  }
  MESSAGE(files << " traces (" << brokenFiles << " corrupted, read to the break), " << rands << " rand(), " << srands << " srand(), " << threads
                << " thread streams, " << pickCalls << " PickRandomValueNotEqual rand() in " << pickOps << " 0x78 opcodes");
  CHECK(mismatches == 0);
  CHECK(pickMismatches == 0);
  CHECK(rands > 0);
}
