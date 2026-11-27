#include "formats/ctl.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <memory>

#include "core/orig_addr.h"
#include "core/text.h"

namespace omikron::formats {

namespace {

constexpr size_t kHeaderSize = 0x58, kTableSize = 0x20, kMoveSize = 0x58, kProfileSize = 0x9C;

template <class T>
T rd(const uint8_t* p) {
  T v;
  std::memcpy(&v, p, sizeof v);
  return v;
}

std::string upper12(const char* p) {
  std::string s(p, strnlen(p, 12));
  for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

}  // namespace

const CtlTable* CtlFile::findTable(uint32_t id) const {
  ORIG_ADDR(0x0046ace0);  // FindAnimationById
  for (const CtlTable& t : tables)
    if (t.id == id) return &t;
  return nullptr;
}

int CtlFile::firstTable() const {
  ORIG_ADDR(0x0046ad90);  // FindStartTable
  for (size_t i = 0; i < tables.size(); ++i)
    if (tables[i].flags & 1) return static_cast<int>(i);
  return -1;
}

CtlRef CtlFile::startMove(int table) const {
  ORIG_ADDR(0x0047dd40);  // FindTableStartMove
  if (table < 0 || static_cast<size_t>(table) >= tables.size()) return {};
  const auto& moves = tables[static_cast<size_t>(table)].moves;
  for (size_t i = 0; i < moves.size(); ++i)
    if (moves[i].flags & ctl_flag::Start) return {table, static_cast<int>(i)};
  return {};
}

const CtlProfile* CtlFile::findProfile(uint32_t id) const {
  ORIG_ADDR(0x0045dcb0);  // FindControlEntry
  for (const CtlProfile& p : profiles)
    if (p.id == id) return &p;
  return nullptr;
}

// The original only checks the magic and the list and link resolution (`Parent not found`, `Child not found`, missing link:
// loading fails).
// Deviation: any read past the end of the file is also an error here.
Result<CtlFile> parseCtl(std::span<const uint8_t> file) {
  ORIG_ADDR(0x0045d270);  // InitControlFile
  if (file.size() < kHeaderSize || rd<uint32_t>(file.data()) != kCtlMagic) return fail("CTL: missing \"CE70\" magic");
  const uint8_t* base = file.data();
  const size_t size = file.size();

  CtlFile ctl;
  ctl.headerFlags = rd<uint32_t>(base + 4);
  const uint32_t tableCount = rd<uint32_t>(base + 0x0C);
  size_t pos = kHeaderSize + static_cast<size_t>(tableCount) * kTableSize;
  if (tableCount > size || pos > size) return fail("CTL: truncated group table");

  // 1. The tables, then their move arrays in order.
  struct Raw {  // raw move fields, before the trailing sections
    const uint8_t* e;
  };
  std::vector<std::vector<Raw>> raws(tableCount);
  ctl.tables.resize(tableCount);
  for (uint32_t t = 0; t < tableCount; ++t) {
    const uint8_t* b = base + kHeaderSize + static_cast<size_t>(t) * kTableSize;
    CtlTable& table = ctl.tables[t];
    table.id = rd<uint32_t>(b);
    const uint32_t n = rd<uint32_t>(b + 4);
    table.flags = rd<uint32_t>(b + 8);
    table.name = fixedFieldToUtf8(reinterpret_cast<const char*>(b + 0x14), 12);
    if (n > (size - pos) / kMoveSize) return fail("CTL: truncated move array");
    table.moves.resize(n);
    raws[t].resize(n);
    for (uint32_t k = 0; k < n; ++k) {
      const uint8_t* e = base + pos + static_cast<size_t>(k) * kMoveSize;
      raws[t][k].e = e;
      CtlMove& m = table.moves[k];
      m.fileOffset = static_cast<uint32_t>(pos + static_cast<size_t>(k) * kMoveSize);
      m.id = rd<uint32_t>(e);
      m.inputMask = rd<uint32_t>(e + 4);
      m.flags = rd<uint32_t>(e + 8);
      m.combat = rd<uint32_t>(e + 0x0C);
      m.windowStart = rd<float>(e + 0x10);
      m.windowEnd = rd<float>(e + 0x14);
      m.startFrame = rd<float>(e + 0x18);
      m.mode = rd<uint16_t>(e + 0x4C);
      m.blend = rd<uint16_t>(e + 0x4E);
      m.phase = rd<uint16_t>(e + 0x50);
      m.hold = rd<uint16_t>(e + 0x52);
      m.priority = rd<uint16_t>(e + 0x54);
    }
    pos += static_cast<size_t>(n) * kMoveSize;
  }

  auto forEachMove = [&](auto&& fn) {
    for (uint32_t t = 0; t < tableCount; ++t)
      for (size_t k = 0; k < ctl.tables[t].moves.size(); ++k) fn(t, k, ctl.tables[t].moves[k], raws[t][k].e);
  };
  auto take = [&](size_t bytes, const char* what) -> const uint8_t* {
    if (pos > size || bytes > size - pos) return nullptr;
    const uint8_t* p = base + pos;
    pos += bytes;
    (void)what;
    return p;
  };
  const std::string truncated = "CTL: truncated section: ";

  // 2. Names (12 bytes) of moves without bits 0x8002.
  bool ok = true;
  forEachMove([&](uint32_t, size_t, CtlMove& m, const uint8_t*) {
    if (!ok || (m.flags & 0x8002)) return;
    const uint8_t* p = take(12, "names");
    if (!p) { ok = false; return; }
    m.name = fixedFieldToUtf8(reinterpret_cast<const char*>(p), 12);
  });
  if (!ok) return fail(truncated + "names");

  // 3. Child lists (byte +0x57), then parent lists (byte +0x56): ids, resolved below.
  std::vector<std::vector<uint32_t>> childIds, parentIds;
  auto readLists = [&](size_t countOffset, std::vector<std::vector<uint32_t>>& out, const char* what) {
    forEachMove([&](uint32_t, size_t, CtlMove&, const uint8_t* e) {
      std::vector<uint32_t> ids;
      const uint8_t n = e[countOffset];
      if (n && ok) {
        const uint8_t* p = take(static_cast<size_t>(n) * 4, what);
        if (!p) { ok = false; return; }
        for (uint8_t i = 0; i < n; ++i) ids.push_back(rd<uint32_t>(p + i * 4));
      }
      out.push_back(std::move(ids));
    });
  };
  readLists(0x57, childIds, "children");
  if (!ok) return fail(truncated + "children");
  readLists(0x56, parentIds, "parents");
  if (!ok) return fail(truncated + "parents");

  // 4. Optional blocks: rotation (0x140), translation (0x280), message (0x10), hit (0x2000000), each for all moves in order.
  forEachMove([&](uint32_t, size_t, CtlMove& m, const uint8_t*) {
    if (!ok || !(m.flags & 0x140)) return;
    const uint8_t* p = take(0x18, "rotation");
    if (!p) { ok = false; return; }
    m.hasRotation = true;
    m.rotation = {rd<float>(p), rd<float>(p + 4), {rd<float>(p + 8), rd<float>(p + 12), rd<float>(p + 16)}};
  });
  forEachMove([&](uint32_t, size_t, CtlMove& m, const uint8_t*) {
    if (!ok || !(m.flags & 0x280)) return;
    const uint8_t* p = take(0x14, "translation");
    if (!p) { ok = false; return; }
    m.hasTranslation = true;
    m.translation = {rd<float>(p), rd<float>(p + 4), {rd<float>(p + 8), rd<float>(p + 12), rd<float>(p + 16)}};
  });
  forEachMove([&](uint32_t, size_t, CtlMove& m, const uint8_t*) {
    if (!ok || !(m.flags & 0x10)) return;
    const uint8_t* p = take(0x0C, "message");
    if (!p) { ok = false; return; }
    m.message = fixedFieldToUtf8(reinterpret_cast<const char*>(p), 12);
  });
  forEachMove([&](uint32_t, size_t, CtlMove& m, const uint8_t*) {
    if (!ok || !(m.flags & 0x2000000)) return;
    const uint8_t* p = take(0x28, "hit");
    if (!p) { ok = false; return; }
    m.hasHit = true;
    for (int i = 0; i < 10; ++i) m.hit.words[static_cast<size_t>(i)] = rd<uint32_t>(p + i * 4);
  });
  if (!ok) return fail(truncated + "move blocks");

  // 5. Combat profiles: the records, then each profile's item arrays (12 groups), then the action lists.
  const uint32_t profileCount = rd<uint32_t>(base + 0x4C);
  if (profileCount > (size - std::min(pos, size)) / kProfileSize) return fail(truncated + "profiles");
  const size_t profileBase = pos;
  pos += static_cast<size_t>(profileCount) * kProfileSize;
  ctl.profiles.resize(profileCount);
  struct ItemRef {
    size_t profile, group, count, offset;
  };
  std::vector<ItemRef> arrays;
  for (uint32_t r = 0; r < profileCount; ++r) {
    const uint8_t* p = base + profileBase + static_cast<size_t>(r) * kProfileSize;
    CtlProfile& prof = ctl.profiles[r];
    prof.id = rd<uint32_t>(p);
    for (int i = 0; i < 4; ++i) prof.delays[static_cast<size_t>(i)] = rd<uint16_t>(p + 4 + i * 2);
    for (size_t g = 0; g < 12; ++g) {
      prof.groups[g].weight = rd<uint32_t>(p + 0x0C + g * 12);
      const uint32_t count = rd<uint32_t>(p + 0x10 + g * 12);
      if (count > (size - std::min(pos, size)) / 0x10) return fail(truncated + "profile items");
      arrays.push_back({r, g, count, pos});
      pos += static_cast<size_t>(count) * 0x10;
    }
  }
  for (const ItemRef& a : arrays) {
    CtlProfileGroup& group = ctl.profiles[a.profile].groups[a.group];
    for (size_t i = 0; i < a.count; ++i) {
      const uint8_t* it = base + a.offset + i * 0x10;
      CtlProfileItem item;
      item.number = rd<uint32_t>(it);
      item.extra = rd<uint32_t>(it + 0x0C);
      const uint32_t n = rd<uint32_t>(it + 4);
      if (n) {
        const uint8_t* p = take(static_cast<size_t>(n) * 4, "actions");
        if (!p) return fail(truncated + "profile actions");
        for (uint32_t k = 0; k < n; ++k) item.actions.push_back(rd<uint32_t>(p + k * 4));
      }
      group.items.push_back(std::move(item));
    }
  }

  // 6. Voices: {u32 n; u32 ?; n x 0x20} for moves with bit 3 of byte +0x4C.
  forEachMove([&](uint32_t, size_t, CtlMove& m, const uint8_t* e) {
    if (!ok || !(e[0x4C] & 8)) return;
    const uint8_t* head = take(8, "voices");
    if (!head) { ok = false; return; }
    const uint32_t n = rd<uint32_t>(head);
    const uint8_t* p = take(static_cast<size_t>(n) * 0x20, "voices");
    if (!p) { ok = false; return; }
    for (uint32_t k = 0; k < n; ++k) {
      const uint8_t* q = p + static_cast<size_t>(k) * 0x20;
      CtlVoice v;
      v.lifetime = rd<float>(q);
      v.rangeStart = rd<float>(q + 4);
      v.rangeEnd = rd<float>(q + 8);
      v.trigger = rd<float>(q + 0x0C);
      v.color = rd<uint32_t>(q + 0x10);
      v.sprite = rd<int16_t>(q + 0x14);
      v.sound = rd<int16_t>(q + 0x16);
      v.node = q[0x18];
      v.flags = q[0x19];
      v.scale = rd<float>(q + 0x1C);
      m.voices.push_back(v);
    }
  });
  if (!ok) return fail(truncated + "voices");

  // 7. Banks: {u32 size; bank} for each named move, unless a move with the same name (case-insensitive, 12 bytes) already has one.
  std::vector<std::pair<std::string, int>> bankByName;  // first move with this name -> its bank
  forEachMove([&](uint32_t, size_t, CtlMove& m, const uint8_t*) {
    if (!ok || (m.flags & 0x8002)) return;
    const std::string key = upper12(m.name.c_str());
    const auto found = std::find_if(bankByName.begin(), bankByName.end(), [&](const auto& kv) { return kv.first == key; });
    if (found != bankByName.end()) {
      m.bank = found->second;
      return;
    }
    const uint8_t* head = take(4, "bank");
    if (!head) { ok = false; return; }
    const uint32_t bytes = rd<uint32_t>(head);
    if (bytes > size - pos) { ok = false; return; }
    // `LoadControlEffectBank` relocates the bank in place in the loaded file: keys read past the array are the bytes that follow
    // in its block (beyond it, the next bank's relocated header is not reproduced).
    const std::span<const uint8_t> block = file.subspan(pos, bytes);
    auto bank = parseAnimBank(block, 0, std::make_shared<const std::vector<uint8_t>>(block.begin(), block.end()));
    if (!bank) { ok = false; return; }
    pos += bytes;
    ctl.banks.push_back(std::move(bank.value()));
    m.bank = static_cast<int>(ctl.banks.size()) - 1;
    bankByName.emplace_back(key, m.bank);
  });
  if (!ok) return fail(truncated + "animation banks");
  ctl.end = pos;

  // 8. Links: parents and children looked up by id in the move's table, the link in all tables (`FindTableEntry`, 0x47db90).
  size_t flat = 0;
  for (uint32_t t = 0; t < tableCount; ++t) {
    auto& moves = ctl.tables[t].moves;
    auto inTable = [&](uint32_t id) -> int {
      for (size_t i = 0; i < moves.size(); ++i)
        if (moves[i].id == id) return static_cast<int>(i);
      return -1;
    };
    for (size_t k = 0; k < moves.size(); ++k, ++flat) {
      for (uint32_t id : parentIds[flat]) {
        const int i = inTable(id);
        if (i < 0) return fail("CTL: parent not found in table " + ctl.tables[t].name);
        moves[k].parents.push_back(i);
      }
      for (uint32_t id : childIds[flat]) {
        const int i = inTable(id);
        if (i < 0) return fail("CTL: child not found in table " + ctl.tables[t].name);
        moves[k].children.push_back(i);
      }
      const uint32_t linkId = rd<uint32_t>(raws[t][k].e + 0x28);
      if (linkId != 0) {
        CtlRef found;
        for (size_t tt = 0; tt < ctl.tables.size() && !found.valid(); ++tt)
          for (size_t i = 0; i < ctl.tables[tt].moves.size(); ++i)
            if (ctl.tables[tt].moves[i].id == linkId) {
              found = {static_cast<int>(tt), static_cast<int>(i)};
              break;
            }
        if (!found.valid()) return fail("CTL: link not found (move " + std::to_string(moves[k].id) + ")");
        moves[k].link = found;
      }
    }
  }
  return ctl;
}

}  // namespace omikron::formats
