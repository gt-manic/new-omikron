#include "formats/animation.h"

#include <algorithm>
#include <cstring>
#include <set>

#include "core/orig_addr.h"
#include "core/text.h"

namespace omikron::formats {

namespace {

constexpr size_t kTrackSize = 0x28;
constexpr size_t kBankHeaderSize = 8;
constexpr size_t kAniClassSize = 0x18;
constexpr size_t kAniAnimationSize = 0x24;
constexpr uint32_t kAniMagic = 0x56302E33;  // "3.0V"

template <class T>
T rd(const uint8_t* p) {
  T v;
  std::memcpy(&v, p, sizeof v);
  return v;
}

}  // namespace

const AnimTrack* AnimBank::findTrack(uint32_t trackId) const {
  ORIG_ADDR(0x00470fe0);  // FindObjectAnimationTrack
  // The g_nAnimationTrackIdOffset offset is 0 unless `RenderObjectInstances` sets it; not ported.
  for (const AnimTrack& t : tracks)
    if (t.trackId == trackId) return &t;
  return nullptr;
}

Vec3 AnimTrack::positionKey(long k) const {
  if (k >= 0 && static_cast<size_t>(k) < positionKeys.size()) return positionKeys[static_cast<size_t>(k)];
  if (k < 0 || !buffer) return {0, 0, 0};
  const size_t at = positionStart + static_cast<size_t>(k) * sizeof(Vec3);
  if (at > buffer->size() || buffer->size() - at < sizeof(Vec3)) return {0, 0, 0};
  Vec3 v;
  std::memcpy(v.data(), buffer->data() + at, sizeof v);
  return v;
}

// The original copies the header into a slot and adds the bank base to each track's non-zero +0x1C and +0x24 fields;
// here the offsets are followed as they are.
// Deviation: the original bounds nothing (keys are read through pointers); a bank whose keys overflow is rejected.
Result<AnimBank> parseAnimBank(std::span<const uint8_t> file, size_t offset, std::shared_ptr<const std::vector<uint8_t>> buffer) {
  ORIG_ADDR(0x0046e5f0);  // RegisterEffectBankPointerTable (reading part)
  if (offset > file.size() || file.size() - offset < kBankHeaderSize) return fail("Animation bank: truncated header");
  const std::span<const uint8_t> bank = file.subspan(offset);

  AnimBank result;
  result.frameCount = rd<uint32_t>(bank.data());
  const uint32_t nodeCount = rd<uint32_t>(bank.data() + 4);
  if (nodeCount > (bank.size() - kBankHeaderSize) / kTrackSize) return fail("Animation bank: truncated track table");
  result.extent = kBankHeaderSize + static_cast<size_t>(nodeCount) * kTrackSize;
  result.tracks.reserve(nodeCount);

  for (uint32_t i = 0; i < nodeCount; ++i) {
    const uint8_t* e = bank.data() + kBankHeaderSize + static_cast<size_t>(i) * kTrackSize;
    const std::string where = "Animation bank: track " + std::to_string(i) + ": ";
    AnimTrack t;
    t.trackId = rd<uint32_t>(e);
    t.name = fixedFieldToUtf8(reinterpret_cast<const char*>(e + 4), 0x14);
    const uint32_t posCount = rd<uint32_t>(e + 0x18), posOffset = rd<uint32_t>(e + 0x1C);
    const uint32_t rotCount = rd<uint32_t>(e + 0x20), rotOffset = rd<uint32_t>(e + 0x24);

    if (posOffset != 0) {
      const size_t bytes = static_cast<size_t>(posCount) * sizeof(Vec3);
      if (posOffset > bank.size() || bank.size() - posOffset < bytes) return fail(where + "translation keys outside the bank");
      t.positionKeys.resize(posCount);
      if (bytes != 0) std::memcpy(t.positionKeys.data(), bank.data() + posOffset, bytes);
      if (buffer) {
        t.buffer = buffer;
        t.positionStart = offset + posOffset;
      }
      result.extent = std::max(result.extent, posOffset + bytes);
    }
    if (rotOffset != 0) {
      const size_t bytes = static_cast<size_t>(rotCount) * sizeof(Quat);
      if (rotOffset > bank.size() || bank.size() - rotOffset < bytes) return fail(where + "rotation keys outside the bank");
      t.rotationKeys.resize(rotCount);
      if (bytes != 0) std::memcpy(t.rotationKeys.data(), bank.data() + rotOffset, bytes);
      result.extent = std::max(result.extent, rotOffset + bytes);
    }
    result.tracks.push_back(std::move(t));
  }
  return result;
}

// Deviation: the original's size check (`size >= count * 0x28 + 4`) is four bytes short, the track table starts at +8;
// `parseAnimBank` requires the full 8-byte header.
Result<AnimBank> parse3da(std::span<const uint8_t> file) {
  ORIG_ADDR(0x0046e690);  // Load3DAnimationBank
  return parseAnimBank(file, 0);
}

const AniAnimation* AniClass::findById(uint32_t wanted) const {
  ORIG_ADDR(0x00434630);  // GetPersoEntryById
  if (wanted == 0) return nullptr;
  for (const AniAnimation& a : animations)
    if (a.id == wanted) return &a;
  return nullptr;
}

std::vector<const AniAnimation*> AniClass::findByKind(uint32_t wanted) const {
  ORIG_ADDR(0x004345e0);  // GetRandomEntryByType (enumeration only; the draw comes from `GameRandom`)
  std::vector<const AniAnimation*> found;
  for (const AniAnimation& a : animations)
    if (a.kind == wanted) found.push_back(&a);
  return found;
}

const AniClass* AniFile::findClass(uint32_t wanted) const {
  ORIG_ADDR(0x00434530);  // GetPersoBankEntry
  for (const AniClass& c : classes)
    if (c.id == wanted) return &c;
  return nullptr;
}

// The original checks the magic, then relocates each pointer (base + offset) along the linked lists and registers each
// animation's bank.
// Deviation: the original detects neither cycles nor overflows; a looping list or one leaving the file fails here.
// A null bank offset is not registered (the original would read the file start; never happens in the data).
Result<AniFile> parseAni(std::span<const uint8_t> file) {
  ORIG_ADDR(0x00434010);  // LoadAnimationBank
  if (file.size() < 8 || rd<uint32_t>(file.data()) != kAniMagic) return fail("ANI: missing \"3.0V\" magic");
  const uint32_t classCount = rd<uint32_t>(file.data() + 4);
  if (classCount > (file.size() - 8) / kAniClassSize) return fail("ANI: truncated class table");

  AniFile result;
  result.classes.reserve(classCount);
  for (uint32_t c = 0; c < classCount; ++c) {
    const uint8_t* e = file.data() + 8 + static_cast<size_t>(c) * kAniClassSize;
    AniClass cls;
    cls.id = rd<uint32_t>(e);
    const uint32_t head = rd<uint32_t>(e + 4);
    cls.flags = rd<uint32_t>(e + 8);
    cls.words[0] = rd<uint16_t>(e + 0x0C);
    cls.words[1] = rd<uint16_t>(e + 0x0E);
    cls.actionDuration = rd<int16_t>(e + 0x10);

    std::set<uint32_t> seen;
    for (uint32_t p = head; p != 0;) {
      const std::string where = "ANI: class " + std::to_string(cls.id) + ": ";
      if (p > file.size() || file.size() - p < kAniAnimationSize) return fail(where + "animation outside the file");
      if (!seen.insert(p).second) return fail(where + "animation list loops");
      const uint8_t* a = file.data() + p;
      AniAnimation anim;
      anim.kind = rd<uint32_t>(a);
      anim.id = rd<uint32_t>(a + 4);
      const uint32_t bankOffset = rd<uint32_t>(a + 8);
      anim.footFrame[0] = rd<float>(a + 0x0C);
      anim.footFrame[1] = rd<float>(a + 0x10);
      anim.footSound[0] = rd<int16_t>(a + 0x14);
      anim.footSound[1] = rd<int16_t>(a + 0x16);
      anim.name = fixedFieldToUtf8(reinterpret_cast<const char*>(a + 0x1C), 8);
      if (bankOffset != 0) {
        auto bank = parseAnimBank(file, bankOffset);
        if (!bank) return fail(where + "animation " + std::to_string(anim.id) + ": " + bank.error());
        anim.bank = std::move(bank.value());
        anim.hasBank = true;
      }
      cls.animations.push_back(std::move(anim));
      p = rd<uint32_t>(a + 0x18);
    }
    result.classes.push_back(std::move(cls));
  }
  return result;
}

}  // namespace omikron::formats
