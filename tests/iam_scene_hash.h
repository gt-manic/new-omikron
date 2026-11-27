#pragma once

// Canonical hashes of IAM\SCENE and IAM\AREA records, shared by the tests: same stream as
// tools/gen_iam_scene_golden.py (little-endian u32, signed integers extended to 32 bits, UTF-8 strings followed
// by a null byte).

#include <cstdint>
#include <string>
#include <vector>

#include "formats/iam_area.h"
#include "formats/iam_scene.h"

namespace iamhash {

using namespace omikron::formats;

inline uint64_t fnv(uint64_t h, const void* p, size_t n) {
  const auto* b = static_cast<const uint8_t*>(p);
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 0x100000001B3ULL;
  return h;
}

// Canonical stream of the 8 tables: same definition as tools/gen_iam_scene_golden.py.
inline std::vector<uint8_t> sceneTablesStream(const omikron::formats::Scene& sc) {
  std::vector<uint8_t> s;
  auto u32 = [&](int64_t v) {
    const uint32_t x = static_cast<uint32_t>(v);
    const auto* p = reinterpret_cast<const uint8_t*>(&x);
    s.insert(s.end(), p, p + 4);
  };
  auto str = [&](const std::string& t) {
    s.insert(s.end(), t.begin(), t.end());
    s.push_back(0);
  };
  u32(sc.entryScript);
  for (size_t n : {sc.spawns.size(), sc.placements.size(), sc.zones.size(), sc.objects.size(), sc.persos.size(),
                   sc.shortKeys.size(), sc.cameras.size(), sc.addresses.size()}) {
    u32(static_cast<int64_t>(n));
  }
  for (const SceneSpawn& e : sc.spawns) {
    u32(e.slot);
    u32(e.persoId);
    for (int32_t v : e.position) u32(v);
    u32(e.angle);
    u32(e.flagBit);
  }
  for (const ScenePlacement& e : sc.placements) {
    u32(e.slot);
    u32(e.objectId);
    for (int32_t v : e.position) u32(v);
    for (int16_t v : e.rotation) u32(v);
    u32(e.flagsIndex);
  }
  for (const SceneZone& z : sc.zones) {
    for (uint32_t v : z.scriptMode) u32(v);
    for (const auto& corner : z.corners) {
      for (int32_t v : corner) u32(v);
    }
    u32(z.facingAngle);
    u32(z.facingWidth);
    u32(z.tag);
    u32(z.reserved);
  }
  for (const SceneObjectDef& o : sc.objects) {
    for (uint16_t v : {o.id, o.type, o.flags, o.statId, o.effectAmount, o.value, o.quantity}) u32(v);
    str(o.name);
  }
  for (const ScenePerso& p : sc.persos) {
    u32(p.signsOffset);
    u32(p.interestsOffset);
    if (p.signsOffset) {
      str(p.signs);
    } else {
      s.push_back(0);
    }
    if (p.interestsOffset) {
      str(p.interests);
    } else {
      s.push_back(0);
    }
    str(p.name);
    str(p.job);
    for (const std::string& b : p.controlBank) str(b);
    str(p.sex);
    str(p.eyes);
    str(p.bloodType);
    str(p.height);
    str(p.weight);
    str(p.model);
    u32(p.runtimeSlot);
    u32(p.id);
    s.insert(s.end(), p.raw.begin(), p.raw.end());
  }
  for (const SceneShortKey& k : sc.shortKeys) {
    for (int32_t v : k.position) u32(v);
    u32(k.angle);
    u32(k.addressId);
  }
  for (const CameraRecord& c : sc.cameras) {
    for (int32_t v : c.position) u32(v);
    for (int32_t v : c.target) u32(v);
    for (int32_t v : c.rawPosition) u32(v);
    for (int32_t v : c.rawTarget) u32(v);
    for (int64_t v : {int64_t{c.tag}, int64_t{c.mode}, int64_t{c.roll}, int64_t{c.fov}, int64_t{c.rawRoll},
                      int64_t{c.rawFov}, int64_t{c.aimBindMode}, int64_t{c.pivotBindMode},
                      int64_t{c.aimSmoothing}, int64_t{c.positionSmoothing}, int64_t{c.angleSmoothing},
                      int64_t{c.reserved}}) {
      u32(v);
    }
  }
  for (const SceneAddress& a : sc.addresses) {
    u32(a.scriptOffset);
    u32(a.group);
  }
  return s;
}


inline void appendU32(std::vector<uint8_t>& s, int64_t v) {
  const uint32_t x = static_cast<uint32_t>(v);
  const auto* p = reinterpret_cast<const uint8_t*>(&x);
  s.insert(s.end(), p, p + 4);
}

inline void appendText(std::vector<uint8_t>& s, const std::string& t) {
  s.insert(s.end(), t.begin(), t.end());
  s.push_back(0);
}

inline uint64_t sceneHash(const Scene& sc) {
  std::vector<uint8_t> s = sceneTablesStream(sc);
  s.insert(s.end(), sc.record.begin(), sc.record.end());
  return fnv(0xCBF29CE484222325ULL, s.data(), s.size());
}

// Area: the 8 tables, then the header fields, then the record.
inline uint64_t areaHash(const Area& a) {
  std::vector<uint8_t> s = sceneTablesStream(a);
  for (int16_t v : a.shopStock) appendU32(s, v);
  for (const std::string* t : {&a.decor, &a.effects, &a.map2d, &a.paths, &a.animBank, &a.sky}) appendText(s, *t);
  appendU32(s, a.music);
  for (uint32_t c : a.dayColors) appendU32(s, c);
  appendU32(s, a.clipDistance);
  appendU32(s, a.pshBank);
  appendU32(s, a.fshBank);
  appendU32(s, a.slideBank);
  appendU32(s, a.motorBank);
  appendU32(s, a.renderMode);
  appendU32(s, a.renderByte);
  s.insert(s.end(), a.record.begin(), a.record.end());
  return fnv(0xCBF29CE484222325ULL, s.data(), s.size());
}

}  // namespace iamhash
