#include "formats/scx.h"

#include <cstring>

#include "core/orig_addr.h"
#include "core/text.h"

namespace omikron::formats {

namespace {

constexpr uint32_t kMagic = 0x00DEAD00;
constexpr uint32_t kVersion = 5;
constexpr uint32_t kEnd = 0xDEADFFFF;
constexpr size_t kHeaderSize = 0x10;
constexpr size_t kObjectSize = 0x64;
constexpr size_t kStepSize = 0x18;
constexpr size_t kNodeNameSize = 0x15;

// Bounded payload reader; an out-of-bounds read is where the original reads neighbouring memory.
class Reader {
 public:
  Reader(std::span<const uint8_t> data) : d_(data) {}
  size_t pos() const { return pos_; }
  size_t size() const { return d_.size(); }
  bool has(uint64_t n) const { return pos_ + n <= d_.size(); }
  bool u32(uint32_t& v) {
    if (!has(4)) return false;
    std::memcpy(&v, d_.data() + pos_, 4);
    pos_ += 4;
    return true;
  }
  const uint8_t* take(uint64_t n) {
    if (!has(n)) return nullptr;
    const uint8_t* p = d_.data() + pos_;
    pos_ += static_cast<size_t>(n);
    return p;
  }
  void seek(size_t p) { pos_ = p; }

