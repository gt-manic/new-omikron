#include "formats/iam_global.h"

#include <cstring>
#include <string>

#include "core/orig_addr.h"
#include "core/text.h"

namespace omikron::formats {

namespace {

constexpr size_t kScriptSize = 8;
constexpr size_t kPairSize = 8;
constexpr size_t kDestinationSize = 0x24;

bool fits(size_t size, uint64_t offset, uint64_t count, uint64_t stride) {
  return offset + count * stride <= size;
}

}  // namespace

Result<Global> parseGlobal(std::span<const uint8_t> file) {
  ORIG_ADDR(0x0040de60);  // LoadGlobalGameData

  if (file.size() < kGlobalHeaderSize) return fail("GLOBAL: file too short");
  auto u32At = [&](size_t o) {
    uint32_t v;
    std::memcpy(&v, file.data() + o, 4);
    return v;
  };
  auto i16At = [&](size_t o) {
    int16_t v;
    std::memcpy(&v, file.data() + o, 2);
    return v;
  };

  const uint32_t scriptsAt = u32At(0x08), pairsAt = u32At(0x0C), destinationsAt = u32At(0x10),
                 camerasAt = u32At(0x14);
  const int16_t scriptCount = i16At(0x18), pairCount = i16At(0x1A), destinationCount = i16At(0x1C),
                cameraCount = i16At(0x1E);
  if (scriptCount < 0 || pairCount < 0 || destinationCount < 0 || cameraCount < 0) {
    return fail("GLOBAL: negative count");
  }
  if (!fits(file.size(), scriptsAt, scriptCount, kScriptSize) ||
      !fits(file.size(), pairsAt, pairCount, kPairSize) ||
      !fits(file.size(), destinationsAt, destinationCount, kDestinationSize) ||
      !fits(file.size(), camerasAt, cameraCount, kCameraRecordSize)) {
    return fail("GLOBAL: table extends past end of file");
  }

  Global g;
  g.record.assign(file.begin(), file.end());
  g.signature[0] = u32At(0x00);
  g.signature[1] = u32At(0x04);

  g.scripts.resize(static_cast<size_t>(scriptCount));
  for (size_t i = 0; i < g.scripts.size(); ++i) {
    const size_t o = scriptsAt + i * kScriptSize;
    g.scripts[i].scriptOffset = u32At(o);
    g.scripts[i].type = i16At(o + 4);
    g.scripts[i].padding = i16At(o + 6);
    if (g.scripts[i].scriptOffset >= file.size()) {
      return fail("GLOBAL: script " + std::to_string(i) + " outside the file");
    }
  }

  g.pairs.resize(static_cast<size_t>(pairCount));
  for (size_t i = 0; i < g.pairs.size(); ++i) {
    const size_t o = pairsAt + i * kPairSize;
    GlobalPair& p = g.pairs[i];
    p.idA = i16At(o);
    p.idB = i16At(o + 2);
    p.result = i16At(o + 4);
    p.rawState = i16At(o + 6);
    p.state = p.rawState != 0 ? 1 : 0;  // the 8 on disk becomes 1 in memory
  }

  g.destinations.resize(static_cast<size_t>(destinationCount));
  for (size_t i = 0; i < g.destinations.size(); ++i) {
    const size_t o = destinationsAt + i * kDestinationSize;
    g.destinations[i].address = i16At(o);
    g.destinations[i].area = i16At(o + 2);
    g.destinations[i].label = fixedFieldToUtf8(reinterpret_cast<const char*>(file.data()) + o + 4, 0x20);
    g.destinations[i].labelRaw.assign(reinterpret_cast<const char*>(file.data()) + o + 4, strnlen(reinterpret_cast<const char*>(file.data()) + o + 4, 0x20));
  }

  g.cameras.resize(static_cast<size_t>(cameraCount));
  for (size_t i = 0; i < g.cameras.size(); ++i) {
    auto camera = parseCameraRecord(file.subspan(camerasAt + i * kCameraRecordSize, kCameraRecordSize));
    if (!camera) return fail(camera.error());
    g.cameras[i] = camera.value();
  }

  std::memcpy(g.objectIds.data(), file.data() + 0x20, sizeof(int16_t) * 16);
  g.specialObject = i16At(0x40);
  std::memcpy(g.messageObjects.data(), file.data() + 0x42, sizeof(int16_t) * 3);
  g.adviceVariable = i16At(0x48);
  std::memcpy(g.reserved.data(), file.data() + 0x4A, 6);
  return g;
}

}  // namespace omikron::formats
