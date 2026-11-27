#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "core/result.h"

namespace omikron::formats {

// Decompresses an LZSS stream into `dst` and returns the number of bytes written.
// Deviation: the original checks nothing; out-of-bounds reads, writes and back-references fail here.
Result<size_t> decompressLzss(std::span<const uint8_t> src, std::span<uint8_t> dst);

}  // namespace omikron::formats