 private:
  std::span<const uint8_t> d_;
  size_t pos_ = 0;
};

template <class T>
T rd(const uint8_t* p) {
  T v;
  std::memcpy(&v, p, sizeof v);
  return v;
}

std::string text(const uint8_t* p, size_t n) { return fixedFieldToUtf8(reinterpret_cast<const char*>(p), n); }

ScxCommand command(const uint8_t* p) {
  ScxCommand c;
  c.code = rd<uint32_t>(p);
  c.paramCount = rd<uint32_t>(p + 4);
  c.firstParam = rd<uint32_t>(p + 8);
  c.next = rd<int32_t>(p + 0xC);
  c.limit = rd<uint32_t>(p + 0x10);
  c.counter = rd<uint32_t>(p + 0x14);
  return c;
}

}  // namespace

const ScxObject* Scx::findByName(const std::string& name) const {
  for (const ScxObject& o : objects) {
    if (o.name == name) return &o;
  }
  return nullptr;
}

const ScxObject* Scx::findById(int16_t id) const {
  for (const ScxObject& o : objects) {
    if (o.id == id) return &o;
  }
  return nullptr;
}

// The original relocates the file in place; key, take and editing ids become the earliest element with that id (unknown id: failure).
static Result<ScxCameraFile> parseCameraFile(std::span<const uint8_t> c) {
  ORIG_ADDR(0x0049eef0);  // ParseCameraFile
  if (c.size() < 0x24) return Error{"SCX: camera file too short"};
  const uint32_t version = rd<uint32_t>(c.data());
  if (version != 3) return Error{"SCX: camera file version " + std::to_string(version) + " (expected 3)"};
  const uint32_t nA = rd<uint32_t>(c.data() + 4), nB = rd<uint32_t>(c.data() + 8), nC = rd<uint32_t>(c.data() + 12), nD = rd<uint32_t>(c.data() + 16);
  const uint64_t fixed = 0x24 + 0x34ull * nA + 0x1Cull * nB + 0x18ull * nC + 0x20ull * nD;
  if (fixed > c.size()) return Error{"SCX: truncated camera file"};
  ScxCameraFile f;
  size_t o = 0x24;
  std::vector<uint32_t> stateIds(nA), keyIds(nB), takeIds(nC);
  for (uint32_t i = 0; i < nA; ++i, o += 0x34) {
    const uint8_t* b = c.data() + o;
    ScxCameraState s;
    stateIds[i] = rd<uint32_t>(b);
    for (int k = 0; k < 3; ++k) {
      s.position[k] = rd<float>(b + 0x10 + 4 * k);
      s.target[k] = rd<float>(b + 0x1C + 4 * k);
    }
    s.roll = rd<float>(b + 0x28);
    s.fov = rd<float>(b + 0x2C);
    f.states.push_back(s);
  }
  const auto firstIndex = [](const std::vector<uint32_t>& ids, uint32_t id) -> int64_t {
    for (size_t i = 0; i < ids.size(); ++i) {
      if (ids[i] == id) return static_cast<int64_t>(i);
    }
    return -1;
  };
  for (uint32_t i = 0; i < nB; ++i, o += 0x1C) {
    const uint8_t* b = c.data() + o;
    keyIds[i] = rd<uint32_t>(b);
    const int64_t state = firstIndex(stateIds, rd<uint32_t>(b + 4));
    if (state < 0) return Error{"SCX: camera key refers to a missing state"};
    f.keys.push_back({static_cast<uint32_t>(state), rd<float>(b + 8)});
  }
  const size_t takeTable = o;
  o += 0x18ull * nC;
  for (uint32_t i = 0; i < nC; ++i) {
    const uint8_t* b = c.data() + takeTable + 0x18ull * i;
    takeIds[i] = rd<uint32_t>(b);
    const uint16_t n = rd<uint16_t>(b + 0xE);
    if (o + 4ull * n > c.size()) return Error{"SCX: truncated camera take"};
    ScxCameraTake t;
    for (uint16_t k = 0; k < n; ++k, o += 4) {
      const int64_t key = firstIndex(keyIds, rd<uint32_t>(c.data() + o));
      if (key < 0) return Error{"SCX: camera take refers to a missing key"};
      t.keys.push_back(static_cast<uint32_t>(key));
    }
    f.takes.push_back(std::move(t));
  }
  const size_t editingTable = o;
  o += 0x20ull * nD;
  for (uint32_t i = 0; i < nD; ++i) {
    const uint8_t* b = c.data() + editingTable + 0x20ull * i;
    ScxCameraEditing e;
    e.key = b[0];
    e.duration = rd<uint32_t>(b + 0x18);
    e.objectId = rd<uint16_t>(b + 0x1C);
    const uint16_t n = rd<uint16_t>(b + 0xC);
    if (o + 4ull * n > c.size()) return Error{"SCX: truncated camera editing"};
    for (uint16_t k = 0; k < n; ++k, o += 4) {
      const int64_t take = firstIndex(takeIds, rd<uint32_t>(c.data() + o));
      if (take < 0) return Error{"SCX: camera editing refers to a missing take"};
      e.takes.push_back(static_cast<uint32_t>(take));
    }
    f.editings.push_back(std::move(e));
  }
  return f;
}

const ScxCameraEditing* ScxCameraFile::findEditing(uint8_t key) const {
  ORIG_ADDR(0x0049f210);  // FindCameraEditingByKey
  for (const ScxCameraEditing& e : editings) {
    if (e.key == key) return &e;
  }
  return nullptr;
}

// Stores `key` in the first free byte of +0x5E..+0x61 of object `objectId`; already stored: nothing. No such object or four
// editings already: the original prints a script warning and the editing has no effect.
static void linkCameraEditing(Scx& scx, uint8_t key, int16_t objectId) {
  ORIG_ADDR(0x0049f230);  // LinkCameraEditingToScript
  ScxObject* target = nullptr;
  for (ScxObject& o : scx.objects) {
    if (o.id == objectId) {
      target = &o;
      break;
    }
  }
  if (!target) return;
  for (uint8_t k : target->cameraKeys) {
    if (k == key) return;
  }
  for (uint8_t& k : target->cameraKeys) {
    if (k == 0) {
      k = key;
      return;
    }
  }
}


// Deviation: a payload overrun is an error (the original prints a message and leaves the loop counting the read as a success),
// and so is a malformed 3DP, 3DA or sprite block (the original returns an empty path or fails).
Result<Scx> parseScx(std::span<const uint8_t> file) {
  ORIG_ADDR(0x00449750);  // LoadSCXScene

  if (file.size() < kHeaderSize) return fail("SCX: file too short");
  if (rd<uint32_t>(file.data()) != kMagic) return fail("SCX: missing 0x00DEAD00 magic (Bad Format)");
  const uint32_t version = rd<uint32_t>(file.data() + 4);
  if (version != kVersion) return fail("SCX: version " + std::to_string(version) + " (expected 5)");
  // +0x08: read and ignored (always 8).
  const uint32_t payloadSize = rd<uint32_t>(file.data() + 0xC);
  if (kHeaderSize + static_cast<uint64_t>(payloadSize) > file.size()) return fail("SCX: truncated payload");

  Scx scx;
  scx.payloadSize = payloadSize;
  Reader r(file.subspan(kHeaderSize, payloadSize));
  size_t blockPos = kHeaderSize + payloadSize;  // block area after the payload, read in tag order
  std::vector<ScxPathFile> pathFiles;

  // Reads a block prefix of `words` dwords (the first is the prefix position); false if the file is truncated.
  auto prefix = [&](size_t words, uint32_t* out) {
    if (blockPos + words * 4 > file.size()) return false;
    for (size_t i = 0; i < words; ++i) out[i] = rd<uint32_t>(file.data() + blockPos + 4 * i);
    return true;
  };

  auto truncated = [](const char* what) { return fail(std::string("SCX: ") + what + " overruns the payload"); };

  uint32_t tag = 0;
  for (;;) {
    if (!r.u32(tag)) return fail("SCX: payload ends before 0xDEADFFFF");
    if (tag == kEnd) break;
    switch (tag) {
      case 0xDEAD0000: {  // 3D paths, 0x20 each
        uint32_t n;
        if (!r.u32(n)) return truncated("3DP table");
        for (uint32_t i = 0; i < n; ++i) {
          const uint8_t* p = r.take(0x20);
          if (!p) return truncated("3DP table");
          scx.sounds3d.push_back({text(p, 0x18), rd<uint32_t>(p + 0x1C)});
        }
        for (uint32_t i = 0; i < n; ++i) {
          uint32_t pre[2];
          if (!prefix(2, pre) || blockPos + 8 + static_cast<uint64_t>(pre[1]) > file.size()) return fail("SCX: truncated 3DP block");
          // `Load3DSoundParameterFile`: u32 n; n x { char[0x14] name, u32 duration (last key time), u32 m, m x 0x20 bytes }.
          Reader b(file.subspan(blockPos + 8, pre[1]));
          uint32_t count;
          if (!b.u32(count)) return fail("SCX: empty 3DP block");
          ScxPathFile pf;
          for (uint32_t k = 0; k < count; ++k) {
            const uint8_t* head = b.take(0x14);
            uint32_t duration, keys;
            if (!head || !b.u32(duration) || !b.u32(keys)) return fail("SCX: truncated 3DP path");
            const uint8_t* raw = b.take(static_cast<uint64_t>(keys) * 0x20);
            if (!raw) return fail("SCX: truncated 3DP path keys");
            ScxPath path;
            path.name = text(head, 0x14);
            path.duration = duration;
            path.keys.resize(keys);
            for (uint32_t j = 0; j < keys; ++j) {
              ScxKey& key = path.keys[j];
              const uint8_t* q = raw + static_cast<size_t>(j) * 0x20;
              key.time = rd<uint32_t>(q);
              for (int c = 0; c < 3; ++c) key.position[c] = rd<float>(q + 4 + 4 * c);
              for (int c = 0; c < 4; ++c) key.rotation[c] = rd<float>(q + 0x10 + 4 * c);
            }
            pf.push_back(std::move(path));
          }
          if (b.pos() != pre[1]) return fail("SCX: 3DP block size does not match its content");
          pathFiles.push_back(std::move(pf));
          scx.blocks.push_back({ScxBlock::Kind::Path3dp, static_cast<uint32_t>(blockPos), pre[1], 0, blockPos + 8});
          blockPos += 8 + pre[1];
        }
        break;
      }
      case 0xDEAD0001: {  // animation banks, 0x24 each
        uint32_t n;
        if (!r.u32(n)) return truncated("3DA table");
        for (uint32_t i = 0; i < n; ++i) {
          const uint8_t* p = r.take(0x24);
          if (!p) return truncated("3DA table");
          scx.anims.push_back({text(p, 0x18), rd<uint32_t>(p + 0x20)});
        }
        for (uint32_t i = 0; i < n; ++i) {
          uint32_t pre[2];
          if (!prefix(2, pre) || pre[1] < 8 || blockPos + 8 + static_cast<uint64_t>(pre[1]) > file.size()) return fail("SCX: truncated 3DA block");
          // `ReadAnimationBank`: nFrames, nNodes, then nNodes tracks of 0x28 bytes.
          ScxAnimInfo info{rd<uint32_t>(file.data() + blockPos + 8), rd<uint32_t>(file.data() + blockPos + 12)};
          if (pre[1] < static_cast<uint64_t>(info.nodeCount) * 0x28 + 4) return fail("SCX: 3DA bank too small for its tracks");
          scx.animInfo.push_back(info);
          auto bank = parseAnimBank(file, blockPos + 8);
          if (!bank.ok()) return fail("SCX: 3DA bank: " + bank.error());
          scx.animBanks.push_back(std::make_shared<const AnimBank>(std::move(bank.value())));
          scx.blocks.push_back({ScxBlock::Kind::Anim3da, static_cast<uint32_t>(blockPos), pre[1], 0, blockPos + 8});
          blockPos += 8 + pre[1];
        }
        break;
      }
      case 0xDEAD0002: {  // scene objects
        uint32_t n;
        if (!r.u32(n)) return truncated("object table");
        const uint8_t* headers = r.take(static_cast<uint64_t>(n) * kObjectSize);
        if (!headers) return truncated("object headers");
        uint32_t paramCount;
        if (!r.u32(paramCount)) return truncated("parameter pool");
        const uint8_t* poolBytes = r.take(static_cast<uint64_t>(paramCount) * 4);
        if (!poolBytes) return truncated("parameter pool");
        scx.params.resize(paramCount);
        if (paramCount) std::memcpy(scx.params.data(), poolBytes, static_cast<size_t>(paramCount) * 4);

        scx.objects.resize(n);
        for (uint32_t i = 0; i < n; ++i) {
          const uint8_t* h = headers + static_cast<size_t>(i) * kObjectSize;
          ScxObject& o = scx.objects[i];
          o.name = text(h + 0x04, 0x14);
          o.id = rd<int16_t>(h + 0x1A);
          o.layer = 0;                                   // `ResetSceneObjectFlags`
          o.flags = rd<uint16_t>(h + 0x1E) & 0xFFF0;     // same
          o.currentStep = rd<uint32_t>(h + 0x24);
          o.loopCount = rd<int32_t>(h + 0x34);
          o.iteration = rd<uint32_t>(h + 0x38);
          o.time = rd<float>(h + 0x58);
          o.active = h[0x5C];
          o.lock = h[0x5D];
        }

        for (uint32_t i = 0; i < n; ++i) {
          ScxObject& o = scx.objects[i];
          const uint8_t* h = headers + static_cast<size_t>(i) * kObjectSize;
          const uint8_t* flag = r.take(1);
          if (!flag) return truncated("object link");
          if (*flag != 0) {
            const uint8_t* name = r.take(kNodeNameSize);
            if (!name) return truncated("parent object name");
            o.hasLink = true;
            o.linkName = text(name, kNodeNameSize);
          }
          const uint32_t nSteps = rd<uint32_t>(h + 0x20), nCmds = rd<uint32_t>(h + 0x2C);
          const uint8_t* steps = r.take(static_cast<uint64_t>(nSteps) * kStepSize);
          const uint8_t* cmds = steps ? r.take(static_cast<uint64_t>(nCmds) * kStepSize) : nullptr;
          if (!steps || !cmds) return truncated("steps and commands");
          // Relocation checks of `Script_FunctionsIndexesToAdresses` (0x44a070) for commands, inlined for steps: the parameter
          // index must be in the pool, the next index in the object's commands (-1: end). An error stops the load.
          auto relocate = [&](const uint8_t* base, uint32_t count, std::vector<ScxCommand>& out) -> bool {
            out.reserve(count);
            for (uint32_t k = 0; k < count; ++k) {
              ScxCommand c = command(base + static_cast<size_t>(k) * kStepSize);
              if (c.firstParam >= paramCount) return false;
              if (c.next != -1 && (c.next < 0 || static_cast<uint32_t>(c.next) >= nCmds)) return false;
              out.push_back(c);
            }
            return true;
          };
          if (!relocate(steps, nSteps, o.steps) || !relocate(cmds, nCmds, o.commands)) {
            return fail("SCX: object \"" + o.name + "\": parameter or command index out of range");
          }
          for (std::vector<std::string>* table : {&o.nodeNames, &o.cameraNames}) {
            uint32_t m;
            if (!r.u32(m)) return truncated("object name table");
            if (!r.take(static_cast<uint64_t>(m) * 8)) return truncated("object name table");  // pointers and handles
            for (uint32_t k = 0; k < m; ++k) {
              const uint8_t* name = r.take(kNodeNameSize);
              if (!name) return truncated("script object names");
              table->push_back(text(name, kNodeNameSize));
            }
          }
        }

        // Links by name: the parent is searched in the whole table (`FindSceneObjectByName`, first match). All headers are read at
        // once, so processing order does not affect the search.
        for (uint32_t i = 0; i < n; ++i) {
          ScxObject& o = scx.objects[i];
          if (!o.hasLink) continue;
          int32_t found = -1;
          for (uint32_t k = 0; k < n; ++k) {
            if (scx.objects[k].name == o.linkName) {
              found = static_cast<int32_t>(k);
              break;
            }
          }
          if (found < 0) continue;
          ScxObject& p = scx.objects[static_cast<size_t>(found)];
          // The loader clears both links before `LinkSceneObject` (0x44b280), which then has no old link to break: the former partner
          // of an already linked object keeps its link (asymmetry kept). A self-link does nothing else.
          o.partner = -1;
          p.partner = -1;
          if (&o == &p) continue;
          o.partner = found;
          p.partner = static_cast<int32_t>(i);
          o.lock = 1;
          p.lock = 0;
          // `TransferLinkedObjectVisibility` (0x44b300) on the member with the active bit: it plays, its partner waits.
          ScxObject* active = nullptr;
          if ((o.active & 1) != 0) active = &o;
          else if ((p.active & 1) != 0) active = &p;
          if (active) {
            ScxObject* other = &scx.objects[static_cast<size_t>(active->partner)];
            active->lock = 1;
            active->active |= 1;
            other->active &= 0xFE;
            other->lock = 0;
          }
        }
        break;
      }
      case 0xDEAD0003: {  // sounds, 0x1A each
        uint32_t n;
        if (!r.u32(n)) return truncated("WAV table");
        for (uint32_t i = 0; i < n; ++i) {
          const uint8_t* p = r.take(0x1A);
          if (!p) return truncated("WAV table");
          scx.wavs.push_back({text(p, 0x16), rd<uint16_t>(p + 0x18)});
        }
        for (uint32_t i = 0; i < n; ++i) {
          uint32_t pre[2];
          if (!prefix(2, pre) || blockPos + 8 + static_cast<uint64_t>(pre[1]) > file.size()) return fail("SCX: truncated WAV block");
          scx.blocks.push_back({ScxBlock::Kind::Wav, static_cast<uint32_t>(blockPos), pre[1], 0, blockPos + 8});
          blockPos += 8 + pre[1];
        }
        break;
      }
      case 0xDEAD0004: {  // sprites, 0x24 each; the editor junk after them goes through the unknown-tag rule
        uint32_t n;
        if (!r.u32(n)) return truncated("sprite table");
        for (uint32_t i = 0; i < n; ++i) {
          const uint8_t* p = r.take(0x24);
          if (!p) return truncated("sprite table");
          scx.sprites.push_back({text(p, 0x17), rd<uint16_t>(p + 0x20)});
        }
        for (uint32_t i = 0; i < n; ++i) {
          uint32_t pre[3];  // position, 3DO model size, texture stream size
          if (!prefix(3, pre) || blockPos + 12 + static_cast<uint64_t>(pre[1]) + pre[2] > file.size()) return fail("SCX: truncated sprite block");
          scx.blocks.push_back({ScxBlock::Kind::Sprite, static_cast<uint32_t>(blockPos), pre[1], pre[2], blockPos + 12});
          blockPos += 12 + static_cast<size_t>(pre[1]) + pre[2];
        }
        break;
      }
      case 0xDEAD0005: {  // 3DO models, 0x1C each
        uint32_t n;
        if (!r.u32(n)) return truncated("model table");
        for (uint32_t i = 0; i < n; ++i) {
          const uint8_t* p = r.take(0x1C);
          if (!p) return truncated("model table");
          scx.models.push_back(text(p, 0x18));
        }
        // Scene models are never used (always n = 0); their texture stream size is not in the prefix.
        if (n != 0) return fail("SCX: scene 3DO models not supported");
        break;
      }
      case 0xDEAD0006: {  // nodes, 0x318 each
        uint32_t n;
        if (!r.u32(n)) return truncated("node table");
        if (!r.take(static_cast<uint64_t>(n) * 0xC6 * 4)) return truncated("node table");
        scx.nodeCount = n;
        break;
      }
      case 0xDEAD0007: {  // message names, 0x20 each
        uint32_t n;
        if (!r.u32(n)) return truncated("message names");
        for (uint32_t i = 0; i < n; ++i) {
          const uint8_t* p = r.take(0x20);
          if (!p) return truncated("message names");
          scx.messageNames.push_back(text(p, 0x20));
        }
        break;
      }
      case 0xDEAD0008:  // `DAT_004c7da4 = 0x100`, no data
        break;
      case 0xDEAD000A: {  // camera file in the block area
        uint32_t pre[2];
        if (!prefix(2, pre) || blockPos + 8 + static_cast<uint64_t>(pre[1]) > file.size()) return fail("SCX: truncated camera block");
        scx.hasCamera = true;
        scx.blocks.push_back({ScxBlock::Kind::Camera, static_cast<uint32_t>(blockPos), pre[1], 0, blockPos + 8});
        blockPos += 8 + pre[1];
        break;
      }
      default:
        // Unknown tag: the original advances by one dword only.
        ++scx.skippedDwords;
        break;
    }
  }
  if (r.pos() != payloadSize) return fail("SCX: bytes after 0xDEADFFFF in the payload");
  scx.blocksEnd = blockPos;
  for (const ScxBlock& b : scx.blocks) {
    if (b.kind != ScxBlock::Kind::Camera) continue;
    auto camera = parseCameraFile(file.subspan(b.dataOffset, b.size));
    if (!camera.ok()) return fail(camera.error());
    scx.camera = std::make_shared<const ScxCameraFile>(std::move(camera.value()));
    // `LoadSCXScene` clears the editing keys of all objects, then links each editing in file order.
    for (const ScxCameraEditing& e : scx.camera->editings) linkCameraEditing(scx, e.key, static_cast<int16_t>(e.objectId));
  }
  scx.pathFiles = std::make_shared<const std::vector<ScxPathFile>>(std::move(pathFiles));
  return scx;
}

}  // namespace omikron::formats
