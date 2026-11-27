#include "formats/iam_container.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <string>

#include "core/orig_addr.h"

namespace omikron::formats {

namespace {

constexpr size_t kPageSize = 0x800;
constexpr size_t kEntriesPerPage = 256;
constexpr size_t kMaxPages = 64;  // safety limit: the original only ever reads one page at a time

}  // namespace

Result<IamContainer> IamContainer::parse(std::vector<uint8_t> file) {
  ORIG_ADDR(0x0040ff90);  // LoadResourceEntry (mode <= 0: directory)

  IamContainer c;
  uint64_t firstData = std::numeric_limits<uint64_t>::max();
  size_t pages = 0;
  std::vector<IamEntry> entries;

  for (;;) {
    if ((pages + 1) * kPageSize > file.size()) return fail("IAM: truncated page directory");
    for (size_t i = 0; i < kEntriesPerPage; ++i) {
      IamEntry e;
      std::memcpy(&e, file.data() + pages * kPageSize + i * sizeof(IamEntry), sizeof(IamEntry));
      if (e.offset != 0 || e.size != 0) firstData = std::min<uint64_t>(firstData, e.offset);
      entries.push_back(e);
    }
    ++pages;
    if (firstData <= pages * kPageSize) break;  // data starts here: no more pages
    if (firstData == std::numeric_limits<uint64_t>::max() || pages >= kMaxPages) {
      return fail("IAM: unterminated page directory");
    }
  }

  while (!entries.empty() && entries.back().offset == 0 && entries.back().size == 0) entries.pop_back();
  for (size_t i = 0; i < entries.size(); ++i) {
    if (uint64_t{entries[i].offset} + entries[i].size > file.size()) {
      return fail("IAM: entry " + std::to_string(i) + " outside the file");
    }
  }
  c.file_ = std::move(file);
  c.entries_ = std::move(entries);
  return c;
}

Result<std::span<const uint8_t>> IamContainer::record(size_t index) const {
  if (index >= entries_.size()) return fail("IAM: entry " + std::to_string(index) + " does not exist");
  const IamEntry& e = entries_[index];
  if (e.offset == 0 && e.size == 0) return fail("IAM: entry " + std::to_string(index) + " is empty");
  return std::span<const uint8_t>(file_).subspan(e.offset, e.size);
}

Result<std::span<const uint8_t>> fixedStrideRecord(std::span<const uint8_t> file, uint32_t stride,
                                                   uint32_t index, uint32_t size) {
  ORIG_ADDR(0x0040ff90);  // LoadResourceEntry (mode >= 1: fixed stride)
  const uint64_t offset = uint64_t{stride} * index;
  if (offset + size > file.size()) return fail("IAM: entry " + std::to_string(index) + " outside the file");
  return file.subspan(offset, size);
}

}  // namespace omikron::formats
