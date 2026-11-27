#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "core/result.h"

namespace omikron::formats {

struct IamEntry {
  uint32_t offset = 0;
  uint32_t size = 0;
};

// Container with a paged directory (`IAM\SCENE`, `IAM\AREA`, `IAM\DIALOG`): 0x800-byte pages at the start of the
// file, each holding 256 `{u32 offset, u32 size}` entries; entry `i` is in page `i >> 8` at slot `i & 0xFF`.
// The data follows the pages.
class IamContainer {
 public:
  // The file stores no entry count: pages are read until the data starts, and the count is the index of
  // the last non-empty entry plus one. Rejects an entry that extends past the end of the file.
  static Result<IamContainer> parse(std::vector<uint8_t> file);

  size_t count() const { return entries_.size(); }
  const IamEntry& entry(size_t index) const { return entries_[index]; }

  // Valid as long as the container lives.
  Result<std::span<const uint8_t>> record(size_t index) const;

 private:
  std::vector<uint8_t> file_;
  std::vector<IamEntry> entries_;
};

// Fixed-stride access (`LoadResourceEntry` with mode >= 1, e.g. `IAM\OBJECT` with stride 0x800): `size` bytes
// at `stride * index`.
Result<std::span<const uint8_t>> fixedStrideRecord(std::span<const uint8_t> file, uint32_t stride,
                                                   uint32_t index, uint32_t size);

}  // namespace omikron::formats
