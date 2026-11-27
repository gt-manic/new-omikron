#include <doctest/doctest.h>

#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "core/game_random.h"
#include "game/ui_objects.h"
#include "game/ui_particles.h"

using namespace omikron;
using namespace omikron::game::ui;

namespace {

struct Lcg {  // the generator of `tools/gen_ui_text_golden.py`
  uint32_t s;
  explicit Lcg(uint32_t seed) : s(seed) {}
  uint32_t next() {
    s = s * 1103515245u + 12345u;
    return (s >> 16) & 0x7FFF;
  }
};

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == sep) {
      out.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  out.push_back(cur);
  return out;
}

}  // namespace

// Cursor sparks: the original machine code of `UpdateParticleElement` (and its four helpers) run on 48 sequences of 40 frames
// (tools/gen_particles_golden.py); the queued quads and the 0x370 emitter bytes after each frame, against the port.
TEST_CASE("Particles: cursor sparks match the original machine code") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/particles_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  size_t cases = 0;
  const int sizes[][2] = {{120, 40}, {128, 96}, {370, 20}, {60, 60}, {300, 300}, {10, 5}, {5, 40}, {1, 1}, {640, 480}, {200, 90}};
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    REQUIRE(f.size() == 9);
    const uint32_t id = static_cast<uint32_t>(std::stoul(f[0]));
    const uint32_t element = static_cast<uint32_t>(std::stoul(f[1], nullptr, 16));
    int index = -1;
    for (int k = 0; k < kElementDefCount; ++k) {
      if (kElementDefs[k].address == element) index = k;
    }
    REQUIRE(index >= 0);
    ParticleEmitter emitter;
    MsvcrtRandom crt;
    crt.seed(static_cast<uint32_t>(std::stoul(f[6])));
    ParticleEmitter::Frame frame;
    frame.red = f[2] == "1";
    frame.displayMode = std::stoi(f[3]);
    frame.alphaSupported = f[4] == "1";
    frame.timer3 = static_cast<uint8_t>(std::stoi(f[5]));
    frame.sprite = element;
    frame.r = kElementDisplay[index].colorR;
    frame.g = kElementDisplay[index].colorG;
    frame.b = kElementDisplay[index].colorB;
    frame.rand = [&] { return crt.next(); };
    Lcg rng(id * 4093 + 11);
    rng.next();  // the `rand` seed
    bool haveTarget = false;
    std::vector<uint8_t> stream;
    for (int image = 0; image < 40; ++image) {
      if (!haveTarget || rng.next() % 9 == 0) {
        const int* size = sizes[rng.next() % 10];
        frame.w = size[0];
        frame.h = size[1];
        frame.x = static_cast<int>(rng.next() % 600 + 10);
        frame.y = static_cast<int>(rng.next() % 440 + 10);
        haveTarget = true;
      }
      const auto append32 = [&](int32_t v) {
        for (int k = 0; k < 4; ++k) stream.push_back(static_cast<uint8_t>(static_cast<uint32_t>(v) >> (8 * k)));
      };
      for (const render::Ui2dQuad& q : emitter.update(frame)) {
        stream.push_back('Q');
        for (int k : {0, 1, 2, 3}) {
          append32(q.v[static_cast<size_t>(k)].x);
          append32(q.v[static_cast<size_t>(k)].y);
        }
        append32(static_cast<int32_t>(q.v[0].color));
        append32(static_cast<int32_t>(q.flags));
        append32(8);  // the priority of `Queue2DQuadCommand(&quad, 4, 8)`
      }
      const std::vector<uint8_t> state = emitter.dump();
      stream.insert(stream.end(), state.begin(), state.end());
    }
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint8_t b : stream) h = (h ^ b) * 0x100000001B3ull;
    char hex[32];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h));
    CHECK_MESSAGE(f[7] == hex, "case " << id << ": quads or emitter state differ");
    CHECK_MESSAGE(stream.size() == std::stoull(f[8]), "case " << id << ": " << stream.size() << " bytes");
    ++cases;
  }
  CHECK(cases == 48);
}
