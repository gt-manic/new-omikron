#include "formats/scene_effects.h"

#include <algorithm>
#include <cstring>

#include "core/orig_addr.h"

namespace omikron::formats {

namespace {

constexpr uint32_t kMagic = 0x56302e35;  // "5.0V"

template <class T>
T rd(const uint8_t* p) {
  T v;
  std::memcpy(&v, p, sizeof(T));
  return v;
}

std::string text(const uint8_t* p, size_t max) {
  size_t n = 0;
  while (n < max && p[n] != 0) ++n;
  return std::string(reinterpret_cast<const char*>(p), n);
}

}  // namespace

SfxSlot parseSfxSlot(const uint8_t* s) {
  SfxSlot slot;
  slot.id = rd<int32_t>(s);
  slot.soundId = rd<int32_t>(s + 4);
  slot.spriteId = rd<int32_t>(s + 8);
  slot.flags = rd<uint32_t>(s + 0xC);
  for (int k = 0; k < 3; ++k) slot.direction[static_cast<size_t>(k)] = rd<float>(s + 0x10 + 4 * k);
  slot.acceleration = rd<float>(s + 0x1C);
  slot.lifetime = rd<float>(s + 0x20);
  slot.soundDelay = rd<float>(s + 0x24);
  slot.spawnDelay = rd<float>(s + 0x28);
  slot.unknown2C = rd<float>(s + 0x2C);
  slot.colorStart = rd<uint32_t>(s + 0x30);
  slot.colorEnd = rd<uint32_t>(s + 0x34);
  slot.size = rd<float>(s + 0x38);
  slot.cone = rd<float>(s + 0x3C);
  slot.rollSpeed = rd<float>(s + 0x40);
  slot.count = rd<int16_t>(s + 0x44);
  slot.name = text(s + 0x46, 8);
  slot.blend = static_cast<int8_t>(s[0x4E]);
  return slot;
}

// Field meanings come from `SpawnObjectEffect`, `Update3DSoundEmitters`, `UpdateActiveScenePaths`, `ActivatePathRuntimeState`
// and `SeekPathPositionByDistance`.
Result<SceneEffects> parseSceneEffects(std::span<const uint8_t> file) {
  ORIG_ADDR(0x0044f630);  // LoadEffectFile
  const size_t size = file.size();
  if (size < 8 || rd<uint32_t>(file.data()) != kMagic) return fail("SFX: unexpected magic");
  SceneEffects out;
  out.animationDescriptors = file[4];
  size_t p = 8 + size_t{40} * out.animationDescriptors;  // animation record count (one byte in a dword)
  if (p + 4 > size) return fail("SFX: animation descriptors out of file");
  out.animationRecords = file[p];
  if (p + 4 + size_t{0x2C} * out.animationRecords > size) return fail("SFX: animation records out of file");
  for (size_t i = 0; i < out.animationRecords; ++i) {
    const uint8_t* r = file.data() + p + 4 + i * 0x2C;
    SfxAnimRecord rec;
    rec.id = rd<int32_t>(r);
    rec.animationId = rd<int16_t>(r + 4);
    rec.flags = rd<uint32_t>(r + 8);
    rec.effect1 = rd<int32_t>(r + 0xC);
    rec.start1 = rd<float>(r + 0x10);
    rec.end1 = rd<float>(r + 0x14);
    rec.handle1 = rd<int32_t>(r + 0x18);
    rec.effect2 = rd<int32_t>(r + 0x1C);
    rec.start2 = rd<float>(r + 0x20);
    rec.end2 = rd<float>(r + 0x24);
    rec.handle2 = rd<int32_t>(r + 0x28);
    out.animRecords.push_back(rec);
  }
  p += 4 + size_t{0x2C} * out.animationRecords;
  if (p + 4 > size) return fail("SFX: animation records out of file");
  const size_t slotCount = file[p];
  p += 4;
  if (p + slotCount * 0x50 > size) return fail("SFX: slots out of file");
  for (size_t i = 0; i < slotCount; ++i) out.slots.push_back(parseSfxSlot(file.data() + p + i * 0x50));
  // The slot after the table (see `SceneEffects::overflowSlot`). `LoadFileToMemory` allocates the exact size, so past the
  // end of the file it is heap: zeros here.
  {
    const size_t tail = p + slotCount * 0x50;
    out.overflowFileBytes = tail < size ? std::min<size_t>(0x50, size - tail) : 0;
    if (out.overflowFileBytes != 0) std::memcpy(out.overflowBytes.data(), file.data() + tail, out.overflowFileBytes);
    out.overflowSlot = parseSfxSlot(out.overflowBytes.data());
  }
  p += slotCount * 0x50;
  if (p + 4 > size) return fail("SFX: sound emitter table out of file");
  const size_t emitterCount = file[p];
  p += 4;
  if (p + emitterCount * 0x10 > size) return fail("SFX: sound emitters out of file");
  for (size_t i = 0; i < emitterCount; ++i) {
    const uint8_t* e = file.data() + p + i * 0x10;
    out.soundEmitters.push_back({rd<int32_t>(e), rd<uint32_t>(e + 4), rd<float>(e + 8), rd<float>(e + 12)});
  }
  p += emitterCount * 0x10;
  if (p >= size) return out;  // no paths (`(int)pbVar8 - (int)param_1 < g_dwEffectFileSize` false)
  const size_t pathCount = file[p];
  p += 4;
  if (p + pathCount * 0x4C > size) return fail("SFX: paths out of file");
  for (size_t i = 0; i < pathCount; ++i) {
    const uint8_t* e = file.data() + p + i * 0x4C;
    SfxPath path;
    path.id = rd<int32_t>(e);
    path.name = text(e + 4, 4);
    path.objectSet = rd<int32_t>(e + 8);
    path.objectId = rd<int32_t>(e + 0xC);
    path.groupId = rd<int32_t>(e + 0x10);
    path.parentType = rd<int32_t>(e + 0x28);
    path.parentId = rd<int32_t>(e + 0x2C);
    path.effect = rd<int32_t>(e + 0x34);
    path.delay = rd<float>(e + 0x38);
    path.time = rd<float>(e + 0x3C);
    path.maxPasses = rd<int32_t>(e + 0x40);
    path.pass = rd<int32_t>(e + 0x44);
    path.flags = rd<uint32_t>(e + 0x48);
    out.paths.push_back(std::move(path));
  }
  p += pathCount * 0x4C;
  if (p + 4 > size) return fail("SFX: node group table out of file");
  const size_t groupCount = file[p];
  p += 4;
  for (size_t g = 0; g < groupCount; ++g) {
    if (p + 0x10 > size) return fail("SFX: node group out of file");
    const uint8_t* h = file.data() + p;
    SfxNodeGroup group;
    group.id = rd<int32_t>(h);
    group.name = text(h + 4, 4);
    const int32_t count = rd<int32_t>(h + 8);
    group.totalLength = rd<float>(h + 0xC);
    if (count < 0 || p + 0x10 + static_cast<size_t>(count) * 0x24 > size) return fail("SFX: nodes out of file");
    for (int32_t k = 0; k < count; ++k) {
      const uint8_t* n = h + 0x10 + static_cast<size_t>(k) * 0x24;
      SfxNode node;
      node.index = rd<int32_t>(n);
      node.effect = rd<int32_t>(n + 4);
      for (int c = 0; c < 3; ++c) node.position[static_cast<size_t>(c)] = rd<float>(n + 8 + 4 * c);
      node.duration = rd<float>(n + 0x14);
      node.parentType = rd<int32_t>(n + 0x18);
      node.parentId = rd<int32_t>(n + 0x1C);
      group.nodes.push_back(node);
    }
    p += 0x10 + static_cast<size_t>(count) * 0x24;
    out.groups.push_back(std::move(group));
  }
  return out;
}

}  // namespace omikron::formats
