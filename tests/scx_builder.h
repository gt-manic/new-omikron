#pragma once

// Builds synthetic SCX files for tests (payload only).

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace scxtest {

using Bytes = std::vector<uint8_t>;

inline void p32(Bytes& b, uint32_t v) {
  const auto* p = reinterpret_cast<const uint8_t*>(&v);
  b.insert(b.end(), p, p + 4);
}
inline void p16(Bytes& b, uint16_t v) {
  const auto* p = reinterpret_cast<const uint8_t*>(&v);
  b.insert(b.end(), p, p + 2);
}
inline void pName(Bytes& b, const std::string& s, size_t size) {
  Bytes f(size, 0);
  std::memcpy(f.data(), s.data(), std::min(s.size(), size));
  b.insert(b.end(), f.begin(), f.end());
}
inline void put32At(Bytes& b, size_t o, uint32_t v) { std::memcpy(&b[o], &v, 4); }

struct TestObject {
  std::string name;
  int16_t id = 0;
  uint16_t flags = 0;
  uint32_t activeWord = 0;  // +0x5C
  uint32_t steps = 1, cmds = 1;
  std::string link;  // empty: no link
  std::vector<std::string> nodes;
  int32_t loop = 1;  // +0x34
};

// Minimal SCX file: the given objects, one sound, one message, an unknown tag before the end.
inline Bytes makeScx(const std::vector<TestObject>& objects, uint32_t stepParam = 0, int32_t stepNext = 0, bool unknownTag = true) {
  Bytes payload;
  // 0xDEAD0002
  p32(payload, 0xDEAD0002);
  p32(payload, static_cast<uint32_t>(objects.size()));
  for (const TestObject& o : objects) {
    Bytes h;
    p32(h, 0);
    pName(h, o.name, 0x14);
    p16(h, 0);
    p16(h, static_cast<uint16_t>(o.id));
    p16(h, 1);       // +0x1C layer
    p16(h, o.flags); // +0x1E
    p32(h, o.steps);
    p32(h, 0);
    p32(h, 0);
    p32(h, o.cmds);
    p32(h, 0);
    p32(h, static_cast<uint32_t>(o.loop));  // +0x34 loop
    p32(h, 0);
    h.resize(0x5C, 0);
    p32(h, o.activeWord);
    p32(h, 0);
    payload.insert(payload.end(), h.begin(), h.end());
  }
  p32(payload, 3);  // pool of 3 parameters
  for (uint32_t v : {10u, 20u, 30u}) p32(payload, v);
  for (const TestObject& o : objects) {
    if (o.link.empty()) {
      payload.push_back(0);
    } else {
      payload.push_back(1);
      pName(payload, o.link, 0x15);
    }
    for (uint32_t k = 0; k < o.steps; ++k) {
      p32(payload, 0x6000017);  // Wait
      p32(payload, 2);
      p32(payload, stepParam);
      p32(payload, static_cast<uint32_t>(stepNext));
      p32(payload, 0xFFFFFFFF);
      p32(payload, 0);
    }
    for (uint32_t k = 0; k < o.cmds; ++k) {
      p32(payload, 0x5000014);
      p32(payload, 4);
      p32(payload, 1);
      p32(payload, 0xFFFFFFFF);
      p32(payload, 1);
      p32(payload, 0);
    }
    p32(payload, static_cast<uint32_t>(o.nodes.size()));
    payload.resize(payload.size() + o.nodes.size() * 8, 0);
    for (const std::string& n : o.nodes) pName(payload, n, 0x15);
    p32(payload, 0);  // table 2
  }
  p32(payload, 0xDEAD0003);
  p32(payload, 1);
  pName(payload, "SND.WAV", 0x16);
  p16(payload, 0);
  p16(payload, 77);  // short id
  p32(payload, 0xDEAD0007);
  p32(payload, 1);
  pName(payload, "MESSAGE", 0x20);
  if (unknownTag) p32(payload, 0x12345678);
  p32(payload, 0xDEADFFFF);

  Bytes file;
  p32(file, 0x00DEAD00);
  p32(file, 5);
  p32(file, 8);
  p32(file, static_cast<uint32_t>(payload.size()));
  file.insert(file.end(), payload.begin(), payload.end());
  // Block area: the only sound (4-byte WAV block).
  p32(file, static_cast<uint32_t>(file.size()));
  p32(file, 4);
  p32(file, 0);
  return file;
}


}  // namespace scxtest
